// ImageWalker by Zac Walker
// Draws ImageWalker's views through libdesktop's render context: fills, text laid out in a box, pictures resampled to
// the pixels they cover, the Fluent symbols and the views' own scroll bars, in application coordinates and colours.

#pragma once

#include "AppLayout.h"
#include "Icons.h"

#include <iw/imaging/Color.h>
#include <libdesktop/ui.h>
#include <libdesktop/ui/scroll_map.h>

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace iw::ui
{
	// How text sits in the box it is drawn in.
	namespace TextFormat
	{
		inline constexpr std::uint32_t left = 1u << 0;
		inline constexpr std::uint32_t center = 1u << 1;
		inline constexpr std::uint32_t right = 1u << 2;
		inline constexpr std::uint32_t verticalCenter = 1u << 3;
		inline constexpr std::uint32_t singleLine = 1u << 4;
		inline constexpr std::uint32_t endEllipsis = 1u << 5;
		// A path loses the end of its folders, so its last component stays.
		inline constexpr std::uint32_t pathEllipsis = 1u << 6;
	}

	// The text pathEllipsis draws for a path wider than `width`: "C:\Users\zac...\photo.jpg". When even
	// "...\photo.jpg" is too wide the name stands alone, shortened at its end if it must be. `measure` gives the
	// drawn width of a string.
	std::wstring path_ellipsis(std::wstring_view path, int width, const std::function<int(std::wstring_view)>& measure);

	struct ArgbImage
	{
		int width{};
		int height{};
		std::span<const std::uint32_t> pixels;
		bool alpha{};
		std::uint64_t cacheToken{};
	};

	class CanvasRenderer
	{
	public:
		explicit CanvasRenderer(render::draw_context& draw, const render::font_face font = render::font_face::dialog) :
			measure_(draw), draw_(&draw), font_(font)
		{
		}

		// One that measures alone, for a view laying itself out: what it would draw is dropped.
		explicit CanvasRenderer(render::measure_context& measure,
		                        const render::font_face font = render::font_face::dialog) :
			measure_(measure), font_(font)
		{
		}

		CanvasRenderer(const CanvasRenderer&) = delete;
		CanvasRenderer& operator=(const CanvasRenderer&) = delete;

		render::draw_context* context() const { return draw_; }
		render::measure_context& measure() const { return measure_; }
		app::recti clip_rect() const;
		void fill(app::recti rect, color value) const;
		void blend_fill(app::recti rect, color value) const;
		void text(std::wstring_view value, app::recti rect, color textColor, std::uint32_t format) const;
		void text(std::wstring_view value, app::recti rect, color textColor, std::uint32_t format,
		          render::font_face font) const;
		app::sizei measure_text(std::wstring_view value, std::uint32_t format = TextFormat::singleLine) const;
		app::sizei measure_text(std::wstring_view value, render::font_face font) const;
		// A Fluent symbol, centred in rect.
		void icon(icon_index symbol, app::recti rect, color ink, render::font_face face = render::font_face::icons) const;
		void image(const ArgbImage& image, app::recti destination) const;
		// The pixels as they are, scaled to destination.
		void pixels(std::span<const std::uint32_t> pixels, app::sizei source, app::recti destination) const;
		void focus(app::recti rect) const;
		void outline(app::recti rect, color value, int width = 1) const;
		void rounded(app::recti rect, color value, int radius) const;
		void scrollbar(const ScrollBar& scroll, const ::ui::scroll_map* map = nullptr) const;
		void scrollbar_mark(const ScrollBar& scroll, int contentPosition) const;
		void clip(app::recti rect) const;
		void reset_clip() const;

	private:
		render::measure_context& measure_;
		render::draw_context* draw_{};
		render::font_face font_;
	};
}
