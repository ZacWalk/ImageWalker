// ImageWalker by Zac Walker
// Implements the views' drawing over libdesktop's render context.

#include "CanvasRenderer.h"
#include <libdesktop/ui/elements.h>
#include "DesktopServices.h"
#include "ImageResampler.h"
#include "Theme.h"

#include <algorithm>
#include <limits>

namespace iw::ui
{
	namespace
	{
		core::recti core_rect(const app::recti value)
		{
			return static_cast<core::recti>(value);
		}

		// The longest prefix that fits, never ending between the halves of a surrogate pair.
		std::wstring fitting_prefix(const std::wstring_view text, const int available,
		                            const std::function<int(std::wstring_view)>& measure)
		{
			size_t low = 0, high = text.size();
			while (low < high)
			{
				const size_t middle = low + (high - low + 1) / 2;
				if (measure(text.substr(0, middle)) <= available) low = middle;
				else high = middle - 1;
			}
			if (low > 0 && low < text.size() && text[low - 1] >= 0xd800 && text[low - 1] <= 0xdbff &&
			    text[low] >= 0xdc00 && text[low] <= 0xdfff)
				--low;
			return std::wstring(text.substr(0, low));
		}
	}

	std::wstring path_ellipsis(std::wstring_view path, int width, const std::function<int(std::wstring_view)>& measure)
	{
		if (!measure || measure(path) <= width) return std::wstring(path);
		constexpr std::wstring_view dots = L"...";
		std::wstring_view name = path;
		const auto end = path.find_last_not_of(L"\\/");
		const auto slash = end == std::wstring_view::npos ? end : path.find_last_of(L"\\/", end);
		if (slash != std::wstring_view::npos && slash > 0)
		{
			std::wstring kept(dots);
			kept.append(path.substr(slash));
			if (const int w = measure(kept); w <= width)
				return fitting_prefix(path.substr(0, slash), width - w, measure) + kept;
			name = path.substr(slash + 1);
			if (measure(name) <= width) return std::wstring(name);
		}
		return fitting_prefix(name, width - measure(dots), measure) + std::wstring(dots);
	}

	app::recti CanvasRenderer::clip_rect() const
	{
		return draw_ ? app::recti(draw_->clip_bounds()) : app::recti{};
	}

	void CanvasRenderer::fill(const app::recti rect, const color value) const
	{
		if (draw_) draw_->draw_rect(core_rect(rect), theme::to_color(value));
	}

	void CanvasRenderer::blend_fill(const app::recti rect, const color value) const
	{
		if (draw_) draw_->draw_rect(core_rect(rect), theme::to_color(value));
	}

	app::sizei CanvasRenderer::measure_text(const std::wstring_view value, const render::font_face font) const
	{
		if (value.empty()) return {};
		return app::sizei(measure_.measure_text(desktop::utf8(value), font, render::text_style::single_line,
		                                     (std::numeric_limits<int>::max)()));
	}

	app::sizei CanvasRenderer::measure_text(const std::wstring_view value, std::uint32_t) const
	{
		return measure_text(value, font_);
	}

	void CanvasRenderer::text(const std::wstring_view value, const app::recti rect, const color textColor,
	                          const std::uint32_t format) const
	{
		text(value, rect, textColor, format, font_);
	}

	void CanvasRenderer::text(const std::wstring_view value, const app::recti bounds, const color textColor,
	                          const std::uint32_t format, const render::font_face font) const
	{
		if (!draw_ || value.empty() || bounds.is_empty()) return;
		std::wstring shortened;
		std::wstring_view shown = value;
		const auto measure = [this, font](const std::wstring_view part)
		{
			return measure_text(part, font).width;
		};
		auto extent = measure_text(shown, font);
		if ((format & TextFormat::pathEllipsis) && extent.width > bounds.width)
		{
			shortened = path_ellipsis(value, bounds.width, measure);
			shown = shortened;
			extent = measure_text(shown, font);
		}
		else if ((format & TextFormat::endEllipsis) && extent.width > bounds.width)
		{
			constexpr std::wstring_view dots = L"...";
			shortened = fitting_prefix(value, (std::max)(0, bounds.width - measure(dots)), measure);
			shortened += dots;
			shown = shortened;
			extent = measure_text(shown, font);
		}
		int x = bounds.x;
		if (format & TextFormat::center) x += (bounds.width - extent.width) / 2;
		else if (format & TextFormat::right) x += bounds.width - extent.width;
		int y = bounds.y;
		if (format & TextFormat::verticalCenter) y += (bounds.height - extent.height) / 2;
		draw_->draw_text(desktop::utf8(shown), {x, y, x + extent.width, y + extent.height}, font,
		                render::text_style::single_line, theme::to_color(textColor), core::color(0, 0, 0, 0));
	}

	void CanvasRenderer::icon(const icon_index symbol, const app::recti rect, const color ink,
	                          const render::font_face face) const
	{
		if (!draw_ || symbol == icon_index::none || rect.is_empty()) return;
		const auto glyph = ::ui::icon_to_utf8(symbol);
		const auto extent = draw_->measure_text(glyph, face, render::text_style::single_line, rect.width);
		const int x = rect.x + (rect.width - extent.cx) / 2;
		const int y = rect.y + (rect.height - extent.cy) / 2;
		draw_->draw_text(glyph, {x, y, x + extent.cx, y + extent.cy}, face, render::text_style::single_line,
		                theme::to_color(ink), core::color(0, 0, 0, 0));
	}

	void CanvasRenderer::pixels(const std::span<const std::uint32_t> source, const app::sizei extent,
	                            const app::recti destination) const
	{
		if (!draw_ || extent.is_empty() || destination.is_empty() ||
		    source.size() < static_cast<size_t>(extent.width) * extent.height)
			return;
		auto surface = std::make_shared<core::surface>();
		if (!surface->assign(core::packed_view(source.data(), extent.width, extent.height, core::pixel_format::bgra8)))
			return;
		render::draw_surface(*draw_, surface, core_rect(destination), 1.0f);
	}

	void CanvasRenderer::image(const ArgbImage& imageValue, const app::recti destination) const
	{
		static thread_local ResampleCache cache;
		const app::recti visible = destination.intersection(clip_rect());
		if (visible.is_empty() || destination.width <= 0 || destination.height <= 0) return;
		const double scaleX = static_cast<double>(imageValue.width) / destination.width;
		const double scaleY = static_cast<double>(imageValue.height) / destination.height;
		const SampleRect source{(visible.x - destination.x) * scaleX, (visible.y - destination.y) * scaleY,
		                        visible.width * scaleX, visible.height * scaleY};
		const auto resampled = cache.resample(imageValue.pixels, {imageValue.width, imageValue.height}, source,
		                                      visible.extent(), imageValue.cacheToken);
		if (!resampled.empty()) pixels(resampled, visible.extent(), visible);
	}

	void CanvasRenderer::focus(const app::recti rect) const
	{
		outline(rect, theme::color_of(theme::Role::windowText), 1);
	}

	void CanvasRenderer::outline(const app::recti r, const color value, const int width) const
	{
		if (!draw_ || r.is_empty()) return;
		const auto c = theme::to_color(value);
		draw_->draw_line({static_cast<double>(r.x), static_cast<double>(r.y)},
		                {static_cast<double>(r.right()), static_cast<double>(r.y)}, c, width);
		draw_->draw_line({static_cast<double>(r.right()), static_cast<double>(r.y)},
		                {static_cast<double>(r.right()), static_cast<double>(r.bottom())}, c, width);
		draw_->draw_line({static_cast<double>(r.right()), static_cast<double>(r.bottom())},
		                {static_cast<double>(r.x), static_cast<double>(r.bottom())}, c, width);
		draw_->draw_line({static_cast<double>(r.x), static_cast<double>(r.bottom())},
		                {static_cast<double>(r.x), static_cast<double>(r.y)}, c, width);
	}

	void CanvasRenderer::rounded(const app::recti rect, const color value, const int radius) const
	{
		if (draw_ && !rect.is_empty()) draw_->draw_rounded_rect(core_rect(rect), theme::to_color(value), radius);
	}

	void CanvasRenderer::scrollbar(const ScrollBar& scroll, const ::ui::scroll_map* map) const
	{
		if (!scroll.visible()) return;
		fill(scroll.track, theme::color_of(theme::Role::scrollbar));
		const int maximumInset = (std::max)(0, (std::min)(scroll.thumb.width, scroll.thumb.height) - 1) / 2;
		const int thickness = scroll.vertical() ? scroll.track.width : scroll.track.height;
		const int inset = std::clamp(thickness / 6, 0, maximumInset);
		fill({scroll.thumb.x + inset, scroll.thumb.y + inset, scroll.thumb.width - inset * 2,
		      scroll.thumb.height - inset * 2},
		     theme::color_of(theme::Role::shadow));
		if (draw_ && map) map->draw(*draw_, {scroll.track.x, scroll.track.y}, 0.62f);
	}

	void CanvasRenderer::scrollbar_mark(const ScrollBar& scroll, const int contentPosition) const
	{
		if (!scroll.visible()) return;
		const auto horizontal = !scroll.vertical();
		const auto thumbLength = horizontal ? scroll.thumb.width : scroll.thumb.height;
		const auto thickness = draw_ ? (std::max)(2, core::round(2 * draw_->scale_factor)) : 2;
		fill(::ui::scroll_mark_bound(core_rect(scroll.track), thumbLength, scroll.viewportExtent,
		                             scroll.contentExtent, contentPosition, thickness, horizontal),
		     theme::color_of(theme::Role::highlight));
	}

	void CanvasRenderer::clip(const app::recti rect) const
	{
		if (draw_) draw_->clip_bounds(core_rect(rect));
	}

	void CanvasRenderer::reset_clip() const
	{
		if (draw_) draw_->restore_clip();
	}
}
