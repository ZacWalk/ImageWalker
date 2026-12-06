// ImageWalker by Zac Walker
// Implements background image and thumbnail decoding, retained image caching, and multi-selection collage
// composition for ImageCanvas.

#include "ImageCanvas.h"
#include "ImageCanvasInternal.h"
#include "DiagnosticLog.h"
#include "Paths.h"
#include "Theme.h"
#include "Work.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace iw
{
	using namespace canvas_detail;

	void ImageCanvas::reset_thumbnail_cache()
	{
		thumbnailMapLayout_.reset();
		thumbnailsComplete_ = 0;
		thumbnailTarget_ = static_cast<size_t>(
			std::ranges::count_if(items_, [](const auto& item) { return has_thumbnail(item.kind); }));
		thumbnails_.assign(items_.size(), {});
		thumbnailStates_.assign(items_.size(), ThumbnailState::none);
		thumbnailResidency_.clear();
		for (size_t index = 0; index < items_.size(); ++index)
			if (!has_thumbnail(items_[index].kind)) thumbnailStates_[index] = ThumbnailState::skipped;
		++generation_;
	}

	bool ImageCanvas::load(const std::filesystem::path& path)
	{
		if (!paths::equal(path_, path)) stop_media();
		retain_displayed_image();
		const auto item = std::ranges::find_if(items_, [&path](const files::FolderItem& value)
		{ return paths::equal(value.path, path); });
		std::error_code kindError;
		displayedKind_ = item == items_.end()
		                     ? files::classify(path, std::filesystem::is_directory(files::native_path(path), kindError))
		                     : item->kind;
		const app::recti client = ui::client_rect(pane_.frame());
		const int width = primaryView_.bounds.width > 0 ? primaryView_.bounds.width : (std::max)(1, client.width);
		const int height = primaryView_.bounds.height > 0 ? primaryView_.bounds.height : (std::max)(1, client.height);
		initialImage_ = {};
		fullImage_ = {};
		halfImage_ = {};
		quarterImage_ = {};
		fullSizePending_ = false;
		decodePending_ = false;
		decodeFailed_ = false;
		mediaHasPoster_ = false;
		mediaScroller_.reset();
		path_ = path;
		// What the canvas shows of the file itself - a listing, a tune's panel, a document - before its player opens.
		show_retro();
		primaryView_.sourceWidth = item == items_.end() ? 0 : item->width;
		primaryView_.sourceHeight = item == items_.end() ? 0 : item->height;
		primaryView_.zoom.carry_to_source({primaryView_.sourceWidth, primaryView_.sourceHeight}, primaryView_.bounds);
		if (displayedKind_ != files::ItemKind::image)
		{
			++imageGeneration_;
			pendingImage_.reset();
			initialImage_ = typeIcons_[static_cast<size_t>(displayedKind_)];
			if (displayedKind_ == files::ItemKind::video && item != items_.end())
			{
				const auto index = static_cast<size_t>(item - items_.begin());
				if (index < thumbnails_.size() && !thumbnails_[index].pixels.empty())
				{
					const auto& thumbnail = thumbnails_[index];
					initialImage_ = {thumbnail.width, thumbnail.height, thumbnail.pixels, thumbnail.originalWidth,
					                 thumbnail.originalHeight};
					mediaHasPoster_ = true;
				}
			}
			primaryView_.sourceWidth = initialImage_.width;
			primaryView_.sourceHeight = initialImage_.height;
			primaryView_.zoom.set_source({primaryView_.sourceWidth, primaryView_.sourceHeight});
			if (media_preview()) primaryView_.zoom.set_fit();
			rebuild_properties();
			rebuild_layout();
			if (media_preview() && zoomModeHandler_) zoomModeHandler_(false);
			// A video or sound opens in the player as it is shown, paused unless a slideshow, a sequence or Autoplay
			// plays it.
			open_player(plays_on_open());
			invalidate();
			return !initialImage_.pixels.empty();
		}
		const std::uint64_t requestGeneration = ++imageGeneration_;
		primaryLoading_.begin(requestGeneration, width, height,
		                      primaryView_.sourceWidth > 0 && primaryView_.sourceHeight > 0);
		primaryLoading_.cap_need_to_source(primaryView_.sourceWidth, primaryView_.sourceHeight);
		const bool restored = restore_retained_image(path, requestGeneration);
		const auto thumbnail = std::ranges::find_if(files_, [&path](const std::filesystem::path& value)
		{ return paths::equal(value, path); });
		if (!restored && thumbnail != files_.end())
		{
			const auto& cached = thumbnails_[static_cast<size_t>(thumbnail - files_.begin())];
			if (!cached.pixels.empty())
			{
				initialImage_ = {cached.width, cached.height, cached.pixels, cached.originalWidth,
				                 cached.originalHeight};
				primaryView_.sourceWidth = cached.originalWidth;
				primaryView_.sourceHeight = cached.originalHeight;
				primaryView_.zoom.set_source({primaryView_.sourceWidth, primaryView_.sourceHeight});
				primaryLoading_.seed_thumbnail(cached.width, cached.height);
			}
		}
		rebuild_properties();
		decodePending_ = primaryLoading_.needs_more();
		if (decodePending_) request_image({path, requestGeneration, width, height, false, false});
		rebuild_layout();
		invalidate();
		return true;
	}

	void ImageCanvas::invalidate_file(const std::filesystem::path& path)
	{
		if (path.empty()) return;
		std::erase_if(retainedImages_, [&path](const RetainedImage& image) { return paths::equal(image.path, path); });
		metadataCache_.erase(path);
		if (!paths::equal(path_, path)) return;
		const auto current = files::snapshot_file(path);
		if (current && current->exists)
		{
			clear_displayed_image();
			reset_thumbnail_cache();
			load(path);
		}
		else
		{
			clear_displayed_image();
			rebuild_properties();
			rebuild_layout();
			invalidate();
		}
	}

	void ImageCanvas::set_item_dimensions(const std::filesystem::path& path, const int width, const int height)
	{
		if (width <= 0 || height <= 0) return;
		const auto found = std::ranges::find_if(items_, [&path](const files::FolderItem& item)
		{ return paths::equal(item.path, path); });
		if (found == items_.end()) return;
		const auto index = static_cast<size_t>(found - items_.begin());
		// A photo's shape sets its tile's in a row of thumbnails, so knowing it can move the whole list.
		if (update_item_dimensions(index, width, height)) invalidate();
		else invalidate_item(static_cast<int>(index));
	}

	void ImageCanvas::clear_displayed_image()
	{
		stop_media();
		std::erase_if(retainedImages_, [this](const RetainedImage& image) { return paths::equal(image.path, path_); });
		initialImage_ = {};
		fullImage_ = {};
		halfImage_ = {};
		quarterImage_ = {};
		++imageGeneration_;
		pendingImage_.reset();
		decodePending_ = false;
		decodeFailed_ = false;
		path_.clear();
		primaryView_.sourceWidth = primaryView_.sourceHeight = 0;
		primaryView_.zoom.set_source({});
	}

	void ImageCanvas::clear_preview()
	{
		clear_displayed_image();
		primaryView_.zoom.set_fit();
		mediaScroller_.reset();
	}

	void ImageCanvas::invalidate_all_files()
	{
		retainedImages_.clear();
		metadataCache_.clear();
		metadataOrder_.clear();
		++metadataGeneration_;
		reset_thumbnail_cache();
		const auto current = path_;
		if (!current.empty()) invalidate_file(current);
		else rebuild_properties();
		invalidate();
	}

	void ImageCanvas::retain_displayed_image()
	{
		if (path_.empty() || displayedKind_ != files::ItemKind::image ||
		    (initialImage_.pixels.empty() && fullImage_.pixels.empty()))
			return;
		const auto existing = std::ranges::find_if(retainedImages_, [this](const RetainedImage& value)
		{ return paths::equal(value.path, path_); });
		if (existing != retainedImages_.end()) retainedImages_.erase(existing);
		retainedImages_.push_back(
			{path_, std::move(initialImage_), std::move(fullImage_), std::move(halfImage_), std::move(quarterImage_)});
		trim_retained_images();
	}

	bool ImageCanvas::restore_retained_image(const std::filesystem::path& path, const std::uint64_t generation)
	{
		const auto found = std::ranges::find_if(retainedImages_, [&path](const RetainedImage& value)
		{ return paths::equal(value.path, path); });
		if (found == retainedImages_.end()) return false;
		initialImage_ = std::move(found->initial);
		fullImage_ = std::move(found->full);
		halfImage_ = std::move(found->half);
		quarterImage_ = std::move(found->quarter);
		retainedImages_.erase(found);
		const auto* best = !fullImage_.pixels.empty() ? &fullImage_ : &initialImage_;
		primaryView_.sourceWidth = best->originalWidth ? best->originalWidth : best->width;
		primaryView_.sourceHeight = best->originalHeight ? best->originalHeight : best->height;
		primaryView_.zoom.set_source({primaryView_.sourceWidth, primaryView_.sourceHeight});
		primaryLoading_.apply(generation, ui::LoadingModel::Phase::source, best->width, best->height);
		return true;
	}

	void ImageCanvas::trim_retained_images()
	{
		constexpr std::uint64_t pixelBudget = 64ull * 1024 * 1024;
		const auto pixels = [](const files::DecodedImage& image)
		{
			return static_cast<std::uint64_t>((std::max)(0, image.width)) * (std::max)(0, image.height);
		};
		std::uint64_t total = 0;
		for (const auto& entry : retainedImages_)
			total += pixels(entry.initial) + pixels(entry.full) + pixels(entry.half) + pixels(entry.quarter);
		while (total > pixelBudget && retainedImages_.size() > 1)
		{
			const auto& entry = retainedImages_.front();
			total -= pixels(entry.initial) + pixels(entry.full) + pixels(entry.half) + pixels(entry.quarter);
			retainedImages_.pop_front();
		}
	}

	void ImageCanvas::request_comparison_image(const int index)
	{
		if (index < 0 || index >= static_cast<int>(items_.size()) || !has_thumbnail(items_[index].kind)) return;
		const auto requestedPath = files_[index];
		const bool needsFullSize = !comparisonView_.zoom.is_fit() || (quickZoom_ && activeComparison_);
		if (paths::equal(requestedPath, comparisonPath_) && !comparisonImage_.pixels.empty() &&
		    (!needsFullSize || (comparisonImage_.width == comparisonImage_.originalWidth &&
		                        comparisonImage_.height == comparisonImage_.originalHeight)))
			return;
		comparisonPath_ = requestedPath;
		const std::uint64_t requestGeneration = ++comparisonGeneration_;
		comparisonLoading_.begin(requestGeneration, (std::max)(1, comparisonView_.bounds.width),
		                         (std::max)(1, comparisonView_.bounds.height),
		                         comparisonView_.sourceWidth > 0 && comparisonView_.sourceHeight > 0);
		request_image({comparisonPath_, requestGeneration, (std::max)(1, comparisonView_.bounds.width),
		               (std::max)(1, comparisonView_.bounds.height), needsFullSize, true});
	}

	void ImageCanvas::set_thumbnail_size(const int size)
	{
		const int value = std::clamp(size, 64, 256);
		if (thumbnailSize_ == value) return;
		if (fullscreen_)
			stripOffset_ = static_cast<int>(
				(std::min)(static_cast<std::int64_t>(INT_MAX),
			               static_cast<std::int64_t>(stripOffset_) * (value + 24) / (thumbnailSize_ + 24)));
		thumbnailSize_ = value;
		rebuild_layout();
		queue_thumbnails();
		invalidate();
	}

	void ImageCanvas::resize_strip_at(const int x)
	{
		const int range = (std::max)(1, stripSizeBounds_.width - 1);
		const int offset = std::clamp(x - stripSizeBounds_.x, 0, range);
		const int value = 64 + offset * 192 / range;
		if (commandHandlers_.resizeThumbnails) commandHandlers_.resizeThumbnails(value);
		else set_thumbnail_size(value);
	}

	void ImageCanvas::queue_thumbnails()
	{
		if (fullscreen_ && (immersive_zoom() || !thumbnailsExpanded_)) return;
		if (!fullscreen_ && mode_ == ItemMode::single) return;
		constexpr size_t maximumBatch = 8;
		constexpr size_t prefetchRadius = 16;
		constexpr size_t residencyBudget = 512;
		// During a slider drag reuse a size tier rather than decoding the same image for every pixel. A row of
		// thumbnails is as high as the size and a tile as wide as its picture's shape, so a wide one is allowed twice
		// the width.
		const int decodeSize = metric((thumbnailSize_ + 63) / 64 * 64);
		const size_t count = files_.size();
		size_t firstVisible = count;
		size_t lastVisible = 0;
		for (const auto& child : itemFlow_.children)
			if (child.id >= 0 && static_cast<size_t>(child.id) < count && child.bounds.intersects(itemsViewport_))
			{
				const auto index = static_cast<size_t>(child.id);
				firstVisible = (std::min)(firstVisible, index);
				lastVisible = (std::max)(lastVisible, index);
			}
		const bool visibleKnown = firstVisible < count;
		const size_t first = visibleKnown && firstVisible > prefetchRadius ? firstVisible - prefetchRadius : 0;
		const size_t last = visibleKnown ? (std::min)(count - 1, lastVisible + prefetchRadius) : 0;
		std::vector<ThumbnailRequest> batch;
		const auto append = [&](const size_t begin, const size_t end)
		{
			for (size_t index = begin; index < end && batch.size() < maximumBatch; ++index)
			{
				if (index >= items_.size() || !has_thumbnail(items_[index].kind)) continue;
				if (fullscreen_ && items_[index].kind != files::ItemKind::image) continue;
				const auto state = thumbnailStates_[index];
				const auto& existing = thumbnails_[index];
				const bool improve = state == ThumbnailState::resident && !existing.pixels.empty() &&
				                     existing.requestedEdge < decodeSize &&
				                     (existing.width < existing.originalWidth ||
				                      existing.height < existing.originalHeight);
				if (!improve && state != ThumbnailState::none && state != ThumbnailState::evicted) continue;
				thumbnailStates_[index] = ThumbnailState::queued;
				batch.push_back({files_[index], generation_, index, decodeSize * 2, decodeSize});
			}
		};
		if (visibleKnown && !thumbnailsInFlight_)
		{
			append(firstVisible, lastVisible + 1);
			append(lastVisible + 1, last + 1);
			append(first, firstVisible);
		}
		// An entry inside the prefetch window must go back on the deque: dropping it leaves the
		// thumbnail resident, untracked and therefore unevictable for the rest of the session.
		for (size_t attempts = thumbnailResidency_.size();
		     visibleKnown && attempts-- && thumbnailResidency_.size() > residencyBudget;)
		{
			const size_t index = thumbnailResidency_.front();
			thumbnailResidency_.pop_front();
			if (index >= thumbnailStates_.size()) continue;
			if (index >= first && index <= last)
			{
				thumbnailResidency_.push_back(index);
				continue;
			}
			if (thumbnailStates_[index] != ThumbnailState::resident) continue;
			thumbnails_[index] = {};
			thumbnailStates_[index] = ThumbnailState::evicted;
		}
		if (!batch.empty())
		{
			thumbnailsInFlight_ = true;
			// Made here, on the UI thread, and called there as the worker's results land: nothing once the canvas has
			// gone.
			auto apply = scope_.guard([this](ThumbnailResult result) { apply_thumbnail(std::move(result)); });
			// The batch is only re-primed once its results have landed, so each new batch is chosen from the viewport
			// as it stands then rather than as it was.
			auto landed = scope_.guard([this]
			{
				thumbnailsInFlight_ = false;
				if (mode_ == ItemMode::items && !fullscreen_)
				{
					rebuild_layout();
					invalidate();
				}
				queue_thumbnails();
			});
			if (!work::queue(work::Queue::thumbnail, [apply, landed, batch = std::move(batch)]
			{
				const auto exiting = work::exit_token();
				for (const auto& request : batch)
				{
					if (exiting.stop_requested()) return;
					ThumbnailResult result;
					try
					{
						result = decode_thumbnail(request);
					}
					catch (...)
					{
						result = {};
						static_cast<ThumbnailRequest&>(result) = request;
						result.requestedEdge = request.height;
						result.width = result.height = 0;
					}
					::platform::run_ui([apply, result = std::move(result)]() mutable { apply(std::move(result)); });
				}
				::platform::run_ui(landed);
			}))
			{
				thumbnailsInFlight_ = false;
				for (auto& state : thumbnailStates_)
					if (state == ThumbnailState::queued) state = ThumbnailState::none;
				diagnostics::write(L"The thumbnail worker is unavailable.\n");
			}
		}
		if (progressHandler_)
		{
			size_t visible = 0, settled = 0;
			if (visibleKnown)
				for (const auto& cell : itemFlow_.children)
				{
					if (cell.id < 0 || !cell.bounds.intersects(itemsViewport_)) continue;
					const auto index = static_cast<size_t>(cell.id);
					if (index >= items_.size() || !has_thumbnail(items_[index].kind)) continue;
					++visible;
					if (thumbnailStates_[index] == ThumbnailState::resident || !thumbnails_[index].pixels.empty())
						++settled;
				}
			progressHandler_(settled, visible);
		}
	}

	bool ImageCanvas::collage_active() const
	{
		return !fullscreen_ && selection_.size() > 1 && display_form() == display::Form::summary;
	}

	void ImageCanvas::rebuild_collage()
	{
		constexpr size_t maximumCells = 24;
		std::vector<int> wanted;
		if (collage_active())
		{
			wanted.reserve((std::min)(maximumCells, selection_.size()));
			for (const int index : selection_.selected())
			{
				if (wanted.size() >= maximumCells) break;
				if (index >= 0 && index < static_cast<int>(files_.size())) wanted.push_back(index);
			}
		}
		// A marquee drag calls this on every mouse move, so an unchanged cell set must not
		// invalidate the decodes already in flight for it. Re-sorting keeps the indices and
		// changes what they mean, so identity is the path, not the index.
		if (std::ranges::equal(wanted, collage_, [this](const int index, const CollageCell& cell)
		{ return index == cell.index && paths::equal(files_[index], cell.path); }))
			return;

		auto previous = std::move(collage_);
		collage_.clear();
		collage_.reserve(wanted.size());
		++collageGeneration_;
		if (wanted.empty())
		{
			collageDecodeSize_ = 0;
			return;
		}
		for (const int index : wanted)
		{
			const auto carried = std::ranges::find_if(previous, [this, index](const CollageCell& cell)
			{ return cell.state == ThumbnailState::resident && paths::equal(cell.path, files_[index]); });
			if (carried != previous.end())
			{
				CollageCell cell = std::move(*carried);
				cell.index = index;
				cell.bounds = {};
				collage_.push_back(std::move(cell));
				continue;
			}
			CollageCell cell;
			cell.index = index;
			cell.path = files_[index];
			cell.kind = items_[index].kind;
			cell.source = {items_[index].width, items_[index].height};
			if (!has_thumbnail(cell.kind))
			{
				cell.image = typeIcons_[static_cast<size_t>(cell.kind)];
				cell.source = {cell.image.width, cell.image.height};
				cell.state = ThumbnailState::skipped;
			}
			else if (static_cast<size_t>(index) < thumbnails_.size() && !thumbnails_[index].pixels.empty())
			{
				// The cached thumbnail stands in until the cell-sized decode lands.
				const auto& thumbnail = thumbnails_[index];
				cell.image = {thumbnail.width, thumbnail.height, thumbnail.pixels, thumbnail.originalWidth,
				              thumbnail.originalHeight};
				if (cell.source.width <= 0 || cell.source.height <= 0)
					cell.source = {thumbnail.originalWidth, thumbnail.originalHeight};
			}
			collage_.push_back(std::move(cell));
		}
		primaryView_.zoom.set_fit();
	}

	void ImageCanvas::arrange_collage()
	{
		if (collage_.empty()) return;
		std::vector<app::sizei> dimensions;
		dimensions.reserve(collage_.size());
		for (const auto& cell : collage_)
			dimensions.push_back(cell.source.width > 0 && cell.source.height > 0 ? cell.source : app::sizei{4, 3});
		const auto cells = ui::layout_collage(primaryView_.bounds, dimensions);
		for (size_t index = 0; index < collage_.size(); ++index)
			collage_[index].bounds = index < cells.size() ? cells[index] : app::recti{};
		queue_collage();
	}

	void ImageCanvas::queue_collage()
	{
		if (collage_.empty() || collageInFlight_) return;
		int longest = 0;
		for (const auto& cell : collage_)
			longest = (std::max)(longest, (std::max)(cell.bounds.width, cell.bounds.height));
		if (longest <= 0) return;
		// One size serves every cell, so the ceiling falls as the cell count rises: a crowded cell is
		// small anyway, and this is what bounds the pixels a collage can hold resident. Growing the
		// selection must lower it again, or 24 new cells inherit the size two cells earned.
		const int ceiling = metric(collage_.size() <= 4 ? 1024 : collage_.size() <= 9 ? 640 : 384);
		const int decodeSize = std::clamp(longest, metric(192), ceiling);
		collageDecodeSize_ = (std::min)(collageDecodeSize_, ceiling);
		if (decodeSize > collageDecodeSize_ * 3 / 2)
		{
			// A materially larger cell deserves a sharper decode; the current image stays on show
			// until the replacement lands. Shrinking never re-decodes, so a resize cannot oscillate.
			collageDecodeSize_ = decodeSize;
			for (auto& cell : collage_)
				if (cell.state == ThumbnailState::resident &&
				    (cell.image.originalWidth > cell.image.width || cell.image.originalHeight > cell.image.height))
					cell.state = ThumbnailState::none;
		}
		std::vector<std::pair<size_t, std::filesystem::path>> batch;
		for (size_t index = 0; index < collage_.size(); ++index)
			if (collage_[index].state == ThumbnailState::none)
			{
				collage_[index].state = ThumbnailState::queued;
				batch.emplace_back(index, collage_[index].path);
			}
		if (batch.empty()) return;
		collageInFlight_ = true;
		const std::uint64_t generation = collageGeneration_;
		const int requestSize = collageDecodeSize_;
		// Made here, on the UI thread, and called there as the worker's cells land: nothing once the canvas has gone.
		auto apply = scope_.guard([this, generation](const size_t cell, files::DecodedImage image)
		{ apply_collage(generation, cell, std::move(image)); });
		auto landed = scope_.guard([this]
		{
			collageInFlight_ = false;
			rebuild_layout();
			invalidate();
		});
		work::queue(work::Queue::thumbnail, [apply, landed, requestSize, batch = std::move(batch)]
		{
			const auto exiting = work::exit_token();
			for (const auto& [cell, path] : batch)
			{
				if (exiting.stop_requested()) return;
				files::DecodedImage image;
				try
				{
					image = files::load_thumbnail(path, requestSize, requestSize);
				}
				catch (...)
				{
					image = {};
				}
				::platform::run_ui([apply, cell, image = std::move(image)]() mutable
				{ apply(cell, std::move(image)); });
			}
			::platform::run_ui(landed);
		});
	}

	void ImageCanvas::apply_collage(const std::uint64_t generation, const size_t cell, files::DecodedImage image)
	{
		if (generation != collageGeneration_ || cell >= collage_.size()) return;
		auto& target = collage_[cell];
		if (image.pixels.empty())
		{
			target.state = ThumbnailState::skipped;
			return;
		}
		const auto layoutChanged = target.index >= 0 &&
		                           update_item_dimensions(static_cast<size_t>(target.index), image.originalWidth,
		                                                  image.originalHeight);
		target.source = image.originalWidth > 0 ? app::sizei{image.originalWidth, image.originalHeight}
		                                        : app::sizei{image.width, image.height};
		target.image = std::move(image);
		target.state = ThumbnailState::resident;
		if (layoutChanged) invalidate();
		else invalidate_image_pane();
	}

	void ImageCanvas::paint_collage(const ui::CanvasRenderer& renderer) const
	{
		const int gap = metric(4);
		for (const auto& cell : collage_)
		{
			const app::recti frame{cell.bounds.x + gap / 2, cell.bounds.y + gap / 2, cell.bounds.width - gap,
			                       cell.bounds.height - gap};
			if (frame.is_empty()) continue;
			if (cell.image.pixels.empty())
			{
				renderer.fill(frame, theme::color_of(theme::Role::face));
			}
			else
			{
				const bool alpha = cell.kind != files::ItemKind::image &&
				                   typeIconAlpha_[static_cast<size_t>(cell.kind)];
				renderer.image({cell.image.width, cell.image.height, cell.image.pixels, alpha},
				               ui::fit_centered({cell.image.width, cell.image.height}, frame));
			}
			if (cell.index == selection_.focus())
				renderer.outline(frame, theme::color_of(theme::Role::highlight), metric(2));
		}
	}

	void ImageCanvas::request_image(ImageRequest request)
	{
		(request.comparison ? pendingComparison_ : pendingImage_) = std::move(request);
		pump_image();
	}

	void ImageCanvas::pump_image()
	{
		if (imageInFlight_) return;
		std::optional<ImageRequest> request;
		if (pendingImage_) request = std::exchange(pendingImage_, std::nullopt);
		else if (pendingComparison_) request = std::exchange(pendingComparison_, std::nullopt);
		else return;
		imageInFlight_ = true;
		// Made here, on the UI thread, and called there once the worker has decoded: nothing once the canvas has gone.
		auto apply = scope_.guard([this](ImageResult result) { apply_image(std::move(result)); });
		work::queue(work::Queue::image, [apply, request = std::move(*request)]
		{
			ImageResult result;
			static_cast<ImageRequest&>(result) = request;
			try
			{
				// A video compared shows its poster.
				if (files::classify(result.path) == files::ItemKind::video)
					result.image = files::load_thumbnail(result.path, result.width, result.height);
				else
					result.image = result.fullSize ? files::load_shown_image(result.path, 0, 0)
					                               : files::load_shown_image(result.path, result.width, result.height);
				if (result.fullSize && !result.comparison && !result.image.pixels.empty())
				{
					const double fitScale = (std::min)(static_cast<double>(result.width) / result.image.width,
					                                   static_cast<double>(result.height) / result.image.height);
					if (fitScale <= 0.25)
					{
						auto half = files::downsample_bgra_2x(result.image);
						result.quarter = files::downsample_bgra_2x(half);
					}
					else if (fitScale <= 0.5) result.half = files::downsample_bgra_2x(result.image);
				}
			}
			catch (...)
			{
				result.image = {};
				result.half = {};
				result.quarter = {};
			}
			::platform::run_ui([apply, result = std::move(result)]() mutable { apply(std::move(result)); });
		});
	}

	ImageCanvas::ThumbnailResult ImageCanvas::decode_thumbnail(const ThumbnailRequest& request)
	{
		ThumbnailResult result;
		static_cast<ThumbnailRequest&>(result) = request;
		// The row height the thumbnail was made for; a wide picture may be up to twice that across.
		result.requestedEdge = request.height;
		auto image = files::load_thumbnail(result.path, result.width, result.height);
		result.width = image.width;
		result.height = image.height;
		result.pixels = std::move(image.pixels);
		result.originalWidth = image.originalWidth;
		result.originalHeight = image.originalHeight;
		return result;
	}

	void ImageCanvas::apply_thumbnail(ThumbnailResult result)
	{
		if (result.generation != generation_ || result.index >= thumbnails_.size()) return;
		const auto layoutChanged = update_item_dimensions(result.index, result.originalWidth, result.originalHeight);
		auto& cached = thumbnails_[result.index];
		if (!cached.requestedEdge)
		{
			thumbnailsComplete_ = (std::min)(thumbnailsComplete_ + 1, thumbnailTarget_);
			thumbnailResidency_.push_back(result.index);
		}
		if (!result.pixels.empty() || cached.pixels.empty())
			cached = {result.width,         result.height,         std::move(result.pixels),
			          result.originalWidth, result.originalHeight, result.requestedEdge};
		else cached.requestedEdge = result.requestedEdge;
		thumbnailStates_[result.index] = ThumbnailState::resident;
		if (displayedKind_ == files::ItemKind::video && paths::equal(path_, result.path) &&
		    !thumbnails_[result.index].pixels.empty())
		{
			mediaHasPoster_ = true;
			const auto& thumbnail = thumbnails_[result.index];
			initialImage_ = {thumbnail.width, thumbnail.height, thumbnail.pixels, thumbnail.originalWidth,
			                 thumbnail.originalHeight};
			primaryView_.sourceWidth = thumbnail.width;
			primaryView_.sourceHeight = thumbnail.height;
			primaryView_.zoom.set_source({thumbnail.width, thumbnail.height});
			rebuild_layout();
			invalidate();
		}
		if (layoutChanged) invalidate();
		else invalidate_item(static_cast<int>(result.index));
	}

	bool ImageCanvas::update_item_dimensions(const size_t index, const int width, const int height)
	{
		if (width <= 0 || height <= 0 || index >= items_.size()) return false;
		auto& item = items_[index];
		if (item.width == width && item.height == height) return false;
		item.width = width;
		item.height = height;
		// Only a row of thumbnails takes its tiles' shapes from the pictures.
		return mode_ == ItemMode::items && !fullscreen_ && has_thumbnail(item.kind) && !group_details(item.kind);
	}

	void ImageCanvas::apply_image(ImageResult result)
	{
		imageInFlight_ = false;
		const bool comparison = result.comparison;
		// A superseded full-size decode still ends the pending request that blocks the next one.
		if (result.fullSize && !comparison) fullSizePending_ = false;
		bool changed = false;
		if (!comparison && result.generation == imageGeneration_)
		{
			if (result.image.pixels.empty())
			{
				if (primaryLoading_.fail(result.generation, ui::LoadingModel::Failure::unreadable))
				{
					decodePending_ = false;
					decodeFailed_ = true;
					changed = true;
				}
			}
			else
			{
				const bool decodedFullSize = result.image.width == result.image.originalWidth &&
				                             result.image.height == result.image.originalHeight;
				primaryLoading_.cap_need_to_source(result.image.originalWidth, result.image.originalHeight);
				if (!primaryLoading_.apply(result.generation, ui::LoadingModel::Phase::source, result.image.width,
				                           result.image.height))
				{
					pump_image();
					return;
				}
				decodePending_ = primaryLoading_.needs_more();
				decodeFailed_ = false;
				if (result.fullSize || decodedFullSize)
				{
					fullImage_ = std::move(result.image);
					halfImage_ = std::move(result.half);
					quarterImage_ = std::move(result.quarter);
				}
				else initialImage_ = std::move(result.image);
				const auto& dimensions = result.fullSize || decodedFullSize ? fullImage_ : initialImage_;
				primaryView_.sourceWidth = dimensions.originalWidth ? dimensions.originalWidth : dimensions.width;
				primaryView_.sourceHeight = dimensions.originalHeight ? dimensions.originalHeight : dimensions.height;
				primaryView_.zoom.set_source({primaryView_.sourceWidth, primaryView_.sourceHeight});
				path_ = result.path;
				const auto item = std::ranges::find_if(files_, [this](const std::filesystem::path& value)
				{ return paths::equal(value, path_); });
				if (item != files_.end())
					update_item_dimensions(static_cast<size_t>(item - files_.begin()), primaryView_.sourceWidth,
					                       primaryView_.sourceHeight);
				rebuild_properties();
				changed = true;
				if (!primaryView_.zoom.is_fit() || quickZoom_) request_full_image();
			}
		}
		else if (comparison && result.generation == comparisonGeneration_)
		{
			if (result.image.pixels.empty())
				changed = comparisonLoading_.fail(result.generation, ui::LoadingModel::Failure::unreadable);
			else
			{
				comparisonLoading_.cap_need_to_source(result.image.originalWidth, result.image.originalHeight);
				if (comparisonLoading_.apply(result.generation, ui::LoadingModel::Phase::source, result.image.width,
				                             result.image.height))
				{
					comparisonImage_ = std::move(result.image);
					comparisonView_.sourceWidth = comparisonImage_.originalWidth ? comparisonImage_.originalWidth
					                                                             : comparisonImage_.width;
					comparisonView_.sourceHeight = comparisonImage_.originalHeight ? comparisonImage_.originalHeight
					                                                               : comparisonImage_.height;
					comparisonView_.zoom.set_source({comparisonView_.sourceWidth, comparisonView_.sourceHeight});
					changed = true;
				}
			}
		}
		pump_image();
		if (changed)
		{
			if (comparison_active()) update_compare_pixel_equality();
			rebuild_layout();
			queue_thumbnails();
			invalidate();
		}
	}

	void ImageCanvas::request_full_image()
	{
		if (path_.empty() || !fullImage_.pixels.empty() || fullSizePending_) return;
		primaryLoading_.require(primaryView_.sourceWidth, primaryView_.sourceHeight);
		fullSizePending_ = true;
		request_image({path_, imageGeneration_, (std::max)(1, primaryView_.bounds.width),
		               (std::max)(1, primaryView_.bounds.height), true, false});
	}

	const files::DecodedImage* ImageCanvas::displayed_image() const
	{
		const bool needsFull = quickZoom_ || !primaryView_.zoom.is_fit();
		if (needsFull && !fullImage_.pixels.empty()) return &fullImage_;
		const double scale = effective_scale(false);
		const int neededWidth = (std::max)(1, static_cast<int>(std::lround(primaryView_.sourceWidth * scale)));
		const int neededHeight = (std::max)(1, static_cast<int>(std::lround(primaryView_.sourceHeight * scale)));
		for (const auto* candidate : {&quarterImage_, &halfImage_, &initialImage_, &fullImage_})
			if (!candidate->pixels.empty() && candidate->width >= neededWidth && candidate->height >= neededHeight)
				return candidate;
		const files::DecodedImage* largest = nullptr;
		for (const auto* candidate : {&initialImage_, &quarterImage_, &halfImage_, &fullImage_})
			if (!candidate->pixels.empty() && (!largest || static_cast<size_t>(candidate->width) * candidate->height >
			                                                   static_cast<size_t>(largest->width) * largest->height))
				largest = candidate;
		return largest;
	}
}
