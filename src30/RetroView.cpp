// ImageWalker by Zac Walker
// The canvas's views of Commodore 64 media, SID tunes, tracker modules and other files, after Diffractor's ui_c64,
// ui_sid, ui_tracker and document views: each a control of libdesktop's drawn in the canvas's pane, the machine lib64's
// host library runs, and libdesktop's read-only text and hex views.

#include "RetroView.h"
#include "DesktopServices.h"
#include "Icons.h"
#include "Paths.h"
#include "Theme.h"
#include "Work.h"

#include <lib64/media.h>
#include <lib64/sid.h>
#include <lib64/video.h>
#include <libdesktop/render/software.h>
#include <libdesktop/ui/syntax.h>
#include <libdesktop/ui/table_element.h>
#include <libdesktop/ui/views.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <optional>
#include <span>

namespace iw
{
	namespace
	{
		// The C64's own blue and light blue, its screen and its border at power-on, as lib64 draws them: 0x00RRGGBB.
		constexpr std::uint32_t c64Blue = 0x211BAE;
		constexpr std::uint32_t c64LightBlue = 0x5F53FE;
		// The most of a Commodore 64 file read for its listing - a 1 MB EasyFlash cartridge, with room to spare - and of
		// any other file for its head, as Diffractor reads one.
		constexpr size_t maximumCommodoreBytes = size_t{4} * 1024 * 1024;
		constexpr size_t maximumDocumentBytes = size_t{1024} * 1024;
		constexpr std::string_view keysHelp = "Arrow keys and Space: joystick. Esc: back.";
		constexpr std::string_view startFailed = "This file could not be started.";

		core::color role(const theme::Role value, const float alpha = 1.0f)
		{
			auto result = theme::to_color(theme::color_of(value));
			result.a *= alpha;
			return result;
		}

		core::color rgb(const std::uint32_t value, const float alpha = 1.0f)
		{
			return {static_cast<float>((value >> 16) & 0xFF) / 255.0f, static_cast<float>((value >> 8) & 0xFF) / 255.0f,
			        static_cast<float>(value & 0xFF) / 255.0f, alpha};
		}

		// A tint of the text colour over whatever the pane is filled with, which reads on light and dark alike.
		core::color tint(const float amount)
		{
			return role(theme::Role::windowText, amount);
		}

		const core::color clear{0.0f, 0.0f, 0.0f, 0.0f};

		void text(render::draw_context& dc, const std::string_view value, const core::recti bounds,
		          const render::font_face face, const core::color ink,
		          const render::text_style style = render::text_style::single_line)
		{
			if (!value.empty() && !bounds.is_empty()) dc.draw_text(value, bounds, face, style, ink, clear);
		}

		int text_width(render::measure_context& mc, const std::string_view value,
		               const render::font_face face = render::font_face::dialog)
		{
			return mc.measure_text(value, face, render::text_style::single_line, 100000).cx;
		}

		// A push button drawn by the control holding it: lit under the pointer, darker while it is held there.
		void button(render::draw_context& dc, const core::recti bounds, const std::string_view label, const bool hot,
		            const bool pressed, const icon_index glyph = icon_index::none, const bool checked = false)
		{
			if (bounds.is_empty()) return;
			const auto fill = pressed   ? tint(0.28f)
			                  : checked ? role(theme::Role::highlight, 0.45f)
			                  : hot     ? tint(0.18f)
			                            : tint(0.10f);
			dc.draw_rounded_rect(bounds, fill, dc.padding1);
			const auto ink = role(theme::Role::windowText);
			if (glyph == icon_index::none)
			{
				text(dc, label, bounds, render::font_face::dialog, ink, render::text_style::single_line_center);
				return;
			}
			const auto icon = ::ui::icon_to_utf8(glyph);
			const auto words = text_width(dc, label);
			const int left = bounds.left + (bounds.width() - (dc.icon_cxy + dc.padding1 + words)) / 2;
			text(dc, icon, {left, bounds.top, left + dc.icon_cxy, bounds.bottom}, render::font_face::icons, ink,
			     render::text_style::single_line_center);
			text(dc, label, {left + dc.icon_cxy + dc.padding1, bounds.top, bounds.right, bounds.bottom},
			     render::font_face::dialog, ink);
		}

		int button_height(render::measure_context& mc)
		{
			return mc.text_line_height(render::font_face::dialog) + mc.padding2 * 2;
		}

		int button_width(render::measure_context& mc, const std::string_view label, const bool glyph = false)
		{
			return text_width(mc, label) + mc.padding2 * 4 + (glyph ? mc.icon_cxy + mc.padding1 : 0);
		}

		// A meter's track and how full it is.
		void meter(render::draw_context& dc, const core::recti track, const double fraction, const core::color ink)
		{
			if (track.is_empty()) return;
			dc.draw_rect(track, tint(0.10f));
			const int filled = static_cast<int>(std::lround(std::clamp(fraction, 0.0, 1.0) * track.width()));
			if (filled > 0) dc.draw_rect({track.left, track.top, track.left + filled, track.bottom}, ink);
		}

		void card(render::draw_context& dc, const core::recti bounds)
		{
			if (!bounds.is_empty()) dc.draw_rounded_rect(bounds, tint(0.05f), dc.padding1);
		}

		// The surface a listing is drawn into, in the C64's characters: lib64's 0x00RRGGBB pixels are, in memory, the
		// blue, green and red a bgrx8 surface holds.
		core::const_surface_ptr listing_surface(const lib64::media_listing& listing, const std::uint32_t ink,
		                                        const std::uint32_t paper)
		{
			if (listing.rows.empty() || listing.columns == 0) return {};
			auto surface = std::make_shared<core::surface>();
			auto* const pixels = surface->alloc(static_cast<int>(listing.width()), static_cast<int>(listing.height()),
			                                    core::pixel_format::bgrx8);
			if (!pixels) return {};
			const auto stride = surface->stride() / sizeof(std::uint32_t);
			const std::span<std::uint32_t> rows(reinterpret_cast<std::uint32_t*>(pixels), stride * listing.height());
			if (!lib64::draw_listing(listing, rows, stride, ink, paper)) return {};
			return surface;
		}

		// The head of a file as text, as Diffractor reads one: by its byte order mark, or as UTF-8 where it is valid and
		// as Windows-1252 where it is not. Not text where it holds a NUL without a mark, or where more than one byte in a
		// hundred is a control that text does not hold.
		std::optional<std::string> as_text(const std::span<const std::uint8_t> bytes)
		{
			std::string result;
			const auto* p = bytes.data();
			auto n = bytes.size();
			const auto utf16 = [&](const bool bigEndian)
			{
				std::u16string units;
				units.reserve(n / 2);
				for (size_t i = 2; i + 1 < n; i += 2)
					units.push_back(bigEndian ? static_cast<char16_t>(p[i] << 8 | p[i + 1])
					                          : static_cast<char16_t>(p[i] | p[i + 1] << 8));
				if (!units.empty() && units.back() >= 0xD800 && units.back() <= 0xDBFF) units.pop_back();
				result = ::core::utf16_to_utf8(std::u16string_view(units));
			};
			if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) result.assign(p + 3, p + n);
			else if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) utf16(false);
			else if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) utf16(true);
			else
			{
				if (std::memchr(p, 0, n) != nullptr) return std::nullopt;
				// A head cut from a longer file can end part way through a character.
				size_t valid = 0;
				bool utf8 = true;
				for (size_t i = 0; i < n && utf8;)
				{
					const auto c = p[i];
					const size_t length = c < 0x80                 ? 1
					                      : c >= 0xC2 && c <= 0xDF ? 2
					                      : c >= 0xE0 && c <= 0xEF ? 3
					                      : c >= 0xF0 && c <= 0xF4 ? 4
					                                               : 0;
					if (length == 0) utf8 = false;
					else if (i + length > n) break;
					else
					{
						for (size_t k = 1; k < length; ++k) utf8 = utf8 && (p[i + k] & 0xC0) == 0x80;
						i += length;
						valid = i;
					}
				}
				if (utf8) result.assign(p, p + valid);
				else
				{
					// The 0x80 to 0x9F row of Windows-1252; the bytes it leaves undefined stay the controls they are.
					static constexpr std::array<char16_t, 32> row8{0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026,
					                                               0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039,
					                                               0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018,
					                                               0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
					                                               0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D,
					                                               0x017E, 0x0178};
					auto out = std::back_inserter(result);
					for (size_t i = 0; i < n; ++i)
						::core::char32_to_utf8(out, p[i] >= 0x80 && p[i] < 0xA0 ? row8[p[i] - 0x80] : p[i]);
				}
			}
			size_t controls = 0;
			for (const auto ch : result)
			{
				const auto c = static_cast<std::uint8_t>(ch);
				if ((c < 0x20 || c == 0x7F) && c != '\t' && c != '\n' && c != '\r' && c != 0x0B && c != 0x0C &&
				    c != 0x08 && c != 0x1A && c != 0x1B)
					++controls;
			}
			if (controls * 100 > result.size()) return std::nullopt;
			return result;
		}

		// The view's colours: the window's own for plain text, and code coloured as VS Code colours it - Dark+ on a dark
		// look, Light+ on a light one.
		class PreviewTheme final : public ::ui::view_theme
		{
		public:
			core::color32 style_color(const ::ui::text_style style) const override
			{
				using ::ui::text_style;
				const auto opaque = [](const core::color32 value)
				{
					return core::rgba(core::get_r(value), core::get_g(value), core::get_b(value));
				};
				switch (style)
				{
				// None, so the pane's own colour shows behind the text.
				case text_style::normal_bkgnd: return 0;
				case text_style::normal_text: return opaque(::ui::style::colors.view_text);
				case text_style::sel_bkgnd: return opaque(::ui::style::colors.view_selected_background);
				case text_style::sel_text: return opaque(::ui::style::colors.view_text);
				default: break;
				}
				if (theme::dark()) return view_theme::style_color(style);
				switch (style)
				{
				case text_style::code_keyword: return core::rgba(0, 0, 255);
				case text_style::code_control:
				case text_style::code_preprocessor: return core::rgba(175, 0, 219);
				case text_style::code_comment: return core::rgba(0, 128, 0);
				case text_style::code_number: return core::rgba(9, 134, 88);
				case text_style::code_string: return core::rgba(163, 21, 21);
				case text_style::code_type: return core::rgba(38, 127, 153);
				case text_style::code_function: return core::rgba(121, 94, 38);
				case text_style::code_identifier: return core::rgba(0, 16, 128);
				case text_style::code_constant: return core::rgba(0, 112, 193);
				case text_style::code_escape: return core::rgba(238, 0, 0);
				case text_style::code_operator:
				case text_style::md_bold:
				case text_style::md_quote: return opaque(::ui::style::colors.view_text);
				case text_style::md_heading1:
				case text_style::md_heading2:
				case text_style::md_heading3:
				case text_style::md_link_text: return core::rgba(0, 92, 197);
				case text_style::md_code: return core::rgba(163, 21, 21);
				case text_style::white_space:
				case text_style::main_wnd_clr:
				case text_style::tool_wnd_clr:
				case text_style::sel_margin: return opaque(::ui::style::colors.view_background);
				default: return core::rgba(96, 96, 96);
				}
			}
		};

		const PreviewTheme& preview_theme()
		{
			static const PreviewTheme theme;
			return theme;
		}

		// A document view in the application's code face, its text from the head of the file.
		template <typename View> class DocumentView final : public View
		{
		public:
			DocumentView() : View(preview_theme()) {}
			render::font_face body_font() const override { return render::font_face::code; }

			void show(const std::string_view value, ::ui::highlight_fn highlight)
			{
				auto buffer = std::make_shared<::ui::text_buffer>(this->default_view_host());
				buffer->set_text(value);
				buffer->read_only(true);
				this->set_buffer(buffer, std::move(highlight));
			}
		};

		// The rows of a hex dump: sixteen bytes each, as they are, which hex_view draws as offset, hexadecimal and
		// printable bytes. Loading replaces the lines, as text_buffer allows a document's owner to.
		class ByteRows final : public ::ui::text_buffer
		{
		public:
			using text_buffer::text_buffer;

			void rows(const std::span<const std::uint8_t> bytes)
			{
				_lines.clear();
				for (size_t at = 0; at < bytes.size(); at += ::ui::hex_view::bytes_per_line)
				{
					const auto count = (std::min)(bytes.size() - at, size_t{::ui::hex_view::bytes_per_line});
					append_line({reinterpret_cast<const char*>(bytes.data() + at), count});
				}
				if (_lines.empty()) append_line({});
				read_only(true);
			}
		};

		class HexView final : public ::ui::hex_view
		{
		public:
			HexView() : hex_view(default_view_host(), preview_theme()) {}
			render::font_face body_font() const override { return render::font_face::code; }

			void show(const std::span<const std::uint8_t> bytes)
			{
				auto buffer = std::make_shared<ByteRows>(default_view_host());
				buffer->rows(bytes);
				set_buffer(buffer, {});
			}
		};
	}

	// The machine as Diffractor shows it: its picture as large as the pane allows - at a whole multiple of its pixels,
	// point sampled, unless that gives up a fifth of the size, then smoothly scaled to fit - with Back and the joystick
	// port under the picture's left edge, or the pane's where the picture is narrower than they are, and the keys it
	// takes at the other end, where they fit.
	class MachineLayout final : public ::ui::elements
	{
	public:
		MachineLayout(::ui::element_ptr back, ::ui::element_ptr port, ::ui::element_ptr hint,
		              ::ui::element_ptr failed) :
			back_(back.get()), port_(port.get()), hint_(hint.get()), failed_(failed.get())
		{
			_children.push_back(make_picture(true));
			_children.push_back(std::move(back));
			_children.push_back(std::move(port));
			_children.push_back(std::move(hint));
			_children.push_back(std::move(failed));
		}

		// Where the machine's pictures are presented. A pane resized from a whole multiple to a smooth scale, or back,
		// makes another, so it is asked for each picture.
		::ui::surface_element* picture() const { return picture_; }

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			update_style_from_children();
			bounds = bounds_in;
			const int gap = mc.padding2;
			const auto backSize = size(mc, back_);
			const auto portSize = size(mc, port_);
			const int rowHeight = (std::max)(backSize.cy, portSize.cy);
			bool whole = true;
			const auto extent = fit({bounds.width(), (std::max)(0, bounds.height() - gap - rowHeight)}, whole);
			if (whole != whole_) _children.front() = make_picture(whole);

			const int block = extent.cy + gap + rowHeight;
			const int left = bounds.left + (bounds.width() - extent.cx) / 2;
			const int top = bounds.top + (std::max)(0, (bounds.height() - block) / 2);
			const core::recti area{left, top, left + extent.cx, top + extent.cy};
			picture_->layout(mc, area);
			const auto failedSize = size(mc, failed_, (std::max)(0, area.width() - gap * 2));
			place(mc, failed_,
			      {area.left + (area.width() - failedSize.cx) / 2, area.top + (area.height() - failedSize.cy) / 2,
			       area.left + (area.width() + failedSize.cx) / 2, area.top + (area.height() + failedSize.cy) / 2});

			const bool underPicture = extent.cx >= backSize.cx + gap + portSize.cx;
			const int rowLeft = underPicture ? area.left : bounds.left;
			const int rowRight = underPicture ? area.right : bounds.right;
			const int rowTop = area.bottom + gap;
			place(mc, back_, {rowLeft, rowTop, rowLeft + backSize.cx, rowTop + rowHeight});
			const int portLeft = rowLeft + backSize.cx + gap;
			place(mc, port_, {portLeft, rowTop, portLeft + portSize.cx, rowTop + rowHeight});
			const auto hintSize = size(mc, hint_);
			const bool hintFits = rowRight - (portLeft + portSize.cx) - gap * 2 >= hintSize.cx;
			hint_->is_visible(hintFits);
			if (hintFits)
			{
				const int hintTop = rowTop + (rowHeight - hintSize.cy) / 2;
				place(mc, hint_, {rowRight - hintSize.cx, hintTop, rowRight, hintTop + hintSize.cy});
			}
		}

	private:
		// The picture's size in what is available: Diffractor's rule.
		static core::sizei fit(const core::sizei available, bool& whole)
		{
			constexpr int width = lib64::host::session::picture_width;
			constexpr int height = lib64::host::session::picture_height;
			whole = true;
			if (available.cx <= 0 || available.cy <= 0) return {};
			const double scale = (std::min)(available.cx / static_cast<double>(width),
			                                available.cy / static_cast<double>(height));
			const double wholeScale = std::floor(scale);
			if (wholeScale >= 1.0 && wholeScale >= scale * 0.8)
			{
				const int times = static_cast<int>(wholeScale);
				return {width * times, height * times};
			}
			whole = false;
			return {(std::max)(1, static_cast<int>(std::lround(width * scale))),
			        (std::max)(1, static_cast<int>(std::lround(height * scale)))};
		}

		// An element's size with its padding and margins, which its own bounds leave out.
		static core::sizei size(render::measure_context& mc, const ::ui::element* const item, const int limit = 100000)
		{
			const auto porch = item->porch() * mc.scale_factor;
			const auto extent = item->measure(mc, (std::max)(0, limit - porch.cx * 2));
			return {extent.cx + porch.cx * 2, extent.cy + porch.cy * 2};
		}

		static void place(render::measure_context& mc, ::ui::element* const item, const core::recti area)
		{
			const auto porch = item->porch() * mc.scale_factor;
			item->layout(mc, area.inflate(-porch.cx, -porch.cy));
		}

		std::unique_ptr<::ui::surface_element> make_picture(const bool whole)
		{
			::ui::surface_element::style look;
			look.whole_multiples = whole;
			look.sampler = whole ? render::texture_sampler::point : render::texture_sampler::bilinear;
			auto next = std::make_unique<::ui::surface_element>(look);
			// The newest picture carries over, so a pane resized shows it at once rather than black.
			if (picture_ && picture_->picture()) next->present(picture_->picture(), ::ui::no_frame());
			picture_ = next.get();
			whole_ = whole;
			return next;
		}

		::ui::surface_element* picture_ = nullptr;
		::ui::element* back_ = nullptr;
		::ui::element* port_ = nullptr;
		::ui::element* hint_ = nullptr;
		::ui::element* failed_ = nullptr;
		bool whole_{true};
	};

	// The listing as the C64 lists a disk, in its own blue, as Diffractor draws it: a row naming something the machine
	// can start is drawn reversed under the pointer and runs it when clicked, and a file holding just one such thing - a
	// program file, a tape of one program, a cartridge - has Start under it as well.
	class ListingControl final : public ::ui::control
	{
	public:
		static constexpr int noPart = -1;
		static constexpr int startPart = -2;

		ListingControl(lib64::media_listing listing, const bool disk, std::function<void(size_t)> run) :
			listing_(std::move(listing)), run_(std::move(run))
		{
			traits.local_coordinates = true;
			traits.focus_on_click = false;
			int runnable = 0;
			for (const auto& row : listing_.rows) runnable += row.runs ? 1 : 0;
			// A disk is chosen from by its rows; anything else holding one thing to run starts it with a button.
			if (!disk && listing_.rows.size() == 1 && runnable == 1) startRow_ = 0;
		}

		core::sizei measure_content(render::measure_context&, const int widthLimit) const override
		{
			return {widthLimit, 0};
		}

		void paint(render::draw_context& dc, bool) const override
		{
			const_cast<ListingControl*>(this)->arrange(dc);
			const int rows = static_cast<int>(listing_.rows.size());
			if (rows == 0 || listing_.columns == 0)
			{
				text(dc, listing_.title.empty() ? "Nothing to list" : listing_.title, core::recti(bounds.extent()),
				     render::font_face::dialog, role(theme::Role::grayText), render::text_style::single_line_center);
				return;
			}
			if (!texture_ || !texture_->is_valid())
			{
				texture_.reset();
				if (const auto surface = listing_surface(listing_, c64LightBlue, c64Blue))
				{
					texture_ = dc.create_texture();
					if (texture_ && texture_->update(surface) == render::texture_update_result::failed)
						texture_.reset();
				}
			}
			const auto frame = listingBounds_.inflate(dc.padding2);
			dc.draw_rect(frame, rgb(c64Blue));
			dc.draw_border(frame, frame.inflate(dc.padding2), rgb(c64LightBlue), rgb(c64LightBlue));
			// Crisp at a whole multiple, and smooth where a narrow pane shrinks the listing.
			const bool whole = std::abs(scale_ - std::round(scale_)) < 0.01;
			const auto sampler = whole ? render::texture_sampler::point : render::texture_sampler::bilinear;
			const core::recti source(0, 0, static_cast<int>(listing_.width()), static_cast<int>(listing_.height()));
			if (texture_) dc.draw_texture(texture_, listingBounds_, source, 1.0f, sampler);
			if (hot_ >= 0 && hot_ < rows)
			{
				if (!reversed_ || !reversed_->is_valid())
				{
					reversed_.reset();
					if (const auto surface = listing_surface(listing_, c64Blue, c64LightBlue))
					{
						reversed_ = dc.create_texture();
						if (reversed_ && reversed_->update(surface) == render::texture_update_result::failed)
							reversed_.reset();
					}
				}
				if (reversed_)
					dc.draw_texture(reversed_, part_bounds(hot_), {0, hot_ * 8, source.right, hot_ * 8 + 8}, 1.0f,
					                sampler);
			}
			if (startRow_ >= 0)
				button(dc, startBounds_, "Start", hot_ == startPart, pressed_ && hot_ == startPart, icon_index::play);
		}

		bool on_event(const ::ui::control_event& event) override
		{
			return ::ui::dispatch(event, [this](const ::ui::placed_event& e) { arrange(e.mc()); },
			                      [this](const ::ui::pointer_move_event& e) { hover(part_at(e.loc)); },
			                      [this](const ::ui::pointer_leave_event&) { hover(noPart); },
			                      [this](const ::ui::pointer_down_event& e)
			{
				tracked_ = part_at(e.loc);
				pressed_ = tracked_ != noPart;
				hover(tracked_);
			},
			                      [this](const ::ui::pointer_up_event& e)
			{
				const auto part = part_at(e.loc);
				const bool click = part != noPart && part == tracked_;
				tracked_ = noPart;
				pressed_ = false;
				invalidate();
				if (!click) return;
				const auto row = part == startPart ? startRow_ : part;
				if (row >= 0 && run_) run_(static_cast<size_t>(row));
			}, [this](const ::ui::capture_lost_event&)
			{
				tracked_ = noPart;
				pressed_ = false;
				invalidate();
			});
		}

		::platform::cursor cursor_at(const core::pointi loc) const override
		{
			return part_at(loc) != noPart ? ::platform::cursor::link : ::platform::cursor::normal;
		}

		void dispatch_event(const ::ui::element_event& event) override
		{
			// A texture knows nothing of the device that made it, so those cached go with the device.
			if (event.type == ::ui::element_event_type::free_graphics_resources)
			{
				texture_.reset();
				reversed_.reset();
			}
		}

		// What a point in the control's own pixels is on: the number of a row that runs, Start, or nothing.
		int part_at(const core::pointi loc) const
		{
			if (startRow_ >= 0 && startBounds_.contains(loc)) return startPart;
			const int rows = static_cast<int>(listing_.rows.size());
			if (rows == 0 || scale_ <= 0.0 || !listingBounds_.contains(loc)) return noPart;
			const int guess = static_cast<int>((loc.y - listingBounds_.top) / (8 * scale_));
			for (int row = (std::max)(0, guess - 1); row <= (std::min)(rows - 1, guess + 1); ++row)
				if (part_bounds(row).contains(loc)) return listing_.rows[static_cast<size_t>(row)].runs ? row : noPart;
			return noPart;
		}

		core::recti part_bounds(const int part) const
		{
			if (part == startPart) return startBounds_;
			if (part < 0 || part >= static_cast<int>(listing_.rows.size())) return {};
			const int top = listingBounds_.top + static_cast<int>(std::lround(part * 8 * scale_));
			const int bottom = listingBounds_.top + static_cast<int>(std::lround((part + 1) * 8 * scale_));
			return {listingBounds_.left, top, listingBounds_.right, bottom};
		}

		int start_row() const { return startRow_; }
		const lib64::media_listing& listing() const { return listing_; }

	private:
		// The listing at a whole multiple of its pixels where the pane is wide enough, two at 100%, and shrunk to fit
		// where it is not; Start under it, as wide as four lines are tall however short its label.
		void arrange(render::measure_context& mc)
		{
			const auto extent = bounds.extent();
			const int innerWidth = extent.cx - mc.padding2 * 4;
			const int textureWidth = static_cast<int>(listing_.width());
			scale_ = (std::max)(1.0, std::round(mc.scale_factor * 2.0));
			if (textureWidth > 0 && textureWidth * scale_ > innerWidth)
				scale_ = static_cast<double>((std::max)(8, innerWidth)) / textureWidth;
			const int w = (std::max)(1, static_cast<int>(std::lround(textureWidth * scale_)));
			const int h = (std::max)(1, static_cast<int>(std::lround(listing_.height() * scale_)));
			const int buttonRow = startRow_ >= 0 ? mc.padding2 * 4 + button_height(mc) : 0;
			const int block = h + mc.padding2 * 2 + buttonRow;
			const int left = (extent.cx - w) / 2;
			const int top = (std::max)(mc.padding2 * 2, (extent.cy - block) / 2);
			listingBounds_ = {left, top, left + w, top + h};
			startBounds_ = {};
			if (startRow_ >= 0)
			{
				const int width = (std::max)(button_width(mc, "Start", true),
				                             mc.text_line_height(render::font_face::dialog) * 4);
				const int x = (extent.cx - width) / 2;
				const int y = listingBounds_.bottom + mc.padding2 * 4;
				startBounds_ = {x, y, x + width, y + button_height(mc)};
			}
		}

		void hover(const int part)
		{
			const auto shown = tracked_ != noPart ? tracked_ : part;
			const bool pressed = tracked_ != noPart && part == tracked_;
			if (shown == hot_ && pressed == pressed_) return;
			hot_ = shown;
			pressed_ = pressed;
			invalidate();
		}

		lib64::media_listing listing_;
		std::function<void(size_t)> run_;
		int startRow_{-1};
		double scale_{1.0};
		core::recti listingBounds_;
		core::recti startBounds_;
		int hot_{noPart};
		int tracked_{noPart};
		bool pressed_{};
		mutable render::texture_ptr texture_;
		mutable render::texture_ptr reversed_;
	};

	// Theme-aware monitor palette matching Diffractor's ui_music.h in Dark mode and adapting cleanly to Light mode.
	namespace monitor_palette
	{
		struct Shade
		{
			core::color32 rgb;
			float alpha;
		};

		inline Shade raised()
		{
			return ::ui::style::is_light() ? Shade{0x000000, 0.08f} : Shade{0xFFFFFF, 0.12f};
		}

		inline Shade line()
		{
			return ::ui::style::is_light() ? Shade{0x000000, 0.12f} : Shade{0xFFFFFF, 0.10f};
		}

		inline core::color32 text()
		{
			return ::ui::style::colors.view_text;
		}
		inline core::color32 text_muted()
		{
			return ::core::lerp(::ui::style::colors.view_text, ::ui::style::colors.view_background, 0.35f);
		}
		inline core::color32 text_faint()
		{
			return ::core::lerp(::ui::style::colors.view_text, ::ui::style::colors.view_background, 0.6f);
		}
		inline core::color32 on_badge()
		{
			return 0x00FFFFFF;
		}
		inline core::color32 accent()
		{
			return ::ui::style::colors.view_selected_background;
		}
		inline core::color32 accent_light()
		{
			return ::ui::style::is_light() ? ::core::darken(::ui::style::colors.view_selected_background, 0.18f)
			                               : ::core::lerp(::ui::style::colors.view_selected_background,
			                                              ::ui::style::colors.view_text, 0.4f);
		}
		inline core::color32 information()
		{
			return ::ui::style::colors.info_background;
		}
		inline core::color32 green()
		{
			return ::ui::style::colors.success_background;
		}
		inline core::color32 orange()
		{
			return ::ui::style::colors.important_background;
		}
		inline core::color32 red()
		{
			return ::ui::style::colors.warning_background;
		}
	}

	// Commodore 64 cartridge visual matching Diffractor's c64_cartridge_control: 3D-shaded black plastic shell,
	// molded grip ridges, center seam, recessed silver label with C64 blue title + Commodore rainbow, green PCB
	// with 22 gold contacts and key slot, soft drop shadow, and Start button underneath.
	class CartridgeControl final : public ::ui::control
	{
		static constexpr double shellWidth = 71.0;
		static constexpr double shellHeight = 89.0;
		static constexpr double shellDepth = 20.0;
		static constexpr double boardWidth = 56.0;
		static constexpr double boardReach = 10.0 / shellWidth;
		static constexpr double cartridgeAspect = (shellHeight + 10.0) / (shellWidth + shellDepth * 0.42);

		std::string title_;
		std::function<void(size_t)> run_;
		int startRow_{-1};
		core::recti cartridge_;
		core::recti start_;
		bool hot_{};
		bool pressed_{};
		mutable render::texture_ptr shadow_;

		static int shadow_spread(const core::recti r) { return (std::max)(4, (std::min)(r.width(), r.height()) / 24); }

		void arrange(render::measure_context& mc)
		{
			const auto extent = bounds.extent();
			const int pad = ::core::round(::ui::panel_element::content_padding * mc.scale_factor);
			const int availW = (std::max)(0, extent.cx - pad * 2);
			const int maxW = ::core::round(240.0 * mc.scale_factor);
			const int btnH = startRow_ >= 0 ? button_height(mc) : 0;
			int width = (std::min)(availW, maxW);
			int height = (std::max)(1, ::core::round(width * cartridgeAspect));
			const int availH = (std::max)(1, extent.cy - pad * 2 - (startRow_ >= 0 ? btnH + mc.padding2 * 4 : 0));
			if (height > availH)
			{
				height = availH;
				width = (std::max)(1, ::core::round(height / cartridgeAspect));
			}
			const int gap = (std::max)(mc.padding2 * 2, shadow_spread({0, 0, width, height}) * 2);
			const int block = height + (startRow_ >= 0 ? gap + btnH : 0);
			const int left = (extent.cx - width) / 2;
			const int top = (std::max)(pad, (extent.cy - block) / 2);
			cartridge_ = {left, top, left + width, top + height};
			start_ = {};
			if (startRow_ >= 0)
			{
				const int btnW = (std::max)(button_width(mc, "Start", true),
				                            mc.text_line_height(render::font_face::dialog) * 5);
				const int bx = (extent.cx - btnW) / 2;
				const int by = cartridge_.bottom + gap;
				start_ = {bx, by, bx + btnW, by + btnH};
			}
		}

	public:
		CartridgeControl(std::string title, const bool runs, std::function<void(size_t)> run) :
			title_(std::move(title)), run_(std::move(run)), startRow_(runs ? 0 : -1)
		{
			traits.local_coordinates = true;
			traits.focus_on_click = false;
		}

		core::sizei measure_content(render::measure_context&, const int widthLimit) const override
		{
			return {widthLimit, 0};
		}

		void dispatch_event(const ::ui::element_event& event) override
		{
			if (event.type == ::ui::element_event_type::free_graphics_resources) shadow_.reset();
		}

		void paint(render::draw_context& dc, bool) const override
		{
			const_cast<CartridgeControl*>(this)->arrange(dc);
			const core::recti panel(0, 0, bounds.width(), bounds.height());
			::ui::draw_panel_background(dc, panel);
			const auto r = cartridge_;
			if (r.width() < 24 || r.height() < 24) return;

			const float alpha = dc.colors.alpha;
			const auto c = [alpha](const core::color32 col)
			{
				return core::color(col, alpha);
			};
			const auto box = [](const double l, const double t, const double ri, const double b)
			{
				return core::recti(::core::round(l), ::core::round(t), ::core::round(ri), ::core::round(b));
			};
			const auto quad = [&](const core::pointd a, const core::pointd b, const core::pointd d,
			                      const core::pointd e, const core::color col)
			{
				const std::array<core::pointd, 4> pts{a, b, d, e};
				dc.draw_polygon(pts, render::polygon_style{.fill = col});
			};

			const int line = (std::max)(1, ::core::round(dc.scale_factor));
			const double faceW = r.width() / (1.0 + (shellDepth * 0.42) / shellWidth);
			const double faceH = faceW * (shellHeight / shellWidth);
			const double dx = faceW * (shellDepth * 0.42) / shellWidth;
			const double dy = dx * 0.65;
			const double drawnW = faceW + dx;
			const double drawnH = drawnW * cartridgeAspect;
			const double fl = r.left + (r.width() - drawnW) / 2.0;
			const double ft = r.top + (r.height() - drawnH) / 2.0 + dy;
			const double fr = fl + faceW;
			const double fb = ft + faceH;

			const int lift = hot_ ? 10 : 0;
			const auto grey = [&](const int v)
			{
				return c(::core::rgb(v + lift, v + lift, v + lift + 4));
			};

			const int spread = shadow_spread(r);
			const auto shade = box(fl, ft, fr, fb).offset(spread / 2, spread / 2).inflate(spread * 2);
			if (!shadow_ || shadow_->dimensions() != shade.extent())
			{
				shadow_.reset();
				auto pixels = std::make_shared<core::surface>();
				if (pixels->alloc(shade.extent(), core::pixel_format::bgra8))
				{
					pixels->make_blank();
					render::software_canvas(*pixels).fill_shadow(core::recti(shade.extent()), spread * 2, 0.4f);
					shadow_ = dc.create_texture();
					if (shadow_) shadow_->update(pixels);
				}
			}
			if (shadow_) dc.draw_texture(shadow_, shade, alpha);

			const double boardW = faceW * boardWidth / shellWidth;
			const double bl = fl + (faceW - boardW) / 2.0 + dx / 2.0;
			const double br = bl + boardW;
			const double boardBottom = fb + faceW * boardReach - dy / 2.0;
			const double pitch = boardW / 22.0;
			const auto board = c(::core::rgb(0x2A, 0x52, 0x38));
			dc.draw_rect(box(bl, fb - dy, bl + pitch * 1.85, boardBottom), board);
			dc.draw_rect(box(bl + pitch * 2.15, fb - dy, br, boardBottom), board);
			for (int i = 0; i < 22; ++i)
			{
				const double middle = bl + pitch * (i + 0.5);
				dc.draw_rect(box(middle - pitch * 0.3, fb, middle + pitch * 0.3, boardBottom - line),
				             c(::core::rgb(0xD2, 0xA8, 0x3E)));
			}

			quad({fl, ft}, {fl + dx, ft - dy}, {fr + dx, ft - dy}, {fr, ft}, grey(0x34));
			quad({fr, ft}, {fr + dx, ft - dy}, {fr + dx, fb - dy}, {fr, fb}, grey(0x11));
			dc.draw_rect(box(fl, ft, fr, fb), grey(0x1E));

			const double ribTop = ft + faceH * 0.035;
			const double ribPitch = faceH * 0.27 / 9.0;
			const double rib = (std::max)(static_cast<double>(line * 2), ribPitch * 0.5);
			for (int i = 0; i < 9; ++i)
			{
				const double y = ribTop + i * ribPitch;
				dc.draw_rect(box(fl, y, fr, y + line), grey(0x40));
				dc.draw_rect(box(fl, y + line, fr, y + rib), grey(0x27));
				dc.draw_rect(box(fl, y + rib, fr, y + rib + line), grey(0x0C));
				quad({fr, y}, {fr + dx, y - dy}, {fr + dx, y + rib - dy}, {fr, y + rib}, grey(0x19));
				quad({fr, y + rib}, {fr + dx, y + rib - dy}, {fr + dx, y + rib + line - dy}, {fr, y + rib + line},
				     grey(0x05));
			}

			dc.draw_rect(box(fl + dx / 2, ft - dy / 2, fr + dx / 2, ft - dy / 2 + line), grey(0x24));
			dc.draw_rect(box(fr + dx / 2, ft - dy / 2, fr + dx / 2 + line, fb - dy / 2), grey(0x06));

			const double inset = faceW * 0.075;
			const auto cavity = box(fl + inset, ft + faceH * 0.36, fr - inset, fb - faceH * 0.07);
			dc.draw_rect(cavity, grey(0x17));
			dc.draw_rect({cavity.left, cavity.top, cavity.right, cavity.top + line * 2}, grey(0x08));
			dc.draw_rect({cavity.left, cavity.top, cavity.left + line, cavity.bottom}, grey(0x0B));
			dc.draw_rect({cavity.left, cavity.bottom - line, cavity.right, cavity.bottom}, grey(0x33));
			dc.draw_rect({cavity.right - line, cavity.top, cavity.right, cavity.bottom}, grey(0x2B));

			const auto label = cavity.inflate(-(std::max)(line * 2, ::core::round(faceW * 0.02)));
			if (label.width() >= 8 && label.height() >= 8)
			{
				const int labelRadius = (std::max)(1, label.width() / 40);
				dc.draw_rounded_rect(label, c(::core::rgb(0xC2, 0xC4, 0xC9)), labelRadius);
				dc.draw_rect({label.left + labelRadius, label.top + line, label.right - labelRadius,
				              label.top + label.height() / 3},
				             c(::core::rgb(0xD3, 0xD5, 0xD9)));

				const int pad = (std::max)(line * 3, label.width() / 14);
				const int textW = (std::max)(1, label.width() - pad * 2);
				const int titleLine = dc.text_line_height(render::font_face::title);
				const int makerH = dc.text_line_height(render::font_face::dialog);
				auto titleStyle = render::text_style::multiline_center;
				int titleH = dc.measure_text(title_, render::font_face::title, titleStyle, textW).cy;
				if (titleH > titleLine * 2)
				{
					titleStyle = render::text_style::single_line_center;
					titleH = titleLine;
				}
				const auto dark = c(::core::rgb(0x34, 0x34, 0x38));
				constexpr std::string_view maker = "commodore";
				constexpr std::string_view model = "64";
				const int makerW =
					dc.measure_text(maker, render::font_face::dialog, render::text_style::single_line, textW).cx;
				const int modelW =
					dc.measure_text(model, render::font_face::dialog, render::text_style::single_line, textW).cx;
				const int stripeH = (std::max)(4, makerH * 3 / 4);
				const int stripeW = (std::max)(line * 2, stripeH / 5);
				const int slant = stripeH / 2;
				constexpr core::color32 rainbow[] = {::core::rgb(0xE0, 0x45, 0x3A), ::core::rgb(0xF0, 0x8A, 0x2C),
				                                     ::core::rgb(0xF2, 0xC2, 0x30), ::core::rgb(0x4A, 0xAD, 0x4F),
				                                     ::core::rgb(0x2C, 0x8E, 0xD6)};
				const int rainbowW = stripeW * static_cast<int>(std::size(rainbow)) + slant;
				const int space = (std::max)(line * 2, pad / 2);
				const bool oneLine = makerW + space + rainbowW + space + modelW <= textW;
				const bool ownLine = !oneLine && makerW <= textW;
				const bool withRainbow = rainbowW + space + modelW <= textW;
				const int gap = makerH / 3;
				const int block = titleH + gap + makerH * (ownLine ? 2 : 1);
				const int textTop = label.top + (std::max)(pad / 2, (label.height() - block) / 2);
				const core::recti titleBounds(label.left + pad, textTop, label.right - pad, textTop + titleH);
				dc.draw_text(title_, titleBounds, render::font_face::title, titleStyle,
				             c(::core::rgb(0x16, 0x7C, 0xC4)), {});

				int makerTop = titleBounds.bottom + gap;
				if (ownLine)
				{
					const int lx = label.left + (label.width() - makerW) / 2;
					dc.draw_text(maker, {lx, makerTop, lx + makerW, makerTop + makerH}, render::font_face::dialog,
					             render::text_style::single_line, dark, {});
					makerTop += makerH;
				}
				const int whole = (oneLine ? makerW + space : 0) + (withRainbow ? rainbowW + space : 0) + modelW;
				int x = label.left + (label.width() - whole) / 2;
				if (oneLine)
				{
					dc.draw_text(maker, {x, makerTop, x + makerW, makerTop + makerH}, render::font_face::dialog,
					             render::text_style::single_line, dark, {});
					x += makerW + space;
				}
				if (withRainbow)
				{
					const double top = static_cast<double>(makerTop + (makerH - stripeH) / 2);
					const double bottom = top + stripeH;
					for (const auto colour : rainbow)
					{
						quad({static_cast<double>(x + slant), top}, {static_cast<double>(x + slant + stripeW), top},
						     {static_cast<double>(x + stripeW), bottom}, {static_cast<double>(x), bottom}, c(colour));
						x += stripeW;
					}
					x += slant + space;
				}
				dc.draw_text(model, {x, makerTop, x + modelW, makerTop + makerH}, render::font_face::dialog,
				             render::text_style::single_line, dark, {});
			}

			if (startRow_ >= 0) button(dc, start_, "Start", hot_, pressed_ && hot_, icon_index::play);
		}

		bool on_event(const ::ui::control_event& event) override
		{
			const auto hit = [this](const core::pointi loc)
			{
				return startRow_ >= 0 && (start_.contains(loc) || cartridge_.contains(loc));
			};
			return ::ui::dispatch(event, [this](const ::ui::placed_event& e) { arrange(e.mc()); },
			                      [this, &hit](const ::ui::pointer_move_event& e)
			{
				const bool over = hit(e.loc);
				if (over != hot_)
				{
					hot_ = over;
					invalidate();
				}
			},
			                      [this](const ::ui::pointer_leave_event&)
			{
				if (hot_)
				{
					hot_ = false;
					invalidate();
				}
			},
			                      [this, &hit](const ::ui::pointer_down_event& e)
			{
				if (e.button == ::platform::pointer_button::left && hit(e.loc))
				{
					pressed_ = true;
					invalidate();
				}
			},
			                      [this, &hit](const ::ui::pointer_up_event& e)
			{
				if (e.button != ::platform::pointer_button::left) return;
				const bool click = std::exchange(pressed_, false) && hit(e.loc);
				invalidate();
				if (click && startRow_ >= 0 && run_) run_(static_cast<size_t>(startRow_));
			}, [this](const ::ui::capture_lost_event&)
			{
				pressed_ = false;
				invalidate();
			});
		}

		::platform::cursor cursor_at(const core::pointi loc) const override
		{
			return startRow_ >= 0 && (start_.contains(loc) || cartridge_.contains(loc)) ? ::platform::cursor::link
			                                                                            : ::platform::cursor::normal;
		}
	};

	// The SID monitor at parity with Diffractor's ui_sid.cpp: multi-panel flex stack (tune selector,
	// three voices with live oscilloscope waveform traces, FREQ/ENV meters, ADSR, GATE badge, note and
	// Mute/Solo; triggered Output oscilloscope; Filter cutoff/resonance/LP-BP-HP/V1-V3 lamps and 15-step
	// Volume meter; and named 25-register write-activity grid). Scales down to 75%, then sheds panels.
	class SidPanel final : public ::ui::control
	{
		static constexpr std::string_view registerNames[lib64::host::sid_register_count] = {
			// clang-format off
			"FQ1L", "FQ1H", "PW1L", "PW1H", "CTL1", "AD1", "SR1",
			"FQ2L", "FQ2H", "PW2L", "PW2H", "CTL2", "AD2", "SR2",
			"FQ3L", "FQ3H", "PW3L", "PW3H", "CTL3", "AD3", "SR3",
			"FCLO", "FCHI", "RESF", "MVOL",
			// clang-format on
		};
		static constexpr int registerColumns = 7;
		static constexpr int registerRows = (lib64::host::sid_register_count + registerColumns - 1) / registerColumns;
		static constexpr size_t activityFrames = 6;
		static constexpr size_t scopeWindow = 2048;
		static constexpr size_t scopeVisible = 1024;
		static constexpr float silencedAlpha = 0.45f;

		struct VoiceView
		{
			std::uint16_t frequency{};
			std::uint16_t pulseWidth{};
			std::uint8_t control{};
			int attack{}, decay{}, sustain{}, release{};
			std::uint8_t envelope{};

			VoiceView(const lib64::host::sid_frame_state& f, const int v)
			{
				const auto* r = f.regs.data() + v * 7;
				frequency = static_cast<std::uint16_t>(r[0] | (r[1] << 8));
				pulseWidth = static_cast<std::uint16_t>((r[2] | (r[3] << 8)) & 0x0FFF);
				control = r[4];
				attack = r[5] >> 4;
				decay = r[5] & 0x0F;
				sustain = r[6] >> 4;
				release = r[6] & 0x0F;
				envelope = f.envelope[static_cast<size_t>(v)];
			}

			bool gate() const { return (control & 0x01) != 0; }
		};

		struct Geometry
		{
			core::recti tunes;
			core::recti tunesLabel;
			std::vector<core::recti> tuneChips;
			core::recti prevTune;
			core::recti nextTune;
			core::recti tuneCounter;
			std::array<core::recti, 3> voices{};
			std::array<core::recti, 3> mute{};
			std::array<core::recti, 3> solo{};
			core::recti output;
			core::recti filter;
			core::recti registers;
			bool compact{};
			bool buttonsWrap{};
			bool filterWraps{};
			int height{};
		};

		static void add_rect(std::vector<render::vertex_rect>& out, const core::recti r, const core::color col)
		{
			if (!r.is_empty() && col.a > 0.0f) out.push_back({r, col});
		}

		static void add_meter(std::vector<render::vertex_rect>& out, const core::recti track, const double fraction,
		                      const int inset, const core::color col)
		{
			const auto inner = track.inflate(-inset);
			if (inner.is_empty()) return;
			const int w = ::core::round(std::clamp(fraction, 0.0, 1.0) * inner.width());
			if (w > 0) add_rect(out, {inner.left, inner.top, inner.left + w, inner.bottom}, col);
		}

		static void add_trace(std::vector<render::vertex_rect>& out, const core::recti r, const std::vector<int>& ys,
		                      const int thickness, const core::color col)
		{
			if (r.is_empty() || ys.empty() || col.a <= 0.0f) return;
			const int n = static_cast<int>(ys.size());
			const int half = thickness / 2;
			for (int i = 0; i < n; ++i)
			{
				const int x0 = r.left + ::core::mul_div(i, r.width(), n);
				const int x1 = (std::max)(x0 + 1, r.left + ::core::mul_div(i + 1, r.width(), n));
				const int y = ys[static_cast<size_t>(i)];
				const int prev = i > 0 ? ys[static_cast<size_t>(i - 1)] : y;
				const int top = (std::max)(r.top, (std::min)(y, prev) - half);
				const int bottom = (std::min)(r.bottom, (std::max)(y, prev) + (thickness - half));
				if (bottom > top) out.push_back({{x0, top, x1, bottom}, col});
			}
		}

		static std::vector<int> voice_shape(const VoiceView& v, const core::recti r, const int columns)
		{
			std::vector<int> ys(static_cast<size_t>((std::max)(columns, 1)));
			const int mid = (r.top + r.bottom) / 2;
			const double amp = (v.envelope / 255.0) * (r.height() / 2.0 - 3.0);
			const double duty = v.pulseWidth / 4096.0;
			for (size_t x = 0; x < ys.size(); ++x)
			{
				const double phase = std::fmod(static_cast<double>(x) / static_cast<double>(ys.size()) * 2.0, 1.0);
				double level = 0.0;
				if (v.control & 0x80)
				{
					const auto h = (static_cast<std::uint32_t>(x) + 1u) * 2654435761u;
					level = static_cast<double>((h >> 8) & 0xFFFF) / 32767.5 - 1.0;
				}
				else if (v.control & 0x40) level = phase < duty ? 1.0 : -1.0;
				else if (v.control & 0x20) level = phase * 2.0 - 1.0;
				else if (v.control & 0x10) level = phase < 0.5 ? phase * 4.0 - 1.0 : 3.0 - phase * 4.0;
				ys[x] = mid - ::core::round(level * amp);
			}
			return ys;
		}

		static std::vector<int> scope_trace(const std::int16_t* samples, const size_t count, const core::recti r,
		                                    const int columns)
		{
			std::vector<int> ys(static_cast<size_t>((std::max)(columns, 1)));
			const int mid = (r.top + r.bottom) / 2;
			size_t start = 0;
			for (size_t i = 1; i < count / 2; ++i)
			{
				if (samples[i - 1] < 0 && samples[i] >= 0)
				{
					start = i;
					break;
				}
			}
			const size_t visible = (std::min)(scopeVisible, count - start);
			const double half = r.height() / 2.0 - 4.0;
			for (size_t x = 0; x < ys.size(); ++x)
			{
				double level = 0.0;
				if (visible > 0)
				{
					const size_t at = start + (std::min)(visible - 1, x * visible / ys.size());
					level = std::clamp(samples[at] / 32768.0 * 2.5, -1.0, 1.0);
				}
				ys[x] = mid - ::core::round(level * half);
			}
			return ys;
		}

		static Geometry layout_geometry(const core::recti area, const double scale, const int songs,
		                                render::measure_context& mc, const int detail, const int buttonText)
		{
			const auto px = [scale](const double v)
			{
				return (std::max)(1, ::core::round(v * scale));
			};
			const int lh = (std::max)(mc.text_line_height(render::font_face::code), px(10));
			const int pad = px(::ui::panel_element::content_padding);
			const int gap = ::core::round(::ui::panel_element::spacing * mc.scale_factor);
			Geometry g;
			g.compact = detail <= 0;
			const int x0 = area.left;
			const int x1 = area.right;
			const int inner = (std::max)(1, x1 - x0);
			int y = area.top;

			if (songs > 1)
			{
				const int chipW = (std::max)(px(30), lh * 2);
				const int chipH = lh + px(6);
				const int chipGap = px(4);
				const int labelW = (std::max)(px(72), mc.measure_text(std::format("Tune {} of {}", songs, songs),
				                                                      render::font_face::code,
				                                                      render::text_style::single_line, 10000)
				                                              .cx +
				                                          px(8));
				const int top = y + pad;
				const int chipsLeft = x0 + pad + labelW + chipGap;
				const int perRow = (std::max)(1, (x1 - pad - chipsLeft + chipGap) / (chipW + chipGap));
				const int rows = (songs + perRow - 1) / perRow;
				g.tunesLabel = {x0 + pad, top, x0 + pad + labelW, top + chipH};
				if (rows <= 3)
				{
					for (int i = 0; i < songs; ++i)
					{
						const int left = chipsLeft + (i % perRow) * (chipW + chipGap);
						const int chipTop = top + (i / perRow) * (chipH + chipGap);
						g.tuneChips.push_back({left, chipTop, left + chipW, chipTop + chipH});
					}
					g.tunes = {x0, y, x1, top + rows * chipH + (rows - 1) * chipGap + pad};
				}
				else
				{
					g.prevTune = {chipsLeft, top, chipsLeft + chipW, top + chipH};
					g.tuneCounter = {g.prevTune.right + chipGap, top, g.prevTune.right + chipGap + px(96), top + chipH};
					g.nextTune = {g.tuneCounter.right + chipGap, top, g.tuneCounter.right + chipGap + chipW,
					              top + chipH};
					g.tunes = {x0, y, x1, top + chipH + pad};
				}
				y = g.tunes.bottom + gap;
			}

			const int minVoiceW = px(g.compact ? 150 : 190);
			const int cols = std::clamp((inner + gap) / (minVoiceW + gap), 1, 3);
			const int voiceW = (inner - (cols - 1) * gap) / cols;
			const int buttonH = lh + px(4);
			const int buttonW = (std::max)(px(40), buttonText + px(12));
			const int gateAndNote = lh * 4 + px(20);
			g.buttonsWrap = gateAndNote + buttonW * 2 + px(4) > voiceW - pad * 2;
			const int meterRows = g.compact ? 2 : 3;
			const int voiceH = pad * 2 + (lh + px(9)) + (px(36) + px(8)) + meterRows * (lh + px(6)) + buttonH +
			                   (g.buttonsWrap ? buttonH + px(6) : 0);

			for (int v = 0; v < 3; ++v)
			{
				const int col = v % cols;
				const int row = v / cols;
				const int vx = x0 + col * (voiceW + gap);
				const int vy = y + row * (voiceH + gap);
				const int vw = (col == cols - 1) ? (x1 - vx) : voiceW;
				g.voices[static_cast<size_t>(v)] = {vx, vy, vx + vw, vy + voiceH};
				const int btnTop = g.voices[static_cast<size_t>(v)].bottom - pad - buttonH;
				g.solo[static_cast<size_t>(v)] = {vx + vw - pad - buttonW, btnTop, vx + vw - pad, btnTop + buttonH};
				g.mute[static_cast<size_t>(v)] = g.solo[static_cast<size_t>(v)].offset(-(buttonW + px(4)), 0);
			}
			const int voiceRows = (3 + cols - 1) / cols;
			y += voiceRows * voiceH + (voiceRows - 1) * gap;

			if (detail >= 1)
			{
				y += gap;
				const int outputH = pad * 2 + lh + px(8) + px(56);
				const int badgeW = (std::max)(px(30), mc.measure_text("V3", render::font_face::code,
				                                                      render::text_style::single_line, 10000)
				                                              .cx +
				                                          px(14));
				const int badgesW = badgeW * 6 + px(6) * 4 + px(24);
				const bool sideBySide = detail >= 4 && inner >= px(760);
				const int leftW = sideBySide ? (inner - gap) / 2 : inner;
				g.filterWraps = leftW - pad * 2 < badgesW + px(60) * 2 + px(24) * 2;
				const int filterH = pad * 2 + lh + px(8) + lh * 2 + px(18) + px(6) +
				                    (g.filterWraps ? lh + px(8) + px(10) : 0) + px(6) + px(24);
				const int regH = pad * 2 + lh + px(8) + registerRows * (lh * 2 + px(8)) + (registerRows - 1) * px(4);

				if (sideBySide)
				{
					const int leftTotal = outputH + gap + filterH;
					const int rightTotal = (std::max)(leftTotal, regH);
					g.output = {x0, y, x0 + leftW, y + outputH};
					g.filter = {x0, g.output.bottom + gap, x0 + leftW, g.output.bottom + gap + filterH};
					g.registers = {x0 + leftW + gap, y, x1, y + rightTotal};
					y += rightTotal;
				}
				else
				{
					g.output = {x0, y, x1, y + outputH};
					y = g.output.bottom;
					if (detail >= 2)
					{
						y += gap;
						g.filter = {x0, y, x1, y + filterH};
						y = g.filter.bottom;
					}
					if (detail >= 4)
					{
						y += gap;
						g.registers = {x0, y, x1, y + regH};
						y = g.registers.bottom;
					}
				}
			}

			g.height = y - area.top;
			return g;
		}

		static Geometry fit_geometry(const core::recti area, const double scale, const int songs,
		                             render::measure_context& mc, const int buttonText, double& usedScale)
		{
			const int avail = area.height();
			const double smallest = scale * 0.75;
			int detail = 0;
			usedScale = smallest;
			for (int d = 4; d >= 0; --d)
			{
				if (d == 3) continue; // detail 3 = no register grid (same as detail 2)
				if (layout_geometry(area, scale, songs, mc, d, buttonText).height <= avail)
				{
					detail = d;
					usedScale = scale;
					break;
				}
				if (layout_geometry(area, smallest, songs, mc, d, buttonText).height <= avail)
				{
					double fits = smallest, overflows = scale;
					for (int i = 0; i < 10; ++i)
					{
						const double mid = (fits + overflows) * 0.5;
						if (layout_geometry(area, mid, songs, mc, d, buttonText).height <= avail) fits = mid;
						else overflows = mid;
					}
					detail = d;
					usedScale = fits;
					break;
				}
			}
			return layout_geometry(area, usedScale, songs, mc, detail, buttonText);
		}

	public:
		SidPanel(std::filesystem::path path, std::function<void(int)> chooseSong) :
			path_(std::move(path)), chooseSong_(std::move(chooseSong))
		{
			traits.local_coordinates = true;
			traits.focus_on_click = false;
		}

		core::sizei measure_content(render::measure_context&, const int widthLimit) const override
		{
			return {widthLimit, 0};
		}

		void dispatch_event(const ::ui::element_event& event) override
		{
			if (event.type == ::ui::element_event_type::free_graphics_resources) verts_.reset();
		}

		void position(const double seconds) { seconds_ = seconds; }

		void paint(render::draw_context& dc, bool) const override
		{
			namespace pal = monitor_palette;
			parts_.clear();
			const auto tune = retro::playing_sid(path_);
			const auto details = tune ? tune->details() : lib64::host::sid_tune_details{};
			const int songs = (std::max)(1, details.songs);
			const int buttonText =
				(std::max)(dc.measure_text("Mute", render::font_face::code, render::text_style::single_line, 10000).cx,
			               dc.measure_text("Solo", render::font_face::code, render::text_style::single_line, 10000).cx);
			const core::recti area(0, 0, bounds.width(), bounds.height());
			double usedScale = dc.scale_factor;
			const auto g = fit_geometry(area, dc.scale_factor, songs, dc, buttonText, usedScale);

			const render::scoped_clip clip(dc, area);
			const auto px = [usedScale](const double v)
			{
				return (std::max)(1, ::core::round(v * usedScale));
			};
			const int lh = (std::max)(dc.text_line_height(render::font_face::code), px(10));
			const int pad = px(::ui::panel_element::content_padding);
			const float alpha = dc.colors.alpha;
			const auto c = [alpha](const core::color32 rgb, const float a = 1.0f)
			{
				return core::color(rgb, alpha * a);
			};
			const auto sh = [alpha](const pal::Shade s, const float a = 1.0f)
			{
				return core::color(s.rgb, alpha * a * s.alpha);
			};

			struct QueuedText
			{
				std::string text;
				core::recti rect;
				core::color col;
				render::text_style style = render::text_style::single_line;
			};
			std::vector<QueuedText> texts;
			const auto qtext = [&](std::string s, const core::recti r, const core::color32 col, const float a = 1.0f,
			                       const render::text_style st = render::text_style::single_line)
			{
				texts.push_back({std::move(s), r, c(col, a), st});
			};
			const auto badge = [&](const std::string_view label, const core::recti r, const core::color fillCol,
			                       const core::color32 textCol, const float a = 1.0f)
			{
				dc.draw_rounded_rect(r, fillCol, px(3));
				qtext(std::string(label), r, textCol, a, render::text_style::single_line_center);
			};

			// Draw panel backgrounds.
			if (!g.tunes.is_empty()) ::ui::draw_panel_background(dc, g.tunes);
			for (const auto& vr : g.voices) ::ui::draw_panel_background(dc, vr);
			if (!g.output.is_empty()) ::ui::draw_panel_background(dc, g.output);
			if (!g.filter.is_empty()) ::ui::draw_panel_background(dc, g.filter);
			if (!g.registers.is_empty()) ::ui::draw_panel_background(dc, g.registers);

			lib64::host::sid_frame_state frames[activityFrames + 1]{};
			size_t frameCount = 0;
			lib64::host::sid_frame_state state{};
			if (tune)
			{
				frameCount = tune->frames_before(seconds_, frames, std::size(frames));
				if (frameCount > 0) state = frames[frameCount - 1];
				else tune->frame_at(seconds_, state);
			}

			// Tune selector panel.
			if (!g.tunes.is_empty())
			{
				qtext(std::format("Tune {} of {}", details.song, songs), g.tunesLabel, pal::text_muted());
				for (size_t i = 0; i < g.tuneChips.size(); ++i)
				{
					const int song = static_cast<int>(i) + 1;
					const bool cur = song == details.song;
					const bool hot = hot_ == song;
					parts_.emplace_back(song, g.tuneChips[i]);
					badge(std::to_string(song), g.tuneChips[i],
					      cur ? c(pal::accent()) : sh(pal::raised(), hot ? 1.8f : 1.0f),
					      cur ? pal::on_badge() : pal::text_muted());
				}
				if (!g.tuneCounter.is_empty())
				{
					parts_.emplace_back(previousTune, g.prevTune);
					parts_.emplace_back(nextTune, g.nextTune);
					badge("<", g.prevTune, sh(pal::raised(), hot_ == previousTune ? 1.8f : 1.0f), pal::text_muted());
					badge(">", g.nextTune, sh(pal::raised(), hot_ == nextTune ? 1.8f : 1.0f), pal::text_muted());
					qtext(std::format("{} / {}", details.song, songs), g.tuneCounter, pal::text(), 1.0f,
					      render::text_style::single_line_center);
				}
			}

			std::vector<render::vertex_rect> rects;
			const int traceThick = px(2);
			const int traceCol = px(1);
			const int inset = px(1);

			// Voices.
			for (int v = 0; v < 3; ++v)
			{
				const auto& r = g.voices[static_cast<size_t>(v)];
				const VoiceView voice(state, v);
				const float a = mix_.is_silent(v) ? silencedAlpha : 1.0f;
				const int x0 = r.left + pad;
				const int x1 = r.right - pad;
				int y = r.top + pad;

				const auto wave = lib64::host::sid_waveform_name(voice.control);
				const int waveW = dc.measure_text(wave, render::font_face::code, render::text_style::single_line, 10000)
				                      .cx +
				                  px(12);
				qtext(std::format("Voice {}", v + 1), {x0, y, x1 - waveW, y + lh}, pal::text(), a);
				badge(wave, {x1 - waveW, y - px(2), x1, y + lh + px(2)}, c(pal::information(), a), pal::on_badge(), a);
				y += lh + px(6);
				dc.draw_rect({x0, y, x1, y + 1}, sh(pal::line(), a));
				y += px(3);

				const core::recti shapeRect{x0, y, x1, y + px(36)};
				if (tune && !shapeRect.is_empty())
				{
					const int cols = (std::max)(1, shapeRect.width() / traceCol);
					add_trace(rects, shapeRect, voice_shape(voice, shapeRect, cols), traceThick,
					          c(voice.gate() ? pal::accent_light() : pal::text_faint(), a));
				}
				y = shapeRect.bottom + px(8);

				const int labelW = px(40);
				const int valueW = px(50);
				const auto meterRow =
					[&](const std::string_view label, const int value, const double frac, const core::color32 fillCol)
				{
					qtext(std::string(label), {x0, y, x0 + labelW, y + lh}, pal::text_muted(), a);
					const int barH = px(12);
					const int barTop = y + (lh - barH) / 2;
					const core::recti track{x0 + labelW, barTop, x1 - valueW, barTop + barH};
					dc.draw_rounded_rect(track, sh(pal::raised(), a), px(2));
					if (tune) add_meter(rects, track, frac, inset, c(fillCol, a));
					qtext(std::to_string(value), {x1 - valueW, y, x1, y + lh}, pal::text(), a,
					      render::text_style::single_line_far);
					y += lh + px(6);
				};
				meterRow("FREQ", voice.frequency, voice.frequency / 65535.0, pal::accent());
				meterRow("ENV", voice.envelope, voice.envelope / 255.0, pal::green());

				if (!g.compact)
				{
					int ax = x0;
					const std::pair<std::string_view, int> adsr[] = {{"A:", voice.attack},
					                                                 {"D:", voice.decay},
					                                                 {"S:", voice.sustain},
					                                                 {"R:", voice.release}};
					for (const auto& [name, val] : adsr)
					{
						const auto num = std::to_string(val);
						const int nw =
							dc.measure_text(name, render::font_face::code, render::text_style::single_line, 10000).cx;
						const int vw =
							dc.measure_text(num, render::font_face::code, render::text_style::single_line, 10000).cx;
						qtext(std::string(name), {ax, y, ax + nw, y + lh}, pal::text_muted(), a);
						qtext(num, {ax + nw, y, ax + nw + vw, y + lh}, pal::text(), a);
						ax += nw + vw + px(12);
					}
					y += lh + px(6);
				}

				const bool inlineBtns = !g.buttonsWrap;
				const int rowTop = inlineBtns ? g.mute[static_cast<size_t>(v)].top : y;
				const int rowBot = rowTop + lh + px(4);
				const int noteRight = inlineBtns ? g.mute[static_cast<size_t>(v)].left : x1;
				const int gateW =
					dc.measure_text("GATE", render::font_face::code, render::text_style::single_line, 10000).cx +
					px(10);
				const core::recti gateRect{x0, rowTop, x0 + gateW, rowBot};
				const bool gateOn = tune && voice.gate();
				dc.draw_rounded_rect(gateRect, sh(pal::raised(), a), px(3));
				if (gateOn) add_rect(rects, gateRect.inflate(-inset), c(pal::green(), a));
				qtext("GATE", gateRect, gateOn ? pal::on_badge() : pal::text(), a,
				      render::text_style::single_line_center);

				const auto note = tune ? lib64::host::sid_note_name(voice.frequency, details.clock_hz) : std::string{};
				qtext(note.empty() ? std::string("-") : note, {gateRect.right + px(8), rowTop, noteRight, rowBot},
				      pal::text(), a);

				const auto muteRect = g.mute[static_cast<size_t>(v)];
				const auto soloRect = g.solo[static_cast<size_t>(v)];
				const bool isMuted = mix_.muted[static_cast<size_t>(v)];
				const bool isSolo = mix_.solo == v;
				parts_.emplace_back(mutePart + v, muteRect);
				parts_.emplace_back(soloPart + v, soloRect);
				badge("Mute", muteRect, isMuted ? c(pal::red()) : sh(pal::raised(), hot_ == mutePart + v ? 1.8f : 1.0f),
				      isMuted ? pal::on_badge() : pal::text_muted());
				badge("Solo", soloRect,
				      isSolo ? c(pal::orange()) : sh(pal::raised(), hot_ == soloPart + v ? 1.8f : 1.0f),
				      isSolo ? pal::on_badge() : pal::text_muted());
			}

			// Output oscilloscope panel.
			if (!g.output.is_empty())
			{
				const auto& r = g.output;
				qtext("Output", {r.left, r.top + pad, r.right, r.top + pad + lh}, pal::text_muted(), 1.0f,
				      render::text_style::single_line_center);
				const core::recti scopeRect{r.left + pad, r.top + pad + lh + px(8), r.right - pad, r.bottom - pad};
				const int mid = (scopeRect.top + scopeRect.bottom) / 2;
				dc.draw_rect({scopeRect.left, mid, scopeRect.right, mid + 1}, sh(pal::line()));
				if (tune && !scopeRect.is_empty())
				{
					std::int16_t samples[scopeWindow]{};
					const size_t count = tune->samples_before(seconds_, samples, scopeWindow);
					if (count > 0)
					{
						const int cols = (std::max)(1, scopeRect.width() / traceCol);
						add_trace(rects, scopeRect, scope_trace(samples, count, scopeRect, cols), traceThick,
						          c(pal::accent_light()));
					}
				}
			}

			// Filter & Volume panel.
			if (!g.filter.is_empty())
			{
				const auto& r = g.filter;
				const auto& regs = state.regs;
				const int cutoff = ((regs[0x16] << 3) | (regs[0x15] & 0x07)) & 0x7FF;
				const int resonance = regs[0x17] >> 4;
				const auto routing = regs[0x17];
				const auto mode = regs[0x18];
				const int volume = mode & 0x0F;

				int y = r.top + pad;
				qtext("Filter", {r.left, y, r.right, y + lh}, pal::text_muted(), 1.0f,
				      render::text_style::single_line_center);
				y += lh + px(8);

				const int x0 = r.left + pad;
				const int x1 = r.right - pad;
				const int colGap = px(24);
				const int badgeGap = px(6);
				const int badgeW = (std::max)(px(30), dc.measure_text("V3", render::font_face::code,
				                                                      render::text_style::single_line, 10000)
				                                              .cx +
				                                          px(14));
				const int badgesW = badgeW * 6 + badgeGap * 4 + colGap;
				const int barsW = g.filterWraps ? (x1 - x0 - colGap) / 2
				                                : (std::max)(px(60), (x1 - x0 - badgesW - colGap * 2) / 2);

				const auto param = [&](const int left, const std::string_view label, const int value, const double frac)
				{
					const int right = left + barsW;
					qtext(std::string(label), {left, y, right, y + lh}, pal::text_muted());
					const core::recti track{left, y + lh + px(4), right, y + lh + px(14)};
					dc.draw_rounded_rect(track, sh(pal::raised()), px(2));
					if (tune) add_meter(rects, track, frac, inset, c(pal::accent()));
					qtext(std::to_string(value), {left, y + lh + px(18), right, y + lh * 2 + px(18)}, pal::text());
				};
				param(x0, "CUTOFF", cutoff, cutoff / 2047.0);
				param(x0 + barsW + colGap, "RES", resonance, resonance / 15.0);

				int lx = g.filterWraps ? x0 : x0 + (barsW + colGap) * 2;
				const int badgeTop = g.filterWraps ? y + lh * 2 + px(18) + px(10) : y + px(8);
				constexpr std::string_view lampNames[] = {"LP", "BP", "HP", "V1", "V2", "V3"};
				const bool lit[] = {(mode & 0x10) != 0,    (mode & 0x20) != 0,    (mode & 0x40) != 0,
				                    (routing & 0x01) != 0, (routing & 0x02) != 0, (routing & 0x04) != 0};
				for (size_t i = 0; i < std::size(lampNames); ++i)
				{
					if (i == 3) lx += colGap - badgeGap;
					const core::recti lamp{lx, badgeTop, lx + badgeW, badgeTop + lh + px(8)};
					dc.draw_rounded_rect(lamp, sh(pal::raised()), px(3));
					if (tune && lit[i]) add_rect(rects, lamp.inflate(-inset), c(pal::accent()));
					qtext(std::string(lampNames[i]), lamp, (tune && lit[i]) ? pal::on_badge() : pal::text(), 1.0f,
					      render::text_style::single_line_center);
					lx += badgeW + badgeGap;
				}

				y += lh * 2 + px(18) + px(6);
				if (g.filterWraps) y += lh + px(8) + px(10);
				dc.draw_rect({x0, y, x1, y + 1}, sh(pal::line()));
				y += px(6);

				const int labelW = (std::max)(px(80), dc.measure_text("Volume", render::font_face::code,
				                                                      render::text_style::single_line, 10000)
				                                              .cx +
				                                          px(12));
				qtext("Volume", {x0, y, x0 + labelW, y + px(24)}, pal::text_muted());
				const int barsLeft = x0 + labelW;
				const int stepGap = px(3);
				const int stepW = (std::max)(1, (x1 - barsLeft - stepGap * 14) / 15);
				for (int i = 0; i < 15; ++i)
				{
					const int sx = barsLeft + i * (stepW + stepGap);
					const core::recti stepRect{sx, y + px(2), sx + stepW, y + px(22)};
					dc.draw_rounded_rect(stepRect, sh(pal::raised()), px(2));
					if (tune && i < volume)
					{
						const auto col = i < 5 ? pal::green() : i < 10 ? pal::orange() : pal::red();
						add_rect(rects, stepRect.inflate(-inset), c(col));
					}
				}
			}

			// Register writes grid.
			if (!g.registers.is_empty())
			{
				const auto& r = g.registers;
				int y = r.top + pad;
				qtext("Register writes", {r.left, y, r.right, y + lh}, pal::text_muted(), 1.0f,
				      render::text_style::single_line_center);
				y += lh + px(8);

				std::array<float, lib64::host::sid_register_count> activity{};
				if (frameCount >= 2)
				{
					for (size_t f = 1; f < frameCount; ++f)
					{
						const float age = static_cast<float>(frameCount - 1 - f);
						const float strength = (std::max)(0.0f, 1.0f - age / static_cast<float>(activityFrames));
						for (int reg = 0; reg < lib64::host::sid_register_count; ++reg)
							if (frames[f].regs[static_cast<size_t>(reg)] !=
							    frames[f - 1].regs[static_cast<size_t>(reg)])
								activity[static_cast<size_t>(reg)] = (std::max)(activity[static_cast<size_t>(reg)],
								                                                strength);
					}
				}

				const int x0 = r.left + pad;
				const int x1 = r.right - pad;
				const int cellGap = px(4);
				const int cellW = (std::max)(1, (x1 - x0 - cellGap * (registerColumns - 1)) / registerColumns);
				const int cellH = (std::max)(lh * 2 + px(8),
				                             (r.bottom - pad - y - cellGap * (registerRows - 1)) / registerRows);
				for (int i = 0; i < lib64::host::sid_register_count; ++i)
				{
					const int col = i % registerColumns;
					const int row = i / registerColumns;
					const int cx = x0 + col * (cellW + cellGap);
					const int cy = y + row * (cellH + cellGap);
					const core::recti cell{cx, cy, cx + cellW, cy + cellH};
					dc.draw_rounded_rect(cell, sh(pal::raised()), px(2));
					if (activity[static_cast<size_t>(i)] > 0.0f)
						add_rect(rects, cell.inflate(-inset), c(pal::accent(), activity[static_cast<size_t>(i)]));
					const bool bright = activity[static_cast<size_t>(i)] > 0.55f;
					qtext(std::string(registerNames[i]),
					      {cell.left, cell.top + px(4), cell.right, cell.top + px(4) + lh},
					      bright ? pal::on_badge() : pal::text_muted(), 1.0f, render::text_style::single_line_center);
					qtext(std::format("{:02X}", state.regs[static_cast<size_t>(i)]),
					      {cell.left, cell.top + px(4) + lh, cell.right, cell.bottom - px(4)},
					      bright ? pal::on_badge() : pal::text(), 1.0f, render::text_style::single_line_center);
				}
			}

			if (!rects.empty())
			{
				if (!verts_) verts_ = dc.create_vertices();
				if (verts_)
				{
					verts_->update_rects(rects);
					dc.draw_vertices(verts_);
				}
			}
			for (const auto& t : texts) dc.draw_text(t.text, t.rect, render::font_face::code, t.style, t.col, {});
		}

		bool on_event(const ::ui::control_event& event) override
		{
			return ::ui::dispatch(event, [this](const ::ui::pointer_move_event& e) { hover(part_at(e.loc)); },
			                      [this](const ::ui::pointer_leave_event&) { hover(noPart); },
			                      [this](const ::ui::pointer_down_event& e) { pressed_ = part_at(e.loc); },
			                      [this](const ::ui::pointer_up_event& e)
			{
				const auto part = part_at(e.loc);
				const bool click = part != noPart && part == pressed_;
				pressed_ = noPart;
				if (click) press(part);
			});
		}

		::platform::cursor cursor_at(const core::pointi loc) const override
		{
			return part_at(loc) != noPart ? ::platform::cursor::link : ::platform::cursor::normal;
		}

		static constexpr int noPart = -1;
		static constexpr int previousTune = 1000;
		static constexpr int nextTune = 1001;
		static constexpr int mutePart = 2000;
		static constexpr int soloPart = 3000;

		int part_at(const core::pointi loc) const
		{
			for (const auto& [part, area] : parts_)
				if (area.contains(loc)) return part;
			return noPart;
		}

		core::recti part_bounds(const int part) const
		{
			for (const auto& [id, area] : parts_)
				if (id == part) return area;
			return {};
		}

		void press(const int part)
		{
			const auto tune = retro::playing_sid(path_);
			if (part >= soloPart && part < soloPart + 3)
			{
				const int voice = part - soloPart;
				mix_.solo = mix_.solo == voice ? -1 : voice;
			}
			else if (part >= mutePart && part < mutePart + 3)
			{
				auto& muted = mix_.muted[static_cast<size_t>(part - mutePart)];
				muted = !muted;
			}
			else
			{
				const auto details = tune ? tune->details() : lib64::host::sid_tune_details{};
				int song = part;
				if (part == previousTune) song = details.song > 1 ? details.song - 1 : details.songs;
				if (part == nextTune) song = details.song < details.songs ? details.song + 1 : 1;
				if (song >= 1 && song <= details.songs && song != details.song && chooseSong_) chooseSong_(song);
				return;
			}
			if (tune) tune->mix(mix_);
			invalidate();
		}

		const lib64::host::sid_voice_mix& mix() const { return mix_; }

	private:
		void hover(const int part)
		{
			if (part == hot_) return;
			hot_ = part;
			invalidate();
		}

		std::filesystem::path path_;
		std::function<void(int)> chooseSong_;
		double seconds_{};
		lib64::host::sid_voice_mix mix_;
		int hot_{noPart};
		int pressed_{noPart};
		mutable std::vector<std::pair<int, core::recti>> parts_;
		mutable render::vertices_ptr verts_;
	};

	// The tracker monitor at parity with Diffractor's ui_tracker.cpp: stack panel, adaptive status line,
	// Follow playback + manual wheel scroll, empty-channel omission, responsive cell detail shedding
	// (full -> effect -> instrument -> note), channel headers with VU levels and Mute/Solo icon buttons,
	// smooth-scrolling playhead bar with previous/next patterns faded above and below.
	class TrackerPanel final : public ::ui::control
	{
		static constexpr float silencedAlpha = 0.45f;
		static constexpr std::string_view templateCell = "C-5 01 v64 C20";

		enum class CellDetail
		{
			note,
			instrument,
			effect,
			full
		};

		static std::vector<std::string_view> cell_fields(const std::string_view cell)
		{
			std::vector<std::string_view> fields;
			size_t start = 0;
			while (start < cell.size())
			{
				const auto space = cell.find(' ', start);
				const auto stop = space == std::string_view::npos ? cell.size() : space;
				if (stop > start) fields.push_back(cell.substr(start, stop - start));
				start = stop + 1;
			}
			return fields;
		}

		static bool is_empty_field(const std::string_view field)
		{
			return std::ranges::all_of(field, [](const char ch) { return ch == '.'; });
		}

		static std::string cell_text(const std::string_view cell, const CellDetail detail)
		{
			const auto fields = cell_fields(cell);
			if (fields.empty()) return std::string(cell);
			std::vector<std::string_view> kept;
			const auto take = static_cast<std::ptrdiff_t>((std::min)(size_t{2}, fields.size()));
			switch (detail)
			{
			case CellDetail::note: kept.assign(fields.begin(), fields.begin() + 1); break;
			case CellDetail::instrument: kept.assign(fields.begin(), fields.begin() + take); break;
			case CellDetail::effect:
				kept.assign(fields.begin(), fields.begin() + take);
				if (fields.size() > 2) kept.push_back(fields.back());
				break;
			case CellDetail::full: kept = fields; break;
			}
			std::string result;
			for (const auto f : kept)
			{
				if (!result.empty()) result += ' ';
				result += f;
			}
			return result;
		}

	public:
		explicit TrackerPanel(std::filesystem::path path) : path_(std::move(path))
		{
			traits.local_coordinates = true;
			traits.focus_on_click = false;
		}

		core::sizei measure_content(render::measure_context&, const int widthLimit) const override
		{
			return {widthLimit, 0};
		}

		void position(const double seconds) { seconds_ = seconds; }
		void playing(const bool isPlaying) { playing_ = isPlaying; }

		void paint(render::draw_context& dc, bool) const override
		{
			namespace pal = monitor_palette;
			parts_.clear();
			const core::recti panel(0, 0, bounds.width(), bounds.height());
			::ui::draw_panel_background(dc, panel);
			const render::scoped_clip clip(dc, panel);

			const auto tune = retro::playing_tracker(path_);
			const auto details = tune ? tune->details() : nullptr;
			media::TrackerFrame frame;
			const bool hasFrame = tune && tune->frame_at(seconds_, frame) && frame.pattern;
			if (hasFrame) lastPattern_ = frame.pattern;

			const float alpha = dc.colors.alpha;
			const auto c = [alpha](const core::color32 rgb, const float a = 1.0f)
			{
				return core::color(rgb, alpha * a);
			};
			const auto sh = [alpha](const pal::Shade s, const float a = 1.0f)
			{
				return core::color(s.rgb, alpha * a * s.alpha);
			};

			const int pad = ::core::round(::ui::panel_element::content_padding * dc.scale_factor);
			const int lineH = dc.text_line_height(render::font_face::code);
			const int rowH = lineH + ::core::round(2.0 * dc.scale_factor);
			const int radius = (std::max)(1, ::core::round(3.0 * dc.scale_factor));
			const double charW = (std::max)(1.0, dc.measure_text("0000000000", render::font_face::code,
			                                                     render::text_style::single_line, 100000)
			                                             .cx /
			                                         10.0);
			const int numbersW = ::core::round(charW * 3.5);

			// Non-empty channels, or all channels if none populated.
			std::vector<int> channels;
			const int totalCh = details && !details->channels.empty() ? static_cast<int>(details->channels.size())
			                    : lastPattern_                        ? lastPattern_->channels
			                                                          : 0;
			for (int ch = 0; ch < totalCh; ++ch)
			{
				const bool empty = details && static_cast<size_t>(ch) < details->emptyChannels.size() &&
				                   details->emptyChannels[static_cast<size_t>(ch)];
				if (!empty) channels.push_back(ch);
			}
			if (channels.empty())
				for (int ch = 0; ch < totalCh; ++ch) channels.push_back(ch);
			const int chCount = static_cast<int>(channels.size());

			// Responsive cell detail shedding so all channels fit before introducing channel paging arrows.
			const std::string_view sampleCell = details && !details->cell.empty() ? std::string_view(details->cell)
			                                                                      : templateCell;
			const double availGridW = (std::max)(1.0, static_cast<double>(panel.width() - pad * 2 - numbersW));
			CellDetail detail = CellDetail::full;
			int cellChars = static_cast<int>(sampleCell.size());
			int visibleCh = chCount;
			if (chCount > 0)
			{
				for (const auto d : {CellDetail::full, CellDetail::effect, CellDetail::instrument, CellDetail::note})
				{
					detail = d;
					cellChars = (std::max)(1, static_cast<int>(cell_text(sampleCell, d).size()));
					const int shown = static_cast<int>((availGridW + charW) / ((cellChars + 1) * charW));
					visibleCh = std::clamp(shown, 1, chCount);
					if (shown >= chCount) break;
				}
			}
			visibleChannels_ = visibleCh;
			channelCount_ = chCount;
			firstChannel_ = std::clamp(firstChannel_, 0, (std::max)(0, chCount - visibleCh));

			// Status line: Order/Total · Pattern XX · Row XX · BPM · Speed, plus < > and Follow.
			const int statusH = lineH + ::core::round(4.0 * dc.scale_factor);
			const core::recti statusRect{pad, pad, panel.right - pad, pad + statusH};
			int rightEdge = statusRect.right;
			const auto badge = [&](const std::string_view label, const core::recti r, const bool lit,
			                       const render::font_face face, const int partId)
			{
				parts_.emplace_back(partId, r);
				const bool hot = hot_ == partId;
				dc.draw_rounded_rect(r, lit ? c(pal::accent()) : sh(pal::raised(), hot ? 1.8f : 1.0f), radius);
				dc.draw_text(label, r, face, render::text_style::single_line_center,
				             c(lit ? pal::on_badge() : pal::text_muted()), {});
			};

			const int followW =
				dc.measure_text("Follow", render::font_face::dialog, render::text_style::single_line, 10000).cx +
				dc.padding2 * 2;
			if (rightEdge - followW > statusRect.left + dc.padding2)
			{
				const core::recti followRect{rightEdge - followW, statusRect.top, rightEdge, statusRect.bottom};
				badge("Follow", followRect, follow_, render::font_face::dialog, followPart);
				rightEdge = followRect.left - dc.padding1;
			}
			if (visibleCh < chCount)
			{
				const int arrowW = statusH;
				const core::recti nextR{rightEdge - arrowW, statusRect.top, rightEdge, statusRect.bottom};
				const core::recti prevR{nextR.left - dc.padding1 - arrowW, statusRect.top, nextR.left - dc.padding1,
				                        statusRect.bottom};
				badge("<", prevR, false, render::font_face::code, prevChannelsPart);
				badge(">", nextR, false, render::font_face::code, nextChannelsPart);
				rightEdge = prevR.left - dc.padding1;
			}

			std::string statusText;
			if (details && hasFrame)
			{
				const int orders = (std::max)(1, details->orders);
				const std::array<std::string, 5> parts = {
					std::format("{:02X}/{:02X}", frame.order, orders - 1),
					std::format("Pattern {:02X}", frame.pattern->index),
					std::format("Row {:02X}", frame.row),
					std::format("{:.0f} BPM", frame.tempo),
					std::format("Speed {}", frame.speed),
				};
				std::array<bool, 5> keep{true, true, true, true, true};
				const auto join = [&]
				{
					std::string out;
					for (size_t i = 0; i < parts.size(); ++i)
					{
						if (!keep[i]) continue;
						if (!out.empty()) out += "  \xC2\xB7  ";
						out += parts[i];
					}
					return out;
				};
				const int textRoom = rightEdge - dc.padding2 - statusRect.left;
				statusText = join();
				for (const int drop : {4, 0, 3})
				{
					if (dc.measure_text(statusText, render::font_face::code, render::text_style::single_line, 100000)
					        .cx <= textRoom)
						break;
					keep[static_cast<size_t>(drop)] = false;
					statusText = join();
				}
			}
			else if (details)
			{
				statusText = std::format("{} orders  \xC2\xB7  {} patterns  \xC2\xB7  {} channels", details->orders,
				                         details->patterns, chCount);
			}
			else statusText = "Loading...";

			dc.draw_text(statusText, {statusRect.left, statusRect.top, rightEdge - dc.padding2, statusRect.bottom},
			             render::font_face::code, render::text_style::single_line, c(pal::text()), {});

			if (chCount == 0) return;

			// Centred table geometry.
			const double colW = (cellChars + 1) * charW;
			const int tableW = numbersW + ::core::round(visibleCh * colW - charW);
			const int gridLeftX = (std::max)(pad, (panel.width() - tableW) / 2);
			const int colsLeft = gridLeftX + numbersW;
			const int bandPad = (std::min)(dc.padding2, gridLeftX - pad);
			const int toggleH = (std::max)(lineH, dc.icon_cxy);
			const int headerTop = statusRect.bottom + dc.padding2;
			const int headerH = lineH + dc.padding1 + toggleH + dc.padding1;
			const int gridTop = headerTop + headerH;
			const int gridBottom = panel.bottom - pad;
			if (gridBottom <= gridTop + rowH) return;
			const core::recti gridRect{gridLeftX, gridTop, gridLeftX + tableW, gridBottom};
			gridArea_ = {panel.left, headerTop, panel.right, gridBottom};

			const auto mix = tune ? tune->mix() : media::TrackerMix{};
			const auto silentAlpha = [&mix](const int ch)
			{
				return mix.is_silent(ch) ? silencedAlpha : 1.0f;
			};

			// Vertical dividers between channels.
			for (int i = 1; i < visibleCh; ++i)
			{
				const int x = colsLeft + ::core::round(i * colW - charW * 0.5);
				dc.draw_rect({x, headerTop, x + 1, gridBottom}, sh(pal::line()));
			}

			// Channel headers: number over green VU level meter + Mute & Solo icon toggles.
			for (int i = 0; i < visibleCh; ++i)
			{
				const int ch = channels[static_cast<size_t>(firstChannel_) + static_cast<size_t>(i)];
				const float a = silentAlpha(ch);
				const int x = colsLeft + ::core::round(i * colW);
				const int w = (std::max)(4, ::core::round(cellChars * charW));
				const core::recti levelRect{x, headerTop, x + w, headerTop + lineH};
				const float level = hasFrame && static_cast<size_t>(ch) < frame.levels.size()
				                        ? std::clamp(frame.levels[static_cast<size_t>(ch)], 0.0f, 1.0f)
				                        : 0.0f;
				dc.draw_rounded_rect(levelRect, sh(pal::raised(), a * 0.6f), radius);
				if (level > 0.0f)
				{
					core::recti lit = levelRect;
					lit.right = lit.left + ::core::round(lit.width() * level);
					dc.draw_rounded_rect(lit, c(pal::green(), a * 0.75f), radius);
				}
				dc.draw_text(std::to_string(ch + 1), levelRect, render::font_face::code,
				             render::text_style::single_line_center, c(pal::text(), a), {});

				const int btnGap = (std::max)(2, dc.padding1 / 2);
				const int btnW = (std::max)(1, (w - btnGap) / 2);
				const int btnTop = levelRect.bottom + dc.padding1;
				const core::recti muteR{x, btnTop, x + btnW, btnTop + toggleH};
				const core::recti soloR{x + btnW + btnGap, btnTop, x + w, btnTop + toggleH};
				const bool muted = static_cast<size_t>(ch) < mix.muted.size() && mix.muted[static_cast<size_t>(ch)];
				const bool solo = mix.solo == ch;
				parts_.emplace_back(mutePart + ch, muteR);
				parts_.emplace_back(soloPart + ch, soloR);
				const auto iconToggle =
					[&](const core::recti r, const icon_index ic, const bool on, const core::color32 col, const int pid)
				{
					dc.draw_rounded_rect(r, on ? c(col) : sh(pal::raised(), hot_ == pid ? 1.8f : 1.0f), radius);
					::ui::draw_icon(dc, ic, r, c(on ? pal::on_badge() : pal::text_muted()), {});
				};
				iconToggle(muteR, icon_index::mute, muted, pal::red(), mutePart + ch);
				iconToggle(soloR, icon_index::headphones, solo, pal::orange(), soloPart + ch);
			}

			// Pattern rows.
			const auto pattern = lastPattern_;
			const int rows = pattern ? pattern->rows : 0;
			const int visibleRows = (std::max)(1, gridRect.height() / rowH);
			rowsVisible_ = visibleRows;
			const int playingRow = hasFrame ? frame.row : -1;
			const int topRow = follow_ && playingRow >= 0 ? playingRow - visibleRows / 2 : manualTopRow_;
			if (follow_ && playingRow >= 0) manualTopRow_ = topRow;
			const bool following = follow_ && playingRow >= 0;
			const double glide = following && playing_ ? frame.rowProgress - 0.5 : 0.0;
			const int glidePx = ::core::round(glide * rowH);

			struct ShownRow
			{
				const media::TrackerPattern* source = nullptr;
				int row = 0;
				bool lit = false;
				bool faint = false;
				core::recti rect;
			};
			std::vector<ShownRow> shown;
			for (int i = -1; i <= visibleRows; ++i)
			{
				const int r = topRow + i;
				const int rTop = gridRect.top + i * rowH - glidePx;
				const core::recti rRect{gridRect.left, rTop, gridRect.right, rTop + rowH};
				if (r >= 0 && r < rows) shown.push_back({pattern.get(), r, r == playingRow, false, rRect});
				else if (following && r < 0 && frame.previousPattern && frame.previousRow + 1 + r >= 0)
					shown.push_back({frame.previousPattern.get(), frame.previousRow + 1 + r, false, true, rRect});
				else if (following && r >= rows && frame.nextPattern && r - rows < frame.nextPattern->rows)
					shown.push_back({frame.nextPattern.get(), r - rows, false, true, rRect});
			}

			const render::scoped_clip gridClip(dc, gridRect.inflate(bandPad, 0));
			for (const auto& sr : shown)
			{
				const auto band = sr.rect.inflate(bandPad, 0);
				const float faint = sr.faint ? 0.5f : 1.0f;
				if (sr.lit && !following) dc.draw_rect(band, c(pal::accent(), 0.35f));
				else if (sr.row % 4 == 0) dc.draw_rect(band, sh(pal::line(), 0.6f * faint));
				if (sr.row == 0 && following)
					dc.draw_rect({band.left, band.top, band.right, band.top + 1}, sh(pal::line(), 2.0f));
			}
			if (following)
			{
				const int barTop = gridRect.top + (playingRow - topRow) * rowH;
				dc.draw_rect(core::recti{gridRect.left, barTop, gridRect.right, barTop + rowH}.inflate(bandPad, 0),
				             c(pal::accent(), ::ui::style::is_light() ? 0.25f : 0.55f));
			}

			for (const auto& sr : shown)
			{
				const float faint = sr.faint ? 0.5f : 1.0f;
				dc.draw_text(std::format("{:02X}", sr.row), {sr.rect.left, sr.rect.top, colsLeft, sr.rect.bottom},
				             render::font_face::code, render::text_style::single_line,
				             c(sr.lit ? pal::text() : pal::text_faint(), faint), {});
				std::string line;
				std::vector<render::text_highlight_t> spans;
				for (int v = 0; v < visibleCh; ++v)
				{
					const int ch = channels[static_cast<size_t>(firstChannel_) + static_cast<size_t>(v)];
					if (v > 0) line += ' ';
					const size_t start = line.size();
					const size_t idx = static_cast<size_t>(sr.row) * static_cast<size_t>(sr.source->channels) +
					                   static_cast<size_t>(ch);
					std::string text = ch < sr.source->channels && idx < sr.source->cells.size()
					                       ? cell_text(sr.source->cells[idx].text, detail)
					                       : std::string{};
					text.resize(static_cast<size_t>(cellChars), ' ');
					line += text;

					const float a = silentAlpha(ch) * faint;
					const auto fields = cell_fields(text);
					size_t fieldStart = start;
					for (size_t f = 0; f < fields.size(); ++f)
					{
						const auto& fld = fields[f];
						const size_t at = line.find(fld, fieldStart);
						if (at == std::string::npos) break;
						core::color32 col = pal::text();
						float fa = a;
						if (is_empty_field(fld))
						{
							col = pal::text_faint();
							fa *= 0.6f;
						}
						else if (f == 1) col = pal::accent_light();
						else if (f > 1 && f + 1 == fields.size()) col = pal::orange();
						else if (f > 1) col = pal::green();
						spans.push_back(
							{static_cast<std::uint32_t>(at), static_cast<std::uint32_t>(fld.size()), c(col, fa)});
						fieldStart = at + fld.size();
					}
				}
				dc.draw_text(line, spans, {colsLeft, sr.rect.top, sr.rect.right, sr.rect.bottom},
				             render::font_face::code, render::text_style::single_line, c(pal::text(), faint), {});
			}

			if (!follow_ && chCount > 0 && (playingRow < topRow || playingRow >= topRow + visibleRows))
			{
				const auto table = gridRect.inflate(bandPad, 0);
				dc.draw_rect({table.left, table.bottom - 2, table.right, table.bottom}, c(pal::accent(), 0.6f));
			}
		}

		bool on_event(const ::ui::control_event& event) override
		{
			return ::ui::dispatch(event, [this](const ::ui::pointer_move_event& e) { hover(part_at(e.loc)); },
			                      [this](const ::ui::pointer_leave_event&) { hover(noPart); },
			                      [this](const ::ui::pointer_down_event& e) { pressed_ = part_at(e.loc); },
			                      [this](const ::ui::pointer_up_event& e)
			{
				const auto part = part_at(e.loc);
				const bool click = part != noPart && part == pressed_;
				pressed_ = noPart;
				if (!click) return;
				if (part == followPart)
				{
					follow_ = !follow_;
					invalidate();
					return;
				}
				if (part == prevChannelsPart || part == nextChannelsPart)
				{
					const int step = (std::max)(1, visibleChannels_);
					firstChannel_ = std::clamp(firstChannel_ + (part == nextChannelsPart ? step : -step), 0,
					                           (std::max)(0, channelCount_ - visibleChannels_));
					invalidate();
					return;
				}
				const auto tune = retro::playing_tracker(path_);
				if (!tune) return;
				auto mix = tune->mix();
				if (part >= soloPart) mix.solo = mix.solo == part - soloPart ? -1 : part - soloPart;
				else if (part >= mutePart)
				{
					const auto channel = static_cast<size_t>(part - mutePart);
					if (mix.muted.size() <= channel) mix.muted.resize(channel + 1);
					mix.muted[channel] = !mix.muted[channel];
				}
				tune->mix(mix);
				invalidate();
			});
		}

		bool wheel(const core::pointi loc, const core::pointi offset, const int delta) override
		{
			const core::recti area = gridArea_.offset(bounds.top_left() + offset);
			if (!area.contains(loc)) return false;
			if (delta == 0 || !lastPattern_) return true;
			const int rows = static_cast<int>(std::lround(-delta / 40.0));
			const int steps = rows != 0 ? rows : (delta > 0 ? -1 : 1);
			const int half = rowsVisible_ / 2;
			follow_ = false;
			manualTopRow_ = std::clamp(manualTopRow_ + steps, -half, (std::max)(-half, lastPattern_->rows - 1 - half));
			invalidate();
			return true;
		}

		::platform::cursor cursor_at(const core::pointi loc) const override
		{
			return part_at(loc) != noPart ? ::platform::cursor::link : ::platform::cursor::normal;
		}

		static constexpr int noPart = -1;
		static constexpr int followPart = 1;
		static constexpr int prevChannelsPart = 2;
		static constexpr int nextChannelsPart = 3;
		static constexpr int mutePart = 1000;
		static constexpr int soloPart = 100000;

		int part_at(const core::pointi loc) const
		{
			for (const auto& [part, area] : parts_)
				if (area.contains(loc)) return part;
			return noPart;
		}

	private:
		void hover(const int part)
		{
			if (part == hot_) return;
			hot_ = part;
			invalidate();
		}

		std::filesystem::path path_;
		double seconds_{};
		bool playing_{};
		bool follow_{true};
		mutable int firstChannel_{};
		mutable int visibleChannels_{};
		mutable int channelCount_{};
		mutable int manualTopRow_{};
		mutable int rowsVisible_{};
		mutable core::recti gridArea_;
		mutable std::shared_ptr<const media::TrackerPattern> lastPattern_;
		int hot_{noPart};
		int pressed_{noPart};
		mutable std::vector<std::pair<int, core::recti>> parts_;
	};

	RetroView::RetroView(::ui::frame& frame, Events events) : events_(std::move(events)), frame_(frame)
	{
	}

	RetroView::~RetroView()
	{
		// The machine's thread is joined as it goes, before anything it calls back into.
		machine_.reset();
	}

	bool RetroView::in_place() const
	{
		// Until what it shows is read, the file's icon shows.
		return root_ && (preview_ == retro::Preview::commodore || preview_ == retro::Preview::document);
	}

	bool RetroView::tune() const
	{
		return preview_ == retro::Preview::sid || preview_ == retro::Preview::tracker;
	}

	void RetroView::show(const std::filesystem::path& path, const files::ItemKind kind)
	{
		const auto preview = retro::preview_of(path, kind);
		if (preview == preview_ && paths::equal(path, path_)) return;
		clear();
		if (preview == retro::Preview::none) return;
		path_ = path;
		preview_ = preview;
		if (tune())
		{
			retro::show_tune(path, 0);
			build();
			return;
		}
		load();
	}

	void RetroView::clear()
	{
		const bool wasRunning = machine_ != nullptr;
		if (machine_)
		{
			keyboard_.release_all(*machine_);
			machine_->stop();
		}
		machine_.reset();
		if (tune()) retro::forget_tune();
		++generation_;
		path_.clear();
		preview_ = retro::Preview::none;
		content_.reset();
		root_.reset();
		listing_ = nullptr;
		sid_ = nullptr;
		tracker_ = nullptr;
		document_ = nullptr;
		machineView_ = nullptr;
		portButton_ = nullptr;
		failedText_ = nullptr;
		laidOut_ = false;
		seconds_ = 0.0;
		playing_ = false;
		if (wasRunning && events_.machineChanged) events_.machineChanged();
	}

	void RetroView::load()
	{
		const auto generation = ++generation_;
		const auto preview = preview_;
		// Made here, on the UI thread, and called there once the worker has read the file: nothing once the view has
		// gone, or shows something else.
		auto deliver = scope_.guard([this, generation](std::shared_ptr<const Loaded> content)
		{
			if (generation == generation_) loaded(std::move(content));
		});
		work::queue(work::Queue::image, [deliver, path = path_, preview]
		{
			auto content = std::make_shared<Loaded>();
			try
			{
				const bool commodore = preview == retro::Preview::commodore;
				const auto head = ::platform::blob_head_from_file(desktop::file_path(path), commodore
				                                                                                ? maximumCommodoreBytes
				                                                                                : maximumDocumentBytes);
				const std::span<const std::uint8_t> bytes(head.data(), head.size());
				if (commodore)
				{
					if (auto listing = lib64::list_media(bytes))
					{
						content->listing = std::move(*listing);
						content->listed = true;
					}
					const auto kind = lib64::identify(bytes);
					content->disk = kind == lib64::media_kind::disk;
					content->cartridge = kind == lib64::media_kind::cartridge;
				}
				else
				{
					content->text = as_text(bytes);
					if (!content->text) content->bytes.assign(bytes.begin(), bytes.end());
				}
			}
			catch (const std::exception& e)
			{
				::core::log("RetroView::load", e.what());
			}
			::platform::run_ui(
				[deliver = std::move(deliver), content = std::shared_ptr<const Loaded>(std::move(content))]() mutable
			{ deliver(std::move(content)); });
		});
	}

	void RetroView::loaded(std::shared_ptr<const Loaded> content)
	{
		content_ = std::move(content);
		build();
	}

	void RetroView::build()
	{
		root_.reset();
		listing_ = nullptr;
		sid_ = nullptr;
		tracker_ = nullptr;
		document_ = nullptr;
		machineView_ = nullptr;
		portButton_ = nullptr;
		failedText_ = nullptr;
		laidOut_ = false;
		switch (preview_)
		{
		case retro::Preview::commodore:
		{
			if (machine_)
			{
				auto back = ::ui::push_button(icon_index::back, "Back", scope_.guard([this] { stop_machine(); }));
				auto portButton = ::ui::push_button(std::format("Joystick port {}", machine_->joystick_port()),
				                                    scope_.guard([this]
				{
					if (machine_) port(machine_->joystick_port() == 1 ? 2 : 1);
				}));
				auto failedText = ::ui::label(startFailed);
				failedText->is_visible(machineStatus_ == lib64::host::session::status::failed);
				portButton_ = portButton.get();
				failedText_ = failedText.get();
				auto machineView = std::make_unique<MachineLayout>(std::move(back), std::move(portButton),
				                                                   ::ui::label(keysHelp), std::move(failedText));
				machineView_ = machineView.get();
				root_ = std::move(machineView);
			}
			else if (content_ && content_->listed)
			{
				auto start = scope_.guard([this](const size_t row) { start_machine(row); });
				if (content_->cartridge)
				{
					const auto title = !content_->listing.title.empty() ? content_->listing.title
					                                                    : desktop::utf8(path_.stem().wstring());
					const bool runs = content_->listing.rows.size() == 1 && content_->listing.rows.front().runs;
					root_ = std::make_unique<CartridgeControl>(title, runs, std::move(start));
				}
				else
				{
					auto listing = std::make_unique<ListingControl>(content_->listing, content_->disk,
					                                                std::move(start));
					listing_ = listing.get();
					root_ = std::move(listing);
				}
			}
			else if (content_) root_ = ::ui::label("This file could not be listed.");
			break;
		}
		case retro::Preview::sid:
		{
			auto sid = std::make_unique<SidPanel>(path_, scope_.guard([this](const int song) { choose_song(song); }));
			sid_ = sid.get();
			root_ = std::move(sid);
			break;
		}
		case retro::Preview::tracker:
		{
			auto tracker = std::make_unique<TrackerPanel>(path_);
			tracker_ = tracker.get();
			root_ = std::move(tracker);
			break;
		}
		case retro::Preview::document:
		{
			if (!content_) break;
			if (content_->text)
			{
				auto extension = desktop::utf8(paths::lowercase_extension(path_));
				if (!extension.empty() && extension.front() == '.') extension.erase(0, 1);
				const auto language = ::ui::syntax::language_from_extension(extension);
				if (extension == "csv")
				{
					auto view = std::make_unique<DocumentView<::ui::csv_view>>();
					view->show(*content_->text, {});
					document_ = view.get();
					root_ = std::move(view);
				}
				else if (language == ::ui::syntax::language::markdown)
				{
					auto view = std::make_unique<DocumentView<::ui::markdown_view>>();
					view->show(*content_->text, ::ui::syntax::for_language(language));
					document_ = view.get();
					root_ = std::move(view);
				}
				else
				{
					auto view = std::make_unique<DocumentView<::ui::read_only_doc_view>>();
					view->show(*content_->text, ::ui::syntax::for_language(language));
					document_ = view.get();
					root_ = std::move(view);
				}
			}
			else
			{
				auto view = std::make_unique<HexView>();
				view->show(content_->bytes);
				document_ = view.get();
				root_ = std::move(view);
			}
			break;
		}
		case retro::Preview::none: break;
		}
		if (events_.invalidate) events_.invalidate();
	}

	void RetroView::layout(render::measure_context& mc, const app::recti bounds)
	{
		if (!root_) return;
		if (laidOut_ && bounds == bounds_) return;
		bounds_ = bounds;
		laidOut_ = true;
		root_->layout(mc, static_cast<core::recti>(bounds));
	}

	void RetroView::render(render::draw_context& dc) const
	{
		if (!root_ || bounds_.is_empty()) return;
		if (sid_) sid_->position(position());
		if (tracker_)
		{
			tracker_->position(position());
			tracker_->playing(playing_);
		}
		root_->render(dc, {});
	}

	void RetroView::visit(core::function_ref<void(::ui::element&, core::pointi)> visit) const
	{
		if (root_) visit(*root_, {});
	}

	void RetroView::playback(const double seconds, const bool playing)
	{
		if (seconds != seconds_ || playing != playing_) positionAt_ = std::chrono::steady_clock::now();
		seconds_ = seconds;
		playing_ = playing;
	}

	double RetroView::position() const
	{
		if (!playing_) return seconds_;
		// The player says where it is ten times a second; the monitors move between.
		const auto since = std::chrono::duration<double>(std::chrono::steady_clock::now() - positionAt_).count();
		return seconds_ + std::clamp(since, 0.0, 0.25);
	}

	void RetroView::tick()
	{
		if (machine_)
		{
			keyboard_.sync(*machine_);
			const auto status = machine_->state();
			if (status != machineStatus_)
			{
				machineStatus_ = status;
				if (failedText_) failedText_->is_visible(status == lib64::host::session::status::failed);
				if (events_.invalidate) events_.invalidate();
			}
		}
		if (playing_)
		{
			if (sid_) sid_->invalidate();
			if (tracker_) tracker_->invalidate();
		}
	}

	bool RetroView::machine_running() const
	{
		return machine_ && machine_->state() != lib64::host::session::status::failed &&
		       machine_->state() != lib64::host::session::status::stopped;
	}

	void RetroView::start_machine(const size_t row)
	{
		if (preview_ != retro::Preview::commodore || !content_ || machine_) return;
		if (row >= content_->listing.rows.size() || !content_->listing.rows[row].runs) return;
		machineStatus_ = lib64::host::session::status::starting;
		pictureNumber_ = 0;
		keyboard_ = {};
		machine_ = std::make_shared<lib64::host::session>(desktop::file_path(path_), content_->listing.rows[row].name);
		machine_->volume(events_.volume ? events_.volume() : 1.0);
		build();
		// Each picture is shown as the machine makes it, on the UI thread, a request at a time: none once the view or
		// the machine has gone.
		const std::weak_ptr machine = machine_;
		auto pending = std::make_shared<std::atomic_bool>(false);
		auto show = scope_.guard([this, machine, pending]
		{
			pending->store(false);
			if (!machine.expired() && machine.lock() == machine_) present_picture();
		});
		machine_->start(events_.audioDevice ? events_.audioDevice() : std::string{}, [show, pending]
		{
			if (!pending->exchange(true)) ::platform::run_ui(show);
		});
		frame_.focus();
		if (events_.machineChanged) events_.machineChanged();
	}

	void RetroView::present_picture()
	{
		if (!machine_ || !machineView_) return;
		std::uint64_t number = 0;
		const auto picture = machine_->frame(number);
		if (!picture || number == pictureNumber_) return;
		pictureNumber_ = number;
		machineView_->picture()->present(picture, frame_);
	}

	bool RetroView::stop_machine()
	{
		if (!machine_) return false;
		keyboard_.release_all(*machine_);
		machine_->stop();
		machine_.reset();
		build();
		if (events_.machineChanged) events_.machineChanged();
		return true;
	}

	void RetroView::choose_song(const int song)
	{
		if (preview_ != retro::Preview::sid) return;
		// The tune chosen is the one every stream the player opens of the file now plays.
		retro::show_tune(path_, song);
		if (events_.chooseSong) events_.chooseSong(song);
	}

	void RetroView::port(const int port)
	{
		if (!machine_) return;
		keyboard_.release_all(*machine_);
		machine_->joystick_port(port);
		if (portButton_) portButton_->text(std::format("Joystick port {}", machine_->joystick_port()));
		if (events_.invalidate) events_.invalidate();
	}

	bool RetroView::machine_key(const ::platform::key key, const ::platform::key_state keys)
	{
		if (!machine_ || keys.alt) return false;
		// A machine that could not start has nothing to type into; the keys are the application's again.
		if (machine_->state() == lib64::host::session::status::failed) return false;
		return keyboard_.press(*machine_, key, keys.repeat);
	}

	bool RetroView::claims_key(const ::platform::key key, const ::platform::key_state keys) const
	{
		if (!document_ || !document_->is_focused() || !keys.primary() || keys.alt) return false;
		return key == ::platform::key::c || key == ::platform::key::a || key == ::platform::key::insert;
	}

	namespace
	{
		std::string tracker_note_name(const int note)
		{
			static constexpr std::array<std::string_view, 12> names{"C-", "C#", "D-", "D#", "E-", "F-",
			                                                        "F#", "G-", "G#", "A-", "A#", "B-"};
			if (note < 1 || note > media::trackerHighestNote) return {};
			return std::format("{}{}", names[static_cast<size_t>(note - 1) % names.size()], (note - 1) / 12);
		}

		std::string tracker_note_range(const media::TrackerBankUse& use)
		{
			if (use.notes == 0) return {};
			if (use.lowest == use.highest) return tracker_note_name(use.lowest);
			return std::format("{}\xE2\x80\x93{}", tracker_note_name(use.lowest), tracker_note_name(use.highest));
		}
	}

	::ui::element_ptr RetroView::make_tracker_bank_panel(const std::filesystem::path& path)
	{
		const auto tune = retro::playing_tracker(path);
		const auto details = tune ? tune->details() : nullptr;
		if (!details || (details->samples.empty() && details->instruments.empty())) return {};

		auto panel = std::make_unique<::ui::panel_element>(::ui::flex_item::stretch);
		panel->flex_container.direction = ::ui::flex_direction::column;
		panel->flex_container.wrap = ::ui::flex_wrap::no_wrap;
		panel->flex_container.align_items = ::ui::flex_align::stretch;
		panel->flex_container.gap = {0, 4};

		const auto code = [](const std::string_view value, const render::text_style style)
		{
			return std::make_unique<::ui::text_element>(value, render::font_face::code, style,
			                                            ::ui::element_style::none);
		};

		const auto addBank = [&](const std::string_view title, const std::vector<std::string>& names,
		                         const std::vector<media::TrackerBankUse>& use)
		{
			if (names.empty()) return;
			const bool withUse = use.size() == names.size();
			auto table = std::make_unique<::ui::table_element>(::ui::flex_item::stretch);
			table->no_shrink_col[0] = true;
			std::vector<::ui::table_heading> headings = {{"#", true, true, true}, {"Name", true, true, false}};
			if (withUse)
			{
				for (const int col : {2, 3, 4}) table->no_shrink_col[static_cast<size_t>(col)] = true;
				headings.push_back({"Notes", true, false, true});
				headings.push_back({"Range", true, true, true});
				headings.push_back({"Channels", true, false, true});
			}
			table->headings(std::move(headings));

			for (size_t i = 0; i < names.size(); ++i)
			{
				std::vector<::ui::element_ptr> cells;
				cells.reserve(withUse ? 5u : 2u);
				cells.push_back(code(std::format("{:02X}", i + 1), render::text_style::single_line));
				cells.push_back(code(names[i].empty() ? std::string_view("-") : std::string_view(names[i]),
				                     render::text_style::single_line));
				std::vector<::ui::table_sort_key> keys = {::ui::table_sort_key(static_cast<std::int64_t>(i + 1)),
				                                          names[i].empty() ? ::ui::table_sort_key{}
				                                                           : ::ui::table_sort_key(names[i])};
				if (withUse)
				{
					const auto& u = use[i];
					const auto count = [](const int n)
					{
						return n > 0 ? std::to_string(n) : std::string{};
					};
					const auto key = [](const int n)
					{
						return n > 0 ? ::ui::table_sort_key(static_cast<std::int64_t>(n)) : ::ui::table_sort_key{};
					};
					cells.push_back(code(count(u.notes), render::text_style::single_line_far));
					cells.push_back(code(tracker_note_range(u), render::text_style::single_line_far));
					cells.push_back(code(count(u.channels), render::text_style::single_line_far));
					keys.push_back(key(u.notes));
					keys.push_back(key(u.notes > 0 ? u.lowest : 0));
					keys.push_back(key(u.channels));
				}
				table->add_row(std::move(cells), std::move(keys));
			}

			panel->add(std::make_unique<::ui::text_element>(title, render::font_face::title,
			                                                render::text_style::single_line, ::ui::flex_item::stretch));
			panel->add(std::move(table));
		};

		addBank("Samples", details->samples, details->sampleUse);
		addBank("Instruments", details->instruments, details->instrumentUse);
		return panel;
	}
}
