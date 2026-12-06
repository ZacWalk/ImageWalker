// ImageWalker by Zac Walker
// Declares the mode strip down the left edge and the folder shortcuts beneath it.

#pragma once

#include "CanvasRenderer.h"
#include "Dpi.h"
#include "Input.h"

#include <libdesktop/ui/pane.h>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace iw
{
	// VS Code-style icon-only activity bar down the left edge: navigation and modes (Folders, Edit, Convert, Rename,
	// Full screen) at the top, and places and pinned favourite folders underneath (with an overflow menu when the
	// window is short). It reports the button pressed and the window decides, so a refusal cannot leave the bar
	// showing a mode the window is not in. Hovering any icon reports its tooltip to the window's command tooltips.
	class ModeBar final : public ::ui::frame_host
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
			more,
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
			// Hover tooltip details: heading (defaults to caption), extra line (folder path or disabled reason),
			// keyboard shortcut(s), and whether a subtle divider follows this button.
			std::wstring tooltip{};
			std::wstring detail{};
			std::vector<::platform::keyboard_accelerator_t> keys{};
			bool separatorAfter{};
		};

		explicit ModeBar(::ui::pane& pane);
		~ModeBar() override;
		ModeBar(const ModeBar&) = delete;
		ModeBar& operator=(const ModeBar&) = delete;

		// The frame its pane is made with: one that takes no drops and needs no ticks.
		static ::ui::frame_style pane_style();

		void set_modes(std::vector<Button> modes);
		void set_shortcuts(std::vector<Button> shortcuts);
		void set_footer(std::vector<Button> footer);
		void set_checked(int id);
		void set_enabled(int id, bool enabled);
		void set_dpi(unsigned int dpi);
		// Icon-only bar width is fixed per DPI rather than widening to fit captions.
		void measure(render::measure_context& mc);
		int width() const { return metric(barWidth); }
		const std::vector<Button>& modes() const { return modes_; }
		const std::vector<Button>& shortcuts() const { return shortcuts_; }
		const std::vector<Button>& footer() const { return footer_; }
		// Where the last layout put each mode, visible shortcut, optional overflow button, and footer button, in the
		// bar's own pixels.
		const std::vector<app::recti>& mode_bounds() const { return modeBounds_; }
		const std::vector<app::recti>& shortcut_bounds() const { return shortcutBounds_; }
		const std::vector<app::recti>& footer_bounds() const { return footerBounds_; }
		app::recti overflow_bounds() const { return overflowBounds_; }
		bool has_overflow() const { return !overflowBounds_.is_empty(); }

		void set_command_handler(std::function<void(const Button&)> handler) { commandHandler_ = std::move(handler); }
		void set_remove_handler(std::function<void(const Button&)> handler) { removeHandler_ = std::move(handler); }
		void set_hover_handler(std::function<void(const ::ui::command_ptr&, core::recti)> handler)
		{
			hoverHandler_ = std::move(handler);
		}

		// What a right click at point, in the bar's own pixels, offers: a shortcut's removal.
		std::vector<::ui::command_ptr> context_menu(app::pointi point);
		// What the overflow button's menu lists when shortcuts exceed the bar's height.
		std::vector<::ui::command_ptr> overflow_menu();
		// Presses the button at point, as a click there does: for the window's tests.
		bool press(app::pointi point);

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		bool on_event(const ::ui::frame_event& e) override;
		void on_pointer_move(const ::platform::pointer_event& e);
		void on_pointer_leave(const ::platform::pointer_event& e);
		void on_pointer_down(const ::platform::pointer_event& e);
		void on_double_click(const ::platform::pointer_event& e);

	private:
		static constexpr int barWidth = 42;
		static constexpr int buttonHeight = 34;
		static constexpr int overflowId = -1;

		struct Hit
		{
			const Button* button{};
			app::recti bounds{};
			bool overflow{};
		};

		int metric(const int value) const { return ui::scale_metric(value, dpi_); }
		void layout();
		void draw_button(const ui::CanvasRenderer& renderer, const Button& button, app::recti bounds, bool hot) const;
		Hit hit_test(app::pointi point) const;
		const Button* button_at(app::pointi point) const;
		void report_hover(const Hit& hit);
		void clear_hover();
		void invalidate();

		// The pane the bar draws in, which owns it.
		::ui::pane& pane_;
		std::vector<Button> modes_;
		std::vector<Button> shortcuts_;
		std::vector<Button> footer_;
		std::vector<app::recti> modeBounds_;
		std::vector<app::recti> shortcutBounds_;
		std::vector<app::recti> footerBounds_;
		std::vector<int> modeSeparators_;
		app::recti overflowBounds_;
		size_t overflowIndex_{};
		std::function<void(const Button&)> commandHandler_;
		std::function<void(const Button&)> removeHandler_;
		std::function<void(const ::ui::command_ptr&, core::recti)> hoverHandler_;
		app::sizei extent_;
		unsigned int dpi_{96};
		int hotId_{};
		int hoveredId_{};
		int separatorY_{};
		int footerSeparatorY_{};
		// What a menu action that may outlast the bar runs through: nothing once the bar has gone. Declared last, so
		// it goes first.
		::platform::ui_scope scope_;
	};

	// The mode bar in the pane it draws in, which owns it: what the window holds.
	using ModeBarPane = ::ui::pane_of<ModeBar>;
}
