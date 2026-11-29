// ImageWalker by Zac Walker
// Shows ImageWalker 3.0's help: the help pages the executable embeds are written to a folder in the user's cache and
// opened in the desktop's browser, the same on every system.

#include "Help.h"
#include "DesktopServices.h"

#include <libdesktop/ui/dialogs.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace iw::help
{
	namespace
	{
		struct Page
		{
			std::string path;
			std::span<const std::uint8_t> bytes;
		};

		// The pages by their path under Help/ - images/normal.jpg - from the list src30/CMakeLists.txt embeds beside
		// them, which are embedded by name alone.
		std::vector<Page> embedded_pages()
		{
			std::vector<Page> result;
			const auto list = ::platform::embedded_resource_text("imagewalker30-help.txt");
			for (size_t start = 0; start < list.size();)
			{
				auto end = list.find('\n', start);
				if (end == std::string_view::npos) end = list.size();
				auto path = list.substr(start, end - start);
				start = end + 1;
				if (path.ends_with('\r')) path.remove_suffix(1);
				if (path.empty()) continue;
				const auto name = path.substr(path.find_last_of('/') + 1);
				const auto bytes = ::platform::embedded_resource_data(name);
				if (bytes.empty()) return {};
				result.push_back({std::string(path), bytes});
			}
			return result;
		}

		bool holds(const std::filesystem::path& path, const std::span<const std::uint8_t> bytes)
		{
			std::ifstream file(path, std::ios::binary);
			if (!file) return false;
			const std::vector<char> current((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
			return std::ranges::equal(current, bytes, [](const char a, const std::uint8_t b)
			{ return static_cast<std::uint8_t>(a) == b; });
		}

		bool write(const std::filesystem::path& path, const std::span<const std::uint8_t> bytes)
		{
			std::error_code error;
			std::filesystem::create_directories(path.parent_path(), error);
			auto staged = path;
			staged += std::format(".{}.tmp", ::platform::process_id());
			{
				std::ofstream file(staged, std::ios::binary | std::ios::trunc);
				file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
				if (!file.flush())
				{
					std::filesystem::remove(staged, error);
					return false;
				}
			}
			std::filesystem::rename(staged, path, error);
			if (!error) return true;
			std::filesystem::remove(staged, error);
			// Another instance may have written the same copy first.
			return holds(path, bytes);
		}
	}

	// The first page, in a folder of the user's cache named after the pages' contents, so builds with different help
	// never share one.
	std::filesystem::path prepare_pages()
	{
		const auto pages = embedded_pages();
		if (pages.empty()) return {};
		std::uint64_t hash = 14695981039346656037ull; // 64-bit FNV-1a
		const auto add = [&hash](const std::uint8_t value)
		{
			hash ^= value;
			hash *= 1099511628211ull;
		};
		for (const auto& page : pages)
		{
			for (const auto character : page.path) add(static_cast<std::uint8_t>(character));
			for (const auto byte : page.bytes) add(byte);
		}
		const auto cache = ::platform::temp_folder();
		if (cache.is_empty()) return {};
		const auto folder = ::platform::to_stream_path(cache) / std::format("ImageWalker-help-{:016x}", hash);
		for (const auto& page : pages)
		{
			const auto path = folder / page.path;
			if (!holds(path, page.bytes) && !write(path, page.bytes)) return {};
		}
		return folder / "iw30.html";
	}

	bool show(const ::ui::frame_ptr& owner)
	{
		const auto report = [&owner](const std::string_view message)
		{
			if (owner)
				::ui::show_message_box(owner, message, "ImageWalker help",
				                       {::platform::message_box_buttons::ok, ::platform::message_box_icon::error});
		};
		const auto page = prepare_pages();
		if (page.empty())
		{
			report("The ImageWalker 3.0 help could not be written to the cache folder.");
			return false;
		}
		if (::platform::open(desktop::file_path(page))) return true;
		report("The ImageWalker 3.0 help could not be opened in the browser.");
		return false;
	}
}