// ImageWalker by Zac Walker
// Installs the embedded icon font and the glyphs libdesktop's own chrome draws from it.

#include "Icons.h"

namespace iw::icons
{
	void install()
	{
		const auto font = ::platform::embedded_resource_data("FluentSystemIcons-Resizable.ttf");
		if (!font.empty()) render::set_icon_font({font.data(), font.size()});
		::ui::set_chrome_icons({.check = icon_index::check,
		                        .checkbox_off = icon_index::checkbox_off,
		                        .checkbox_on = icon_index::checkbox_on,
		                        .radio_off = icon_index::radio_off,
		                        .radio_on = icon_index::radio_on,
		                        .close = icon_index::close,
		                        .maximize = icon_index::maximize,
		                        .minimize = icon_index::minimize,
		                        .restore = icon_index::restore});
	}
}
