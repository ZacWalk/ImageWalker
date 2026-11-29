// ImageWalker by Zac Walker
// Declares the drawn control set used by the task-view controls panel.

#pragma once

#include "CanvasRenderer.h"
#include "Dpi.h"
#include "AppLayout.h"
#include "Input.h"

#include <functional>
#include <string>
#include <vector>

namespace iw::ui
{
	enum class ControlKind
	{
		heading,
		label,
		checkBox,
		radio,
		slider,
		choice,
		folder,
		text,
		button,
		link,
		separator,
		custom,
		// The card a task's panel opens with, as Diffractor's: its symbol on a tinted square and its name in the title
		// font, then what it does, in a shaded box.
		card
	};

	// A label beginning "\u2022  " is a bullet point, its lines hanging beside the bullet.
	struct Control
	{
		int id{};
		ControlKind kind{ControlKind::label};
		std::wstring label;
		std::wstring text;   // folder path, chosen choice, edited text, or what a card says under its name
		std::wstring suffix; // slider value readout unit
		// The symbol a heading, button or card shows before its label: a button with one and no label is the symbol
		// alone. A folder or text field with one ends in a button showing it.
		icon_index icon{icon_index::none};
		bool showValue{true}; // a slider whose label carries its own readout hides the raw value
		bool visible{true};
		bool checked{};
		// A button drawn as its symbol alone, in a centred row of them; its label still names it, in its bubble and to
		// an agent.
		bool symbolOnly{};
		// A field with its label before it on its line, rather than above it.
		bool inlineLabel{};
		int value{};
		int minimum{};
		int maximum{100};
		int group{}; // radio exclusivity, and nothing else
		int indent{};
		// Buttons sharing a row number sit side by side: symbols centred, named buttons as wide as their names.
		int buttonRow{};
		// A custom control's height before scaling; zero is the default.
		int height{};
		bool enabled{true};
		std::vector<std::wstring> choices;
		std::function<void()> changed;
		// What the button ending a text field does; the field itself takes the keyboard.
		std::function<void()> pressed;
		std::function<std::wstring(int)> readout;
		std::function<void(const CanvasRenderer&, app::recti)> draw;
		std::function<bool(MouseMessage, app::recti, app::pointi)> mouse;

		app::recti bounds;                 // whole row, filled by layout
		app::recti hit;                    // the part that responds to the mouse
		app::recti valueHit;               // a slider's number, or the button ending a text field
		std::vector<std::wstring> wrapped; // label lines, or a card's text lines, filled by layout
	};

	// The accent as text reads it - a link, a new name in a review - lightened on the dark look's grey, as
	// Diffractor's.
	iw::color accent_text();
	// What a task's panel stands on beside its view: the dialogs' shade.
	iw::color panel_background();

	// A vertical stack of drawn controls. It owns hit testing and value changes; anything that
	// needs a window - a folder picker, a popup menu, a hosted edit - is raised to the host.
	class ControlPanel
	{
	public:
		void set_dpi(const unsigned int dpi) { dpi_ = dpi ? dpi : 96; }
		void set_compact(const bool value) { compact_ = value; }
		unsigned int dpi() const { return dpi_; }
		void clear()
		{
			controls_.clear();
			contentHeight_ = hotId_ = pressedId_ = focusedId_ = 0;
			dragging_ = false;
		}
		Control& add(Control control);
		Control* find(int id);
		const Control* find(int id) const;
		std::vector<Control>& controls() { return controls_; }
		const std::vector<Control>& controls() const { return controls_; }

		void layout(app::recti bounds, const CanvasRenderer& renderer);
		void draw(const CanvasRenderer& renderer) const;
		int content_height() const { return contentHeight_; }

		// The host opens pickers, popups and links; the panel never creates a window.
		void set_activate_handler(std::function<void(Control&)> handler) { activate_ = std::move(handler); }
		void set_invalidate_handler(std::function<void()> handler) { invalidate_ = std::move(handler); }

		bool mouse_move(app::pointi point);
		bool mouse_down(app::pointi point);
		bool mouse_up(app::pointi point);
		bool double_click(app::pointi point);
		bool cancel_drag();
		void mouse_leave();
		bool dragging() const { return dragging_; }
		int hot_id() const { return hotId_; }
		int focused_id() const { return focusedId_; }
		bool focus(int id);
		bool focus_next(bool reverse = false);
		bool key(const KeyInput& input);
		void set_interactive(bool enabled);
		bool interactive() const { return interactive_; }

		// The row a hosted edit control must occupy, or an empty rect when there is none.
		app::recti text_bounds(int id) const;

		void set_checked(int id, bool checked);
		void set_value(int id, int value);
		void set_enabled(int id, bool enabled);
		void set_visible(int id, bool visible);
		void set_text(int id, std::wstring text);

	private:
		// Where a card puts its tinted symbol, its name and the first line of what it says.
		struct CardParts
		{
			app::recti badge;
			app::recti title;
			int textTop{};
			int height{};
		};

		int metric(const int value) const { return scale_metric(value, dpi_); }
		Control* control_at(app::pointi point);
		void apply_radio(const Control& chosen);
		int slider_value_at(const Control& control, int x) const;
		CardParts card_parts(const Control& control, app::recti bounds, const CanvasRenderer& renderer) const;
		// Lays out the visible buttons of one row from y, wrapping as they need; answers the bottom of the last line.
		int layout_button_row(const std::vector<size_t>& members, int left, int width, int y,
		                      const CanvasRenderer& renderer);
		static bool focusable(const Control& control);
		void notify_changed(const Control& control) const;

		std::vector<Control> controls_;
		std::function<void(Control&)> activate_;
		std::function<void()> invalidate_;
		unsigned int dpi_{96};
		int contentHeight_{};
		int hotId_{};
		int pressedId_{};
		int focusedId_{};
		bool dragging_{};
		bool interactive_{true};
		bool compact_{};
		int dragValue_{};
	};
}
