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
#include <libdesktop/ui/syntax.h>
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
			back_(std::move(back)), port_(std::move(port)), hint_(std::move(hint)), failed_(std::move(failed))
		{
			_children = {make_picture(true), back_, port_, hint_, failed_};
		}

		// Where the machine's pictures are presented. A pane resized from a whole multiple to a smooth scale, or back,
		// makes another, so it is asked for each picture.
		const std::shared_ptr<::ui::surface_element>& picture() const { return picture_; }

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
		static core::sizei size(render::measure_context& mc, const ::ui::element_ptr& item, const int limit = 100000)
		{
			const auto porch = item->porch() * mc.scale_factor;
			const auto extent = item->measure(mc, (std::max)(0, limit - porch.cx * 2));
			return {extent.cx + porch.cx * 2, extent.cy + porch.cy * 2};
		}

		static void place(render::measure_context& mc, const ::ui::element_ptr& item, const core::recti area)
		{
			const auto porch = item->porch() * mc.scale_factor;
			item->layout(mc, area.inflate(-porch.cx, -porch.cy));
		}

		std::shared_ptr<::ui::surface_element> make_picture(const bool whole)
		{
			::ui::surface_element::style look;
			look.whole_multiples = whole;
			look.sampler = whole ? render::texture_sampler::point : render::texture_sampler::bilinear;
			auto next = std::make_shared<::ui::surface_element>(look);
			// The newest picture carries over, so a pane resized shows it at once rather than black.
			if (picture_ && picture_->picture()) next->present(picture_->picture(), nullptr);
			picture_ = next;
			whole_ = whole;
			return next;
		}

		std::shared_ptr<::ui::surface_element> picture_;
		::ui::element_ptr back_;
		::ui::element_ptr port_;
		::ui::element_ptr hint_;
		::ui::element_ptr failed_;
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

		void on_placed(render::measure_context& mc) override { arrange(mc); }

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

		void on_pointer_move(const ::platform::pointer_event& e) override { hover(part_at(e.loc)); }
		void on_pointer_leave(const ::platform::pointer_event&) override { hover(noPart); }

		void on_pointer_down(const ::platform::pointer_event& e) override
		{
			tracked_ = part_at(e.loc);
			pressed_ = tracked_ != noPart;
			hover(tracked_);
		}

		void on_pointer_up(const ::platform::pointer_event& e) override
		{
			const auto part = part_at(e.loc);
			const bool click = part != noPart && part == tracked_;
			tracked_ = noPart;
			pressed_ = false;
			invalidate();
			if (!click) return;
			const auto row = part == startPart ? startRow_ : part;
			if (row >= 0 && run_) run_(static_cast<size_t>(row));
		}

		void on_capture_lost() override
		{
			tracked_ = noPart;
			pressed_ = false;
			invalidate();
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

	// The SID monitor, after Diffractor's: the tune's details and its other tunes, then each voice - its waveform, note,
	// pitch and envelope, its gate, and its mute and solo - the chip's output, its filter and volume, and the registers
	// the tune writes, faded as they go untouched. What does not fit the pane's height is left out from the bottom.
	class SidPanel final : public ::ui::control
	{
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

		void position(const double seconds) { seconds_ = seconds; }

		void paint(render::draw_context& dc, bool) const override
		{
			parts_.clear();
			const auto tune = retro::playing_sid(path_);
			const auto ink = role(theme::Role::windowText);
			const auto quiet = role(theme::Role::grayText);
			const auto accent = role(theme::Role::highlight);
			const int width = bounds.width();
			const int height = bounds.height();
			const int pad = dc.padding2 * 2;
			const int line = dc.text_line_height(render::font_face::dialog);
			const int titleLine = dc.text_line_height(render::font_face::title);
			int y = pad;

			const auto details = tune ? tune->details() : lib64::host::sid_tune_details{};
			const bool known = tune && !details.title.empty();
			const auto title = known ? details.title : desktop::utf8(path_.filename().wstring());
			text(dc, title, {pad, y, width - pad, y + titleLine}, render::font_face::title, ink);
			y += titleLine;
			if (known)
			{
				auto by = details.author;
				if (!details.released.empty()) by += by.empty() ? details.released : " \u00b7 " + details.released;
				text(dc, by, {pad, y, width - pad, y + line}, render::font_face::dialog, quiet);
				y += line;
				text(dc,
				     std::format("{} \u00b7 {}", lib64::host::sid_chip_name(details.chip_8580),
				                 details.ntsc ? "NTSC" : "PAL"),
				     {pad, y, width - pad, y + line}, render::font_face::dialog, quiet);
				y += line;
			}
			else
			{
				text(dc, tune ? "Reading the tune..." : "Finding how long the tune lasts...",
				     {pad, y, width - pad, y + line}, render::font_face::dialog, quiet);
				y += line;
			}
			y += dc.padding2;

			// The file's tunes: a chip for each, or the arrows either side of a counter where there are too many.
			const int songs = known ? details.songs : 0;
			if (songs > 1)
			{
				const auto label = std::format("Tune {} of {}", details.song, songs);
				const int labelWidth = text_width(dc, label);
				const int chipHeight = line + dc.padding1 * 2;
				text(dc, label, {pad, y, pad + labelWidth, y + chipHeight}, render::font_face::dialog, ink);
				int x = pad + labelWidth + dc.padding2 * 2;
				const int chipWidth = text_width(dc, std::to_string(songs)) + dc.padding2 * 2;
				const bool chips = x + songs * (chipWidth + dc.padding1) <= width - pad;
				if (chips)
					for (int song = 1; song <= songs; ++song)
					{
						const core::recti chip{x, y, x + chipWidth, y + chipHeight};
						add(dc, chip, song, std::to_string(song), song == details.song);
						x += chipWidth + dc.padding1;
					}
				else
				{
					const int arrow = chipHeight + dc.padding2;
					add(dc, {x, y, x + arrow, y + chipHeight}, previousTune, "\u2039", false);
					add(dc, {x + arrow + dc.padding1, y, x + arrow * 2 + dc.padding1, y + chipHeight}, nextTune,
					    "\u203a", false);
				}
				y += chipHeight + dc.padding2;
			}

			if (!tune) return;
			lib64::host::sid_frame_state now;
			const bool playing = tune->frame_at(seconds_, now);

			// The voices.
			const int rowHeight = line + dc.padding1 * 2;
			const int voices = rowHeight * 3 + dc.padding2 * 2;
			if (y + voices > height) return;
			card(dc, {pad / 2, y, width - pad / 2, y + voices});
			int rowTop = y + dc.padding2;
			const int nameWidth = text_width(dc, "Voice 3") + dc.padding2;
			const int waveWidth = text_width(dc, "SAW+PULSE") + dc.padding2;
			const int noteWidth = text_width(dc, "C#8") + dc.padding2;
			const int toggleWidth = text_width(dc, "Solo") + dc.padding2 * 2;
			for (int v = 0; v < 3; ++v)
			{
				const auto* const r = now.regs.data() + v * 7;
				int x = pad;
				const bool silent = mix_.is_silent(v);
				const auto voiceInk = silent ? quiet : ink;
				text(dc, std::format("Voice {}", v + 1), {x, rowTop, x + nameWidth, rowTop + rowHeight},
				     render::font_face::dialog, voiceInk);
				x += nameWidth;
				const auto frequency = static_cast<std::uint16_t>(r[0] | r[1] << 8);
				text(dc, playing ? lib64::host::sid_waveform_name(r[4]) : std::string{},
				     {x, rowTop, x + waveWidth, rowTop + rowHeight}, render::font_face::code, voiceInk);
				x += waveWidth;
				text(dc, playing ? lib64::host::sid_note_name(frequency, details.clock_hz) : std::string{},
				     {x, rowTop, x + noteWidth, rowTop + rowHeight}, render::font_face::code, voiceInk);
				x += noteWidth;
				const int right = width - pad - toggleWidth * 2 - dc.padding1 * 2;
				const int meters = (std::max)(0, right - x - dc.padding2 * 2 - rowHeight);
				const int meterHeight = (std::max)(2, rowHeight / 4);
				const int mid = rowTop + rowHeight / 2;
				// Pitch on a scale of octaves, as a note is heard, and the envelope's level as the chip holds it.
				const double pitch = frequency > 0 ? std::log2(static_cast<double>(frequency)) / 16.0 : 0.0;
				meter(dc, {x, mid - meterHeight - 1, x + meters, mid - 1}, playing ? pitch : 0.0, accent);
				meter(dc, {x, mid + 1, x + meters, mid + 1 + meterHeight}, playing ? now.envelope[v] / 255.0 : 0.0,
				      voiceInk);
				x += meters + dc.padding2;
				const int lamp = rowHeight / 2;
				const core::recti gate{x, mid - lamp / 2, x + lamp, mid - lamp / 2 + lamp};
				if (playing && (r[4] & 1) != 0) dc.fill_ellipse(gate, accent);
				else dc.draw_ellipse(gate, quiet, dc.scale_factor);
				add(dc, {right + dc.padding1, rowTop, right + dc.padding1 + toggleWidth, rowTop + rowHeight},
				    mutePart + v, "Mute", mix_.muted[static_cast<size_t>(v)]);
				add(dc,
				    {right + dc.padding1 * 2 + toggleWidth, rowTop, right + dc.padding1 * 2 + toggleWidth * 2,
				     rowTop + rowHeight},
				    soloPart + v, "Solo", mix_.solo == v);
				rowTop += rowHeight;
			}
			y += voices + dc.padding2;

			// The chip's output: the samples heard up to now.
			const int scopeHeight = (std::max)(line * 3, height / 6);
			if (y + scopeHeight > height) return;
			card(dc, {pad / 2, y, width - pad / 2, y + scopeHeight});
			text(dc, "Output", {pad, y, width - pad, y + line}, render::font_face::dialog, quiet);
			{
				std::array<std::int16_t, 1024> samples{};
				const auto count = tune->samples_before(seconds_, samples.data(), samples.size());
				const core::recti scope{pad, y + line, width - pad, y + scopeHeight - dc.padding1};
				if (count > 1 && scope.width() > 2 && scope.height() > 2)
				{
					std::vector<core::pointd> points;
					const int columns = (std::min)(scope.width(), static_cast<int>(count));
					points.reserve(static_cast<size_t>(columns));
					for (int c = 0; c < columns; ++c)
					{
						const auto s = samples[static_cast<size_t>(c) * count / static_cast<size_t>(columns)];
						points.push_back({scope.left + static_cast<double>(c) * scope.width() / columns,
						                  scope.top + scope.height() * (0.5 - s / 65536.0)});
					}
					dc.draw_polyline(points, accent, (std::max)(1.0, dc.scale_factor));
				}
			}
			y += scopeHeight + dc.padding2;

			// The filter, the voices it takes, its cutoff and resonance, and the volume.
			const int filterHeight = rowHeight + dc.padding2 * 2;
			if (y + filterHeight > height) return;
			card(dc, {pad / 2, y, width - pad / 2, y + filterHeight});
			{
				const int top = y + dc.padding2;
				int x = pad;
				text(dc, "Filter", {x, top, x + nameWidth, top + rowHeight}, render::font_face::dialog, quiet);
				x += nameWidth;
				const auto mode = now.regs[0x18];
				const auto routing = now.regs[0x17];
				constexpr std::array<std::string_view, 6> lamps{"LP", "BP", "HP", "V1", "V2", "V3"};
				const std::array<bool, 6> lit{(mode & 0x10) != 0,    (mode & 0x20) != 0,    (mode & 0x40) != 0,
				                              (routing & 0x01) != 0, (routing & 0x02) != 0, (routing & 0x04) != 0};
				const int lampWidth = text_width(dc, "HP") + dc.padding2;
				for (size_t i = 0; i < lamps.size(); ++i)
				{
					const core::recti badge{x, top, x + lampWidth, top + rowHeight};
					if (playing && lit[i])
						dc.draw_rounded_rect(badge, role(theme::Role::highlight, 0.45f), dc.padding1);
					text(dc, lamps[i], badge, render::font_face::code, playing && lit[i] ? ink : quiet,
					     render::text_style::single_line_center);
					x += lampWidth + dc.padding1;
				}
				x += dc.padding2;
				const int rest = width - pad - x;
				const int each = (std::max)(0, (rest - dc.padding2 * 2) / 3);
				const int mid = top + rowHeight / 2;
				const int meterHeight = (std::max)(2, rowHeight / 4);
				const auto cutoff = (now.regs[0x15] & 0x07) | now.regs[0x16] << 3;
				meter(dc, {x, mid - meterHeight / 2, x + each, mid + meterHeight / 2 + 1},
				      playing ? cutoff / 2047.0 : 0.0, accent);
				x += each + dc.padding2;
				meter(dc, {x, mid - meterHeight / 2, x + each, mid + meterHeight / 2 + 1},
				      playing ? (routing >> 4) / 15.0 : 0.0, accent);
				x += each + dc.padding2;
				meter(dc, {x, mid - meterHeight / 2, x + each, mid + meterHeight / 2 + 1},
				      playing ? (mode & 0x0F) / 15.0 : 0.0, ink);
			}
			y += filterHeight + dc.padding2;

			// The registers the tune writes, a voice to a row and the filter's last, lit as they are written and faded
			// as they go untouched.
			const int cellHeight = line + dc.padding1;
			const int gridHeight = line + cellHeight * 4 + dc.padding2 * 2;
			if (y + gridHeight > height) return;
			card(dc, {pad / 2, y, width - pad / 2, y + gridHeight});
			text(dc, "Register writes", {pad, y + dc.padding1, width - pad, y + dc.padding1 + line},
			     render::font_face::dialog, quiet);
			std::array<lib64::host::sid_frame_state, 25> recent{};
			const auto count = tune->frames_before(seconds_, recent.data(), recent.size());
			const int cellWidth = text_width(dc, "00", render::font_face::code) + dc.padding2;
			for (int reg = 0; reg < lib64::host::sid_register_count; ++reg)
			{
				const int rowIndex = reg < 21 ? reg / 7 : 3;
				const int column = reg < 21 ? reg % 7 : reg - 21;
				const int x = pad + column * (cellWidth + dc.padding1);
				const int top = y + dc.padding1 + line + rowIndex * cellHeight;
				const core::recti cell{x, top, x + cellWidth, top + cellHeight - 1};
				// How recently it was written with a new value: 1 in the frame shown, falling over the frames before.
				double activity = 0.0;
				for (size_t k = count; k-- > 1;)
				{
					if (recent[k].writes[static_cast<size_t>(reg)] > 0 &&
					    recent[k].regs[static_cast<size_t>(reg)] != recent[k - 1].regs[static_cast<size_t>(reg)])
					{
						activity = 1.0 - static_cast<double>(count - 1 - k) / static_cast<double>(recent.size());
						break;
					}
				}
				if (playing && activity > 0.0)
					dc.draw_rect(cell, role(theme::Role::highlight, static_cast<float>(0.15 + 0.5 * activity)));
				text(dc, std::format("{:02X}", now.regs[static_cast<size_t>(reg)]), cell, render::font_face::code,
				     playing ? ink : quiet, render::text_style::single_line_center);
			}
		}

		void on_pointer_move(const ::platform::pointer_event& e) override { hover(part_at(e.loc)); }
		void on_pointer_leave(const ::platform::pointer_event&) override { hover(noPart); }
		void on_pointer_down(const ::platform::pointer_event& e) override { pressed_ = part_at(e.loc); }

		void on_pointer_up(const ::platform::pointer_event& e) override
		{
			const auto part = part_at(e.loc);
			const bool click = part != noPart && part == pressed_;
			pressed_ = noPart;
			if (click) press(part);
		}

		::platform::cursor cursor_at(const core::pointi loc) const override
		{
			return part_at(loc) != noPart ? ::platform::cursor::link : ::platform::cursor::normal;
		}

		// A part as the panel was last drawn: a tune's chip, the arrows, a voice's mute or solo.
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
		void add(render::draw_context& dc, const core::recti area, const int part, const std::string_view label,
		         const bool checked) const
		{
			parts_.emplace_back(part, area);
			button(dc, area, label, hot_ == part, pressed_ == part && hot_ == part, icon_index::none, checked);
		}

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
	};

	// The tracker monitor, after Diffractor's: the module's details, where it is - its order, pattern, row, speed and
	// tempo - and its pattern about the row playing, a column for each channel the pane has room for, each under its
	// level and the mute and solo that silence it.
	class TrackerPanel final : public ::ui::control
	{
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

		void paint(render::draw_context& dc, bool) const override
		{
			parts_.clear();
			const auto tune = retro::playing_tracker(path_);
			const auto details = tune ? tune->details() : nullptr;
			const auto ink = role(theme::Role::windowText);
			const auto quiet = role(theme::Role::grayText);
			const auto accent = role(theme::Role::highlight);
			const int width = bounds.width();
			const int height = bounds.height();
			const int pad = dc.padding2 * 2;
			const int line = dc.text_line_height(render::font_face::dialog);
			const int titleLine = dc.text_line_height(render::font_face::title);
			int y = pad;

			const auto title = details && !details->title.empty() ? details->title
			                                                      : desktop::utf8(path_.filename().wstring());
			text(dc, title, {pad, y, width - pad, y + titleLine}, render::font_face::title, ink);
			y += titleLine;
			std::string about;
			if (details)
				for (const auto* part : {&details->artist, &details->type, &details->tracker})
					if (!part->empty()) about += (about.empty() ? "" : " \u00b7 ") + *part;
			text(dc, details ? about : "Reading the module...", {pad, y, width - pad, y + line},
			     render::font_face::dialog, quiet);
			y += line;

			media::TrackerFrame frame;
			const bool playing = tune && tune->frame_at(seconds_, frame) && frame.pattern;
			if (details)
			{
				const auto where =
					playing
						? std::format("Order {} of {} \u00b7 Pattern {} \u00b7 Row {} \u00b7 Speed {} \u00b7 Tempo {}",
				                      frame.order + 1, details->orders, frame.pattern->index, frame.row, frame.speed,
				                      std::lround(frame.tempo))
						: std::format("{} orders \u00b7 {} patterns \u00b7 {} channels", details->orders,
				                      details->patterns, details->channels.size());
				text(dc, where, {pad, y, width - pad, y + line}, render::font_face::dialog, quiet);
				y += line;
			}
			y += dc.padding2;
			if (!details) return;

			// The pattern: a column of row numbers, then a column for each channel that fits.
			const int code = dc.text_line_height(render::font_face::code);
			const int charWidth = (std::max)(1, text_width(dc, "0000000000", render::font_face::code) / 10);
			const int numberWidth = charWidth * 4;
			const auto cell = details->cell.empty() ? std::string("... .. .. ...") : details->cell;
			const int cellWidth = static_cast<int>(cell.size()) * charWidth + dc.padding2;
			const int channels = static_cast<int>(details->channels.size());
			const int fits = (std::max)(1, (width - pad * 2 - numberWidth) / (std::max)(1, cellWidth));
			const int shown = (std::min)(channels, fits);
			const int headerHeight = line + dc.padding1 * 3 + (std::max)(3, line / 4);
			const int left = pad + numberWidth;
			const int gridTop = y + headerHeight;
			if (gridTop + code * 3 > height) return;
			card(dc, {pad / 2, y, width - pad / 2, height - dc.padding1});

			// Each channel's heading: its number, its level, and its mute and solo where the column has room.
			const auto mix = tune->mix();
			const int toggle = line + dc.padding1;
			for (int c = 0; c < shown; ++c)
			{
				const int x = left + c * cellWidth;
				const core::recti head{x, y + dc.padding1, x + cellWidth - dc.padding1, y + dc.padding1 + line};
				const bool silent = mix.is_silent(c);
				text(dc, std::to_string(c + 1), head, render::font_face::dialog, silent ? quiet : ink);
				if (head.width() >= toggle * 2 + text_width(dc, "00") + dc.padding2)
				{
					add(dc,
					    {head.right - toggle * 2 - dc.padding1, head.top, head.right - toggle - dc.padding1,
					     head.bottom},
					    mutePart + c, "M", c < static_cast<int>(mix.muted.size()) && mix.muted[static_cast<size_t>(c)]);
					add(dc, {head.right - toggle, head.top, head.right, head.bottom}, soloPart + c, "S", mix.solo == c);
				}
				const int levelTop = head.bottom + dc.padding1;
				const double level = playing && static_cast<size_t>(c) < frame.levels.size()
				                         ? frame.levels[static_cast<size_t>(c)]
				                         : 0.0;
				meter(dc, {x, levelTop, x + cellWidth - dc.padding2, levelTop + (std::max)(3, line / 4)}, level,
				      silent ? quiet : accent);
			}
			if (shown < channels)
				text(dc, std::format("+{}", channels - shown), {width - pad - numberWidth, y, width - pad, y + line},
				     render::font_face::dialog, quiet, render::text_style::single_line_far);

			if (!playing) return;
			const auto& pattern = *frame.pattern;
			const int visible = (std::max)(1, (height - dc.padding2 - gridTop) / code);
			const int first = frame.row - visible / 2;
			const int currentTop = gridTop + (frame.row - first) * code;
			dc.draw_rect({pad / 2, currentTop, width - pad / 2, currentTop + code},
			             role(theme::Role::highlight, 0.30f));
			for (int i = 0; i < visible; ++i)
			{
				const int row = first + i;
				if (row < 0 || row >= pattern.rows) continue;
				const int top = gridTop + i * code;
				text(dc, std::format("{:3}", row), {pad, top, left, top + code}, render::font_face::code, quiet);
				for (int c = 0; c < shown && c < pattern.channels; ++c)
				{
					const auto& value = pattern.cells[static_cast<size_t>(row) * pattern.channels + c];
					const int x = left + c * cellWidth;
					const bool silent = mix.is_silent(c);
					// Runs of one highlight - note, instrument, volume, effect - each in its colour.
					size_t start = 0;
					while (start < value.text.size())
					{
						const char mark = start < value.highlight.size() ? value.highlight[start] : ' ';
						size_t end = start + 1;
						while (end < value.text.size() &&
						       (end < value.highlight.size() ? value.highlight[end] : ' ') == mark)
							++end;
						const auto colour = silent                       ? quiet
						                    : mark == 'n' || mark == 'm' ? ink
						                    : mark == 'i'                ? accent
						                    : mark == 'u' || mark == 'v' ? rgb(0x2E9E5B)
						                    : mark == 'e' || mark == 'f' ? rgb(0xD08A2B)
						                                                 : quiet;
						const int at = x + static_cast<int>(start) * charWidth;
						text(dc, std::string_view(value.text).substr(start, end - start),
						     {at, top, at + static_cast<int>(end - start) * charWidth + charWidth, top + code},
						     render::font_face::code, colour);
						start = end;
					}
				}
			}
		}

		void on_pointer_move(const ::platform::pointer_event& e) override { hover(part_at(e.loc)); }
		void on_pointer_leave(const ::platform::pointer_event&) override { hover(noPart); }
		void on_pointer_down(const ::platform::pointer_event& e) override { pressed_ = part_at(e.loc); }

		void on_pointer_up(const ::platform::pointer_event& e) override
		{
			const auto part = part_at(e.loc);
			const bool click = part != noPart && part == pressed_;
			pressed_ = noPart;
			if (!click) return;
			const auto tune = retro::playing_tracker(path_);
			if (!tune) return;
			auto mix = tune->mix();
			if (part >= soloPart) mix.solo = mix.solo == part - soloPart ? -1 : part - soloPart;
			else
			{
				const auto channel = static_cast<size_t>(part - mutePart);
				if (mix.muted.size() <= channel) mix.muted.resize(channel + 1);
				mix.muted[channel] = !mix.muted[channel];
			}
			tune->mix(mix);
			invalidate();
		}

		::platform::cursor cursor_at(const core::pointi loc) const override
		{
			return part_at(loc) != noPart ? ::platform::cursor::link : ::platform::cursor::normal;
		}

		static constexpr int noPart = -1;
		static constexpr int mutePart = 0;
		static constexpr int soloPart = 100000;

		int part_at(const core::pointi loc) const
		{
			for (const auto& [part, area] : parts_)
				if (area.contains(loc)) return part;
			return noPart;
		}

	private:
		void add(render::draw_context& dc, const core::recti area, const int part, const std::string_view label,
		         const bool checked) const
		{
			parts_.emplace_back(part, area);
			button(dc, area, label, hot_ == part, pressed_ == part && hot_ == part, icon_index::none, checked);
		}

		void hover(const int part)
		{
			if (part == hot_) return;
			hot_ = part;
			invalidate();
		}

		std::filesystem::path path_;
		double seconds_{};
		int hot_{noPart};
		int pressed_{noPart};
		mutable std::vector<std::pair<int, core::recti>> parts_;
	};

	RetroView::RetroView(Events events) : events_(std::move(events))
	{
	}

	RetroView::~RetroView()
	{
		alive_.reset();
		// The machine's thread is joined as it goes, before anything it calls back into.
		machine_.reset();
	}

	void RetroView::attach(const ::ui::frame_ptr& frame)
	{
		frame_ = frame;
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
		listing_.reset();
		sid_.reset();
		tracker_.reset();
		document_.reset();
		machineView_.reset();
		portButton_.reset();
		failedText_.reset();
		laidOut_ = false;
		seconds_ = 0.0;
		playing_ = false;
		if (wasRunning && events_.machineChanged) events_.machineChanged();
	}

	void RetroView::load()
	{
		const auto generation = ++generation_;
		const auto preview = preview_;
		work::queue(work::Queue::image, [this, alive = std::weak_ptr(alive_), path = path_, preview, generation]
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
					content->disk = lib64::identify(bytes) == lib64::media_kind::disk;
				}
				else
				{
					content->text = as_text(bytes);
					if (!content->text) content->bytes.assign(bytes.begin(), bytes.end());
				}
			}
			catch (const std::exception& e)
			{
				::core::log(__FUNCTION__, e.what());
			}
			::platform::run_ui([this, alive, generation, content = std::shared_ptr<const Loaded>(std::move(content))]
			{
				if (!alive.expired() && generation == generation_) loaded(content);
			});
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
		listing_.reset();
		sid_.reset();
		tracker_.reset();
		document_.reset();
		machineView_.reset();
		portButton_.reset();
		failedText_.reset();
		laidOut_ = false;
		switch (preview_)
		{
		case retro::Preview::commodore:
		{
			if (machine_)
			{
				const std::weak_ptr alive = alive_;
				auto back = ::ui::push_button(icon_index::back, "Back", [this, alive]
				{
					if (!alive.expired()) stop_machine();
				});
				portButton_ = ::ui::push_button(std::format("Joystick port {}", machine_->joystick_port()),
				                                [this, alive]
				{
					if (!alive.expired() && machine_) port(machine_->joystick_port() == 1 ? 2 : 1);
				});
				failedText_ = ::ui::label(startFailed);
				failedText_->is_visible(machineStatus_ == lib64::host::session::status::failed);
				machineView_ = std::make_shared<MachineLayout>(back, portButton_, ::ui::label(keysHelp), failedText_);
				root_ = machineView_;
			}
			else if (content_ && content_->listed)
			{
				const std::weak_ptr alive = alive_;
				listing_ = std::make_shared<ListingControl>(content_->listing, content_->disk,
				                                            [this, alive](const size_t row)
				{
					if (!alive.expired()) start_machine(row);
				});
				root_ = listing_;
			}
			else if (content_) root_ = ::ui::label("This file could not be listed.");
			break;
		}
		case retro::Preview::sid:
		{
			const std::weak_ptr alive = alive_;
			sid_ = std::make_shared<SidPanel>(path_, [this, alive](const int song)
			{
				if (!alive.expired()) choose_song(song);
			});
			root_ = sid_;
			break;
		}
		case retro::Preview::tracker:
			tracker_ = std::make_shared<TrackerPanel>(path_);
			root_ = tracker_;
			break;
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
					auto view = std::make_shared<DocumentView<::ui::csv_view>>();
					view->show(*content_->text, {});
					document_ = view;
				}
				else if (language == ::ui::syntax::language::markdown)
				{
					auto view = std::make_shared<DocumentView<::ui::markdown_view>>();
					view->show(*content_->text, ::ui::syntax::for_language(language));
					document_ = view;
				}
				else
				{
					auto view = std::make_shared<DocumentView<::ui::read_only_doc_view>>();
					view->show(*content_->text, ::ui::syntax::for_language(language));
					document_ = view;
				}
			}
			else
			{
				auto view = std::make_shared<HexView>();
				view->show(content_->bytes);
				document_ = view;
			}
			root_ = document_;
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
		if (tracker_) tracker_->position(position());
		root_->render(dc, {});
	}

	void RetroView::visit(const std::function<void(const ::ui::element_ptr&, core::pointi)>& visit) const
	{
		if (root_) visit(root_, {});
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
		// Each picture is shown as the machine makes it, on the UI thread, a request at a time.
		const std::weak_ptr alive = alive_;
		const std::weak_ptr machine = machine_;
		auto pending = std::make_shared<std::atomic_bool>(false);
		machine_->start(events_.audioDevice ? events_.audioDevice() : std::string{}, [this, alive, machine, pending]
		{
			if (pending->exchange(true)) return;
			::platform::run_ui([this, alive, machine, pending]
			{
				pending->store(false);
				if (!alive.expired() && !machine.expired() && machine.lock() == machine_) present_picture();
			});
		});
		if (frame_) frame_->focus();
		if (events_.machineChanged) events_.machineChanged();
	}

	void RetroView::present_picture()
	{
		if (!machine_ || !machineView_ || !frame_) return;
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

	bool RetroView::machine_key(const char32_t key, const ::platform::key_state keys)
	{
		if (!machine_ || keys.alt) return false;
		// A machine that could not start has nothing to type into; the keys are the application's again.
		if (machine_->state() == lib64::host::session::status::failed) return false;
		return keyboard_.press(*machine_, key, keys.repeat);
	}

	bool RetroView::claims_key(const char32_t key, const ::platform::key_state keys) const
	{
		if (!document_ || !document_->is_focused() || !keys.control || keys.alt) return false;
		return key == U'C' || key == U'A' || key == ::platform::keys::INSERT;
	}
}
