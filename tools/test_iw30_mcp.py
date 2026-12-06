#!/usr/bin/env python3
# Purpose: Drives ImageWalker 3.0's agent session (-mcp), served by libdesktop's agent host, end to end over its pipes
# as an MCP client does: a command line it refuses and a tier it does not know, the handshake, the tools a session
# withholds until its client grants them, the window's state, views and selection, commands refused without write, the
# bars' controls and the mode bar, the main menu opened and chosen from, folders opened and left, the Options dialog
# cancelled, and the Convert task read and set through its panel. A second session, which may write and take pictures,
# works the controls as a user does - a breadcrumb's subfolders, the mode bar, the Options button - converts a photo,
# reads back the file it wrote, takes a screenshot and reads the log. Each session draws its window out of sight and
# starts from the settings in a profile of its own. Give the program's path: CTest runs it against the program it built.

import base64
import json
import os
import queue
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib


def png_chunk(kind, data):
    body = kind + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)


def write_png(path, width, height, colour):
    """A small photograph-sized picture, made without an imaging library."""
    rows = b"".join(b"\x00" + bytes(colour) * width for _ in range(height))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) + png_chunk(b"IDAT", zlib.compress(rows)) +
                png_chunk(b"IEND", b""))


class Session:
    def __init__(self, arguments, stderr_path):
        self._stderr = open(stderr_path, "w", encoding="utf-8", errors="replace")
        self.process = subprocess.Popen(arguments, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self._stderr)
        self._lines = queue.Queue()
        self._next = 1
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for raw in self.process.stdout:
            self._lines.put(raw.decode("utf-8", errors="replace").rstrip("\r\n"))
        self._lines.put(None)

    def send(self, message):
        self.process.stdin.write((json.dumps(message) + "\n").encode("utf-8"))
        self.process.stdin.flush()

    def request(self, method, params=None, timeout=120):
        request_id = self._next
        self._next += 1
        self.send({"jsonrpc": "2.0", "id": request_id, "method": method, "params": params or {}})
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError(f"{method}: no answer in {timeout} s")
            line = self._lines.get(timeout=remaining)
            if line is None:
                raise AssertionError(f"{method}: the session ended without answering")
            try:
                message = json.loads(line)
            except json.JSONDecodeError:
                continue
            if message.get("id") == request_id:
                return message

    def start(self):
        answer = self.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                             "clientInfo": {"name": "iw30-mcp-test", "version": "1"}})
        self.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        return answer

    def call(self, name, arguments=None, timeout=120):
        """The tool's result: its structured content where it has some, else its text, and whether it failed."""
        answer = self.request("tools/call", {"name": name, "arguments": arguments or {}}, timeout)
        if "error" in answer:
            return {"error": answer["error"].get("message", "")}, True
        result = answer["result"]
        return result, bool(result.get("isError"))

    def idle(self, seconds=60):
        """Waits for the window to settle, then answers with what it shows."""
        self.call("wait_until_idle", {"timeout_s": seconds}, timeout=seconds + 30)
        return structured(self.call("ui_state")[0])

    def control_ids(self, scope):
        controls, _ = self.call("ui_controls", {"scope": scope})
        return [c["id"] for c in structured(controls).get("controls", [])]

    def tools(self):
        return [t["name"] for t in self.request("tools/list").get("result", {}).get("tools", [])]

    def close(self, timeout=60):
        try:
            self.process.stdin.close()
        except OSError:
            pass
        try:
            return self.process.wait(timeout=timeout)
        finally:
            self._stderr.close()


def text_of(result):
    return "\n".join(c.get("text", "") for c in result.get("content", []) if c.get("type") == "text")


def structured(result):
    return result.get("structuredContent", {})


def menu_rows(answer):
    """The rows of the open menu's first level an answer shows, and the buttons of its rows of buttons, by text."""
    menu = structured(answer).get("menu") or {}
    levels = menu.get("levels") or [{}]
    texts = []
    for row in levels[0].get("rows", []):
        if "text" in row:
            texts.append(row["text"])
        texts += [cell.get("text") for cell in row.get("buttons", [])]
    return texts


def same_path(a, b):
    return os.path.normcase(os.path.normpath(a or "")) == os.path.normcase(os.path.normpath(b or ""))


class Checks:
    def __init__(self):
        self.failures = 0
        self.total = 0

    def check(self, condition, message):
        self.total += 1
        if condition:
            print(f"  ok   {message}")
        else:
            self.failures += 1
            print(f"  FAIL {message}")
        return condition


def main():
    if len(sys.argv) != 2:
        print("usage: test_iw30_mcp.py <imagewalker30 executable>")
        return 2
    exe = os.path.abspath(sys.argv[1])
    checks = Checks()
    work = os.path.realpath(tempfile.mkdtemp(prefix="iw30-mcp-"))
    try:
        photos = os.path.join(work, "Photos")
        holiday = os.path.join(photos, "Holiday")
        os.makedirs(holiday)
        for name, colour in (("a.png", (200, 40, 40)), ("b.png", (40, 160, 40)), ("c.png", (40, 40, 200))):
            write_png(os.path.join(photos, name), 96, 64, colour)
        write_png(os.path.join(holiday, "beach.png"), 64, 48, (220, 200, 120))
        # Taller than the window: what zooming past fitting is seen with.
        tall = os.path.join(work, "Tall")
        os.makedirs(tall)
        write_png(os.path.join(tall, "tall.png"), 1200, 1800, (90, 140, 200))

        print("A command line the session cannot read")
        refused = subprocess.run([exe, "-mcp", "-profile:"], stdin=subprocess.DEVNULL, capture_output=True,
                                 timeout=60)
        checks.check(refused.returncode != 0 and b"profile" in refused.stderr,
                     "a profile with no folder ends the run at once, saying why on stderr")
        unknown = subprocess.run([exe, "-tool:status", "-mcp-allow:everything"], stdin=subprocess.DEVNULL,
                                 capture_output=True, timeout=60)
        try:
            problems = json.loads(unknown.stdout.decode("utf-8", errors="replace")).get("problems", [])
        except json.JSONDecodeError:
            problems = []
        checks.check(unknown.returncode == 0 and any("everything" in p for p in problems),
                     "a tier the session does not know is reported by status, not guessed at")

        print("A session that may only read")
        session = Session([exe, "-mcp", "-profile:" + os.path.join(work, "profile-read"), photos],
                          os.path.join(work, "read.stderr.txt"))
        try:
            started = session.start()
            checks.check(started.get("result", {}).get("serverInfo", {}).get("name") == "ImageWalker 3.0",
                         "the handshake names ImageWalker 3.0")
            tools = session.tools()
            checks.check({"status", "help", "ui_state", "command_list", "command_run", "ui_controls",
                          "dialog_respond", "menu_respond", "navigate", "select", "item_info", "task_state",
                          "task_set", "wait_until_idle", "log_read"} <= set(tools),
                         "the session offers libdesktop's tools and ImageWalker's own")
            checks.check("screenshot" not in tools and "ui_act" not in tools,
                         "a session granted nothing has no screenshot and no input of its own")
            status, _ = session.call("status")
            withheld = structured(status).get("withheld", [])
            checks.check({"tool": "screenshot", "needs": "-mcp-allow:capture"} in withheld and
                         {"tool": "ui_act", "needs": "-mcp-allow:write"} in withheld,
                         "status names the tools withheld and the tier each needs")

            state = session.idle()
            checks.check(same_path(state.get("folder"), photos) and state.get("items") == 4 and
                         "Holiday" in state.get("shown", []),
                         "the folder given on the command line is shown with its photos and subfolder")

            details, _ = session.call("command_run", {"command": "view_details"})
            checks.check(structured(details).get("view") == "details", "a command runs by its name")
            session.call("command_run", {"command": "view_thumbnails"})

            selected, _ = session.call("select", {"names": ["b.png"]})
            checks.check(structured(selected).get("selection") == ["b.png"] and
                         structured(selected).get("display") == "photo" and
                         structured(selected).get("shown_picture", "").endswith("b.png"),
                         "selecting a photo shows it, as a click does")

            deleted, failed = session.call("command_run", {"command": "delete"})
            checks.check(failed and "write" in text_of(deleted) and os.path.exists(os.path.join(photos, "b.png")),
                         "a command that changes files is refused without write, and changes nothing")
            rotated, rot_failed = session.call("command_run", {"command": "rotate_left"})
            checks.check(rot_failed and "write" in text_of(rotated),
                         "rotate_left is refused without write")

            # Verbose metadata toggle + Pin + Compare 2 items + Split compare
            session.call("command_run", {"command": "verbose_metadata"})
            checks.check(session.idle().get("verbose_metadata") is True,
                         "verbose_metadata turns on verbose metadata panels")
            session.call("command_run", {"command": "verbose_metadata"})
            checks.check(session.idle().get("verbose_metadata") is False,
                         "verbose_metadata toggles back off")

            session.call("select", {"names": ["a.png"]})
            session.call("command_run", {"command": "pin"})
            pinned_state = session.idle()
            checks.check(pinned_state.get("pinned", "").endswith("a.png"),
                         "pin holds the focused item for comparison")
            session.call("select", {"names": ["b.png"]})
            cmp_state = session.idle()
            checks.check(cmp_state.get("display") == "comparison",
                         "selecting a second item while one is pinned opens Compare 2 items")
            session.call("command_run", {"command": "split_compare"})
            checks.check(session.idle().get("split_compare") is True,
                         "split_compare toggles overlay curtain comparison on")
            session.call("command_run", {"command": "split_compare"})
            session.call("select", {"names": ["a.png"]})
            session.call("command_run", {"command": "pin"})
            checks.check(not session.idle().get("pinned"),
                         "pin toggles off to leave comparison")

            title = session.control_ids("title")
            mode_ids = session.control_ids("mode")
            checks.check("title/button/Favorite" in title and "title/button/Settings and more" in title and
                         "title/crumb/Photos" in title and "title/crumb-menu/Photos" in title and
                         "title/button/Folder tree" not in title,
                         "ui_controls lists Favorite star beside the address bar along with breadcrumbs and menu")
            checks.check("mode/button/Pin" not in mode_ids,
                         "Pin button has been removed from the left mode bar")
            status_ids = session.control_ids("status")
            checks.check("mode/button/Convert" in mode_ids and
                         "status/button/Options..." in status_ids and
                         "status/button/Tools" in status_ids,
                         "ui_controls lists the mode bar's modes and the status bar's buttons (incl. Tools)")

            # Star / favorite toggle pins the current folder to the left mode bar and unpins it again
            checks.check(session.idle().get("favorite") is False, "Photos starts unstarred")
            session.call("command_run", {"command": "favorite"})
            fav_on = session.idle()
            checks.check(fav_on.get("favorite") is True and "mode/button/Photos" in session.control_ids("mode"),
                         "Favorite star adds the current folder to the left mode bar")
            session.call("command_run", {"command": "favorite"})
            fav_off = session.idle()
            checks.check(fav_off.get("favorite") is False and "mode/button/Photos" not in session.control_ids("mode"),
                         "Favorite star toggles the folder back off the left mode bar")

            menu, _ = session.call("command_run", {"command": "menu"})
            rows = menu_rows(menu)
            checks.check(all(row in rows for row in ("Open folder...", "Cut", "Copy", "Paste", "Zoom in", "Play",
                                                     "Organize", "Settings", "Help", "Exit")),
                         "\"...\" opens the main menu: the Edit and Zoom rows, playing, tools, Organize, settings, "
                         "help and Exit")
            chosen, _ = session.call("menu_respond", {"choose": "Settings > Folder tree"})
            checks.check(structured(chosen).get("window", {}).get("folder_tree") is False and
                         not structured(chosen).get("menu"),
                         "choosing from the main menu runs the row and closes the menu")
            session.call("menu_respond", {"cancel": True})
            session.call("command_run", {"command": "folder_tree"})

            opened, _ = session.call("navigate", {"path": holiday})
            checks.check(same_path(structured(opened).get("folder"), holiday) and
                         structured(opened).get("shown") == ["beach.png"], "navigate opens a folder")
            session.call("command_run", {"command": "back"})
            checks.check(same_path(session.idle().get("folder"), photos), "Back returns to the folder before")

            options, _ = session.call("command_run", {"command": "options"})
            dialogs = structured(options).get("dialogs", [])
            checks.check(len(dialogs) == 1 and dialogs[0].get("title") == "Options",
                         "Options opens its dialog, which the call answers with")
            pressed, failed = session.call("dialog_respond", {"button": "OK"})
            checks.check(failed and "write" in text_of(pressed), "accepting a dialog needs write")
            cancelled, _ = session.call("dialog_respond", {"cancel": True})
            checks.check(not structured(cancelled).get("dialogs"), "cancelling closes the dialog")

            session.call("select", {"names": ["a.png"]})
            info_res, info_failed = session.call("item_info")
            info_data = structured(info_res)
            checks.check(not info_failed and info_data.get("name") == "a.png" and info_data.get("kind") == "image" and
                         info_data.get("width", 0) > 0,
                         "item_info reads selected image dimensions and metadata")
            session.call("command_run", {"command": "convert"})
            session.idle()
            task, _ = session.call("task_state")
            panel_labels = [c.get("label", "") for c in structured(task).get("panel", [])]
            checks.check(structured(task).get("title") == "Convert or Resize" and
                         any(c.get("name") == "task_run" for c in structured(task).get("commands", [])) and
                         isinstance(structured(task).get("plan_rows"), list),
                         "Convert opens its task with Run among its commands and plan_rows")
            checks.check(all(any(lbl.startswith(pfx) for lbl in panel_labels)
                             for pfx in ("JPEG -", "PNG -", "WEBP -", "JPEG XL -", "AVIF -")) and
                         not any(lbl.startswith("TIFF -") for lbl in panel_labels),
                         "Convert offers Diffractor's exact 5 formats (JPEG, PNG, WebP, JPEG XL, AVIF) and drops TIFF")
            checks.check("task/slider/Quality" in session.control_ids("task"),
                         "ui_controls lists the task's panel by its labels")
            _, failed = session.call("task_set", {"label": "Quality", "value": "70"})
            task, _ = session.call("task_state")
            quality = [c for c in structured(task).get("panel", []) if c.get("label") == "Quality"]
            checks.check(not failed and quality and quality[0].get("value") == 70,
                         "the task's panel is set by its labels")
            run, failed = session.call("command_run", {"command": "task_run"})
            checks.check(failed and "write" in text_of(run), "running a task needs write")
            closed, _ = session.call("command_run", {"command": "task_close"})
            checks.check("task" not in structured(closed), "Close leaves the task")

            # Photo Edit save options parity (JPEG, WebP, JPEG XL, AVIF)
            session.call("command_run", {"command": "edit"})
            session.idle()
            edit_task, _ = session.call("task_state")
            edit_labels = [c.get("label", "") for c in structured(edit_task).get("panel", [])]
            checks.check(structured(edit_task).get("title") == "Edit" and
                         all(lbl in edit_labels for lbl in ("JPEG save quality", "WebP save quality",
                                                            "JPEG XL save quality", "AVIF save quality")),
                         "Edit exposes JPEG, WebP, JPEG XL and AVIF save options")
            session.call("command_run", {"command": "task_close"})
            session.idle()

            session.call("navigate", {"path": tall})
            session.call("select", {"names": ["tall.png"]})
            fitted = session.idle().get("zoom") or {}
            zooms = []
            for _ in range(3):
                session.call("command_run", {"command": "zoom_in"})
                zooms.append(session.idle().get("zoom") or {})
            percents = [fitted.get("percent", 0)] + [z.get("percent", 0) for z in zooms]
            whole_steps = all(later > earlier * 1.05 for earlier, later in zip(percents, percents[1:]))
            checks.check(fitted.get("fit") and whole_steps and percents[-1] >= percents[0] * 1.5 and
                         all(z.get("zoomed_in") for z in zooms),
                         f"Zoom in steps a tall picture up by whole steps, the window given to it ({percents})")
            for _ in range(3):
                session.call("command_run", {"command": "zoom_out"})
            unzoomed = session.idle().get("zoom") or {}
            checks.check(unzoomed.get("fit") and not unzoomed.get("zoomed_in"),
                         f"and Zoom out fits it in its pane again, the bars back ({unzoomed})")
        finally:
            checks.check(session.close() == 0, "closing the session's input ends it cleanly")

        print("A session that may write and take pictures")
        session = Session([exe, "-mcp", "-mcp-allow:write,capture,launch",
                           "-profile:" + os.path.join(work, "profile-write"),
                           photos], os.path.join(work, "write.stderr.txt"))
        try:
            session.start()
            session.idle()
            subfolders, _ = session.call("ui_act", {"id": "title/crumb-menu/Photos"})
            checks.check("Holiday" in menu_rows(subfolders), "a breadcrumb's chevron, pressed, drops down its subfolders")
            session.call("menu_respond", {"choose": "Holiday"})
            opened = session.idle()
            checks.check(same_path(opened.get("folder"), holiday) and opened.get("shown") == ["beach.png"],
                         "choosing a subfolder opens it")
            session.call("command_run", {"command": "back"})
            session.idle()

            options, _ = session.call("ui_act", {"id": "status/button/Options..."})
            dialogs = structured(options).get("dialogs", [])
            checks.check(len(dialogs) == 1 and dialogs[0].get("title") == "Options",
                         "the Options button, pressed, opens its dialog")
            session.call("dialog_respond", {"cancel": True})

            session.call("select", {"names": ["c.png"]})
            session.call("ui_act", {"id": "mode/button/Convert"})
            session.idle()
            task, _ = session.call("task_state")
            checks.check(structured(task).get("title") == "Convert or Resize", "the Convert mode, pressed, opens its task")
            _, failed = session.call("command_run", {"command": "task_run"})
            session.idle(120)
            converted = os.path.join(photos, "c.jpg")
            with open(converted, "rb") if os.path.exists(converted) else open(os.devnull, "rb") as f:
                head = f.read(3)
            checks.check(not failed and head == b"\xff\xd8\xff", "Convert writes the photo as a JPEG beside it")

            # Also convert to JPEG XL and AVIF and verify both decode cleanly
            _, jxl_set_err = session.call("task_set", {"label": "JPEG XL - Smallest files for photos", "value": "true"})
            session.idle(60)
            _, jxl_run_err = session.call("command_run", {"command": "task_run"})
            session.idle(120)
            jxl_path = os.path.join(photos, "c.jxl")
            jxl_info, jxl_info_err = session.call("item_info", {"path": jxl_path})
            checks.check(not jxl_set_err and not jxl_run_err and os.path.exists(jxl_path) and not jxl_info_err and
                         structured(jxl_info).get("width") == 96,
                         "Convert writes a decodable JPEG XL (.jxl) file")

            _, avif_set_err = session.call("task_set", {"label": "AVIF - Small files, widely supported", "value": "true"})
            session.idle(60)
            _, avif_run_err = session.call("command_run", {"command": "task_run"})
            session.idle(120)
            avif_path = os.path.join(photos, "c.avif")
            avif_info, avif_info_err = session.call("item_info", {"path": avif_path})
            checks.check(not avif_set_err and not avif_run_err and os.path.exists(avif_path) and not avif_info_err and
                         structured(avif_info).get("width") == 96,
                         "Convert writes a decodable AVIF (.avif) file")
            session.call("command_run", {"command": "task_close"})
            session.idle()

            # Copy to folder search dialog: predicts Holiday subfolder, filters on typing, and copies cleanly
            session.call("select", {"names": ["b.png"]})
            session.idle()
            copy_dlg, _ = session.call("command_run", {"command": "copy_to_folder"})
            copy_dialogs = structured(copy_dlg).get("dialogs", [])
            copy_rows = [r.get("text", "") for r in (copy_dialogs[0].get("rows", []) if copy_dialogs else [])]
            checks.check(len(copy_dialogs) == 1 and copy_dialogs[0].get("title") == "Copy to folder" and
                         any(same_path(r, holiday) for r in copy_rows),
                         "Copy to folder opens Diffractor-style search dialog predicting the Holiday subfolder")
            filtered, _ = session.call("dialog_respond", {"fields": {"Search": "hol"}})
            filtered_dialogs = structured(filtered).get("dialogs", [])
            filtered_rows = [r.get("text", "") for r in (filtered_dialogs[0].get("rows", []) if filtered_dialogs else [])]
            checks.check(bool(filtered_rows) and same_path(filtered_rows[0], holiday),
                         "typing 'hol' in Copy to folder narrows results with Holiday ranked first")
            copied_res, _ = session.call("dialog_respond", {"choose": filtered_rows[0] if filtered_rows else holiday})
            # Dismiss the transfer results summary dialog if shown.
            if structured(copied_res).get("dialogs"):
                session.call("dialog_respond", {"button": "Close"})
            session.idle()
            checks.check(os.path.exists(os.path.join(holiday, "b.png")),
                         "choosing Holiday in Copy to folder copies b.png into Holiday")

            # Move to folder remembers Holiday at the top of recent predictions and cancels cleanly
            move_dlg, _ = session.call("command_run", {"command": "move_to_folder"})
            move_dialogs = structured(move_dlg).get("dialogs", [])
            move_rows = [r.get("text", "") for r in (move_dialogs[0].get("rows", []) if move_dialogs else [])]
            checks.check(len(move_dialogs) == 1 and move_dialogs[0].get("title") == "Move to folder" and
                         bool(move_rows) and same_path(move_rows[0], holiday),
                         "Move to folder opens with Holiday predicted first from recent destinations")
            session.call("dialog_respond", {"cancel": True})
            session.idle()

            # Open with search dialog: lists apps & built-in tools, fuzzy-filters and invokes Convert
            open_dlg, _ = session.call("command_run", {"command": "open_with"})
            open_dialogs = structured(open_dlg).get("dialogs", [])
            open_rows = [r.get("text", "") for r in (open_dialogs[0].get("rows", []) if open_dialogs else [])]
            checks.check(len(open_dialogs) == 1 and open_dialogs[0].get("title") == "Open with app or tool" and
                         "Convert or Resize" in open_rows and "Photo Edit" in open_rows,
                         "Open with opens Diffractor-style search dialog listing apps and built-in tools")
            ow_filtered, _ = session.call("dialog_respond", {"fields": {"Search": "conv"}})
            ow_dialogs = structured(ow_filtered).get("dialogs", [])
            ow_rows = [r.get("text", "") for r in (ow_dialogs[0].get("rows", []) if ow_dialogs else [])]
            checks.check(bool(ow_rows) and ow_rows[0] == "Convert or Resize",
                         "typing 'conv' in Open with narrows directly to Convert or Resize")
            session.call("dialog_respond", {"choose": "Convert or Resize"})
            session.idle()
            ow_task, _ = session.call("task_state")
            checks.check(structured(ow_task).get("title") == "Convert or Resize",
                         "choosing Convert or Resize in Open with launches the Convert task")
            session.call("command_run", {"command": "task_close"})
            session.idle()

            # Verify FolderTree splitter drags smoothly via real pointer input without losing capture
            def canvas_bounds():
                all_c = structured(session.call("ui_controls")[0]).get("controls", [])
                cb, tw, sh = None, 0, 0
                for c in all_c:
                    b = c.get("bounds", [0, 0, 0, 0])
                    if c.get("scope") == "title":
                        tw = max(tw, b[0] + b[2])
                    if c.get("scope") == "status":
                        sh = max(sh, b[1] + b[3])
                    if c.get("id", "").startswith("canvas/content/"):
                        cb = b
                return max(tw, (cb[0] + cb[2]) if cb else 0), max(sh, (cb[1] + cb[3] + 40) if cb else 0), cb

            ww, wh, cb0 = canvas_bounds()
            if cb0 and ww > 0 and wh > 0:
                sx = (cb0[0] - 8.0) / ww
                sy = (cb0[1] + 50.0) / wh
                tx = (cb0[0] + 90.0) / ww
                session.call("ui_input", {"steps": f"point at {sx:.4f} {sy:.4f}\ndrag at {tx:.4f} {sy + 0.12:.4f}"})
                session.idle()
                _, _, cb1 = canvas_bounds()
                checks.check(cb1 is not None and cb1[0] > cb0[0] + 40,
                             f"FolderTree splitter drags smoothly via ui_input ({cb0[0]} -> {cb1[0] if cb1 else None})")

            # Light and Dark theme screenshots
            for cmd, expected_theme in (("appearance_light", "light"), ("appearance_dark", "dark")):
                session.call("command_run", {"command": cmd})
                st = session.idle()
                shot, shot_err = session.call("screenshot", {"max_size": 512})
                imgs = [c for c in shot.get("content", []) if c.get("type") == "image"]
                raw = base64.b64decode(imgs[0]["data"]) if imgs else b""
                checks.check(st.get("appearance") == expected_theme and not shot_err and raw.startswith(b"\x89PNG") and
                             len(raw) > 1000,
                             f"{expected_theme} theme renders and captures cleanly")

            picture, failed = session.call("screenshot", {"max_size": 800})
            images = [c for c in picture.get("content", []) if c.get("type") == "image"]
            data = base64.b64decode(images[0]["data"]) if images else b""
            checks.check(not failed and data.startswith(b"\x89PNG") and len(data) > 1000,
                         "a screenshot is a PNG of the window")
            log, _ = session.call("log_read", {"lines": 50})
            checks.check(bool(text_of(log)), "log_read answers with the run's latest lines")

            print("Another screen, where there is one")
            session.call("navigate", {"path": tall})
            session.call("select", {"names": ["tall.png"]})
            session.idle()
            session.call("command_run", {"command": "other_screen"})
            other = session.idle().get("other_screen")
            if not other:
                print("  (one screen: skipped)")
            else:
                checks.check(not other.get("zoomed_in") and not other.get("frames_window"),
                             "another screen shows the photo fitted, framing nothing while the window shows it all")
                for _ in range(3):
                    session.call("command_run", {"command": "zoom_in"})
                other = session.idle().get("other_screen") or {}
                checks.check(not other.get("zoomed_in") and other.get("frames_window"),
                             f"zooming the window leaves it fitted, framing what the window shows ({other})")
                session.call("command_run", {"command": "fit"})
                session.call("ui_input", {"steps": "point presentation 0.5 0.5\nwheel up 2"})
                state = session.idle()
                other = state.get("other_screen") or {}
                checks.check(other.get("zoomed_in") and (state.get("zoom") or {}).get("fit") and
                             other.get("framed_in_window"),
                             f"its wheel zooms it alone, and the window frames what it shows ({state.get('zoom')}, "
                             f"{other})")
                session.call("ui_input", {"steps": "point presentation 0.5 0.5\ndouble-click"})
                other = session.idle().get("other_screen") or {}
                checks.check(not other.get("zoomed_in") and not other.get("framed_in_window"),
                             f"a double-click there fits it again ({other})")
                at = other.get("close_at") or [0, 0]
                checks.check(0.5 < at[0] < 1 and 0 < at[1] < 0.5,
                             f"ui_state says where Close is, at its top right ({at})")
                session.call("ui_input",
                             {"steps": f"point presentation 0.5 0.5\npoint presentation {at[0]} {at[1]}\nclick"})
                checks.check(not session.idle().get("other_screen"), "Close, at its top right, turns it off")
        finally:
            checks.check(session.close() == 0, "the second session ends cleanly")
    finally:
        shutil.rmtree(work, ignore_errors=True)

    print(f"{checks.total} checks, {checks.failures} failure(s)")
    return 1 if checks.failures else 0


if __name__ == "__main__":
    sys.exit(main())
