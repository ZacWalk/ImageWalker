// ImageWalker by Zac Walker
// Declares the mode strip down the left edge and the folder shortcuts beneath it.

#pragma once

#include "CanvasRenderer.h"
#include "Dpi.h"
#include "Input.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace iw
{
	// 2.0's way into a mode, drawn in a pane of its own: one column of buttons with a symbol over a caption, and the
	// user's folders underneath. It reports the button pressed and the window decides, so a refusal cannot leave the
	// bar showing a mode the window is not in.
	class ModeBar final : public ::ui::frame_host, public std::enable_shared_from_this<ModeBar>
	{
	public:
		enum class Glyph
		{
			browse,
			folders,
			convert,
			rename,
			edit,
			fullscreen,
			folder,
			pin,
			pictures,
			videos,
			music,
			documents,
			desktop,
			downloads
		};

		struct Button
		{
			int id{};
			Glyph glyph{Glyph::browse};
			std::wstring caption{};
			std::filesystem::path path{}; // shortcuts only
			bool checked{};
			bool enabled{true};
			bool removable{};
		};

		~ModeBar() override;

		bool create(const ::ui::frame_ptr& parent);
		const ::ui::frame_ptr& frame() const { return frame_; }

		void set_modes(std::vector<Button> modes);
		void set_shortcuts(std::vector<Button> shortcuts);
		void set_checked(int id);
		void set_enabled(int id, bool enabled);
		void set_dpi(unsigned int dpi);
		// Measures the modes' captions, so the bar is as wide as the widest needs - and never narrower than a square
		// button - whatever the system's font. A shortcut, being the user's folder name, may still be cut short.
		void measure(render::measure_context& mc);
		int width() const { return (std::max)(metric(buttonEdge), captionWidth_ + metric(8)) + metric(4); }
		const std::vector<Button>& modes() const { return modes_; }
		const std::vector<Button>& shortcuts() const { return shortcuts_; }
		// Where the last layout put each mode and each shortcut, in the bar's own pixels: a shortcut the bar's end cut
		// off has none.
		const std::vector<app::recti>& mode_bounds() const { return modeBounds_; }
		const std::vector<app::recti>& shortcut_bounds() const { return shortcutBounds_; }

		void set_command_handler(std::function<void(const Button&)> handler) { commandHandler_ = std::move(handler); }
		void set_remove_handler(std::function<void(const Button&)> handler) { removeHandler_ = std::move(handler); }

		// What a right click at point, in the bar's own pixels, offers: a shortcut's removal.
		std::vector<::ui::command_ptr> context_menu(app::pointi point);
		// Presses the button at point, as a click there does: for the window's tests.
		bool press(app::pointi point);

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		void on_pointer_move(const ::platform::pointer_event& e) override;
		void on_pointer_leave(const ::platform::pointer_event& e) override;
		void on_pointer_down(const ::platform::pointer_event& e) override;
		void on_double_click(const ::platform::pointer_event& e) override;

	private:
		static constexpr int buttonEdge = 64;

		int metric(const int value) const { return ui::scale_metric(value, dpi_); }
		void layout();
		void draw_button(const ui::CanvasRenderer& renderer, const Button& button, app::recti bounds, bool hot) const;
		const Button* button_at(app::pointi point) const;
		void invalidate();

		::ui::frame_ptr frame_;
		std::vector<Button> modes_;
		std::vector<Button> shortcuts_;
		std::vector<app::recti> modeBounds_;
		std::vector<app::recti> shortcutBounds_;
		std::function<void(const Button&)> commandHandler_;
		std::function<void(const Button&)> removeHandler_;
		app::sizei extent_;
		unsigned int dpi_{96};
		int captionWidth_{};
		int hotId_{};
		int separatorY_{};
	};

	using ModeBarPtr = std::shared_ptr<ModeBar>;
}
