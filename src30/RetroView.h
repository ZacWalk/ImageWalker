// ImageWalker by Zac Walker
// What the canvas shows of a file that is neither a photo nor a video, as Diffractor shows it: a Commodore 64 disk's,
// tape's, cartridge's or program's listing, whose rows run what they name, and the machine running it with the way
// back; a SID tune's details, its other tunes, its voices, its output and its registers as it plays; a tracker module's
// details and patterns as they play; and any other file's head as text, or as a hex dump where it is not text. Nothing
// here changes a file.

#pragma once

#include "AppLayout.h"
#include "Files.h"
#include "Retro.h"

#include <lib64/host/session.h>
#include <lib64/listing.h>
#include <libdesktop/ui.h>
#include <libdesktop/ui/compose.h>
#include <libdesktop/ui/controls.h>
#include <libdesktop/ui/elements.h>
#include <libdesktop/ui/shell.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace iw
{
	namespace tests
	{
		class RetroViewAccess;
	}

	class RetroView
	{
		friend class tests::RetroViewAccess;

	public:
		struct Events
		{
			// What the view draws changed: the canvas's pane is drawn again.
			std::function<void()> invalidate;
			// Another of a SID file's tunes chosen, 1-based: the player opens it.
			std::function<void(int)> chooseSong;
			// The machine started or stopped, which holds the screen saver off while it runs.
			std::function<void()> machineChanged;
			// The sound the machine plays through, and how loud, as the player's: 0 to 1.
			std::function<std::string()> audioDevice;
			std::function<double()> volume;
		};

		// Its pictures are presented in frame - the canvas's pane, which outlives it.
		RetroView(::ui::frame& frame, Events events);
		~RetroView();
		RetroView(const RetroView&) = delete;
		RetroView& operator=(const RetroView&) = delete;

		// What the canvas shows now, of the kind the items list gives it; nothing for a photo, a video or a folder.
		void show(const std::filesystem::path& path, files::ItemKind kind);
		void clear();
		retro::Preview preview() const { return preview_; }
		const std::filesystem::path& path() const { return path_; }
		// Drawn in place of the file's icon: a listing, the machine, a document.
		bool in_place() const;
		// Drawn in the player's picture area: a SID tune's or a tracker module's panel.
		bool tune() const;

		// Where it is drawn, in the pane's client pixels, laid out again only where that changes.
		void layout(render::measure_context& mc, app::recti bounds);
		void render(render::draw_context& dc) const;
		void visit(core::function_ref<void(::ui::element&, core::pointi)> visit) const;

		// Where the tune shown is, in seconds, and whether it plays: what the monitors show.
		void playback(double seconds, bool playing);
		// Twenty times a second: the keys held on the machine let go once up, and the monitors drawn again as the tune
		// moves.
		void tick();

		bool machine_running() const;
		// A key for the running machine, ahead of the window's own: false where none runs or it is not the C64's.
		bool machine_key(::platform::key key, ::platform::key_state keys);
		// Escape and Back: the machine is switched off and its listing shows again.
		bool stop_machine();
		// Copying from a document that has the keyboard takes its text, not the files.
		bool claims_key(::platform::key key, ::platform::key_state keys) const;

		// Starts the machine on a row of the listing, as clicking it does.
		void start_machine(size_t row);
		void port(int port);
		// Plays another of a SID file's tunes, 1-based, as its chip in the panel does.
		void choose_song(int song);

		// Builds Diffractor's Sample & Instrument bank panel (sortable table with note counts, note range
		// and channel counts) for the active tracker module; null until loaded or for non-tracker items.
		static ::ui::element_ptr make_tracker_bank_panel(const std::filesystem::path& path);

	private:
		// What a Commodore 64 file or another file was read as, on a worker: a listing, or the head as text or bytes.
		struct Loaded
		{
			lib64::media_listing listing;
			bool disk{};
			bool cartridge{};
			bool listed{};
			std::optional<std::string> text;
			std::vector<std::uint8_t> bytes;
		};

		void load();
		void loaded(std::shared_ptr<const Loaded> content);
		void build();
		void present_picture();
		double position() const;

		Events events_;
		// The canvas's pane, which owns the view and so outlives it: where the machine's pictures are presented.
		::ui::frame& frame_;
		std::filesystem::path path_;
		retro::Preview preview_{retro::Preview::none};
		std::uint64_t generation_{};
		std::shared_ptr<const Loaded> content_;
		::ui::element_ptr root_;
		class ListingControl* listing_ = nullptr;
		class SidPanel* sid_ = nullptr;
		class TrackerPanel* tracker_ = nullptr;
		::ui::control* document_ = nullptr;
		class MachineLayout* machineView_ = nullptr;
		::ui::button* portButton_ = nullptr;
		::ui::text_element* failedText_ = nullptr;
		app::recti bounds_;
		bool laidOut_{};

		std::shared_ptr<lib64::host::session> machine_;
		lib64::host::keyboard keyboard_;
		std::uint64_t pictureNumber_{};
		lib64::host::session::status machineStatus_{lib64::host::session::status::starting};

		double seconds_{};
		bool playing_{};
		std::chrono::steady_clock::time_point positionAt_{};

		// What the view's workers, its machine and its buttons call back through: nothing once the view has gone.
		// Declared last, so it goes first.
		::platform::ui_scope scope_;
	};
}
