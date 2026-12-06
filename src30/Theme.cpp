// ImageWalker by Zac Walker
// The light and dark palettes, the system's contrast colours, and installing whichever is shown.

#include "Theme.h"

namespace iw::theme
{
	namespace
	{
		Appearance currentChoice = Appearance::system;
		Look currentLook = Look::light;

		iw::color system(const ::platform::system_color value)
		{
			return iw::color::from_packed(::platform::system_color_value(value));
		}
	}

	iw::color color_of(const Look look, const Role role)
	{
		using enum Role;
		if (look == Look::contrast)
		{
			using ::platform::system_color;
			switch (role)
			{
			case window:
			case bar: return system(system_color::window);
			case windowText:
			case warningText: return system(system_color::window_text);
			case face:
			case hover:
			case checked:
			case button: return system(system_color::button_face);
			case shadow:
			case buttonText: return system(system_color::button_text);
			case highlight: return system(system_color::highlight);
			case highlightText: return system(system_color::highlight_text);
			case grayText: return system(system_color::gray_text);
			case scrollbar: return system(system_color::scrollbar);
			}
			return system(system_color::window_text);
		}

		// Dark is Diffractor's: a mid-grey title and status bar round a darker view.
		if (look == Look::dark)
		{
			switch (role)
			{
			case window: return {51, 51, 51};
			case windowText:
			case buttonText: return {238, 238, 238};
			case face: return {43, 43, 43};
			case bar: return {102, 102, 102};
			case shadow: return {120, 120, 120};
			case highlight: return {0, 120, 212};
			case highlightText: return {255, 255, 255};
			case grayText: return {170, 170, 170};
			case scrollbar: return {43, 43, 43};
			case hover: return {72, 72, 72};
			case checked: return {38, 84, 120};
			case warningText: return {255, 155, 134};
			case button: return {68, 68, 68};
			}
		}

		switch (role)
		{
		case window: return {255, 255, 255};
		case windowText:
		case buttonText: return {26, 26, 26};
		case face: return {243, 243, 243};
		case bar: return {226, 226, 226};
		case shadow: return {150, 150, 150};
		case highlight: return {0, 103, 192};
		case highlightText: return {255, 255, 255};
		case grayText: return {104, 104, 104};
		case scrollbar: return {232, 232, 232};
		case hover: return {229, 241, 251};
		case checked: return {204, 228, 247};
		case warningText: return {176, 48, 32};
		case button: return {225, 225, 225};
		}
		return colors::black;
	}

	iw::color color_of(const Role role)
	{
		return color_of(currentLook, role);
	}

	iw::color handle_color(const bool hover, const bool pressed, const bool checked)
	{
		if (pressed) return color_of(Role::highlight);
		if (hover) return color_of(Role::hover);
		if (checked) return color_of(Role::checked);
		return color_of(Role::face);
	}

	::ui::style::theme palette(const Look look)
	{
		const auto role = [look](const Role value)
		{
			return packed(color_of(look, value));
		};
		::ui::style::theme theme;
		theme.menu_background = look == Look::dark ? 0x00444444 : role(Role::face);
		theme.menu_text = role(Role::buttonText);
		theme.menu_shortcut_text = look == Look::dark ? core::bgr(0x006699EE) : role(Role::grayText);
		theme.toolbar_background = role(Role::bar);
		theme.sidebar_background = role(Role::window);
		theme.bubble_background = look == Look::dark ? 0x00333333 : role(Role::face);
		theme.group_background = look == Look::dark ? 0x00444444 : role(Role::face);
		theme.view_background = role(Role::window);
		theme.view_text = role(Role::windowText);
		theme.view_selected_background = role(Role::highlight);
		theme.match_text = look == Look::dark ? core::bgr(0x0066CCFF) : role(Role::highlight);
		theme.dialog_background = look == Look::dark ? 0x00555555 : role(Role::face);
		theme.dialog_text = role(Role::buttonText);
		theme.dialog_selected_text = role(Role::highlightText);
		theme.dialog_selected_background = role(Role::highlight);
		theme.button_background = look == Look::dark ? 0x00444444 : packed({225, 225, 225});
		// Fields - the breadcrumbs, the address, a dialog's text - are dark with white text in the dark look.
		theme.edit_background = look == Look::contrast ? role(Role::window)
		                        : look == Look::dark   ? ::ui::style::dark_edit_background
		                                               : packed({250, 250, 250});
		theme.edit_text = look == Look::contrast ? role(Role::windowText)
		                  : look == Look::dark   ? ::ui::style::dark_edit_text
		                                         : packed({26, 26, 26});
		theme.desktop_background = ::platform::system_color_value(::platform::system_color::desktop);
		theme.important_background = core::bgr(0xcc6611);
		theme.warning_background = core::bgr(0xaa2211);
		theme.success_background = core::bgr(0x2e8b33);
		theme.info_background = core::bgr(0x117799);
		return theme;
	}

	void apply(const Appearance choice)
	{
		currentChoice = choice;
		const auto system = ::platform::system_appearance();
		currentLook = look_for(choice, system.dark, system.high_contrast);
		::ui::style::set_palette(palette(currentLook));
	}

	Appearance choice()
	{
		return currentChoice;
	}

	Look look()
	{
		return currentLook;
	}

	bool dark()
	{
		return currentLook == Look::dark;
	}

	render::color_style frame_colors()
	{
		return {packed(color_of(Role::window)), packed(color_of(Role::windowText)), packed(color_of(Role::highlight))};
	}

	::ui::frame_style pane_style()
	{
		::ui::frame_style style;
		style.can_drop = true;
		style.hardware_accelerated = true;
		style.timer = std::chrono::milliseconds{50};
		style.colors = frame_colors();
		return style;
	}
}
