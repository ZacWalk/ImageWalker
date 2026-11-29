// ImageWalker by Zac Walker
// The self-tests' Linux side: UI work pumped without a message loop, an EXIF photo written byte by byte, and no WIC
// photo writer or system media backend to use or set aside.

#pragma once

#include "Files.h"
#include "Paths.h"
#include "PhotoFixtures.h"
#include "Tools.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace iw::tests
{
	namespace system_fixtures
	{
		// A path the tests write in Windows' spelling, as the system spells it: Linux has no drives, so a drive is a
		// top-level folder - C:\a\b is /C/a/b.
		inline std::filesystem::path fixture_path(const std::wstring_view windows)
		{
			std::wstring text(windows);
			if (text.size() >= 2 && text[1] == L':') text = L"/" + text.substr(0, 1) + text.substr(2);
			std::ranges::replace(text, L'\\', L'/');
			return std::filesystem::path(text);
		}

		// The name a file has on disk, as its folder spells it; empty when it is not there.
		inline std::wstring stored_name(const std::filesystem::path& path)
		{
			std::error_code error;
			for (const auto& entry : std::filesystem::directory_iterator(path.parent_path(), error))
				if (entry.path().filename() == path.filename()) return entry.path().filename().wstring();
			return {};
		}

		// Linux's file systems tell names that differ only in case apart: they are two files.
		inline bool names_ignore_case()
		{
			return false;
		}

		// Linux has no sharing modes: a file held open can still be renamed and written.
		inline bool held_files_are_exclusive()
		{
			return false;
		}

		// A program file the tool tests discover, from its Windows spelling: Linux programs have no extension.
		inline std::wstring program_fixture(const std::wstring_view windows)
		{
			std::wstring name(windows);
			if (name.size() > 4 && paths::iequals(std::wstring_view(name).substr(name.size() - 4), L".exe"))
				name.resize(name.size() - 4);
			return name;
		}

		template <class Reporter> void check_program_names(Reporter& reporter)
		{
			reporter.check(tools::declaration_is_usable({L"gimp-2.10", L"{exe-path} {item-path}"}) &&
			                   tools::declaration_is_usable({L"run.sh", L"{exe-path} {item-path}"}),
			               L"a Linux tool is a program file of any name");
		}

		// Writes an 8 x 8 JPEG whose camera and capture fields are EXIF ASCII, the type cameras use: a JPEG the
		// application encodes, with the EXIF segment a camera writes after its JFIF one.
		inline bool write_exif_jpeg(const std::filesystem::path& path)
		{
			using namespace orientation_fixtures;
			const files::DecodedImage grey{8, 8, std::vector<std::uint32_t>(64, 0xff808080u), 8, 8};
			if (!files::save_image(grey, path, files::ImageSaveFormat::jpeg)) return false;
			const auto encoded = read_bytes(path);
			if (encoded.size() < 4 || encoded[0] != 0xFF || encoded[1] != 0xD8) return false;

			std::vector<std::uint8_t> exif{'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0};
			const auto u16 = [&exif](const std::uint32_t value)
			{
				for (int index = 0; index < 2; ++index) exif.push_back(static_cast<std::uint8_t>(value >> 8 * index));
			};
			const auto u32 = [&exif](const std::uint32_t value)
			{
				for (int index = 0; index < 4; ++index) exif.push_back(static_cast<std::uint8_t>(value >> 8 * index));
			};
			const auto entry = [&](const std::uint32_t tag, const std::uint32_t type, const std::uint32_t count,
			                       const std::uint32_t value)
			{
				u16(tag);
				u16(type);
				u32(count);
				u32(value);
			};
			const auto ascii = [&exif](const std::string_view value)
			{
				exif.insert(exif.end(), value.begin(), value.end());
				exif.push_back(0);
			};
			// IFD0 at 8 links the EXIF directory and holds the make and model, stored after it at 50 and 58; the
			// EXIF directory at 68 holds the capture date, stored at 86. Offsets count from the byte order mark.
			u16(3);
			entry(271, 2, 8, 50);
			entry(272, 2, 10, 58);
			entry(34665, 4, 1, 68);
			u32(0);
			ascii("TestCam");
			ascii("QA-9000  ");
			u16(1);
			entry(36867, 2, 20, 86);
			u32(0);
			ascii("2025:07:14 10:20:30");

			size_t at = 2;
			if (encoded.size() > 6 && encoded[2] == 0xFF && encoded[3] == 0xE0)
				at += 2 + (static_cast<size_t>(encoded[4]) << 8 | encoded[5]);
			if (at > encoded.size()) return false;
			std::vector<std::uint8_t> bytes(encoded.begin(), encoded.begin() + static_cast<std::ptrdiff_t>(at));
			append_segment(bytes, 0xE1, exif);
			bytes.insert(bytes.end(), encoded.begin() + static_cast<std::ptrdiff_t>(at), encoded.end());
			return write_bytes(path, bytes);
		}

		// Linux's contrast colours are libdesktop's own, which the contrast look takes as they are.
		template <class Reporter> void check_contrast_colours(Reporter&)
		{
		}
	}

	namespace orientation_fixtures
	{
		// The fixture photos with orientation, camera fields, profiles and text are written and read through Windows
		// Imaging Component; Linux tests what needs none.
		inline bool photo_writer_available()
		{
			return false;
		}

		inline std::filesystem::path system_profile(const wchar_t*)
		{
			return {};
		}

		inline bool write_photo(const std::filesystem::path&, const files::DecodedImage&, const Photo&)
		{
			return false;
		}

		inline std::wstring property_text(const std::filesystem::path&, const wchar_t*)
		{
			return {};
		}

		inline std::vector<std::string> profile_spaces(const std::filesystem::path&)
		{
			return {};
		}
	}

	namespace media_fixtures
	{
		// Linux has no system media backend: the bundled decoders are all there is, so there is nothing to set aside.
		struct WithoutSystemMedia
		{
		};

		template <class Reporter> void check_media_imports(Reporter&)
		{
		}

		template <class Reporter> void check_unavailable_injection(Reporter&)
		{
		}

		// Waits on the test thread, which stands in for the UI thread: posted UI work runs here.
		inline bool wait_until(const std::function<bool()>& ready, const std::chrono::milliseconds timeout)
		{
			const auto end = std::chrono::steady_clock::now() + timeout;
			do
			{
				::platform::pump_ui_tasks();
				if (ready()) return true;
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			} while (std::chrono::steady_clock::now() < end);
			return ready();
		}
	}
}
