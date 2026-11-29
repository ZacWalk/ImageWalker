// ImageWalker by Zac Walker
// The application's colours: light or dark as the user chooses or as the system is set, or the system's own contrast
// theme, drawn by ImageWalker's views and installed as libdesktop's palette for the chrome, controls and dialogs.

#pragma once

#include <iw/imaging/Color.h>
#include <libdesktop/ui.h>

namespace iw::theme
{
	// The user's choice, in Options: the system's appearance, or always light or dark.
	enum class Appearance
	{
		system,
		light,
		dark
	};

	// What is shown: light, dark, or the system's contrast colours.
	enum class Look
	{
		light,
		dark,
		contrast
	};

	// What each colour is for.
	enum class Role
	{
		window,
		windowText,
		face,
		bar,
		shadow,
		highlight,
		highlightText,
		grayText,
		buttonText,
		scrollbar,
		hover,
		checked,
		warningText,
		button
	};

	// What a choice shows on a system set as given: a contrast theme wins over any choice, as its colours are the
	// user's own.
	constexpr Look look_for(const Appearance choice, const bool systemDark, const bool highContrast)
	{
		if (highContrast) return Look::contrast;
		if (choice == Appearance::system) return systemDark ? Look::dark : Look::light;
		return choice == Appearance::dark ? Look::dark : Look::light;
	}

	// Shows the choice: what it looks like on this system now becomes the colours every view and libdesktop's
	// palette draw with. Called again when the system's appearance changes, to follow it.
	void apply(Appearance choice);
	Appearance choice();
	Look look();
	bool dark();

	iw::color color_of(Role role);
	iw::color color_of(Look look, Role role);
	// A splitter or handle as the pointer leaves it: pressed, under the pointer, or at rest.
	iw::color handle_color(bool hover, bool pressed, bool checked);
	// libdesktop's palette for a look.
	::ui::style::theme palette(Look look);
	// What a frame clears to and draws text and a selection in.
	render::color_style frame_colors();
	// How each of ImageWalker's panes is made: a child of the window, ticking twenty times a second, taking drops,
	// in the frame colours. A pane takes the keyboard when its view asks for it.
	::ui::frame_style pane_style();

	constexpr core::color32 packed(const iw::color value)
	{
		return value.pack();
	}

	inline core::color to_color(const iw::color value)
	{
		return core::color(core::rgba(value.r, value.g, value.b, value.a));
	}
}
