// ImageWalker by Zac Walker
// Where ImageWalker keeps its settings, and a section of them cleared.

#include "Settings.h"

#include <string>

namespace iw::settings
{
	::core::folder_path folder()
	{
		auto result = ::platform::running_app_path().folder();
		if (result.is_empty()) result = ::platform::current_directory();
		return result;
	}

	void clear_section(const std::string_view section)
	{
		const auto store = ::platform::settings();
		// A key that holds nothing is left alone, as each write rewrites the file.
		const auto clear = [&store, section](const std::string_view key)
		{
			if (!store->get(section, key, std::string{}).empty()) store->write(section, key, std::string_view{});
		};
		for (int i = 0; i < 256; ++i)
		{
			clear("Path" + std::to_string(i));
			clear("Collection" + std::to_string(i));
		}
		for (const auto key : {"WholeCollection", "CollectionCount", "WindowLeft", "WindowTop", "WindowWidth",
		                       "WindowHeight", "Maximized", "ShowFolderTree", "FolderTreeWidth", "ThumbnailSize",
		                       "ViewMode", "FitImage", "PasteImageFormat"})
			clear(key);
	}
}
