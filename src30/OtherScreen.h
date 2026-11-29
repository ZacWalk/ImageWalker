// ImageWalker by Zac Walker
// The selection shown on another screen, full screen on black, while the window keeps its panel beside it: Diffractor's
// "Show on another screen".

#pragma once

#include "ZoomModel.h"

#include <libdesktop/ui.h>
#include <libdesktop/ui/shell.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace iw
{
	// Where the window, or the other screen, shows part of a photo, drawn on the photo the other shows: a white frame
	// edged in black, which reads on a light picture and a dark one alike.
	void draw_shown_frame(render::draw_context& dc, core::recti bounds);

	class OtherScreen final : public ::ui::frame_host
	{
	public:
		OtherScreen();
		~OtherScreen() override;
		OtherScreen(const OtherScreen&) = delete;
		OtherScreen& operator=(const OtherScreen&) = delete;

		// Shown over the whole of monitor, a screen's bounds, owned by owner's window; moved there when it shows.
		bool show(const ::ui::frame_ptr& owner, core::recti monitor);
		void hide();
		bool shown() const { return frame_ != nullptr; }
		core::recti monitor() const { return monitor_; }
		// The picture it shows - a photo, a video's frame - or none: black. A still - a photo - zooms here, apart
		// from the window, as the window's does: the wheel steps it about the pointer, a press held on it fitted
		// looks at it at 100% until let go, a drag moves it magnified and a double-click goes between Fit and 100%.
		void present(::core::const_surface_ptr picture, bool still = false);
		const ::core::const_surface_ptr& picture() const { return surface_->picture(); }
		// The subtitle on show over the video it shows, each line on show where more than one is, or nothing.
		void subtitle(std::wstring_view text);
		// What the window shows of the photo, as fractions of it, where it shows less than all of it: framed here.
		void window_shown(std::optional<::core::rectd> part);
		// Told what this screen shows of the photo, as fractions of it, where it is less than all of it, as it changes.
		void set_shown_handler(std::function<void(std::optional<::core::rectd>)> handler);
		// The window's frame round what this screen shows, dragged: what it shows moved by delta, fractions of the
		// photo, from where it was as the drag began.
		void move_shown(::core::pointd delta, bool begin);
		// Told when Close, which fades in at its top right while the pointer moves over it, is pressed.
		void set_close_handler(std::function<void()> handler) { closeHandler_ = std::move(handler); }
		// The scale the photo is shown at, as a percentage, and whether that is past fitting the screen.
		int zoom_percent() const;
		bool zoomed_in() const;
		// Whether it frames what the window shows of the photo.
		bool frames_window() const { return still_ && windowShown_.has_value(); }
		// Close's centre, as fractions of the screen, once it is laid out.
		std::optional<::core::pointd> close_at() const;

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		void on_window_destroy() override;
		void on_pointer_move(const ::platform::pointer_event& e) override;
		void on_pointer_down(const ::platform::pointer_event& e) override;
		void on_pointer_up(const ::platform::pointer_event& e) override;
		void on_double_click(const ::platform::pointer_event& e) override;
		void on_pointer_leave(const ::platform::pointer_event& e) override;
		bool on_wheel(const ::platform::wheel_event& e) override;
		void tick() override;
		void visit_elements(const std::function<void(const ::ui::element_ptr&, core::pointi)>& visit) override;

	private:
		enum class Drag
		{
			none,
			pan,
			inspect
		};

		// The subtitle drawn on its band at size, its lines no wider than most.
		static core::surface_ptr draw_subtitle(const std::string& text, int size, int most);
		// The screen, in its own pixels, which the photo is zoomed in.
		app::recti viewport() const;
		bool zooms() const;
		// The photo where its zoom puts it, and tells what it shows where that changed.
		void place();
		void zoom_changed();
		void show_close(bool show);
		void update_cursor(core::pointi loc);

		::ui::frame_ptr frame_;
		// It is its frame's host, which the frame holds weakly: it does not own the screen, which ends first.
		std::shared_ptr<::ui::frame_host> binding_;
		std::shared_ptr<::ui::surface_element> surface_;
		core::recti monitor_;
		std::string subtitle_;
		// The subtitle as last drawn, and what it was drawn for.
		core::surface_ptr subtitlePicture_;
		std::string subtitleText_;
		int subtitleSize_{};
		int subtitleWidth_{};

		bool still_{};
		ui::ZoomModel zoom_;
		std::optional<::core::rectd> windowShown_;
		std::optional<::core::rectd> shownTold_;
		std::function<void(std::optional<::core::rectd>)> shownHandler_;
		Drag drag_{Drag::none};
		core::pointi dragStart_;
		ui::ZoomModel dragFrom_;
		int wheelRemainder_{};

		// Close, at the top right: faded in while the pointer moves over the screen, out once it rests or leaves.
		::ui::animate_alpha closeAlpha_;
		core::recti closeBounds_;
		bool closeHover_{};
		bool closePressed_{};
		std::chrono::steady_clock::time_point pointerMoved_{};
		std::function<void()> closeHandler_;
	};
}
