// ImageWalker by Zac Walker
// Where ImageWalker keeps its settings, which platform::settings() reads and writes: the INI file named after it,
// beside its executable unless a profile names another folder.

#pragma once

#include <libdesktop/platform.h>

#include <string_view>

namespace iw::settings
{
	// The folder beside the executable, where a portable ImageWalker keeps its settings.
	::core::folder_path folder();
	// The INI file deletes nothing, so a section's numbered lists and keys are written empty instead.
	void clear_section(std::string_view section);
}
