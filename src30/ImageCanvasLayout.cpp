// ImageWalker by Zac Walker
// Implements two-pane and fullscreen layout, grouped item lists, the minimap scrollbar and hover bubble, and
// item, group, detail-row, tile, and strip painting for ImageCanvas.

#include "ImageCanvas.h"
#include "ImageCanvasInternal.h"
#include "DesktopServices.h"
#include "Format.h"
#include "Media.h"
#include "Theme.h"

#include <libdesktop/ui/elements.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace iw
{
	using namespace canvas_detail;

	namespace
	{
		// An item's picture in the scroll bar's bubble: its thumbnail, as wide as the bubble lets it be up to 160
		// pixels at 100%, and as tall as its shape makes that.
		class BubblePicture final : public ::ui::element
		{
		public:
			explicit BubblePicture(core::const_surface_ptr picture) : picture_(std::move(picture)) { padding(0); }

			core::sizei measure(render::measure_context& mc, const int widthLimit) const override
			{
				if (!picture_) return {};
				const auto size = picture_->dimensions();
				if (size.cx <= 0 || size.cy <= 0) return {};
				const int widest = core::round(160 * mc.scale_factor);
				const int width = widthLimit > 0 ? (std::min)(widthLimit, widest) : widest;
				const int height = (std::max)(1,
				                              static_cast<int>(static_cast<std::int64_t>(width) * size.cy / size.cx));
				const int tallest = core::round(160 * mc.scale_factor);
				if (height <= tallest) return {width, height};
				return {(std::max)(1, static_cast<int>(static_cast<std::int64_t>(tallest) * size.cx / size.cy)),
				        tallest};
			}

			void render(render::draw_context& dc, const core::pointi elementOffset) const override
			{
				if (!picture_) return;
				if (!texture_) texture_ = dc.create_texture();
				if (!texture_) return;
				if (!uploaded_)
				{
					if (texture_->update(picture_) == render::texture_update_result::failed) return;
					uploaded_ = true;
				}
				dc.draw_texture(texture_, bounds.offset(elementOffset), dc.colors.alpha,
				                render::texture_sampler::bilinear);
			}

			void dispatch_event(const ::ui::element_event& event) override
			{
				if (event.type != ::ui::element_event_type::free_graphics_resources) return;
				texture_.reset();
				uploaded_ = false;
			}

		private:
			core::const_surface_ptr picture_;
			mutable render::texture_ptr texture_;
			mutable bool uploaded_{};
		};
	}

	void ImageCanvas::paint_item_scrollbar(const ui::CanvasRenderer& renderer, const ui::ScrollBar& scroll)
	{
		if (!scroll.visible() || scroll.track.is_empty()) return;

		// Full screen's strip: a point for each picture along it.
		const core::sizei pixels{scroll.track.width, scroll.track.height};
		const core::sizei content{scroll.contentExtent, pixels.cy};
		const auto ink = ::ui::scroll_map::pixel_color(theme::color_of(theme::Role::windowText).pack());
		const ThumbnailMapLayout layout{pixels, content, metric(thumbnailSize_), ink};
		if (thumbnailMapLayout_ != layout)
		{
			thumbnailMapLayout_ = layout;
			thumbnailMap_.reset(pixels);
			for (const auto& item : itemFlow_.children)
			{
				const auto x = item.bounds.x + item.bounds.width / 2 - itemsViewport_.x;
				thumbnailMap_.plot(core::pointi{x + scroll.offset, pixels.cy / 2}, content, ink);
			}
		}
		renderer.scrollbar(scroll, &thumbnailMap_);

		const auto mark = [&](const int index)
		{
			const auto bounds = item_rect(index);
			if (bounds.is_empty()) return;
			renderer.scrollbar_mark(scroll, bounds.x + bounds.width / 2 - itemsViewport_.x + scroll.offset);
		};
		mark(active_selection().focus());
		mark(fullscreenSelection_.secondary());
	}

	void ImageCanvas::rebuild_layout()
	{
		layoutDirty_ = false;
		if (!_tracking) _controller_invalid = true;
		const app::recti client = ui::client_rect(pane_.frame());
		const int width = (std::max)(0, client.width);
		const int height = (std::max)(0, client.height);
		const int scrollWidth = metric(render::measure_context::base_scroll_width);
		itemsListed_ = false;
		rootElement_ = {};
		rootElement_.style.axis = fullscreen_ && !immersive_zoom() ? ui::Axis::column : ui::Axis::row;
		propertyToggleBounds_ = {};
		comparisonPropertyToggleBounds_ = {};
		propertyHeaderBounds_ = {};
		comparisonPropertyHeaderBounds_ = {};
		stripHeaderBounds_ = {};
		stripToggleBounds_ = {};
		stripSizeBounds_ = {};
		mediaColumnBounds_ = {};

		ui::Element image;
		image.id = -10;
		if (fullscreen_ && !immersive_zoom())
		{
			image.style.grow = 1;
			image.style.minimum = metric(180);
			ui::Element items;
			items.id = -12;
			items.style.basis = thumbnailsExpanded_ ? metric(thumbnailSize_ + 78) + metric(18) : metric(32);
			rootElement_.children.push_back(std::move(image));
			rootElement_.children.push_back(std::move(items));
		}
		else if (mode_ == ItemMode::single || immersive_zoom())
		{
			image.style.grow = 1;
			rootElement_.children.push_back(std::move(image));
		}
		else
		{
			const int minimumPane = metric(180);
			const int split = std::clamp(splitterPosition_ < 0 ? width * 3 / 5 : metric(splitterPosition_), minimumPane,
			                             (std::max)(minimumPane, width - minimumPane));
			image.style.basis = (std::max)(0, split - scrollWidth / 2);
			image.style.minimum = metric(120);
			ui::Element splitter;
			splitter.id = -11;
			splitter.style.basis = scrollWidth;
			ui::Element items;
			items.id = -12;
			items.style.grow = 1;
			items.style.minimum = metric(120);
			rootElement_.children.push_back(std::move(image));
			rootElement_.children.push_back(std::move(splitter));
			rootElement_.children.push_back(std::move(items));
		}
		ui::FlexBox::arrange(rootElement_, {0, 0, width, height});
		imagePane_ = rootElement_.children.front().bounds;
		if (fullscreen_ && !immersive_zoom())
		{
			splitterBounds_ = {};
			itemsViewport_ = rootElement_.children[1].bounds;
		}
		else if (mode_ == ItemMode::single || immersive_zoom())
		{
			splitterBounds_ = {};
			itemsViewport_ = {};
			itemFlow_ = {};
			contentHeight_ = 0;
		}
		else
		{
			mediaColumnBounds_ = rootElement_.children[1].bounds;
			splitterBounds_ = mediaColumnBounds_;
			itemsViewport_ = rootElement_.children[2].bounds;
		}

		if (immersive_zoom())
		{
			mediaScroller_.layout({}, static_cast<core::recti>(imagePane_), {});
			paneMarkerBounds_ = {};
			paneMarkerHeight_ = 0;
			compareScrubberBounds_ = {};
			selectionStackBounds_ = {};
			if (comparison_active() && activeComparison_)
			{
				primaryView_.bounds = {};
				comparisonView_.bounds = imagePane_;
			}
			else
			{
				primaryView_.bounds = imagePane_;
				comparisonView_.bounds = {};
			}
			// Bottom-center zoom bar (Fit, Out, 100%, In) + bottom-right navigator thumbnail.
			const int btnSize = metric(30);
			const int gap = metric(4);
			const int barW = btnSize * 4 + gap * 3 + metric(12);
			const int barX = imagePane_.x + (imagePane_.width - barW) / 2;
			const int barY = imagePane_.bottom() - btnSize - metric(16);
			for (int i = 0; i < 4; ++i)
				zoomBarButtons_[static_cast<size_t>(i)] = {barX + metric(6) + i * (btnSize + gap), barY, btnSize,
				                                           btnSize};
			zoomNavBounds_ = {};
			const auto& zv = active_view();
			if (zv.sourceWidth > 0 && zv.sourceHeight > 0 && !zv.zoom.is_fit())
			{
				const int maxNav = metric(136);
				const auto fitted = ui::fit_centered({zv.sourceWidth, zv.sourceHeight}, {0, 0, maxNav, maxNav});
				zoomNavBounds_ = {imagePane_.right() - fitted.width - metric(16),
				                  imagePane_.bottom() - fitted.height - metric(16), fitted.width, fitted.height};
			}
			propertyFlow_ = {};
			thumbnailScroll_ = {};
			layout_media_preview();
			return;
		}
		zoomBarButtons_ = {};
		zoomNavBounds_ = {};

		if (fullscreen_)
		{
			mediaScroller_.layout({}, static_cast<core::recti>(imagePane_), {});
			const bool comparing = comparison_active();
			paneMarkerBounds_ = {};
			paneMarkerHeight_ = comparing && !splitCompare_ ? metric(26) : 0;
			compareScrubberBounds_ = {};
			const int mediaTop = imagePane_.y + paneMarkerHeight_;
			const int scrubberH = comparing && comparing_videos() ? metric(44) : 0;
			const int mediaH = (std::max)(0, imagePane_.height - metric(8) - paneMarkerHeight_ - scrubberH);
			if (comparing && splitCompare_)
			{
				primaryView_.bounds = comparisonView_.bounds = {imagePane_.x, mediaTop, imagePane_.width, mediaH};
			}
			else
			{
				const int halfWidth = comparing ? imagePane_.width / 2 : imagePane_.width;
				primaryView_.bounds = {imagePane_.x, mediaTop, halfWidth, mediaH};
				comparisonView_.bounds = comparing ? app::recti{imagePane_.x + halfWidth, mediaTop,
				                                                (std::max)(0, imagePane_.width - halfWidth), mediaH}
				                                   : app::recti{};
			}
			if (paneMarkerHeight_ > 0)
			{
				paneMarkerBounds_[0] = {primaryView_.bounds.x, imagePane_.y, primaryView_.bounds.width,
				                        paneMarkerHeight_};
				paneMarkerBounds_[1] = {comparisonView_.bounds.x, imagePane_.y, comparisonView_.bounds.width,
				                        paneMarkerHeight_};
			}
			if (scrubberH > 0)
				compareScrubberBounds_ = {imagePane_.x + metric(16), mediaTop + mediaH + metric(4),
				                          (std::max)(0, imagePane_.width - metric(32)), scrubberH - metric(8)};
			primaryView_.normalBounds = primaryView_.bounds;
			comparisonView_.normalBounds = comparisonView_.bounds;
			layout_media_preview();
			propertyFlow_ = {};
			stripHeaderBounds_ = {itemsViewport_.x, itemsViewport_.y, itemsViewport_.width, metric(32)};
			stripToggleBounds_ = {stripHeaderBounds_.right() - metric(32), stripHeaderBounds_.y, metric(32),
			                      metric(32)};
			if (thumbnailsExpanded_ && stripHeaderBounds_.width >= metric(280))
				stripSizeBounds_ = {stripToggleBounds_.x - metric(142), stripHeaderBounds_.y, metric(124),
				                    stripHeaderBounds_.height};
			if (!thumbnailsExpanded_)
			{
				itemsViewport_ = {};
				itemFlow_ = {};
				thumbnailScroll_ = {};
				return;
			}
			itemsViewport_.y += stripHeaderBounds_.height;
			itemsViewport_.height = (std::max)(0, itemsViewport_.height - stripHeaderBounds_.height);
			itemFlow_ = {};
			itemFlow_.bounds = itemsViewport_;
			const int tileWidth = metric(thumbnailSize_ + 16);
			const int tileHeight = metric(thumbnailSize_ + 38);
			const int shownCount = static_cast<int>(
				std::ranges::count_if(items_, [](const files::FolderItem& item) { return is_viewable(item.kind); }));
			stripContentWidth_ = metric(8) + shownCount * (tileWidth + metric(8));
			thumbnailScroll_.layout(itemsViewport_, stripContentWidth_, stripOffset_, metric(18), metric(28));
			stripOffset_ = thumbnailScroll_.offset;
			int x = itemsViewport_.x + metric(8) - thumbnailScroll_.offset;
			for (int index = 0; index < static_cast<int>(items_.size()); ++index)
			{
				if (!is_viewable(items_[index].kind)) continue;
				ui::Element item;
				item.id = index;
				item.bounds = {x, itemsViewport_.y + metric(8), tileWidth, tileHeight};
				itemFlow_.children.push_back(std::move(item));
				x += tileWidth + metric(8);
			}
			contentHeight_ = tileHeight + metric(16);
			return;
		}

		// Diffractor's layout_media_column: media keeps at least half the pane height where possible,
		// with the libdesktop::ui selection stack (primary panel, description, tracker bank, verbose
		// metadata & streams) stacked immediately below and scrolled cleanly when taller than the pane.
		const bool comparing = comparison_active();
		paneMarkerBounds_ = {};
		paneMarkerHeight_ = comparing && !splitCompare_ ? metric(26) : 0;
		compareScrubberBounds_ = {};
		const int scrubberH = comparing && comparing_videos() ? metric(44) : 0;
		const int stackEstimate = selectionStack_ ? (selectionStackHeight_ > 0 ? selectionStackHeight_ : metric(160))
		                                          : 0;
		const int stackGap = stackEstimate > 0 ? metric(8) : 0;
		// Media never shrinks below half of the pane (or 220 DIP), even when verbose metadata is huge.
		const int minMediaH = (std::max)(metric(220), imagePane_.height / 2);
		const int preferredMediaH = (std::max)(minMediaH, imagePane_.height - stackEstimate - stackGap - metric(12));
		const app::recti proposedFitBounds{imagePane_.x + metric(12), imagePane_.y + metric(12) + paneMarkerHeight_,
		                                   (std::max)(0, imagePane_.width - metric(24)),
		                                   (std::max)(0, preferredMediaH - metric(24) - paneMarkerHeight_ - scrubberH)};
		const int imageSectionHeight = primaryView_.zoom.is_effectively_fit(proposedFitBounds)
		                                   ? preferredMediaH
		                                   : (std::max)(minMediaH, static_cast<int>(primaryView_.sourceHeight *
		                                                                            primaryView_.zoom.effective_scale(
																						primaryView_.bounds)) +
		                                                               metric(32) + paneMarkerHeight_ + scrubberH);
		imageContentHeight_ = imageSectionHeight + stackGap + stackEstimate + metric(12);
		const bool mediaCanScroll = imageContentHeight_ > imagePane_.height && imagePane_.height > 0;
		app::recti imageViewport = imagePane_;
		if (mode_ == ItemMode::single)
		{
			core::recti scrollRect;
			if (mediaCanScroll)
			{
				imageViewport.width = (std::max)(0, imagePane_.width - scrollWidth);
				scrollRect = {imageViewport.right(), imagePane_.y, imagePane_.right(), imagePane_.bottom()};
			}
			mediaScroller_.layout({imageViewport.width, imageContentHeight_}, static_cast<core::recti>(imageViewport),
			                      scrollRect);
		}
		else
		{
			// Single Diffractor divider column: upper half resizes panes, lower half scrolls media when needed.
			const auto parts = ::ui::split_scroll_column(static_cast<core::recti>(mediaColumnBounds_), mediaCanScroll);
			splitterBounds_ = parts.handle;
			mediaScroller_.layout({imageViewport.width, imageContentHeight_}, static_cast<core::recti>(imageViewport),
			                      parts.scroll);
		}
		const int mediaOriginY = imagePane_.y - media_scroll_offset() + metric(12) + paneMarkerHeight_;
		const int mediaAvailH = (std::max)(0, imageSectionHeight - metric(24) - paneMarkerHeight_ - scrubberH);
		primaryView_.bounds = {imageViewport.x + metric(12), mediaOriginY,
		                       (std::max)(0, imageViewport.width - metric(24)), mediaAvailH};
		comparisonView_.bounds = {};
		primaryView_.normalBounds = proposedFitBounds;
		comparisonView_.normalBounds = {};
		if (comparing)
		{
			if (splitCompare_)
			{
				comparisonView_.bounds = primaryView_.bounds;
				comparisonView_.normalBounds = proposedFitBounds;
			}
			else
			{
				const int gap = metric(8);
				const auto split = [gap](const app::recti whole)
				{
					const int half = (std::max)(0, (whole.width - gap) / 2);
					return std::pair{app::recti{whole.x, whole.y, half, whole.height},
					                 app::recti{whole.x + half + gap, whole.y, (std::max)(0, whole.width - half - gap),
					                            whole.height}};
				};
				std::tie(primaryView_.bounds, comparisonView_.bounds) = split(primaryView_.bounds);
				std::tie(primaryView_.normalBounds, comparisonView_.normalBounds) = split(proposedFitBounds);
				if (paneMarkerHeight_ > 0)
				{
					const int markerY = mediaOriginY - paneMarkerHeight_;
					paneMarkerBounds_[0] = {primaryView_.bounds.x, markerY, primaryView_.bounds.width,
					                        paneMarkerHeight_};
					paneMarkerBounds_[1] = {comparisonView_.bounds.x, markerY, comparisonView_.bounds.width,
					                        paneMarkerHeight_};
				}
			}
			if (scrubberH > 0)
				compareScrubberBounds_ = {imageViewport.x + metric(16), mediaOriginY + mediaAvailH + metric(4),
				                          (std::max)(0, imageViewport.width - metric(32)), scrubberH - metric(8)};
		}
		layout_media_preview();
		arrange_collage();
		selectionStackBounds_ = selectionStack_
		                            ? app::recti{imageViewport.x, imagePane_.y + imageSectionHeight + stackGap,
		                                         imageViewport.width, stackEstimate}
		                            : app::recti{};
		propertyFlow_ = {};
		propertyToggleBounds_ = {};

		if (mode_ == ItemMode::single) return;

		// The list fills its pane until it is longer than the pane, when it gives the scroll bar the pane's right edge
		// and lays itself out again narrower, its rows justified to the width they have.
		const app::recti pane = itemsViewport_;
		int offset = itemsScroller_.scroll_offset().y;
		contentHeight_ = layout_groups(pane, offset);
		app::recti rail;
		if (contentHeight_ > pane.height)
		{
			// The scroll bar is a minimap of the list: wide enough for a group's name, and for two pixels for each
			// thumbnail abreast, at the thumbnails' size.
			const int railWidth = ::ui::scroller::minimap_width(pane.width, metric(thumbnailSize_ + 8), metric(36),
			                                                    static_cast<double>(dpi_) / ui::default_dpi);
			itemsViewport_ = {pane.x, pane.y, (std::max)(0, pane.width - railWidth), pane.height};
			rail = {itemsViewport_.right(), pane.y, pane.right() - itemsViewport_.right(), pane.height};
			contentHeight_ = layout_groups(itemsViewport_, offset);
		}
		itemsScroller_.minimap = true;
		itemsScroller_.layout({itemsViewport_.width, contentHeight_}, itemsViewport_, rail);
		// A list that shrank under its offset is laid out again where the scroll bar now holds it.
		if (const int held = itemsScroller_.scroll_offset().y; held != offset)
		{
			offset = held;
			contentHeight_ = layout_groups(itemsViewport_, offset);
		}
		itemsListed_ = true;
		update_items_scroller();
	}

	int ImageCanvas::splitter_x() const
	{
		return !mediaColumnBounds_.is_empty() ? mediaColumnBounds_.x + mediaColumnBounds_.width / 2
		                                      : imagePane_.right();
	}

	app::recti ImageCanvas::item_rect(const int index) const
	{
		if (fullscreen_)
		{
			const auto item = std::ranges::find(itemFlow_.children, index, &ui::Element::id);
			return item == itemFlow_.children.end() ? app::recti{} : item->bounds;
		}
		return index >= 0 && index < static_cast<int>(itemFlow_.children.size()) ? itemFlow_.children[index].bounds
		                                                                         : app::recti{};
	}

	void ImageCanvas::invalidate_item(const int index) const
	{
		const app::recti bounds = item_rect(index);
		if (!bounds.is_empty()) pane_.frame().invalidate(bounds);
	}

	void ImageCanvas::invalidate_image_pane() const
	{
		if (!primaryView_.bounds.is_empty()) pane_.frame().invalidate(primaryView_.bounds);
	}

	int ImageCanvas::hit_test_item(const app::pointi point) const
	{
		if ((!fullscreen_ && mode_ == ItemMode::single) || !itemsViewport_.contains(point)) return -1;
		const auto* hit = ui::FlexBox::hit_test(itemFlow_, point);
		return hit && hit->id >= 0 ? hit->id : -1;
	}

	int ImageCanvas::layout_groups(const app::recti viewport, const int offset)
	{
		groups_.clear();
		itemFlow_ = {};
		itemFlow_.bounds = viewport;
		const int count = static_cast<int>(items_.size());
		itemFlow_.children.resize(items_.size());
		const int margin = metric(8);
		const int left = viewport.x + margin;
		const int width = (std::max)(1, viewport.width - margin * 2);
		const int headerHeight = metric(40);
		const int toggleSize = metric(32);
		const int columnsHeight = metric(28);
		const int rowHeight = metric(40);
		const int gap = metric(4);
		const int origin = viewport.y - offset;
		// Diffractor's rows of thumbnails: as many tiles as fit at the thumbnail height, each as wide as its picture's
		// shape, then the row's height chosen to fill the width - within a third of the size either way - cropping a
		// little off the sides of a tile rather than leaving a gap.
		const double lineHeight = metric(thumbnailSize_);
		const double shortest = lineHeight * 0.77;
		const double narrowest = metric(20);
		const double padding = metric(4);
		const double defaultColumns = (std::max)(1.0, width / (lineHeight + padding * 2.0));
		const double nominal = (std::max)(narrowest, (width - padding * 3.0) / defaultColumns);
		constexpr int maximumColumns = 100;
		constexpr double cropTolerance = 0.05;
		std::array<double, maximumColumns> nominals{};
		std::array<double, maximumColumns> aspects{};
		std::array<double, maximumColumns> widths{};
		std::uint64_t key = mix(mix(14695981039346656037ull, viewport.width), count);
		int y = metric(4);
		for (int first = 0; first < count;)
		{
			const auto kind = items_[first].kind;
			int last = first + 1;
			while (last < count && items_[last].kind == kind) ++last;
			Group group;
			group.kind = kind;
			group.first = first;
			group.last = last;
			group.details = group_details(kind);
			const int top = y;
			group.header = {left, origin + y, width, headerHeight};
			group.toggle = {group.header.right() - toggleSize, group.header.y + (headerHeight - toggleSize) / 2,
			                toggleSize, toggleSize};
			y += headerHeight;
			if (group.details)
			{
				group.columns = {left, origin + y, width, columnsHeight};
				y += columnsHeight;
				for (int index = first; index < last; ++index)
				{
					auto& child = itemFlow_.children[index];
					child.id = index;
					child.bounds = {left, origin + y, width, rowHeight};
					y += rowHeight;
				}
			}
			else
			{
				double previousHeight = 0.0;
				for (int next = first; next < last;)
				{
					double x = 0.0;
					int columns = 0;
					const int lineStart = next;
					while (next < last && columns < maximumColumns)
					{
						const auto& item = items_[next];
						// A picture whose shape is known is that shape; a folder, a sound, or a picture not yet read
						// is about square.
						double cx = nominal;
						double aspect = 0.0;
						if (has_thumbnail(item.kind) && item.width > 0 && item.height > 0)
						{
							aspect = std::clamp(static_cast<double>(item.width) / item.height, 0.4, 3.0);
							cx = (std::max)(narrowest, aspect * lineHeight);
						}
						if (columns > 0 && x + cx / 1.5 > width) break;
						nominals[columns] = cx;
						aspects[columns] = aspect;
						++columns;
						++next;
						x += cx;
					}
					const bool endBreak = next == last;
					const double gaps = static_cast<double>(gap) * (columns - 1);
					double elasticAspect = 0.0;
					double fixedWidth = 0.0;
					for (int column = 0; column < columns; ++column)
					{
						if (aspects[column] > 0.0) elasticAspect += aspects[column];
						else fixedWidth += nominals[column];
					}
					const double elasticWidth = (std::max)(0.0, width - gaps - fixedWidth);
					const double fitHeight = elasticAspect > 0.0 ? elasticWidth / elasticAspect : lineHeight;
					// The last row is never taller than the row above it, so the end of a group does not read as
					// another size of thumbnail.
					const double tallest = endBreak && previousHeight > 0.0 ? previousHeight : lineHeight * 1.33;
					double height = std::clamp(fitHeight, shortest, (std::max)(shortest, tallest));
					if (height > fitHeight && elasticWidth > 0.0)
						height = (std::max)(narrowest, (std::min)(height, fitHeight / (1.0 - cropTolerance)));
					double total = 0.0;
					for (int column = 0; column < columns; ++column)
					{
						widths[column] = aspects[column] > 0.0 ? (std::max)(narrowest, aspects[column] * height)
						                                       : nominals[column];
						total += widths[column];
					}
					double spacing = gap;
					if (total > width - gaps)
					{
						const double shrink = (width - gaps) / total;
						for (int column = 0; column < columns; ++column) widths[column] *= shrink;
					}
					else if (!endBreak && columns > 1)
						spacing = std::clamp((width - total) / (columns - 1), static_cast<double>(gap), gap * 5.5);
					const int rowTop = origin + y;
					const int rowPixels = (std::max)(1, static_cast<int>(std::lround(height)));
					double along = 0.0;
					for (int column = 0; column < columns; ++column)
					{
						const int x0 = static_cast<int>(std::lround(along));
						const int x1 = static_cast<int>(std::lround(along + widths[column]));
						auto& child = itemFlow_.children[lineStart + column];
						child.id = lineStart + column;
						child.bounds = {left + x0, rowTop, (std::max)(1, x1 - x0), rowPixels};
						along += widths[column] + spacing;
					}
					y += rowPixels + gap;
					previousHeight = height;
				}
			}
			group.bounds = {viewport.x, origin + top, viewport.width, y - top};
			y += margin;
			key = mix(mix(key, static_cast<int>(kind)), group.details ? last : -last);
			groups_.push_back(group);
			first = last;
		}
		for (const auto& child : itemFlow_.children)
			key = mix(mix(mix(mix(key, child.bounds.x), child.bounds.y - origin), child.bounds.width),
			          child.bounds.height);
		itemsLayoutKey_ = key;
		return y;
	}

	void ImageCanvas::set_items_offset(const int offset)
	{
		if (!itemsListed_) return;
		const int maximum = (std::max)(0, itemsScroller_.scroll_extent().cy - itemsScroller_.client_bounds().height());
		const int value = std::clamp(offset, 0, maximum);
		if (value == itemsScroller_.scroll_offset().y) return;
		itemsScroller_.scroll_offset(core::pointi{0, value});
		rebuild_layout();
		queue_thumbnails();
		invalidate();
	}

	void ImageCanvas::update_items_scroller()
	{
		const int origin = itemsViewport_.y - itemsScroller_.scroll_offset().y;
		std::vector<::ui::scroller_run> runs;
		runs.reserve(groups_.size());
		for (const auto& group : groups_)
			runs.push_back({files::group_name(group.kind), display::kind_icon(group.kind), group.bounds.y - origin});
		itemsScroller_.sections_from_runs(runs, contentHeight_);
		std::vector<int> marks;
		for (const int index : selection_.selected())
			if (const auto bounds = item_rect(index); !bounds.is_empty())
				marks.push_back(bounds.y + bounds.height / 2 - origin);
		std::ranges::sort(marks);
		itemsScroller_.marks(std::move(marks), theme::packed(theme::color_of(theme::Role::highlight)));
		const auto track = itemsScroller_.can_scroll() ? itemsScroller_.track_bounds() : core::recti{};
		auto key = mix(mix(itemsLayoutKey_, track.width()), track.height());
		key = mix(key, theme::packed(theme::color_of(theme::Role::windowText)));
		key = mix(key, theme::packed(theme::color_of(theme::Role::window)));
		if (key == itemsMapKey_) return;
		itemsMapKey_ = key;
		paint_items_map();
	}

	void ImageCanvas::paint_items_map()
	{
		const auto track = itemsScroller_.can_scroll() ? itemsScroller_.track_bounds() : core::recti{};
		itemsMap_.reset(track.extent());
		if (track.is_empty()) return;
		const app::pointi origin{itemsViewport_.x, itemsViewport_.y - itemsScroller_.scroll_offset().y};
		const auto extent = itemsScroller_.scroll_extent();
		const auto ink = ::ui::scroll_map::entry_ink(theme::packed(theme::color_of(theme::Role::window)),
		                                             theme::packed(theme::color_of(theme::Role::windowText)));
		for (const auto& child : itemFlow_.children)
		{
			if (child.id < 0 || child.bounds.is_empty()) continue;
			itemsMap_.block(static_cast<core::recti>(child.bounds.offset(-origin.x, -origin.y)), extent, ink);
		}
	}

	int ImageCanvas::scroll_item_at(const app::pointi point) const
	{
		if (!itemsListed_ || !itemsScroller_.can_scroll()) return -1;
		// Below a short list's map the bar shows nothing to name.
		if (point.y >= itemsScroller_.track_bounds().bottom) return -1;
		const int origin = itemsViewport_.y - itemsScroller_.scroll_offset().y;
		const int y = itemsScroller_.scrollbar_pos_to_logical(point.y);
		int best = -1;
		int distance = INT_MAX;
		for (const auto& child : itemFlow_.children)
		{
			if (child.id < 0) continue;
			const int away = std::abs(child.bounds.y + child.bounds.height / 2 - origin - y);
			if (away < distance)
			{
				distance = away;
				best = child.id;
			}
		}
		return best;
	}

	void ImageCanvas::show_scroll_bubble(const app::pointi point)
	{
		const int index = scroll_item_at(point);
		if (index < 0 || index >= static_cast<int>(items_.size()))
		{
			hide_scroll_bubble();
			return;
		}
		if (index == scrollBubbleItem_ && scrollBubble_ && scrollBubble_->is_visible()) return;
		scrollBubbleItem_ = index;
		auto content = std::make_unique<::ui::elements>();
		content->flex_container.direction = ::ui::flex_direction::column;
		content->flex_container.align_items = ::ui::flex_align::center;
		const auto& thumbnail = thumbnails_[index];
		const auto& icon = typeIcons_[static_cast<size_t>(items_[index].kind)];
		const auto& shown = thumbnail.pixels.empty() ? icon.pixels : thumbnail.pixels;
		const int shownWidth = thumbnail.pixels.empty() ? icon.width : thumbnail.width;
		const int shownHeight = thumbnail.pixels.empty() ? icon.height : thumbnail.height;
		if (!shown.empty() && shownWidth > 0 && shownHeight > 0)
		{
			auto picture = std::make_shared<core::surface>();
			if (picture->assign(core::packed_view(shown.data(), shownWidth, shownHeight, core::pixel_format::bgra8)))
				content->add(std::make_unique<BubblePicture>(std::move(picture)));
		}
		content->add(std::make_unique<::ui::text_element>(desktop::utf8(files_[index].filename().wstring()),
		                                                  render::font_face::dialog,
		                                                  render::text_style::single_line_center,
		                                                  ::ui::element_options{}));
		if (!scrollBubble_) scrollBubble_ = pane_.frame().create_bubble();
		if (!scrollBubble_) return;
		// Beside the scroll bar, level with the pointer, as Diffractor's.
		const app::recti rail(itemsScroller_.scroll_bounds());
		const auto screen = pane_.frame().client_to_screen(core::pointi{rail.x, point.y});
		scrollBubble_->show(std::move(content),
		                    core::recti{screen.x, screen.y - 1, screen.x + rail.width, screen.y + 1}, -1, 200, true);
	}

	void ImageCanvas::hide_scroll_bubble()
	{
		scrollBubbleItem_ = -1;
		if (scrollBubble_) scrollBubble_->hide();
	}

	void ImageCanvas::paint_items(const ui::CanvasRenderer& renderer)
	{
		if (fullscreen_)
		{
			paint_strip(renderer);
			return;
		}
		if (!itemsListed_) return;
		renderer.fill(itemsViewport_, theme::color_of(theme::Role::window));
		if (files_.empty())
		{
			const std::wstring message = totalItemCount_ == 0
			                                 ? L"empty folder"
			                                 : std::format(L"Click to show {} filtered out items.", totalItemCount_);
			renderer.text(message, itemsViewport_, theme::color_of(theme::Role::grayText),
			              ui::TextFormat::center | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
			return;
		}
		renderer.clip(itemsViewport_);
		for (const auto& group : groups_)
			if (group.bounds.intersects(itemsViewport_)) paint_group(renderer, group);
		renderer.reset_clip();
		if (auto* dc = renderer.context(); dc && itemsScroller_.can_scroll())
			itemsScroller_.draw_scroll(*dc, &itemsMap_);
	}

	void ImageCanvas::paint_group(const ui::CanvasRenderer& renderer, const Group& group)
	{
		const auto text = theme::color_of(theme::Role::windowText);
		const auto gray = theme::color_of(theme::Role::grayText);
		// The heading: what the group holds and how many, and the button that turns it to details or back.
		if (group.header.intersects(itemsViewport_))
		{
			const auto name = desktop::wide(files::group_name(group.kind));
			const int nameWidth = renderer.measure_text(name, render::font_face::title).width;
			const app::recti title{group.header.x + metric(4), group.header.y,
			                       (std::max)(0, (std::min)(nameWidth, group.toggle.x - group.header.x - metric(12))),
			                       group.header.height};
			renderer.text(name, title, text,
			              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
			                  ui::TextFormat::endEllipsis,
			              render::font_face::title);
			const app::recti counted{title.right() + metric(10), group.header.y,
			                         (std::max)(0, group.toggle.x - title.right() - metric(14)), group.header.height};
			renderer.text(std::format(L"{}", group.last - group.first), counted, gray,
			              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
			const bool hover = hoverToggle_ >= 0 && hoverToggle_ < static_cast<int>(groups_.size()) &&
			                   groups_[hoverToggle_].kind == group.kind && groups_[hoverToggle_].first == group.first;
			if (hover) renderer.rounded(group.toggle, theme::color_of(theme::Role::hover), metric(4));
			renderer.icon(group.details ? icon_index::thumbnails : icon_index::details, group.toggle,
			              hover ? text : gray);
		}
		if (group.details)
		{
			if (group.columns.intersects(itemsViewport_))
			{
				renderer.fill(group.columns, theme::color_of(theme::Role::face));
				bool first = true;
				for (const auto& cell : detail_cells(group.kind, group.columns, metric(180), metric(84)))
				{
					const auto column = static_cast<size_t>(cell.column);
					std::wstring label(detail_labels[column]);
					if (detail_fields[column] == sortField_) label += sortAscending_ ? L" \x25B2" : L" \x25BC";
					app::recti caption = cell.bounds;
					caption.x += first ? metric(8) : metric(6);
					caption.width = (std::max)(0, caption.width - metric(12));
					renderer.text(label, caption, theme::color_of(theme::Role::buttonText),
					              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
					                  ui::TextFormat::endEllipsis);
					if (!first)
						renderer.fill({cell.bounds.x, cell.bounds.y + metric(6), 1, cell.bounds.height - metric(12)},
						              theme::color_of(theme::Role::shadow));
					first = false;
				}
			}
			for (int index = group.first; index < group.last; ++index)
				if (item_rect(index).intersects(itemsViewport_)) paint_detail_row(renderer, index);
			return;
		}
		for (int index = group.first; index < group.last; ++index)
			if (item_rect(index).intersects(itemsViewport_)) paint_tile(renderer, index);
	}

	void ImageCanvas::paint_detail_row(const ui::CanvasRenderer& renderer, const int index)
	{
		const app::recti row = item_rect(index);
		const bool selected = active_selection().contains(index);
		renderer.fill(row, theme::color_of(selected               ? theme::Role::highlight
		                                   : index == hoverIndex_ ? theme::Role::face
		                                                          : theme::Role::window));
		const auto& item = items_[index];
		const auto cells = detail_cells(item.kind, row, metric(180), metric(84));
		const app::recti nameCell = cells.front().bounds;
		// The row's picture: its thumbnail where one has been made, else the icon of its type.
		const app::recti picture{nameCell.x + metric(4), row.y + metric(4), metric(32), metric(32)};
		const auto& thumbnail = thumbnails_[index];
		const auto& icon = detailTypeIcons_[static_cast<size_t>(item.kind)];
		if (!thumbnail.pixels.empty())
		{
			const double scale = (std::min)(static_cast<double>(picture.width) / thumbnail.width,
			                                static_cast<double>(picture.height) / thumbnail.height);
			const int width = (std::max)(1, static_cast<int>(std::lround(thumbnail.width * scale)));
			const int height = (std::max)(1, static_cast<int>(std::lround(thumbnail.height * scale)));
			renderer.image({thumbnail.width, thumbnail.height, thumbnail.pixels, false},
			               {picture.x + (picture.width - width) / 2, picture.y + (picture.height - height) / 2, width,
			                height});
		}
		else if (!icon.pixels.empty())
			renderer.image({icon.width, icon.height, icon.pixels, typeIconAlpha_[static_cast<size_t>(item.kind)]},
			               picture);
		const color textColor = theme::color_of(selected ? theme::Role::highlightText : theme::Role::windowText);
		const bool pinned = is_pinned(item.path);
		app::recti name = nameCell;
		name.x += metric(42);
		name.width = (std::max)(0, name.width - metric(pinned ? 70 : 48));
		renderer.text(item.path.filename().wstring(), name, textColor,
		              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
		                  ui::TextFormat::endEllipsis);
		if (pinned)
		{
			const app::recti pinRect{nameCell.right() - metric(24), row.y + (row.height - metric(20)) / 2, metric(20),
			                         metric(20)};
			renderer.icon(icon_index::pin, pinRect,
			              selected ? theme::color_of(theme::Role::highlightText)
			                       : theme::color_of(theme::Role::highlight));
		}
		for (size_t at = 1; at < cells.size(); ++at)
		{
			std::wstring value;
			switch (cells[at].column)
			{
			case DetailColumn::name: break;
			case DetailColumn::modified: value = item.hasModified ? format::modified(item.modified) : L""; break;
			case DetailColumn::type: value = format::item_type(item); break;
			case DetailColumn::size: value = item.hasSize ? format::size(item.size) : L""; break;
			case DetailColumn::dimensions: value = format::dimensions(item.width, item.height); break;
			case DetailColumn::duration: value = item.hasDuration ? media::duration_text(item.duration) : L""; break;
			}
			app::recti cell = cells[at].bounds;
			cell.x += metric(6);
			cell.width = (std::max)(0, cell.width - metric(12));
			renderer.text(value, cell, textColor,
			              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
			                  ui::TextFormat::endEllipsis);
		}
		if (index == active_selection().focus()) renderer.focus(row);
	}

	void ImageCanvas::paint_tile(const ui::CanvasRenderer& renderer, const int index)
	{
		const app::recti tile = item_rect(index);
		const bool selected = active_selection().contains(index);
		const bool hover = index == hoverIndex_;
		const bool focused = index == active_selection().focus();
		const auto& item = items_[index];
		const auto& thumbnail = thumbnails_[index];
		const bool picture = !thumbnail.pixels.empty();
		if (picture)
		{
			// The picture covers its tile, a little of its sides cropped where the row's height asked for that.
			const double scale = (std::max)(static_cast<double>(tile.width) / thumbnail.width,
			                                static_cast<double>(tile.height) / thumbnail.height);
			const int width = (std::max)(1, static_cast<int>(std::lround(thumbnail.width * scale)));
			const int height = (std::max)(1, static_cast<int>(std::lround(thumbnail.height * scale)));
			renderer.clip(tile.intersection(itemsViewport_));
			renderer.image({thumbnail.width, thumbnail.height, thumbnail.pixels, false},
			               {tile.x + (tile.width - width) / 2, tile.y + (tile.height - height) / 2, width, height});
			renderer.reset_clip();
		}
		else
		{
			renderer.fill(tile, theme::color_of(theme::Role::face));
			const auto& icon = typeIcons_[static_cast<size_t>(item.kind)];
			const app::recti area{tile.x + metric(8), tile.y + metric(6), tile.width - metric(16),
			                      tile.height - metric(36)};
			if (!icon.pixels.empty() && area.width > 0 && area.height > 0)
			{
				const double scale = (std::min)({1.0, static_cast<double>(area.width) / icon.width,
				                                 static_cast<double>(area.height) / icon.height});
				const int width = (std::max)(1, static_cast<int>(std::lround(icon.width * scale)));
				const int height = (std::max)(1, static_cast<int>(std::lround(icon.height * scale)));
				renderer.image({icon.width, icon.height, icon.pixels, typeIconAlpha_[static_cast<size_t>(item.kind)]},
				               {area.x + (area.width - width) / 2, area.y + (area.height - height) / 2, width, height});
			}
		}
		// A video's or a sound's length, in its corner.
		if (item.hasDuration && tile.width > metric(72))
		{
			const auto length = media::duration_text(item.duration);
			const auto extent = renderer.measure_text(length);
			const app::recti badge{tile.right() - extent.width - metric(14), tile.y + metric(6),
			                       extent.width + metric(8), extent.height + metric(4)};
			renderer.blend_fill(badge, color(0, 0, 0, 150));
			renderer.text(length, badge, color(255, 255, 255),
			              ui::TextFormat::center | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
		}
		// Pinned item badge in the top-left corner, matching Diffractor.
		if (is_pinned(item.path))
		{
			const int side = metric(22);
			const app::recti badge{tile.x + metric(6), tile.y + metric(6), side, side};
			renderer.rounded(badge, theme::color_of(theme::Role::highlight), metric(4));
			renderer.icon(icon_index::pin, badge, theme::color_of(theme::Role::highlightText));
		}
		// The name: always under an icon; over a picture while it is pointed at, selected or has the focus.
		if (!picture || hover || selected || focused)
		{
			const app::recti band{tile.x, tile.bottom() - metric(26), tile.width, metric(26)};
			if (picture) renderer.blend_fill(band, color(0, 0, 0, 140));
			renderer.text(item.path.filename().wstring(), band.inflate(-metric(4), 0),
			              picture ? color(255, 255, 255) : theme::color_of(theme::Role::windowText),
			              ui::TextFormat::center | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
			                  ui::TextFormat::endEllipsis);
		}
		const auto highlight = theme::color_of(theme::Role::highlight);
		if (selected)
		{
			renderer.blend_fill(tile, highlight.with_alpha(64));
			const int edge = (std::max)(2, metric(3));
			renderer.outline(tile.inflate(-(edge + 1) / 2), highlight, edge);
		}
		else if (hover) renderer.blend_fill(tile, theme::color_of(theme::Role::windowText).with_alpha(24));
		if (focused) renderer.focus(tile);
	}

	void ImageCanvas::paint_strip(const ui::CanvasRenderer& renderer)
	{
		const auto foreground = theme::color_of(theme::Role::windowText);
		renderer.fill(stripHeaderBounds_, theme::color_of(theme::Role::face));
		renderer.text(L"Filmstrip",
		              {stripHeaderBounds_.x + metric(12), stripHeaderBounds_.y, stripHeaderBounds_.width - metric(52),
		               stripHeaderBounds_.height},
		              foreground, ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
		renderer.text(thumbnailsExpanded_ ? L"\x25BC" : L"\x25B2", stripToggleBounds_, foreground,
		              ui::TextFormat::center | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
		if (!stripSizeBounds_.is_empty())
		{
			const int y = stripSizeBounds_.y + stripSizeBounds_.height / 2;
			const int knob = (stripSizeBounds_.width - 1) * (thumbnailSize_ - 64) / 192;
			renderer.fill({stripSizeBounds_.x, y - 1, stripSizeBounds_.width, 2}, theme::color_of(theme::Role::shadow));
			renderer.fill({stripSizeBounds_.x + knob - metric(4), y - metric(8), metric(8), metric(16)},
			              theme::color_of(theme::Role::highlight));
		}
		if (!thumbnailsExpanded_) return;
		renderer.fill(itemsViewport_, theme::color_of(theme::Role::window));
		renderer.clip(itemsViewport_);
		for (const auto& child : itemFlow_.children)
		{
			const int index = child.id;
			const app::recti tile = child.bounds;
			if (index < 0 || index >= static_cast<int>(items_.size()) || !tile.intersects(itemsViewport_)) continue;
			const bool selected = active_selection().contains(index);
			renderer.fill(tile, theme::color_of(selected               ? theme::Role::highlight
			                                    : index == hoverIndex_ ? theme::Role::face
			                                                           : theme::Role::window));
			const app::recti imageArea{tile.x + metric(8), tile.y + metric(8), tile.width - metric(16),
			                           tile.height - metric(39)};
			const auto& thumb = thumbnails_[index];
			const auto* icon = thumb.pixels.empty() ? &typeIcons_[static_cast<size_t>(items_[index].kind)] : nullptr;
			const int visualWidth = icon ? icon->width : thumb.width;
			const int visualHeight = icon ? icon->height : thumb.height;
			const std::span<const std::uint32_t> visualPixels = icon ? icon->pixels : thumb.pixels;
			if (!visualPixels.empty())
			{
				const double scale = (std::min)(static_cast<double>(imageArea.width) / visualWidth,
				                                static_cast<double>(imageArea.height) / visualHeight);
				const int width = (std::max)(1, static_cast<int>(std::lround(visualWidth * scale)));
				const int height = (std::max)(1, static_cast<int>(std::lround(visualHeight * scale)));
				renderer.image({visualWidth, visualHeight, visualPixels,
				                icon && typeIconAlpha_[static_cast<size_t>(items_[index].kind)]},
				               {imageArea.x + (imageArea.width - width) / 2,
				                imageArea.y + (imageArea.height - height) / 2, width, height});
			}
			else renderer.fill(imageArea, theme::color_of(theme::Role::face));
			const app::recti text{tile.x + metric(5), tile.bottom() - metric(27), tile.width - metric(10), metric(23)};
			renderer.text(files_[index].filename().wstring(), text,
			              theme::color_of(selected ? theme::Role::highlightText : theme::Role::windowText),
			              ui::TextFormat::center | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
			                  ui::TextFormat::endEllipsis);
			if (index == active_selection().focus()) renderer.focus(tile);
		}
		renderer.reset_clip();
		paint_item_scrollbar(renderer, thumbnailScroll_);
	}
}
