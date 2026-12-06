// ImageWalker by Zac Walker
// Implements verbose metadata block extraction (EXIF, IPTC, XMP, ICC, Structure, Raw, Media) and
// FFmpeg stream inspection matching Diffractor's metadata.cpp, files.cpp, and av_format.cpp.

#include "VerboseMetadata.h"

#include "DesktopServices.h"
#include "FfmpegInput.h"
#include "Files.h"
#include "Paths.h"

#include <iw/imaging/detail/FileStream.h>
#include <libfiles/decode.h>
#include <libfiles/exif_listing.h>
#include <libfiles/icc.h>
#include <libfiles/identify.h>
#include <libfiles/iptc.h>
#include <libfiles/media.h>
#include <libfiles/raw.h>
#include <libfiles/reader.h>
#include <libfiles/scan.h>
#include <libfiles/xmp.h>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/avstring.h>
#include <libavutil/display.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>

namespace iw::verbose
{
	namespace
	{
		constexpr size_t maxHexDumpBytes = 64 * 1024;
		constexpr size_t maxRawXmpBytes = 256 * 1024;
		constexpr std::string_view xmpSignature("http://ns.adobe.com/xap/1.0/\0", 29);

		bool is_junk(const std::uint8_t* p, const size_t s)
		{
			static constexpr std::uint8_t junk[] = {0x12, 0xf8, 0x0f, 0x3b};
			return s >= 4 && std::memcmp(p, junk, 4) == 0;
		}

		bool is_binary_text(const std::string_view text)
		{
			for (const auto c : text)
			{
				const auto u = static_cast<std::uint8_t>(c);
				if (u < 0x20 && u != '\t' && u != '\n' && u != '\r') return true;
				if (u == 0x7f) return true;
			}
			return false;
		}

		std::string_view vendor_blob_name(const std::uint8_t* p, const size_t len)
		{
			if (!p || len == 0) return {};
			const std::string_view sv(reinterpret_cast<const char*>(p), len);
			if (sv.find("JKJK") != std::string_view::npos) return "Samsung camera debug data";
			return {};
		}

		std::string_view exif_directory_title(const int ifd)
		{
			switch (ifd)
			{
			case 0: return "Main image (IFD0)";
			case 1: return "Thumbnail (IFD1)";
			case 2: return "Exif";
			case 3: return "GPS";
			case 4: return "Interoperability";
			default: return "Other";
			}
		}

		bool read_listed_number(const libfiles::exif_listing& listing, const std::uint16_t tag, double& out)
		{
			for (const auto& directory : listing.directories)
			{
				if (directory.directory != libfiles::exif_directory::exif) continue;
				for (const auto& e : directory.entries)
				{
					if (e.tag != tag) continue;
					if (e.bytes.empty() || e.count == 0) return false;
					const auto* const p = e.bytes.data();
					const bool little = listing.little_endian;
					const auto u16 = [&](const std::uint8_t* q)
					{
						return static_cast<std::uint16_t>(little ? q[0] | q[1] << 8 : q[0] << 8 | q[1]);
					};
					const auto u32 = [&](const std::uint8_t* q)
					{
						return little ? static_cast<std::uint32_t>(q[0]) | static_cast<std::uint32_t>(q[1]) << 8 |
						                    static_cast<std::uint32_t>(q[2]) << 16 |
						                    static_cast<std::uint32_t>(q[3]) << 24
						              : static_cast<std::uint32_t>(q[0]) << 24 |
						                    static_cast<std::uint32_t>(q[1]) << 16 |
						                    static_cast<std::uint32_t>(q[2]) << 8 | static_cast<std::uint32_t>(q[3]);
					};
					size_t size = 0;
					switch (e.type)
					{
					case 3:
					case 8: size = 2; break;
					case 4:
					case 9: size = 4; break;
					case 5:
					case 10: size = 8; break;
					default: return false;
					}
					if (e.bytes.size() < size) return false;
					switch (e.type)
					{
					case 3: out = u16(p); return true;
					case 8: out = static_cast<std::int16_t>(u16(p)); return true;
					case 4: out = u32(p); return true;
					case 9: out = static_cast<std::int32_t>(u32(p)); return true;
					case 5:
						if (u32(p + 4) == 0) return false;
						out = static_cast<double>(u32(p)) / u32(p + 4);
						return true;
					default:
						if (static_cast<std::int32_t>(u32(p + 4)) == 0) return false;
						out = static_cast<double>(static_cast<std::int32_t>(u32(p))) /
						      static_cast<std::int32_t>(u32(p + 4));
						return true;
					}
				}
				return false;
			}
			return false;
		}

		// Decodes a small embedded JPEG/PNG thumbnail into a core::surface for the verbose tree.
		::core::const_surface_ptr decode_embedded_thumbnail(const std::span<const std::uint8_t> bytes)
		{
			if (bytes.size() < 16) return {};
			libfiles::memory_stream stream(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
			libfiles::reader reader(stream);

			class SurfaceSink final : public libfiles::image_sink
			{
			public:
				::core::surface_ptr surface;
				libfiles::pixel_buffer allocate(const libfiles::frame_info& frame) override
				{
					if (frame.width == 0 || frame.height == 0 || frame.width > 4096 || frame.height > 4096) return {};
					surface = std::make_shared<::core::surface>();
					auto* pixels = surface->alloc(static_cast<int>(frame.width), static_cast<int>(frame.height),
					                              ::core::pixel_format::bgrx8);
					if (!pixels) return {};
					return {pixels, static_cast<std::size_t>(surface->stride())};
				}
			};

			SurfaceSink sink;
			libfiles::decode_options options;
			options.target_width = 256;
			options.target_height = 256;
			options.fit_within_target = true;
			options.map_to_srgb = true;
			const auto decoded = libfiles::decode(reader, sink, options);
			if (!decoded.success || !sink.surface) return {};
			return sink.surface;
		}

		std::vector<Row> to_rows(const std::vector<libfiles::structure_row>& source)
		{
			std::vector<Row> result;
			result.reserve(source.size());
			for (const auto& r : source)
			{
				auto& added = result.emplace_back();
				added.key = r.key;
				added.value = r.value;
				added.shape = r.shape;
				added.id = r.id;
				added.depth = r.depth;
				added.container = r.container;
				added.openByDefault = r.open_by_default;
				if (const auto* table = std::get_if<libfiles::structure_table>(&r.detail);
				    table && !table->values.empty() && table->columns > 0)
					added.detail = NumericDetail{table->values, table->columns};
				else if (const auto* blob = std::get_if<std::vector<std::uint8_t>>(&r.detail); blob && !blob->empty())
					added.detail = BinaryDetail{
						std::vector<std::uint8_t>(blob->begin(),
					                              blob->begin() + (std::min)(blob->size(), maxHexDumpBytes)),
						false};
				else if (const auto* text = std::get_if<std::string>(&r.detail); text && !text->empty())
					added.detail = *text;
			}
			return result;
		}

		std::vector<Row> exif_to_rows(const std::span<const std::uint8_t> data)
		{
			std::vector<Row> result;
			const auto listing = libfiles::list_exif(data);

			for (const auto& directory : listing.directories)
			{
				const auto ifdIndex = static_cast<int>(directory.directory);
				auto& section = result.emplace_back();
				section.key = std::format("{} ({})", exif_directory_title(ifdIndex), directory.entries.size());
				section.container = true;
				section.id = std::format("exif.ifd.{}", ifdIndex);
				section.openByDefault = directory.directory == libfiles::exif_directory::exif;

				for (const auto& e : directory.entries)
				{
					const std::string_view rendered = e.value;
					const auto vendor = vendor_blob_name(e.bytes.data(), e.bytes.size());
					const bool readable = vendor.empty() && (!rendered.empty() || e.bytes.size() <= 4) &&
					                      !is_junk(reinterpret_cast<const std::uint8_t*>(rendered.data()),
					                               rendered.size()) &&
					                      !is_binary_text(rendered);
					auto& row = result.emplace_back();
					row.key = e.name ? *e.name : std::format("Tag 0x{:04x}", e.tag);
					row.value = readable
					                ? std::string(rendered)
					                : std::format("{}, {} bytes", vendor.empty() ? std::string_view{"binary"} : vendor,
					                              e.bytes.size());
					row.depth = 1;
					row.shape = std::format("{} x{}, 0x{:04x}", libfiles::exif_type_name(e.type), e.count, e.tag);
					row.id = std::format("exif.{}.{:04x}", ifdIndex, e.tag);
					if (!e.bytes.empty())
					{
						const auto kept = (std::min)(e.bytes.size(), maxHexDumpBytes);
						row.detail = BinaryDetail{std::vector<std::uint8_t>(e.bytes.begin(), e.bytes.begin() + kept),
						                          false};
					}
				}
			}

			if (!listing.maker_note.empty())
			{
				std::string title = "MakerNote";
				for (const auto& directory : listing.directories)
				{
					const auto make = std::ranges::find(directory.entries, std::uint16_t{0x010f},
					                                    &libfiles::exif_listing_entry::tag);
					if (make == directory.entries.end()) continue;
					const auto trimmed = ::core::trim(std::string_view{make->value});
					if (!trimmed.empty() && !is_binary_text(trimmed)) title = std::format("MakerNote ({})", trimmed);
					break;
				}
				auto& section = result.emplace_back();
				section.key = std::format("{} ({})", title, listing.maker_note.size());
				section.container = true;
				section.id = "exif.mnote";

				for (const auto& v : listing.maker_note)
				{
					const std::string_view rendered = v.value;
					const bool readable = !rendered.empty() &&
					                      !is_junk(reinterpret_cast<const std::uint8_t*>(rendered.data()),
					                               rendered.size()) &&
					                      !is_binary_text(rendered);
					auto& row = result.emplace_back();
					row.key = v.name ? *v.name : std::format("Tag 0x{:04x}", v.id);
					row.value = readable ? std::string(rendered) : std::string{"binary"};
					row.depth = 1;
					row.shape = std::format("0x{:04x}", v.id);
					row.id = std::format("exif.mnote.{:04x}", v.id);
				}
			}

			// Derived camera metrics, matching Diffractor's EXIF listing.
			{
				std::vector<Row> derived;
				double focal = 0.0, focal35 = 0.0, fNumber = 0.0, exposure = 0.0, px = 0.0, py = 0.0;
				const bool hasFocal = read_listed_number(listing, 0x920a, focal) && focal > 0.0;
				const bool hasFocal35 = read_listed_number(listing, 0xa405, focal35) && focal35 > 0.0;
				const bool hasFNumber = read_listed_number(listing, 0x829d, fNumber) && fNumber > 0.0;
				const bool hasExposure = read_listed_number(listing, 0x829a, exposure) && exposure > 0.0;
				const bool hasPixels = read_listed_number(listing, 0xa002, px) &&
				                       read_listed_number(listing, 0xa003, py) && px > 0.0 && py > 0.0;
				const double crop = (hasFocal && hasFocal35) ? focal35 / focal : 0.0;
				if (crop > 0.0)
				{
					auto& row = derived.emplace_back();
					row.key = "Crop factor";
					row.value = std::format("{:.2f}x", crop);
					row.shape = "focal.35 / focal";
				}
				if (hasFocal35)
				{
					const double fov = 2.0 * std::atan(36.0 / (2.0 * focal35)) * (180.0 / std::numbers::pi);
					auto& row = derived.emplace_back();
					row.key = "Field of view";
					row.value = std::format("{:.1f}\u00b0 horizontal", fov);
					row.shape = "36mm / focal.35";
				}
				const double coc = crop > 0.0 ? 0.03 / crop : 0.0;
				if (coc > 0.0)
				{
					auto& row = derived.emplace_back();
					row.key = "Circle of confusion";
					row.value = std::format("{:.3f} mm", coc);
					row.shape = "0.03mm / crop";
				}
				if (coc > 0.0 && hasFNumber)
				{
					const double hyperfocal = (focal * focal) / (fNumber * coc) + focal;
					auto& row = derived.emplace_back();
					row.key = "Hyperfocal distance";
					row.value = std::format("{:.2f} m", hyperfocal / 1000.0);
					row.shape = "focal2 / (fnumber x coc)";
				}
				if (hasFNumber && hasExposure)
				{
					const double ev = 2.0 * std::log2(fNumber) - std::log2(exposure);
					auto& row = derived.emplace_back();
					row.key = "Light value";
					row.value = std::format("{:.1f} EV", ev);
					row.shape = "aperture + shutter, ISO 100";
				}
				if (hasPixels)
				{
					auto& row = derived.emplace_back();
					row.key = "Megapixels";
					row.value = std::format("{:.1f} MP", (px * py) / 1'000'000.0);
					row.shape = "width x height";
				}
				if (!derived.empty())
				{
					auto& section = result.emplace_back();
					section.key = std::format("Derived ({})", derived.size());
					section.container = true;
					section.id = "exif.derived";
					int index = 0;
					for (auto& row : derived)
					{
						row.depth = 1;
						row.id = std::format("exif.derived.{}", index++);
						result.push_back(std::move(row));
					}
				}
			}

			if (!listing.thumbnail.empty())
			{
				auto& row = result.emplace_back();
				row.key = "Embedded thumbnail";
				row.value = std::format("{} bytes", listing.thumbnail.size());
				row.id = "exif.thumbnail";
				row.shape = "binary";
				if (auto surface = decode_embedded_thumbnail(listing.thumbnail))
					row.detail = ImageDetail{std::move(surface)};
				else
				{
					const auto kept = (std::min)(listing.thumbnail.size(), maxHexDumpBytes);
					row.detail = BinaryDetail{
						std::vector<std::uint8_t>(listing.thumbnail.begin(), listing.thumbnail.begin() + kept), false};
				}
			}

			return result;
		}

		std::vector<Row> iptc_to_rows(const std::span<const std::uint8_t> data)
		{
			std::vector<Row> result;
			int index = 0;
			for (auto& entry : libfiles::list_iptc(data))
			{
				auto& row = result.emplace_back();
				row.key = std::move(entry.title);
				row.value = std::move(entry.value);
				row.id = std::format("iptc.{}", index++);
			}
			return result;
		}

		std::string_view xmp_schema_title(const std::string_view ns)
		{
			if (ns == "http://purl.org/dc/elements/1.1/") return "Dublin Core";
			if (ns == "http://ns.adobe.com/xap/1.0/") return "XMP Basic";
			if (ns == "http://ns.adobe.com/xap/1.0/rights/") return "XMP Rights";
			if (ns == "http://ns.adobe.com/xap/1.0/mm/") return "XMP Media Management";
			if (ns == "http://ns.adobe.com/xap/1.0/sType/ResourceEvent#") return "Resource Event";
			if (ns == "http://ns.adobe.com/xap/1.0/sType/ResourceRef#") return "Resource Reference";
			if (ns == "http://ns.adobe.com/photoshop/1.0/") return "Photoshop";
			if (ns == "http://ns.adobe.com/camera-raw-settings/1.0/") return "Camera Raw";
			if (ns == "http://ns.adobe.com/exif/1.0/") return "Exif";
			if (ns == "http://ns.adobe.com/exif/1.0/aux/") return "Exif Auxiliary";
			if (ns == "http://ns.adobe.com/tiff/1.0/") return "TIFF";
			if (ns == "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/") return "IPTC Core";
			if (ns == "http://iptc.org/std/Iptc4xmpExt/2008-02-29/") return "IPTC Extension";
			if (ns == "http://ns.adobe.com/xmp/1.0/DynamicMedia/") return "Dynamic Media";
			if (ns == "http://ns.microsoft.com/photo/1.0/") return "Microsoft Photo";
			if (ns == "http://ns.google.com/photos/1.0/camera/") return "Google Camera";
			return {};
		}

		int xmp_path_depth(const std::string_view path)
		{
			int depth = 0;
			for (const auto c : path)
				if (c == '/' || c == '[') ++depth;
			return depth;
		}

		std::string xmp_shape(const libfiles::xmp::option_bits options, const int arrayCount)
		{
			std::string result;
			if (libfiles::xmp::is_array(options))
			{
				if (libfiles::xmp::is_alt_text(options)) result = "Alt (language)";
				else if (libfiles::xmp::is_alternate(options)) result = "Alt";
				else if (libfiles::xmp::is_ordered(options)) result = "Seq";
				else result = "Bag";
				result += std::format(" ({})", arrayCount);
			}
			else if (libfiles::xmp::is_struct(options))
				result = "Struct";
			if (libfiles::xmp::is_qualifier_node(options))
			{
				if (!result.empty()) result += ", ";
				result += "qualifier";
			}
			return result;
		}

		std::vector<Row> xmp_to_rows(const std::span<const std::uint8_t> xmp, bool& parsed)
		{
			std::vector<Row> result;
			parsed = false;
			std::string_view text(reinterpret_cast<const char*>(xmp.data()), xmp.size());
			if (text.size() > xmpSignature.size() && text.starts_with(xmpSignature))
				text.remove_prefix(xmpSignature.size());
			const bool complete = text.find("</rdf:RDF>") != std::string_view::npos;
			libfiles::xmp::meta meta;
			if (!meta.parse(text)) return result;

			std::string currentSchema;
			for (const auto& node : meta.properties())
			{
				if (libfiles::xmp::is_schema(node.options) || node.path.empty()) continue;
				if (node.schema != currentSchema)
				{
					currentSchema = node.schema;
					const auto title = xmp_schema_title(node.schema);
					auto& section = result.emplace_back();
					section.key = title.empty() ? node.schema : std::string(title);
					section.container = true;
					section.id = std::format("xmp.ns.{}", node.schema);
					if (!title.empty()) section.shape = node.schema;
				}
				const bool isContainer = libfiles::xmp::is_array(node.options) || libfiles::xmp::is_struct(node.options);
				const int arrayCount = libfiles::xmp::is_array(node.options)
				                           ? meta.count_array_items(node.schema, node.path)
				                           : 0;
				auto& row = result.emplace_back();
				row.key = node.path;
				row.value = node.value;
				row.depth = xmp_path_depth(node.path) + 1;
				row.container = isContainer;
				row.id = std::format("xmp.{}", node.path);
				row.shape = xmp_shape(node.options, arrayCount);
				constexpr size_t inlineLimit = 200;
				if (row.value.size() > inlineLimit)
				{
					row.detail = row.value;
					row.value = row.value.substr(0, inlineLimit) + "\xE2\x80\xA6";
				}
			}
			parsed = !result.empty() || complete;
			return result;
		}

		std::vector<Row> icc_to_rows(const std::span<const std::uint8_t> data, const bool hdr)
		{
			auto rows = libfiles::list_icc(data);
			const auto summary = std::ranges::find_if(rows, [](const libfiles::structure_row& row)
			{ return row.container && row.id == "icc.summary"; });
			if (summary != rows.end())
			{
				const auto end = std::find_if(std::next(summary), rows.end(), [](const libfiles::structure_row& row)
				{ return row.container || row.depth < 1; });
				std::string_view shown;
				switch (libfiles::icc_srgb_mapping(data))
				{
				case libfiles::srgb_mapping::mapped: shown = "mapped to sRGB"; break;
				case libfiles::srgb_mapping::srgb: shown = "as sRGB"; break;
				case libfiles::srgb_mapping::unmapped:
				default: shown = "without the profile"; break;
				}
				libfiles::structure_row row;
				row.key = "Shown";
				row.value = hdr ? "by its HDR description, not the profile" : std::string(shown);
				row.depth = 1;
				rows.insert(end, std::move(row));
			}
			return to_rows(rows);
		}

		// A small element showing a decoded embedded thumbnail surface inside the property tree.
		class ThumbnailElement final : public ::ui::element
		{
			::core::const_surface_ptr surface_;
			mutable render::texture_ptr texture_;

		public:
			explicit ThumbnailElement(::core::const_surface_ptr surface) :
				::ui::element(::ui::flex_item::center), surface_(std::move(surface))
			{
			}

			void dispatch_event(const ::ui::element_event& event) override
			{
				if (event.type == ::ui::element_event_type::free_graphics_resources) texture_.reset();
			}

			::core::sizei measure(render::measure_context&, const int widthLimit) const override
			{
				if (!surface_) return {};
				const auto dims = surface_->dimensions();
				if (dims.cx <= 0 || dims.cy <= 0) return {};
				if (dims.cx <= widthLimit) return dims;
				return {widthLimit, (std::max)(1, ::core::mul_div(dims.cy, widthLimit, dims.cx))};
			}

			void render(render::draw_context& dc, const ::core::pointi offset) const override
			{
				if (!surface_ || bounds.is_empty()) return;
				if (!texture_ || !texture_->is_valid())
				{
					texture_ = dc.create_texture();
					if (texture_ && texture_->update(surface_) == render::texture_update_result::failed)
						texture_.reset();
				}
				if (texture_)
				{
					const auto dims = surface_->dimensions();
					dc.draw_texture(texture_, bounds.offset(offset), {0, 0, dims.cx, dims.cy}, dc.colors.alpha);
				}
			}
		};

		// Formats raw bytes as offset, hex pairs and printable ASCII, matching Diffractor's hex dump.
		std::string format_hex_dump(const std::span<const std::uint8_t> bytes)
		{
			constexpr size_t perLine = 16;
			constexpr size_t shownMax = 4096;
			const size_t shown = (std::min)(bytes.size(), shownMax);
			std::string out;
			out.reserve(shown * 4 + 64);
			for (size_t offset = 0; offset < shown; offset += perLine)
			{
				if (!out.empty()) out += '\n';
				out += std::format("{:08x}  ", offset);
				for (size_t i = 0; i < perLine; ++i)
				{
					if (offset + i < shown) out += std::format("{:02x} ", bytes[offset + i]);
					else out += "   ";
					if (i == 7) out += ' ';
				}
				out += ' ';
				for (size_t i = 0; i < perLine && offset + i < shown; ++i)
				{
					const auto b = bytes[offset + i];
					out += (b >= 0x20 && b < 0x7f) ? static_cast<char>(b) : '.';
				}
			}
			if (bytes.size() > shown)
				out += std::format("\n... ({} more bytes)", bytes.size() - shown);
			return out;
		}

		std::string_view matrix_name(const int space)
		{
			switch (space)
			{
			case AVCOL_SPC_BT709: return "BT.709";
			case AVCOL_SPC_FCC: return "FCC";
			case AVCOL_SPC_BT470BG:
			case AVCOL_SPC_SMPTE170M: return "BT.601";
			case AVCOL_SPC_SMPTE240M: return "SMPTE 240M";
			case AVCOL_SPC_BT2020_NCL: return "BT.2020";
			case AVCOL_SPC_BT2020_CL: return "BT.2020 constant luminance";
			case AVCOL_SPC_ICTCP: return "ICtCp";
			default: return {};
			}
		}

		std::string video_colour_text(const AVCodecParameters& codec)
		{
			const auto* desc = codec.format == AV_PIX_FMT_NONE
			                       ? nullptr
			                       : av_pix_fmt_desc_get(static_cast<AVPixelFormat>(codec.format));
			if (desc && ((desc->flags & AV_PIX_FMT_FLAG_RGB) != 0 || desc->nb_components < 3)) return {};
			int space = codec.color_space;
			bool assumed = false;
			if (space == AVCOL_SPC_UNSPECIFIED || space == AVCOL_SPC_RESERVED)
			{
				if (codec.width <= 0 || codec.height <= 0) return {};
				if (codec.color_primaries == AVCOL_PRI_BT2020 || codec.color_trc == AVCOL_TRC_SMPTE2084 ||
				    codec.color_trc == AVCOL_TRC_ARIB_STD_B67)
					space = AVCOL_SPC_BT2020_NCL;
				else space = (codec.width >= 1280 || codec.height >= 720) ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
				assumed = true;
			}
			const auto name = matrix_name(space);
			auto text = name.empty() ? std::format("matrix {}", space) : std::string(name);
			if (codec.color_range == AVCOL_RANGE_JPEG) text += " full range";
			if (assumed) text += " (assumed)";
			return text;
		}

		std::string video_scan_text(const AVFieldOrder order)
		{
			switch (order)
			{
			case AV_FIELD_TT:
			case AV_FIELD_BT: return "interlaced, top field first";
			case AV_FIELD_BB:
			case AV_FIELD_TB: return "interlaced, bottom field first";
			default: return {};
			}
		}

		std::string audio_sample_type_text(const AVCodecParameters& codec)
		{
			if (codec.bits_per_raw_sample > 0) return std::format("{}bit", codec.bits_per_raw_sample);
			if (codec.bits_per_coded_sample > 0) return std::format("{}bit", codec.bits_per_coded_sample);
			const auto sample = static_cast<AVSampleFormat>(codec.format);
			switch (sample)
			{
			case AV_SAMPLE_FMT_U8:
			case AV_SAMPLE_FMT_U8P: return "8bit";
			case AV_SAMPLE_FMT_S16:
			case AV_SAMPLE_FMT_S16P: return "16bit";
			case AV_SAMPLE_FMT_S32:
			case AV_SAMPLE_FMT_S32P: return "32bit";
			case AV_SAMPLE_FMT_FLT:
			case AV_SAMPLE_FMT_FLTP: return "32bit float";
			case AV_SAMPLE_FMT_DBL:
			case AV_SAMPLE_FMT_DBLP: return "64bit float";
			default: return {};
			}
		}

		double stream_rotation(const AVStream& stream)
		{
			const auto* matrix = av_packet_side_data_get(stream.codecpar->coded_side_data,
			                                             stream.codecpar->nb_coded_side_data,
			                                             AV_PKT_DATA_DISPLAYMATRIX);
			if (!matrix || matrix->size < 9 * sizeof(std::int32_t)) return 0.0;
			const double theta = -av_display_rotation_get(reinterpret_cast<const std::int32_t*>(matrix->data));
			return std::isfinite(theta) ? std::round(theta) : 0.0;
		}

		void append_token(std::string& text, const std::string_view token)
		{
			if (token.empty()) return;
			if (!text.empty()) text += "  ";
			text += token;
		}

		void inspect_ffmpeg_media(const std::filesystem::path& path, const std::stop_token& stop, Info& out)
		{
			media::ffmpeg::Input input(path, stop);
			if (input.open() < 0 || !input.format) return;
			const auto& fmt = *input.format;
			if (fmt.bit_rate > 0) out.bitrate = fmt.bit_rate;

			// Container tags.
			std::vector<Row> mediaRows;
			if (fmt.iformat && fmt.iformat->long_name)
			{
				auto& row = mediaRows.emplace_back();
				row.key = "Format";
				row.value = fmt.iformat->long_name;
				row.id = "media.format";
			}
			for (const AVDictionaryEntry* tag = nullptr;
			     (tag = av_dict_get(fmt.metadata, "", tag, AV_DICT_IGNORE_SUFFIX)) != nullptr;)
			{
				if (!tag->key || !tag->value || !*tag->value) continue;
				auto& row = mediaRows.emplace_back();
				row.key = tag->key;
				row.value = tag->value;
				row.id = std::format("media.tag.{}", tag->key);
			}

			int audioTrack = 0;
			for (unsigned i = 0; i < fmt.nb_streams; ++i)
			{
				const auto& st = *fmt.streams[i];
				const auto& codec = *st.codecpar;
				Stream s;
				s.index = static_cast<int>(i);
				s.streamId = static_cast<int>(i);
				switch (codec.codec_type)
				{
				case AVMEDIA_TYPE_VIDEO: s.kind = StreamKind::video; break;
				case AVMEDIA_TYPE_AUDIO:
					s.kind = StreamKind::audio;
					s.audioTrackNumber = ++audioTrack;
					break;
				case AVMEDIA_TYPE_SUBTITLE: s.kind = StreamKind::subtitle; break;
				default: s.kind = StreamKind::data; break;
				}
				if (const auto* titleTag = av_dict_get(st.metadata, "title", nullptr, 0);
				    titleTag && titleTag->value && *titleTag->value)
					s.title = titleTag->value;
				if (const auto* langTag = av_dict_get(st.metadata, "language", nullptr, 0);
				    langTag && langTag->value && *langTag->value && std::string_view(langTag->value) != "und")
				{
					if (s.title.empty()) s.title = langTag->value;
					else s.title += std::format(" ({})", langTag->value);
				}
				if (s.title.empty() && s.kind == StreamKind::audio)
					s.title = std::format("Track {}", s.audioTrackNumber);

				if (const auto* cname = avcodec_get_name(codec.codec_id)) s.codec = cname;
				if (codec.codec_tag != 0)
				{
					char buf[AV_FOURCC_MAX_STRING_SIZE]{};
					const std::string tagStr = av_fourcc_make_string(buf, codec.codec_tag);
					if (tagStr.find('[') == std::string::npos) s.fourcc = tagStr;
				}

				if (s.kind == StreamKind::video)
				{
					if (const auto* profile = avcodec_profile_name(codec.codec_id, codec.profile))
						append_token(s.codec, profile);
					if (const auto* pixName = av_get_pix_fmt_name(static_cast<AVPixelFormat>(codec.format)))
						s.format = pixName;
					if (const auto* desc = codec.format == AV_PIX_FMT_NONE
					                           ? nullptr
					                           : av_pix_fmt_desc_get(static_cast<AVPixelFormat>(codec.format)))
					{
						if (desc->comp[0].depth > 0) append_token(s.format, std::format("{}bit", desc->comp[0].depth));
					}
					append_token(s.format, video_colour_text(codec));
					if (codec.color_trc == AVCOL_TRC_SMPTE2084) append_token(s.format, "HDR PQ");
					else if (codec.color_trc == AVCOL_TRC_ARIB_STD_B67) append_token(s.format, "HDR HLG");
					append_token(s.format, video_scan_text(codec.field_order));
					if (const double rot = stream_rotation(st); rot != 0.0)
						append_token(s.format, std::format("rotation={:.0f}", rot));

					if (out.videoCodec.empty() && (st.disposition & AV_DISPOSITION_ATTACHED_PIC) == 0)
					{
						out.videoCodec = s.codec;
						if (const auto* pixName = av_get_pix_fmt_name(static_cast<AVPixelFormat>(codec.format)))
							out.pixelFormat = pixName;
					}
				}
				else if (s.kind == StreamKind::audio)
				{
					s.format = format_sample_rate(codec.sample_rate);
					if (codec.ch_layout.nb_channels > 0)
						append_token(s.format, format_channels(codec.ch_layout.nb_channels));
					const auto sampleType = audio_sample_type_text(codec);
					append_token(s.format, sampleType);
					if (out.audioCodec.empty())
					{
						out.audioCodec = s.codec;
						out.audioSampleRate = codec.sample_rate;
						out.audioChannels = codec.ch_layout.nb_channels;
						out.audioSampleType = sampleType;
					}
				}
				out.streams.push_back(std::move(s));
			}

			if (!mediaRows.empty())
			{
				Block block;
				block.standard = Standard::media;
				block.rows = std::move(mediaRows);
				out.blocks.push_back(std::move(block));
			}
		}
	}

	bool Info::has_content() const
	{
		if (!streams.empty()) return true;
		return std::ranges::any_of(blocks, [](const Block& b)
		{ return !b.rows.empty() || !b.raw.empty() || !b.parsed; });
	}

	std::string_view standard_name(const Standard standard)
	{
		switch (standard)
		{
		case Standard::media: return "Media";
		case Standard::raw: return "Raw";
		case Standard::exif: return "EXIF";
		case Standard::iptc: return "IPTC";
		case Standard::xmp: return "XMP";
		case Standard::icc: return "ICC";
		case Standard::structure: return "Structure";
		}
		return "Metadata";
	}

	std::string format_block_title(const Block& block)
	{
		int valueCount = 0;
		for (const auto& r : block.rows)
			if (!r.container) ++valueCount;
		auto title = std::string(standard_name(block.standard));
		std::string summary;
		if (block.bytes > 0) summary = ::platform::format_size(::core::file_size(block.bytes));
		if (valueCount > 0)
		{
			if (!summary.empty()) summary += ", ";
			summary += std::format("{} values", valueCount);
		}
		if (!block.parsed)
		{
			if (!summary.empty()) summary += ", ";
			summary += "not understood";
		}
		if (!summary.empty()) title = std::format("{}  ({})", title, summary);
		return title;
	}

	std::string format_sample_rate(const int sampleRate)
	{
		if (sampleRate <= 0) return {};
		if (sampleRate % 1000 == 0) return std::format("{} kHz", sampleRate / 1000);
		return std::format("{:.1f} kHz", sampleRate / 1000.0);
	}

	std::string format_channels(const int channels)
	{
		switch (channels)
		{
		case 0: return {};
		case 1: return "Mono";
		case 2: return "Stereo";
		case 6: return "5.1";
		case 8: return "7.1";
		default: return std::format("{} ch", channels);
		}
	}

	std::string format_bitrate(const std::int64_t bitsPerSecond)
	{
		if (bitsPerSecond <= 0) return {};
		if (bitsPerSecond >= 1'000'000) return std::format("{:.1f} Mbps", bitsPerSecond / 1'000'000.0);
		return std::format("{} kbps", bitsPerSecond / 1000);
	}

	Info inspect(const std::filesystem::path& path, const std::stop_token& stop)
	{
		Info out;
		if (path.empty() || stop.stop_requested()) return out;
		const auto kind = files::classify(path);

		if (kind == files::ItemKind::video || kind == files::ItemKind::audio)
		{
			inspect_ffmpeg_media(path, stop, out);
			// Also check libfiles media scan for XMP and container structure.
			if (const auto input = imaging::open_file_stream(path))
			{
				try
				{
					libfiles::reader reader(*input);
					const auto media = libfiles::scan_media(reader, libfiles::scan_intent::inspect);
					if (!media.xmp.empty())
					{
						bool parsed = false;
						auto rows = xmp_to_rows(media.xmp, parsed);
						std::string raw(reinterpret_cast<const char*>(media.xmp.data()),
						                (std::min)(media.xmp.size(), maxRawXmpBytes));
						out.blocks.push_back(
							{Standard::xmp, media.xmp.size(), parsed, std::move(raw), std::move(rows)});
					}
					if (!media.structure.empty())
						out.blocks.push_back({Standard::structure, 0, true, {}, to_rows(media.structure)});
				}
				catch (...)
				{
				}
			}
			return out;
		}

		if (kind != files::ItemKind::image) return out;

		// Check camera raw first when the extension is a raw format.
		const auto ext = paths::lowercase_extension(path);
		const bool looksRaw = ext == L".dng" || ext == L".cr2" || ext == L".cr3" || ext == L".nef" || ext == L".arw" ||
		                      ext == L".orf" || ext == L".rw2" || ext == L".raf" || ext == L".pef" || ext == L".srw" ||
		                      ext == L".3fr" || ext == L".fff" || ext == L".iiq" || ext == L".mrw" || ext == L".dcr" ||
		                      ext == L".erf" || ext == L".nrw" || ext == L".sr2" || ext == L".srf";

		const auto input = imaging::open_file_stream(path);
		if (!input) return out;

		try
		{
			libfiles::reader reader(*input);
			const auto scanned = libfiles::scan(reader, libfiles::scan_intent::inspect);

			if (looksRaw)
			{
				const auto raw = libfiles::scan_raw(files::native_path(path), libfiles::scan_intent::inspect, nullptr);
				if (raw.success && !raw.listing.empty())
					out.blocks.push_back({Standard::raw, 0, true, {}, to_rows(raw.listing)});
				if (raw.success && !raw.xmp.empty() && scanned.metadata.xmp.empty())
				{
					bool parsed = false;
					auto rows = xmp_to_rows(raw.xmp, parsed);
					std::string rawText(reinterpret_cast<const char*>(raw.xmp.data()),
					                    (std::min)(raw.xmp.size(), maxRawXmpBytes));
					out.blocks.push_back(
						{Standard::xmp, raw.xmp.size(), parsed, std::move(rawText), std::move(rows)});
				}
			}

			if (!scanned.metadata.exif.empty())
			{
				auto rows = exif_to_rows(scanned.metadata.exif);
				const bool parsed = !rows.empty();
				out.blocks.push_back(
					{Standard::exif, scanned.metadata.exif.size(), parsed, {}, std::move(rows)});
			}
			if (!scanned.metadata.iptc.empty())
			{
				auto rows = iptc_to_rows(scanned.metadata.iptc);
				const bool parsed = !rows.empty();
				out.blocks.push_back(
					{Standard::iptc, scanned.metadata.iptc.size(), parsed, {}, std::move(rows)});
			}
			if (!scanned.metadata.xmp.empty())
			{
				bool parsed = false;
				auto rows = xmp_to_rows(scanned.metadata.xmp, parsed);
				std::string rawText(reinterpret_cast<const char*>(scanned.metadata.xmp.data()),
				                    (std::min)(scanned.metadata.xmp.size(), maxRawXmpBytes));
				out.blocks.push_back(
					{Standard::xmp, scanned.metadata.xmp.size(), parsed, std::move(rawText), std::move(rows)});
			}
			if (!scanned.metadata.icc.empty())
			{
				auto rows = icc_to_rows(scanned.metadata.icc, scanned.hdr);
				const bool parsed = !rows.empty();
				out.blocks.push_back(
					{Standard::icc, scanned.metadata.icc.size(), parsed, {}, std::move(rows)});
			}
			if (!scanned.structure.empty())
				out.blocks.push_back({Standard::structure, 0, true, {}, to_rows(scanned.structure)});
		}
		catch (...)
		{
		}
		return out;
	}

	std::vector<::ui::property_tree_row> make_tree_rows(const Block& block)
	{
		const auto prefix = std::format("{}", static_cast<int>(block.standard));
		std::vector<::ui::property_tree_row> rows;
		rows.reserve(block.rows.size() + (block.raw.empty() ? 0u : 1u));
		for (const auto& r : block.rows)
		{
			auto& added = rows.emplace_back();
			added.key = r.key;
			added.value = r.value;
			added.shape = r.shape;
			added.id = std::format("{}/{}", prefix, r.id.empty() ? std::string_view(r.key) : std::string_view(r.id));
			added.depth = r.depth;
			added.container = r.container;
			added.open_by_default = r.openByDefault;
			added.prose = r.prose;
			if (const auto* text = std::get_if<std::string>(&r.detail))
				added.detail = *text;
			else if (const auto* binary = std::get_if<BinaryDetail>(&r.detail); binary && !binary->bytes.empty())
				added.detail = format_hex_dump(binary->bytes);
			else if (const auto* num = std::get_if<NumericDetail>(&r.detail);
			         num && !num->values.empty() && num->columns > 0)
				added.detail_element = std::make_unique<::ui::numeric_table_element>(num->values, num->columns);
			else if (const auto* img = std::get_if<ImageDetail>(&r.detail); img && img->surface)
				added.detail_element = std::make_unique<ThumbnailElement>(img->surface);
		}
		if (!block.raw.empty())
		{
			auto& added = rows.emplace_back();
			added.key = "Raw block";
			added.value = std::format("{} bytes", block.raw.size());
			added.detail = block.raw;
			added.id = std::format("{}/raw", prefix);
			added.is_raw = true;
		}
		return rows;
	}
}
