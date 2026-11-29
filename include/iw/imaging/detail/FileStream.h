// ImageWalker by Zac Walker
// A file libfiles reads through libdesktop: opened shared, so it excludes no other program's edits, and read at offsets
// through libdesktop's platform::file_stream.

#pragma once

// Preserve historical min/max macros around inline modern code.
#pragma push_macro("min")
#pragma push_macro("max")
#undef min
#undef max

#include <iw/imaging/Geometry.h>
#include <libfiles/stream.h>
#include <libdesktop/platform.h>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

namespace iw::imaging
{
	inline ::core::file_path desktop_file_path(const std::filesystem::path& path)
	{
		const auto utf8 = path.u8string();
		return ::core::file_path(std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()));
	}

	// The file at path as a stream libfiles reads, or null where it cannot be opened.
	inline std::unique_ptr<::platform::file_stream<libfiles::stream>> open_file_stream(
		const std::filesystem::path& path)
	{
		auto file = ::platform::open_file(desktop_file_path(path), ::platform::file_open_mode::read_shared);
		if (!file) return nullptr;
		return std::make_unique<::platform::file_stream<libfiles::stream>>(std::move(file));
	}
}

#pragma pop_macro("max")
#pragma pop_macro("min")
