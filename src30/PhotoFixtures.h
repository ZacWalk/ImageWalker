// ImageWalker by Zac Walker
// Fixture photos for the orientation and metadata tests: what one carries, and JPEG segments read and written
// byte by byte, independently of the code under test.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace iw::tests::orientation_fixtures
{
	enum class Container
	{
		jpeg,
		png,
		tiff
	};

	// What a fixture photo carries besides its stored pixels.
	struct Photo
	{
		Container container{Container::jpeg};
		int orientation{}; // 0 writes no orientation tag
		bool camera{};     // EXIF camera, date, GPS, maker note and pixel size, and XMP orientation
		bool cmyk{};
		std::filesystem::path profile;
		const char* pngText{};
	};

	inline const std::vector<std::uint8_t>& maker_note()
	{
		static const std::vector<std::uint8_t> bytes{'T', 'e', 's', 't', 'C', 'a', 'm', 0,
		                                             1,   2,   3,   4,   250, 251, 252, 253};
		return bytes;
	}

	inline std::wstring hex(const std::vector<std::uint8_t>& bytes)
	{
		std::wstring result;
		for (const auto byte : bytes) result += std::format(L"{:02x}", byte);
		return result;
	}

	inline std::vector<std::uint8_t> read_bytes(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary | std::ios::ate);
		if (!file) return {};
		std::vector<std::uint8_t> bytes(static_cast<size_t>(file.tellg()));
		file.seekg(0);
		if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return {};
		return bytes;
	}

	inline bool write_bytes(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes)
	{
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		return static_cast<bool>(file);
	}

	struct Segment
	{
		std::uint8_t marker{};
		std::vector<std::uint8_t> payload;
	};

	// The segments before the first scan, read independently of the code under test.
	inline std::vector<Segment> header_segments(const std::vector<std::uint8_t>& bytes)
	{
		std::vector<Segment> result;
		size_t at = 2;
		while (at + 4 <= bytes.size() && bytes[at] == 0xFF && bytes[at + 1] != 0xDA)
		{
			const size_t length = static_cast<size_t>(bytes[at + 2]) << 8 | bytes[at + 3];
			if (length < 2 || at + 2 + length > bytes.size()) break;
			result.push_back({bytes[at + 1],
			                  {bytes.begin() + static_cast<std::ptrdiff_t>(at + 4),
			                   bytes.begin() + static_cast<std::ptrdiff_t>(at + 2 + length)}});
			at += 2 + length;
		}
		return result;
	}

	inline bool starts(const std::vector<std::uint8_t>& payload, const std::string_view prefix)
	{
		return payload.size() >= prefix.size() && std::memcmp(payload.data(), prefix.data(), prefix.size()) == 0;
	}

	inline void append_segment(std::vector<std::uint8_t>& bytes, const std::uint8_t marker,
	                           const std::vector<std::uint8_t>& payload)
	{
		const size_t length = payload.size() + 2;
		bytes.insert(bytes.end(),
		             {0xFF, marker, static_cast<std::uint8_t>(length >> 8), static_cast<std::uint8_t>(length & 0xFF)});
		bytes.insert(bytes.end(), payload.begin(), payload.end());
	}

	inline std::vector<std::uint8_t> payload(const std::string_view identifier, const std::string_view body)
	{
		std::vector<std::uint8_t> result(identifier.begin(), identifier.end());
		result.insert(result.end(), body.begin(), body.end());
		return result;
	}

	// IFD0 at offset 8 holds the orientation and the EXIF directory link and points on to IFD1,
	// the thumbnail directory; the EXIF directory at 38 holds the pixel size, as a SHORT and a
	// LONG. In the segment, the orientation value is at 24, the IFD1 link at 40, the width
	// at 54 and the height at 66.
	inline std::vector<std::uint8_t> exif_segment(const bool little, const std::uint32_t orientationType = 3,
	                                              const std::uint32_t firstDirectory = 8)
	{
		std::vector<std::uint8_t> bytes{'E', 'x', 'i', 'f', 0, 0};
		const auto u16 = [&bytes, little](const std::uint32_t value)
		{
			for (int index = 0; index < 2; ++index)
				bytes.push_back(static_cast<std::uint8_t>(value >> 8 * (little ? index : 1 - index)));
		};
		const auto u32 = [&bytes, little](const std::uint32_t value)
		{
			for (int index = 0; index < 4; ++index)
				bytes.push_back(static_cast<std::uint8_t>(value >> 8 * (little ? index : 3 - index)));
		};
		const auto entry = [&](const std::uint32_t tag, const std::uint32_t type, const std::uint32_t value)
		{
			u16(tag);
			u16(type);
			u32(1);
			if (type == 4) u32(value);
			else
			{
				u16(value);
				u16(0);
			}
		};
		bytes.push_back(little ? 'I' : 'M');
		bytes.push_back(little ? 'I' : 'M');
		u16(42);
		u32(firstDirectory);
		u16(2);
		entry(274, orientationType, 6);
		entry(34665, 4, 38);
		u32(68);
		u16(2);
		entry(40962, 3, 4000);
		entry(40963, 4, 3000);
		u32(0);
		u16(1);
		entry(513, 4, 0);
		u32(0);
		return bytes;
	}

	inline std::uint32_t read_number(const std::vector<std::uint8_t>& bytes, const size_t at, const size_t size,
	                                 const bool little)
	{
		std::uint32_t value = 0;
		for (size_t index = 0; index < size && at + index < bytes.size(); ++index)
			value |= static_cast<std::uint32_t>(bytes[at + index]) << 8 * (little ? index : size - 1 - index);
		return value;
	}
}
