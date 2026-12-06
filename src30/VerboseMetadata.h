// ImageWalker by Zac Walker
// Reads a file's verbose metadata blocks (EXIF, IPTC, XMP, ICC, Structure, Raw, Media) and FFmpeg
// stream details at parity with Diffractor, and turns them into libdesktop property_tree rows.

#pragma once

#include <libdesktop/core.h>
#include <libdesktop/ui/property_tree.h>

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace iw::verbose
{
	enum class Standard
	{
		media,
		raw,
		exif,
		iptc,
		xmp,
		icc,
		structure
	};

	struct BinaryDetail
	{
		std::vector<std::uint8_t> bytes;
		bool isImage = false;
	};

	struct NumericDetail
	{
		std::vector<std::uint16_t> values;
		int columns = 1;
	};

	struct ImageDetail
	{
		::core::const_surface_ptr surface;
	};

	using RowDetail = std::variant<std::monostate, std::string, BinaryDetail, NumericDetail, ImageDetail>;

	struct Row
	{
		std::string key;
		std::string value;
		std::string shape;
		std::string id;
		int depth = 0;
		bool container = false;
		bool openByDefault = false;
		bool prose = false;
		RowDetail detail;
	};

	struct Block
	{
		Standard standard = Standard::structure;
		std::uint64_t bytes = 0;
		bool parsed = true;
		std::string raw;
		std::vector<Row> rows;
	};

	enum class StreamKind
	{
		video,
		audio,
		subtitle,
		data
	};

	struct Stream
	{
		int index = 0;
		StreamKind kind = StreamKind::data;
		std::string title;
		std::string codec;
		std::string fourcc;
		std::string format;
		int audioTrackNumber = 0;
		int streamId = -1;
	};

	struct Info
	{
		std::vector<Stream> streams;
		std::vector<Block> blocks;
		std::string videoCodec;
		std::string pixelFormat;
		std::string audioCodec;
		std::string audioSampleType;
		std::int64_t bitrate = 0;
		int audioSampleRate = 0;
		int audioChannels = 0;

		[[nodiscard]] bool has_content() const;
	};

	// Short display name of a metadata standard ("EXIF", "IPTC", "XMP", "ICC", "Structure", "Media", "Raw").
	[[nodiscard]] std::string_view standard_name(Standard standard);

	// Section heading with byte size, value count and parse status, matching Diffractor's add_metadata_elements.
	[[nodiscard]] std::string format_block_title(const Block& block);

	// Reads all verbose blocks and stream descriptions for a file. Safe to run on a worker thread.
	[[nodiscard]] Info inspect(const std::filesystem::path& path, const std::stop_token& stop = {});

	// Converts a Block into libdesktop property_tree_row items (with hex views, numeric tables and embedded images).
	[[nodiscard]] std::vector<::ui::property_tree_row> make_tree_rows(const Block& block);

	// Formats audio sample rate ("48 kHz"), channels ("Stereo", "5.1"), and bit rate ("1.5 Mbps") as Diffractor does.
	[[nodiscard]] std::string format_sample_rate(int sampleRate);
	[[nodiscard]] std::string format_channels(int channels);
	[[nodiscard]] std::string format_bitrate(std::int64_t bitsPerSecond);
}
