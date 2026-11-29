// ImageWalker by Zac Walker
// The help: pages the executable embeds, written out to the user's cache and opened in the browser.

#pragma once

#include <libdesktop/ui.h>

#include <filesystem>

namespace iw::help
{
	// Writes the help pages to a folder of the user's cache named after their contents, unless an identical copy is
	// there, and answers the first page; empty when they cannot be written.
	std::filesystem::path prepare_pages();
	// Opens the first page in the browser; says why over owner where it cannot.
	bool show(const ::ui::frame_ptr& owner);
}