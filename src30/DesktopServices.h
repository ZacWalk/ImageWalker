// ImageWalker by Zac Walker
// Converts application text, paths and operation results at the libdesktop boundary.

#pragma once

#include <libdesktop/platform.h>

#include <cstdint>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

namespace iw::desktop
{
	// Application text is std::wstring in the form std::filesystem::path gives it on each system - UTF-16 on
	// Windows, UTF-32 on Linux - and libdesktop's text is UTF-8.
	inline std::string utf8(const std::wstring_view text)
	{
		if constexpr (sizeof(wchar_t) == sizeof(char16_t)) return ::core::utf16_to_utf8(text);
		else
		{
			std::string result;
			result.reserve(text.size());
			auto out = std::back_inserter(result);
			for (const auto character : text)
			{
				const auto code = static_cast<char32_t>(character);
				::core::char32_to_utf8(out, code <= 0x10ffff && (code < 0xd800 || code > 0xdfff) ? code : 0xfffd);
			}
			return result;
		}
	}

	inline std::wstring wide(const std::string_view text)
	{
		if constexpr (sizeof(wchar_t) == sizeof(char16_t)) return ::core::utf8_to_utf16(text);
		else
		{
			std::wstring result;
			result.reserve(text.size());
			for (auto i = text.begin(); i < text.end();)
				result.push_back(static_cast<wchar_t>(::core::pop_utf8_char(i, text.end())));
			return result;
		}
	}

	inline std::string utf8_path(const std::filesystem::path& path)
	{
		const auto text = path.u8string();
		return {reinterpret_cast<const char*>(text.data()), text.size()};
	}

	// A path named in UTF-8: libdesktop's conversion on Windows, and on Linux the bytes as they are, since a file name
	// there need not be UTF-8.
	inline std::filesystem::path path_from_utf8(const std::string_view text)
	{
		if constexpr (sizeof(wchar_t) == sizeof(char16_t)) return std::filesystem::path(::core::utf8_to_utf16(text));
		else return std::filesystem::path(std::string(text));
	}

	inline ::core::file_path file_path(const std::filesystem::path& path)
	{
		return ::core::file_path(utf8_path(path));
	}

	inline ::core::folder_path folder_path(const std::filesystem::path& path)
	{
		return ::core::folder_path(utf8_path(path));
	}

	inline std::filesystem::path stream_path(const std::filesystem::path& path)
	{
		return ::platform::to_stream_path(file_path(path));
	}

	inline std::error_code operation_error(const ::platform::file_op_result& result,
	                                       const std::error_code fallback = std::make_error_code(std::errc::io_error))
	{
		if (result.success()) return {};
		if (result.error) return result.error;
		if (result.code == ::platform::file_op_result_code::already_exists)
			return std::make_error_code(std::errc::file_exists);
		return fallback;
	}

	inline std::error_code attributes_error(const ::platform::file_attributes_t& attributes)
	{
		if (attributes.exists()) return {};
		if (attributes.confirmed_missing()) return std::make_error_code(std::errc::no_such_file_or_directory);
		return std::make_error_code(std::errc::io_error);
	}
}
