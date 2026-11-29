// ImageWalker by Zac Walker
// ImageWalker 3.0's agent session on libdesktop's host: the window's commands with what each needs of the session,
// what the window shows and what keeps it busy, the parts it draws itself as the targets the host's ui_controls and
// ui_act work, and ImageWalker's own tools for what the host's cannot do - opening a folder or a file, selecting items
// by name, and reading and setting a task's panel.

#include "Agent.h"

#include "Breadcrumbs.h"
#include "DesktopServices.h"
#include "Display.h"
#include "MainWindow.h"
#include "Paths.h"

#include <libdesktop/ui/media_controls.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <system_error>

namespace iw
{
	namespace
	{
		namespace mcp = ::core::mcp;

		constexpr std::string_view instructions =
			"Drives ImageWalker 3.0's window, a photo browser and editor: ui_state reads what it shows, navigate opens "
			"a folder and select selects its items by name, command_list and command_run work its commands by name - "
			"menu opens the \"...\" menu - ui_controls and ui_act work its bars, mode bar, folder tree, player and "
			"task panel as a user does, dialog_respond and menu_respond answer what opens, and task_state and task_set "
			"read and set a task's panel. wait_until_idle waits for folders, pictures, thumbnails and tasks before a "
			"screenshot. Call help for more. Close stdin to end the session.";

		constexpr std::string_view overview =
			"ImageWalker 3.0 shows a folder: the mode bar - Browse, Folders, Convert, Rename, Edit, Full screen, "
			"then the places and folders pinned under them - the folder tree, and the canvas of the folder's items with "
			"what the selection shows as beside them: a photo, the player for a video or a sound, two items compared or "
			"a summary. A task - Convert, Rename, Edit - takes the canvas's place, its panel beside its "
			"review, until Close.\n"
			"- ui_state: the folder, the view, the items and the selection, what it shows as, the player, the status and "
			"the task, and any dialog or menu.\n"
			"- navigate opens a folder, or a file's folder with the file shown; select selects items by name, and open "
			"opens the first as a double click does.\n"
			"- command_list and command_run: every command by its name, as the menu, the bars and the keys run it; menu "
			"opens the \"...\" menu, which menu_respond chooses from: Settings > Folder tree.\n"
			"- ui_controls and ui_act: everything the window offers now, by id - title/crumb/<folder> and "
			"title/crumb-menu/<folder> for the breadcrumbs, mode/button/<mode>, tree/folder/<folder>, canvas/... for the "
			"items and the player, task/<kind>/<label> for a task's panel, status/... - worked with a user's input.\n"
			"- task_state and task_set read and set a task's panel by its labels; command_run task_run runs it.\n"
			"- wait_until_idle waits for a folder being read, pictures and thumbnails decoding and a task working; "
			"screenshot shows the window.\n"
			"Copying, cutting, pasting, renaming, deleting, transfers, Undo, running and saving tasks need write; Open "
			"with, Show in file browser and the user guide, which open another program, need launch; Exit is not run.";

		constexpr std::string_view waitProperty =
			R"("wait_s":{"type":"number","minimum":0,"maximum":600,"description":"How long to wait for the answer before replying with a job to wait on; 50 by default."})";

		// What a tool reads back once what it did has settled: a folder read, the selection's picture decoded.
		constexpr double settledQuietSeconds = 0.2;

		std::string utf8(const std::wstring_view text)
		{
			return desktop::utf8(text);
		}

		std::string_view form_name(const display::Form form)
		{
			switch (form)
			{
			case display::Form::photo: return "photo";
			case display::Form::media: return "player";
			case display::Form::file: return "file";
			case display::Form::folder: return "folder";
			case display::Form::comparison: return "comparison";
			case display::Form::summary: return "summary";
			case display::Form::none: break;
			}
			return "nothing";
		}

		std::string_view appearance_name(const theme::Appearance appearance)
		{
			switch (appearance)
			{
			case theme::Appearance::light: return "light";
			case theme::Appearance::dark: return "dark";
			case theme::Appearance::system: break;
			}
			return "system";
		}

		std::string_view repeat_name(const media::Repeat repeat)
		{
			switch (repeat)
			{
			case media::Repeat::all: return "all";
			case media::Repeat::one: return "one";
			case media::Repeat::none: break;
			}
			return "none";
		}

		// What a control of a task's panel is to a session, as the host names libdesktop's own: none for what is only
		// read.
		std::string_view panel_kind(const ui::ControlKind kind)
		{
			switch (kind)
			{
			case ui::ControlKind::checkBox: return "check";
			case ui::ControlKind::radio: return "radio";
			case ui::ControlKind::slider: return "slider";
			case ui::ControlKind::choice: return "choice";
			case ui::ControlKind::folder:
			case ui::ControlKind::text: return "edit";
			case ui::ControlKind::button:
			case ui::ControlKind::link: return "button";
			default: return {};
			}
		}

		std::string joined(const std::vector<std::string>& parts)
		{
			std::string result;
			for (const auto& part : parts) result += (result.empty() ? "" : ", ") + part;
			return result;
		}

		// What the window shows once a tool's work has settled, or once its wait ran out.
		mcp::tool_result view_result(const ::ui::agent_host& host, const bool settled)
		{
			::core::json::writer json;
			json.object();
			auto text = host.app().agent_view(json, 20);
			json.boolean("settled", settled).end_object();
			if (!settled) text += "\nStill busy: wait_until_idle waits for it.";
			return mcp::structured_result(std::move(text), json.str());
		}

		// Does what a tool asks as a click would - once the call has returned to the loop, so a dialog the work opens
		// runs its own loop there - and answers once the window has settled, or at once with a dialog or menu that
		// opened. work says why it could not, where it could not.
		void act(::ui::agent_host& host, const mcp::call_ptr& call, const std::string_view tool,
		         std::function<std::string()> work, std::function<mcp::tool_result(bool settled)> answer)
		{
			const auto job = host.start_job(tool);
			::platform::run_ui([&host, job, work = std::move(work), answer = std::move(answer)]() mutable
			{
				if (auto failed = work(); !failed.empty())
				{
					job->complete(mcp::tool_result::error(std::move(failed)));
					return;
				}
				host.when([&host] { return host.settled(); }, settledQuietSeconds,
				          ::ui::agent_host::longest_wait_seconds,
				          [job, answer = std::move(answer)](const bool settled) { job->complete(answer(settled)); });
			});
			host.wait(call, job, ::ui::agent_host::wait_seconds(*call), true);
		}

		// The breadcrumbs: each folder, the chevron after it that drops its subfolders down, the folders that gave way
		// behind a menu of them, and the part beside them that takes a path typed in their place.
		void walk_crumbs(::ui::agent_walk& walk, const ::ui::agent_region& region, const Breadcrumbs& crumbs)
		{
			// The crumbs are placed in the control's own coordinates; the walk's targets are in its frame's pixels.
			const auto to_frame = crumbs.origin();
			const auto add = [&](std::string kind, std::string label, const core::recti bounds)
			{
				::ui::agent_target t;
				t.kind = std::move(kind);
				t.label = std::move(label);
				t.bounds = bounds.offset(to_frame);
				walk.target(region, std::move(t));
			};
			if (crumbs.hidden() > 0) add("crumb-more", "Earlier folders", crumbs.overflow());
			auto right = crumbs.overflow().is_empty() ? crumbs.bounds.left : crumbs.overflow().right;
			for (const auto& crumb : crumbs.crumbs())
			{
				add("crumb", utf8(crumb.label), crumb.bounds);
				add("crumb-menu", utf8(crumb.label), crumb.chevron);
				right = (std::max)({right, crumb.bounds.right, crumb.chevron.right});
			}
			add("part", "address", core::recti(right, crumbs.bounds.top, crumbs.bounds.right, crumbs.bounds.bottom));
		}
	}

	::ui::agent_command agent_command_of(const CommandPtr& command)
	{
		static constexpr std::array<std::string_view, 9> changes{"copy",           "cut",    "paste",
		                                                         "rename",         "delete", "copy_to_folder",
		                                                         "move_to_folder", "undo",   "task_run"};
		static constexpr std::array<std::string_view, 4> opens{"open_with", "open_with_menu", "show_in_folder", "help"};
		const std::string_view id = command->id();
		::ui::agent_command result{.name = command->id(), .command = command->command()};
		if (id == "exit")
		{
			result.need = ::ui::agent_tier::refused;
			result.why = "ends the session: close the session's input instead";
			result.user_may_run = true;
		}
		else if (std::ranges::find(changes, id) != changes.end() || id.find("save") != std::string_view::npos)
		{
			result.need = ::ui::agent_tier::write;
			result.why = "changes files or the clipboard";
		}
		else if (std::ranges::find(opens, id) != opens.end())
		{
			result.need = ::ui::agent_tier::launch;
			result.why = "opens another program or a folder on the user's desktop";
		}
		return result;
	}

	::core::mcp::server_info Agent::agent_info()
	{
		return {.name = "ImageWalker 3.0", .version = "3.0.0", .instructions = std::string(instructions)};
	}

	::ui::window_frame_ptr Agent::agent_window()
	{
		const auto window = window_.lock();
		return window ? window->frame() : nullptr;
	}

	::ui::frame_host* Agent::agent_window_host()
	{
		return window_.lock().get();
	}

	std::vector<std::pair<std::string, std::string>> Agent::agent_help()
	{
		return {{"overview", std::string(overview)}};
	}

	std::vector<::ui::agent_command> Agent::agent_commands()
	{
		std::vector<::ui::agent_command> result;
		const auto window = window_.lock();
		if (!window) return result;
		for (const auto* commands : {&window->commands_, &window->taskCommands_})
			for (const auto& command : *commands)
				if (command) result.push_back(agent_command_of(command));
		// The window's own Close ends the session as Exit does.
		for (const auto& caption : window->captionCommands_)
			if (caption && caption->caption == ::ui::caption_glyph::close)
				result.push_back({.name = "close_window",
				                  .command = caption,
				                  .need = ::ui::agent_tier::refused,
				                  .why = "closes the window, which ends the session: close the session's input instead",
				                  .user_may_run = true});
		return result;
	}

	std::vector<std::string> Agent::agent_busy()
	{
		std::vector<std::string> busy;
		const auto window = window_.lock();
		if (!window) return busy;
		if (window->scanning_) busy.emplace_back("reading the folder");
		if (window->canvas_.loading()) busy.emplace_back("decoding the picture shown");
		if (window->canvas_.thumbnails_loading()) busy.emplace_back("making thumbnails");
		if (window->informationProgressActive_) busy.emplace_back("reading the items' properties");
		if (window->task_ && window->task_->busy()) busy.emplace_back("working on the task");
		return busy;
	}

	void Agent::agent_update()
	{
		if (const auto window = window_.lock()) window->refresh_commands();
	}

	std::string Agent::agent_status(::core::json::writer& json)
	{
		json.text("profile", profile_.empty() ? std::string("the user's own") : utf8(profile_.wstring()));
		const auto window = window_.lock();
		if (!window) return {};
		return std::format("{} items in {}", window->collection_.visible_items().size(),
		                   utf8(window->folder_.wstring()));
	}

	void Agent::agent_window_status(::core::json::writer& json)
	{
		if (const auto window = window_.lock())
			json.text("folder", utf8(window->folder_.wstring())).text("view", view_name(*window));
	}

	std::string_view Agent::view_name(const MainWindow& window)
	{
		// Every group as details, every group as thumbnails, or each kind its own way.
		if (window.detailKinds_ == MainWindow::allDetailKinds) return "details";
		if (window.detailKinds_ == 0) return "thumbnails";
		return "mixed";
	}

	std::string Agent::agent_view(::core::json::writer& json, const size_t listed)
	{
		const auto shared = window_.lock();
		if (!shared) return {};
		const auto& window = *shared;
		const auto& visible = window.collection_.visible_items();
		const auto selected = window.canvas_.selected_paths();
		const auto form = window.canvas_.display_form();
		const auto folder = utf8(window.folder_.wstring());
		json.text("folder", folder).text("view", view_name(window)).text("display", form_name(form));
		json.boolean("fullscreen", window.fullscreen_).boolean("folder_tree", window.showTree_);
		json.boolean("mode_bar", window.showModeBar_).boolean("photos_only", window.collection_.photos_only());
		json.text("appearance", appearance_name(theme::choice())).boolean("scanning", window.scanning_);
		json.text("status", utf8(window.task_ ? window.task_->status_line() : window.statusText_));
		json.integer("items", static_cast<int64_t>(visible.size())).key("shown").array();
		for (size_t i = 0; i < visible.size() && i < listed; ++i) json.text(utf8(visible[i].path.filename().wstring()));
		json.end_array().integer("selected", static_cast<int64_t>(selected.size())).key("selection").array();
		for (size_t i = 0; i < selected.size() && i < listed; ++i) json.text(utf8(selected[i].filename().wstring()));
		json.end_array();
		if (const auto focused = window.canvas_.focused_index();
		    focused >= 0 && static_cast<size_t>(focused) < window.files_.size())
			json.text("focused", utf8(window.files_[static_cast<size_t>(focused)].filename().wstring()));
		json.text("shown_picture", utf8(window.canvas_.path().wstring()));
		json.boolean("slideshow", window.canvas_.slideshow());
		if (window.canvas_.can_zoom())
		{
			json.key("zoom").object().integer("percent", window.canvas_.zoom_percent());
			json.boolean("fit", window.canvas_.zoom_fits()).boolean("zoomed_in", window.canvas_.zoomed_in());
			json.end_object();
		}
		// What another screen shows: its own zoom of a photo, whether the window frames what it shows, and where its
		// Close is.
		if (window.otherScreen_.shown())
		{
			json.key("other_screen").object().integer("zoom_percent", window.otherScreen_.zoom_percent());
			json.boolean("zoomed_in", window.otherScreen_.zoomed_in());
			json.boolean("frames_window", window.otherScreen_.frames_window());
			json.boolean("framed_in_window", window.canvas_.other_shown_frame().width > 0);
			if (const auto at = window.otherScreen_.close_at())
			{
				json.key("close_at").array().number(std::round(at->X * 1000.0) / 1000.0);
				json.number(std::round(at->Y * 1000.0) / 1000.0).end_array();
			}
			json.end_object();
		}
		if (const auto& transport = window.canvas_.transport(); transport && form == display::Form::media)
		{
			const auto& state = transport->state();
			json.key("media").object();
			json.number("position", std::round(state.position * 1000.0) / 1000.0);
			json.number("length", state.has_length() ? state.end - state.start : 0.0);
			json.boolean("playing", state.playing).boolean("muted", state.muted).number("volume", state.volume);
			if (const auto& subtitle = window.canvas_.subtitle(); !subtitle.empty())
				json.text("subtitle", utf8(subtitle));
			json.end_object();
		}
		// The playback options, as the Playback menu shows them.
		const auto& playback = window.canvas_.playback();
		json.key("playback").object().integer("volume", playback.volume).boolean("muted", playback.muted);
		json.boolean("auto_play", playback.autoPlay).boolean("auto_advance", playback.autoAdvance);
		json.boolean("resume", playback.resume).text("repeat", repeat_name(playback.repeat));
		json.text("audio_output", playback.audioOutput.empty() ? std::string("default") : playback.audioOutput);
		json.end_object();
		if (window.task_)
		{
			json.key("task").object().text("title", utf8(window.task_->title()));
			json.text("status", utf8(window.task_->status_line())).boolean("busy", window.task_->busy()).end_object();
		}

		auto text = std::format("{} - {} view: {} items, {} selected", folder, view_name(window), visible.size(),
		                        selected.size());
		if (form != display::Form::none) text += std::format(", shown as {}", form_name(form));
		if (window.task_)
			text += std::format(". The task {}: {}", utf8(window.task_->title()), utf8(window.task_->status_line()));
		for (size_t i = 0; i < visible.size() && i < listed; ++i)
			text += "\n  " + utf8(visible[i].path.filename().wstring());
		return text;
	}

	void Agent::agent_targets(::ui::agent_walk& walk)
	{
		const auto shared = window_.lock();
		if (!shared || !shared->frame_) return;
		const auto& window = *shared;

		// The title bar: the history, the breadcrumbs or the address box, Open folder, the "..." menu and the
		// window's own buttons.
		if (window.showBars_ && window.titleBar_)
		{
			const ::ui::agent_region title{.scope = "title", .frame = window.frame_};
			for (const auto& control : window.titleBar_->shown())
			{
				if (control == window.breadcrumbs_) walk_crumbs(walk, title, *window.breadcrumbs_);
				else walk.control(title, control, control == window.addressEdit_ ? "Address" : "");
			}
		}

		// The mode bar: the modes, then the places and folders pinned under them.
		if (window.modeRegion_ && window.modeRegion_->is_visible() && window.modeBar_)
		{
			const auto& bar = *window.modeBar_;
			const ::ui::agent_region modes{.scope = "mode", .frame = bar.frame()};
			const auto add = [&](const std::vector<ModeBar::Button>& buttons, const std::vector<app::recti>& bounds)
			{
				for (size_t i = 0; i < buttons.size() && i < bounds.size(); ++i)
				{
					::ui::agent_target t;
					t.kind = "button";
					t.label = utf8(buttons[i].caption);
					t.enabled = buttons[i].enabled;
					if (buttons[i].checked) t.checked = true;
					t.bounds = bounds[i];
					walk.target(modes, std::move(t));
				}
			};
			add(bar.modes(), bar.mode_bounds());
			add(bar.shortcuts(), bar.shortcut_bounds());
		}

		// The folder tree: each folder it lists, scrolled into view to be worked.
		if (window.treeRegion_ && window.treeRegion_->is_visible() && window.folderPane_)
		{
			const auto& view = window.folderPane_->view();
			const auto& rows = view->model().rows();
			const auto origin = view->origin();
			const auto shown = view->frame_bounds();
			const std::weak_ptr<folders::FolderTreeView> weak = view;
			for (size_t row = 0; row < rows.size(); ++row)
			{
				const ::ui::agent_region tree{.scope = "tree",
				                              .frame = window.folderPane_->frame(),
				                              .visible = shown,
				                              .reveal = [weak, row](core::recti)
				{
					if (const auto folders = weak.lock()) folders->reveal_row(row);
				}};
				::ui::agent_target t;
				t.kind = "folder";
				t.label = utf8(rows[row].folder->label);
				t.value = utf8(rows[row].folder->path.wstring());
				t.bounds = view->row_bounds(row).offset(origin);
				walk.target(tree, std::move(t));
			}
		}

		// The canvas: the items and what the selection shows, and the player's controls while it plays.
		if (!window.task_ && window.canvas_.frame() && window.canvas_.frame()->is_visible())
		{
			const auto& frame = window.canvas_.frame();
			const ::ui::agent_region canvas{.scope = "canvas", .frame = frame};
			::ui::agent_target content;
			content.kind = "content";
			content.label = window.fullscreen_ ? "full screen" : std::string(view_name(window));
			content.bounds = core::recti(frame->client_extent());
			content.focus = [weak = std::weak_ptr<::ui::frame>(frame)]
			{
				if (const auto pane = weak.lock()) pane->focus();
			};
			walk.target(canvas, std::move(content));
			if (const auto& transport = window.canvas_.transport(); transport && transport->is_visible())
			{
				const auto& scrubber = transport->scrubber();
				transport->visit_children([&](const ::ui::element_ptr& child)
				{
					if (child == scrubber && scrubber->is_visible())
					{
						// The track, where a press seeks and a drag scrubs.
						const auto& state = transport->state();
						::ui::agent_target position;
						position.kind = "slider";
						position.label = "Position";
						position.value = std::format("{} of {}", ::ui::format_media_time(state.position, state.end),
						                             ::ui::format_media_time(state.end, state.end));
						position.enabled = scrubber->enabled && state.can_seek;
						position.control = scrubber;
						position.bounds = scrubber->parts().track.offset(scrubber->origin());
						walk.target(canvas, std::move(position));
					}
					else if (child->kind == ::ui::element_kind::control)
						walk.control(canvas, std::static_pointer_cast<::ui::control>(child),
						             child == transport->volume_slider() ? "Volume" : "");
				});
			}
		}

		// A task in the canvas's place: its panel's controls, scrolled into view to be worked.
		if (const auto& task = window.task_; task && task->frame())
		{
			const std::weak_ptr<TaskView> weak = task;
			for (const auto& control : task->panel().controls())
			{
				const auto kind = panel_kind(control.kind);
				if (!control.visible || kind.empty() || control.label.empty()) continue;
				const ::ui::agent_region panel{.scope = "task",
				                               .frame = task->frame(),
				                               .visible = task->panel_viewport(),
				                               .reveal = [weak, id = control.id](core::recti)
				{
					if (const auto shown = weak.lock()) shown->reveal_control(id);
				}};
				::ui::agent_target t;
				t.kind = std::string(kind);
				t.label = without_mnemonic(utf8(control.label));
				t.enabled = control.enabled;
				if (kind == "check" || kind == "radio") t.checked = control.checked;
				if (kind == "slider") t.value = std::to_string(control.value);
				else if (kind == "edit" || kind == "choice") t.value = utf8(control.text);
				const auto text = task->panel().text_bounds(control.id);
				t.bounds = !text.is_empty() ? text : !control.hit.is_empty() ? control.hit : control.bounds;
				walk.target(panel, std::move(t));
			}
		}

		// The status bar: Options and Open with, the view's buttons and the thumbnails' size, or the task's commands.
		if (window.showBars_ && window.statusBar_)
		{
			const ::ui::agent_region status{.scope = "status", .frame = window.frame_};
			for (const auto& control : window.statusBar_->shown())
				walk.control(status, control, control == window.sizeSlider_ ? "Thumbnail size" : "");
		}
	}

	mcp::tool_result Agent::task_state() const
	{
		const auto window = window_.lock();
		const auto task = window ? window->task_ : nullptr;
		if (!task)
		{
			return mcp::tool_result::error("No task is open: command_run convert, batch_rename or edit opens one.");
		}
		window->refresh_states();
		::core::json::writer json;
		json.object().text("title", utf8(task->title())).text("status", utf8(task->status_line()));
		json.boolean("busy", task->busy()).integer("rows", static_cast<int64_t>(task->plan().rows.size()));
		json.key("commands").array();
		for (const auto& command : window->taskCommands_)
		{
			if (!command) continue;
			const auto& shown = *command->command();
			json.object().text("name", command->id()).text("text", without_mnemonic(shown.text));
			json.boolean("enabled", shown.enable).boolean("visible", shown.visible);
			if (!shown.enable && !shown.disabled_reason.empty()) json.text("why_disabled", shown.disabled_reason);
			json.end_object();
		}
		json.end_array().key("panel").array();
		std::string text = std::format("{}: {}", utf8(task->title()), utf8(task->status_line()));
		for (const auto& control : task->panel().controls())
		{
			// A divider or the selection's thumbnails say nothing to read.
			if (!control.visible || (control.label.empty() && control.text.empty())) continue;
			const auto kind = panel_kind(control.kind);
			const auto label = without_mnemonic(utf8(control.label));
			json.object().text("label", label).text("kind", kind.empty() ? std::string_view("text") : kind);
			json.boolean("enabled", control.enabled);
			if (control.kind == ui::ControlKind::checkBox || control.kind == ui::ControlKind::radio)
				json.boolean("checked", control.checked);
			if (control.kind == ui::ControlKind::slider)
				json.integer("value", control.value)
					.integer("minimum", control.minimum)
					.integer("maximum", control.maximum);
			if (!control.text.empty()) json.text("text", utf8(control.text));
			if (!control.choices.empty())
			{
				json.key("choices").array();
				for (const auto& choice : control.choices) json.text(utf8(choice));
				json.end_array();
			}
			json.end_object();
			if (!kind.empty() && !label.empty())
			{
				text += std::format("\n  {} {}", kind, label);
				if (control.kind == ui::ControlKind::slider) text += std::format(" = {}", control.value);
				else if (control.kind == ui::ControlKind::checkBox || control.kind == ui::ControlKind::radio)
					text += control.checked ? " [x]" : " [ ]";
				else if (!control.text.empty()) text += " = '" + utf8(control.text) + "'";
				if (!control.enabled) text += " (disabled)";
			}
		}
		json.end_array().end_object();
		return mcp::structured_result(std::move(text), json.str());
	}

	void Agent::add_tools(::ui::agent_host& host)
	{
		{
			mcp::tool t;
			t.name = "navigate";
			t.title = "Open a folder or a file";
			t.description =
				"Opens a folder by its full path, as the address box does - or a file's folder, with the file selected "
				"and shown - and answers once the folder has been read, with what the window shows.";
			t.input_schema = std::format(
				R"({{"type":"object","properties":{{"path":{{"type":"string","minLength":1,"maxLength":4096,"description":"A folder's or a file's full path"}},{}}},"required":["path"],"additionalProperties":false}})",
				waitProperty);
			t.handler = [this, &host](const mcp::call_ptr& call)
			{
				const auto given = call->text("path");
				const auto path = desktop::path_from_utf8(given);
				std::error_code error;
				const bool folder = std::filesystem::is_directory(files::native_path(path), error);
				if (!folder && !std::filesystem::is_regular_file(files::native_path(path), error))
					return call->finish(mcp::tool_result::error("There is no folder or file at " + given));
				if (host.refused_while_modal(call)) return;
				act(host, call, "navigate", [this, path, folder, given]
				{
					const auto window = window_.lock();
					const bool opened = window && (folder ? window->open_folder(path)
					                                      : window->open_folder(path.parent_path(), true, true, path));
					return opened ? std::string{} : "ImageWalker could not open " + given;
				}, [&host](const bool settled) { return view_result(host, settled); });
			};
			host.add(std::move(t), ::ui::agent_tier::read, true);
		}

		{
			mcp::tool t;
			t.name = "select";
			t.title = "Select items";
			t.description =
				"Selects items of the folder shown by their file names, in place of the selection, and shows them as a "
				"click does: a photo, the player for a video or a sound, two items compared, or a summary. open opens "
				"the first as a double click does - a folder is browsed, a video or a sound plays.";
			t.input_schema = std::format(
				R"({{"type":"object","properties":{{"names":{{"type":"array","minItems":1,"maxItems":256,"items":{{"type":"string","minLength":1,"maxLength":255}}}},"open":{{"type":"boolean"}},{}}},"required":["names"],"additionalProperties":false}})",
				waitProperty);
			t.handler = [this, &host](const mcp::call_ptr& call)
			{
				const auto window = window_.lock();
				if (!window) return call->finish(mcp::tool_result::error("ImageWalker's window is not open"));
				std::vector<size_t> indexes;
				std::vector<std::string> missing;
				for (const auto& name : call->texts("names"))
				{
					const auto wanted = desktop::path_from_utf8(name).wstring();
					const auto found = std::ranges::find_if(window->files_, [&wanted](const std::filesystem::path& file)
					{ return paths::iequals(file.filename().wstring(), wanted); });
					if (found == window->files_.end()) missing.push_back(name);
					else indexes.push_back(static_cast<size_t>(found - window->files_.begin()));
				}
				if (indexes.empty() || !missing.empty())
				{
					return call->finish(
						mcp::tool_result::error(std::format("Not among the items shown: {}. ui_state names them.",
					                                        missing.empty() ? "none named" : joined(missing))));
				}
				if (host.refused_while_modal(call)) return;
				act(host, call, "select", [this, indexes, open = call->flag("open", false)]
				{
					const auto shown = window_.lock();
					if (!shown) return std::string("ImageWalker's window has closed");
					if (std::ranges::any_of(indexes,
					                        [&shown](const size_t index) { return index >= shown->files_.size(); }))
						return std::string("The folder changed: select again from what ui_state shows");
					shown->canvas_.clear_selection();
					for (size_t i = 0; i < indexes.size(); ++i)
						shown->canvas_.select_index(static_cast<int>(indexes[i]), false, i > 0);
					shown->update_selection_status();
					if (open) shown->activate_item(shown->files_[indexes.front()]);
					else shown->refresh_commands();
					return std::string{};
				}, [&host](const bool settled) { return view_result(host, settled); });
			};
			host.add(std::move(t), ::ui::agent_tier::read, true);
		}

		{
			mcp::tool t;
			t.name = "task_state";
			t.title = "Read the task";
			t.description =
				"The task open in the canvas's place - Convert, Rename, Edit: its title and status, whether "
				"it is working, how many rows its review has, its commands, and its panel's controls with their values, "
				"which task_set sets.";
			t.input_schema = R"({"type":"object","additionalProperties":false})";
			t.annotations.read_only = true;
			t.annotations.idempotent = true;
			t.handler = [this](const mcp::call_ptr& call)
			{
				call->finish(task_state());
			};
			host.add(std::move(t), ::ui::agent_tier::read, true);
		}

		{
			mcp::tool t;
			t.name = "task_set";
			t.title = "Set the task's panel";
			t.description =
				"Sets the control of the task's panel with that label as the user would: true or false for a check box, "
				"a radio button's or a choice's text, a slider's number, a field's text, or press for a button. Answers "
				"with the task once it has settled, or with a dialog the control opened.";
			t.input_schema = std::format(
				R"({{"type":"object","properties":{{"label":{{"type":"string","minLength":1,"maxLength":256}},"value":{{"type":"string","maxLength":4096}},{}}},"required":["label","value"],"additionalProperties":false}})",
				waitProperty);
			t.handler = [this, &host](const mcp::call_ptr& call)
			{
				const auto window = window_.lock();
				if (!window || !window->task_)
				{
					return call->finish(mcp::tool_result::error(
						"No task is open: command_run convert, batch_rename or edit opens one."));
				}
				if (host.refused_while_modal(call)) return;
				act(host, call, "task_set", [this, label = call->text("label"), value = call->text("value")]
				{
					const auto shown = window_.lock();
					const auto task = shown ? shown->task_ : nullptr;
					if (!task) return std::string("The task has closed");
					if (!task->set_control(desktop::wide(label), desktop::wide(value)))
						return std::format("The task's {} is not there, is dimmed, or does not take {}", label, value);
					return std::string{};
				}, [this](bool) { return task_state(); });
			};
			host.add(std::move(t), ::ui::agent_tier::read, true);
		}
	}
}
