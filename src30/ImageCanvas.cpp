// ImageWalker by Zac Walker
// Implements the retained two-pane image preview, selection summary, thumbnail browser, and background decoding.

#include "ImageCanvas.h"
#include "DesktopServices.h"
#include "DiagnosticLog.h"
#include "MediaPlayer.h"
#include "RetroView.h"
#include "Files.h"
#include "Format.h"
#include "Paths.h"
#include "Media.h"
#include "OtherScreen.h"
#include "Theme.h"
#include "Work.h"

#include <libdesktop/ui/elements.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace iw
{
	namespace
	{
		bool has_thumbnail(const files::ItemKind kind)
		{
			return kind == files::ItemKind::image || kind == files::ItemKind::video;
		}

		// What full screen and a slideshow show: photos, videos and sounds.
		bool is_viewable(const files::ItemKind kind)
		{
			return kind == files::ItemKind::image || media::is_media(kind);
		}

		// The details' columns: what each heading says, what a click on it sorts by, and its share of a row's width.
		enum class DetailColumn : std::uint8_t
		{
			name,
			modified,
			type,
			size,
			dimensions,
			duration
		};
		constexpr std::array detail_labels{L"Name", L"Date modified", L"Type", L"Size", L"Dimensions", L"Duration"};
		constexpr std::array detail_fields{files::SortField::name,       files::SortField::modified,
		                                   files::SortField::type,       files::SortField::size,
		                                   files::SortField::dimensions, files::SortField::duration};
		constexpr std::array detail_weights{28, 20, 14, 12, 14, 12};

		// The columns a group's details show, as Diffractor chooses them for a kind: what tells one of the kind from
		// another first, so a narrow list keeps those.
		std::span<const DetailColumn> detail_columns(const files::ItemKind kind)
		{
			using enum DetailColumn;
			static constexpr std::array folders{name, modified, type};
			static constexpr std::array photos{name, dimensions, size, modified, type};
			static constexpr std::array videos{name, duration, dimensions, size, modified, type};
			static constexpr std::array sounds{name, duration, size, modified, type};
			static constexpr std::array others{name, size, modified, type};
			switch (kind)
			{
			case files::ItemKind::folder: return folders;
			case files::ItemKind::image: return photos;
			case files::ItemKind::video: return videos;
			case files::ItemKind::audio: return sounds;
			case files::ItemKind::document:
			case files::ItemKind::other: break;
			}
			return others;
		}

		struct DetailCell
		{
			DetailColumn column{};
			app::recti bounds;
		};

		// As many of a group's columns as the width gives the name and each other column its least, each a share of
		// the width by its weight.
		std::vector<DetailCell> detail_cells(const files::ItemKind kind, const app::recti bounds, const int nameLeast,
		                                     const int least)
		{
			const auto wanted = detail_columns(kind);
			size_t count = 1;
			while (count < wanted.size() && nameLeast + static_cast<int>(count) * least <= bounds.width) ++count;
			int total = 0;
			for (size_t index = 0; index < count; ++index) total += detail_weights[static_cast<size_t>(wanted[index])];
			std::vector<DetailCell> cells;
			cells.reserve(count);
			int consumed = 0;
			int weight = 0;
			for (size_t index = 0; index < count; ++index)
			{
				weight += detail_weights[static_cast<size_t>(wanted[index])];
				const int right = static_cast<int>(static_cast<std::int64_t>(bounds.width) * weight / total);
				cells.push_back({wanted[index], {bounds.x + consumed, bounds.y, right - consumed, bounds.height}});
				consumed = right;
			}
			return cells;
		}

		// One step of a running FNV-1a hash, for a number that changes when anything laid out does.
		constexpr std::uint64_t mix(const std::uint64_t key, const std::int64_t value)
		{
			return (key ^ static_cast<std::uint64_t>(value)) * 1099511628211ull;
		}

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
				const int height = (std::max)(1, static_cast<int>(static_cast<std::int64_t>(width) * size.cy / size.cx));
				const int tallest = core::round(160 * mc.scale_factor);
				if (height <= tallest) return {width, height};
				return {(std::max)(1, static_cast<int>(static_cast<std::int64_t>(tallest) * size.cx / size.cy)), tallest};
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

	ImageCanvas::ImageCanvas() = default;

	ImageCanvas::~ImageCanvas()
	{
		if (holdingScreen_) ::platform::enable_screen_saver(true);
		if (scrollBubble_) scrollBubble_->hide();
		scrollBubble_.reset();
		if (frame_) frame_->destroy();
		binding_.reset();
	}

	bool ImageCanvas::create(const ::ui::frame_ptr& parent)
	{
		// The type icons, by kind, in the order files::ItemKind names them.
		constexpr std::array resources{"folder.bmp", "photo.bmp", "document.bmp", "video.bmp", "audio.bmp", "other.bmp"};
		for (size_t index = 0; index < resources.size(); ++index)
		{
			bool hasAlpha = false;
			typeIcons_[index] = files::embedded_bitmap(resources[index], &hasAlpha);
			typeIconAlpha_[index] = hasAlpha;
			detailTypeIcons_[index] = typeIcons_[index];
			while (detailTypeIcons_[index].width > 32 || detailTypeIcons_[index].height > 32)
				detailTypeIcons_[index] = files::downsample_bgra_2x(detailTypeIcons_[index]);
		}
		if (!parent) return false;
		binding_ = std::shared_ptr<::ui::frame_host>(this, [](::ui::frame_host*) {});
		frame_ = parent->create_frame(binding_, theme::pane_style());
		if (!frame_ || frame_ == ::ui::no_frame())
		{
			frame_.reset();
			return false;
		}
		create_transport();
		create_retro();
		return true;
	}

	void ImageCanvas::restore_surface()
	{
		if (!frame_) return;
		thumbnailMap_.free_graphics_resources();
		itemsMap_.free_graphics_resources();
		itemsMapKey_ = ~0ull;
		rebuild_layout();
		queue_thumbnails();
		invalidate();
	}

	void ImageCanvas::set_dpi(const unsigned int dpi)
	{
		const unsigned int value = dpi ? dpi : ui::default_dpi;
		if (dpi_ == value) return;
		dpi_ = value;

		const int detailSize = metric(32);
		for (size_t index = 0; index < typeIcons_.size(); ++index)
		{
			detailTypeIcons_[index] = typeIcons_[index];
			while (detailTypeIcons_[index].width / 2 >= detailSize && detailTypeIcons_[index].height / 2 >= detailSize)
				detailTypeIcons_[index] = files::downsample_bgra_2x(detailTypeIcons_[index]);
		}

		reset_thumbnail_cache();
		rebuild_layout();
		queue_thumbnails();
		invalidate();
	}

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
		displayedKind_ = item == items_.end()
		                     ? files::classify(path, std::filesystem::is_directory(files::native_path(path)))
		                     : item->kind;
		const app::recti client = frame_ ? ui::client_rect(frame_) : app::recti{};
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
		imageScroll_.offset = 0;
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
		imageScroll_.offset = 0;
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

	void ImageCanvas::set_splitter_position(const int position)
	{
		splitterPosition_ = position;
		rebuild_layout();
		invalidate();
	}

	bool ImageCanvas::image_hit(const app::pointi point) const
	{
		return !collage_active() && !media_preview() && displayed_image() && primaryView_.bounds.contains(point);
	}

	bool ImageCanvas::comparison_hit(const app::pointi point) const
	{
		return comparison_active() && !comparisonImage_.pixels.empty() && comparisonView_.bounds.contains(point);
	}

	bool ImageCanvas::inspect_hit(const app::pointi point) const
	{
		const bool comparison = comparison_hit(point);
		if (!comparison && !image_hit(point)) return false;
		const auto& target = view(comparison);
		return target.zoom.is_fit() && target.zoom.destination(target.bounds).contains(point);
	}

	bool ImageCanvas::immersive_zoom() const
	{
		if (collage_active()) return false;
		// Past what fits the pane the picture had before it was zoomed: the window gives it all its room then, and
		// measured against that room instead, a step of zoom would fit it again and the bars come back and forth.
		const auto exceedsFit = [](const ImageView& value)
		{
			return !value.zoom.is_fit() && value.zoom.effective_scale(value.normalBounds) >
			                                   value.zoom.fit_scale(value.normalBounds) + 1e-9;
		};
		return quickZoom_ || exceedsFit(primaryView_) || (comparison_active() && exceedsFit(comparisonView_));
	}

	double ImageCanvas::fit_scale(const bool comparison) const
	{
		const auto& value = view(comparison);
		return value.zoom.fit_scale(value.bounds);
	}

	double ImageCanvas::effective_scale(const bool comparison) const
	{
		if (quickZoom_ && activeComparison_ == comparison) return quickZoomScale_;
		const auto& value = view(comparison);
		return value.zoom.effective_scale(value.bounds);
	}

	app::recti ImageCanvas::image_destination(const double scale, const bool comparison) const
	{
		const auto& value = view(comparison);
		const bool quick = quickZoom_ && activeComparison_ == comparison;
		if (!quick) return value.zoom.destination_at_scale(value.bounds, scale);
		const int width = (std::max)(1, static_cast<int>(std::lround(value.sourceWidth * scale)));
		const int height = (std::max)(1, static_cast<int>(std::lround(value.sourceHeight * scale)));
		const double positionX = quickZoomX_;
		const double positionY = quickZoomY_;
		const int x = width > value.bounds.width
		                  ? value.bounds.x + static_cast<int>(positionX * (value.bounds.width - width))
		                  : value.bounds.x + (value.bounds.width - width) / 2;
		const int y = height > value.bounds.height
		                  ? value.bounds.y + static_cast<int>(positionY * (value.bounds.height - height))
		                  : value.bounds.y + (value.bounds.height - height) / 2;
		return {x, y, width, height};
	}

	void ImageCanvas::set_zoom(const double scale, const app::pointi focus)
	{
		if (media_preview()) return;
		const bool comparison = comparison_active() && activeComparison_;
		if (comparison && comparisonImage_.pixels.empty()) return;
		if (!comparison && (collage_active() || !displayed_image())) return;
		auto& value = view(comparison);
		const auto sourcePoint = value.zoom.source_at(value.bounds, focus);
		value.zoom.set_explicit(scale, value.bounds, focus);
		rebuild_layout();
		value.zoom.set_explicit_at_source(scale, value.bounds, focus, sourcePoint);
		if (zoomModeHandler_) zoomModeHandler_(immersive_zoom());
		if (frame_)
			frame_->set_cursor(immersive_zoom() ? ::platform::cursor::size_all : ::platform::cursor::normal);
		if (comparison) request_comparison_image(comparison_index());
		else request_full_image();
		invalidate();
	}

	void ImageCanvas::zoom_at(const double factor, const app::pointi focus)
	{
		step_zoom(factor >= 1.0 ? 1 : -1, focus);
	}

	void ImageCanvas::step_zoom(const int direction, const app::pointi focus)
	{
		const bool comparison = comparison_active() && activeComparison_;
		if ((comparison && comparisonImage_.pixels.empty()) ||
		    (!comparison && (collage_active() || !displayed_image())))
			return;
		auto& value = view(comparison);
		const auto sourcePoint = value.zoom.source_at(value.bounds, focus);
		// Stepped against the view at fit while the window shows its bars, and against all the room it has once
		// zoomed past that; zooming out past fit fits the picture again rather than leaving it a fraction short.
		const auto viewport = immersive_zoom() || value.normalBounds.width <= 0 ? value.bounds : value.normalBounds;
		const double before = value.zoom.effective_scale(viewport);
		const double normalFit = value.zoom.fit_scale(value.normalBounds);
		value.zoom.step(direction, viewport, focus);
		if (direction < 0 && !value.zoom.is_fit() && before > normalFit + 1e-9 &&
		    value.zoom.explicit_scale() <= normalFit + 1e-9)
			value.zoom.set_fit();
		if (value.zoom.is_fit())
		{
			rebuild_layout();
		}
		else
		{
			const double target = value.zoom.explicit_scale();
			rebuild_layout();
			value.zoom.set_explicit_at_source(target, value.bounds, focus, sourcePoint);
			if (comparison) request_comparison_image(comparison_index());
			else request_full_image();
		}
		if (zoomModeHandler_) zoomModeHandler_(immersive_zoom());
		if (frame_)
			frame_->set_cursor(immersive_zoom() ? ::platform::cursor::size_all : ::platform::cursor::normal);
		invalidate();
	}

	void ImageCanvas::reset_zoom(const double scale)
	{
		const app::recti bounds = active_view().bounds;
		set_zoom(scale, {bounds.x + bounds.width / 2, bounds.y + bounds.height / 2});
		active_view().zoom.set_center(0.5, 0.5);
		invalidate();
	}

	void ImageCanvas::pan_by(const int x, const int y)
	{
		auto& value = active_view();
		value.zoom.pan_by(value.bounds, x, y);
		invalidate();
	}

	void ImageCanvas::begin_quick_zoom(const app::pointi point)
	{
		activeComparison_ = comparison_hit(point);
		if (!image_hit(point) && !activeComparison_) return;
		const app::recti fittedImage = image_destination(fit_scale(activeComparison_), activeComparison_);
		if (!fittedImage.contains(point)) return;
		quickZoomScale_ = 1.0;
		quickZoomX_ = std::clamp(static_cast<double>(point.x - fittedImage.x) / (std::max)(1, fittedImage.width), 0.0,
		                         1.0);
		quickZoomY_ = std::clamp(static_cast<double>(point.y - fittedImage.y) / (std::max)(1, fittedImage.height), 0.0,
		                         1.0);
		quickZoom_ = true;
		if (activeComparison_) request_comparison_image(comparison_index());
		else request_full_image();
		rebuild_layout();
		if (zoomModeHandler_) zoomModeHandler_(true);
		if (frame_) frame_->set_cursor(::platform::cursor::size_all);
		invalidate();
	}

	void ImageCanvas::begin_inspect_candidate(const app::pointi point)
	{
		if (!inspect_hit(point)) return;
		activeComparison_ = comparison_hit(point);
		if (frame_) frame_->capture_pointer(true);
		begin_quick_zoom(point);
	}

	void ImageCanvas::commit_quick_zoom()
	{
		if (!quickZoom_) return;
		auto& value = active_view();
		const app::recti bounds = value.bounds;
		value.zoom.set_explicit(quickZoomScale_, bounds, {bounds.x + bounds.width / 2, bounds.y + bounds.height / 2});
		value.zoom.set_center(quickZoomX_, quickZoomY_);
		quickZoom_ = false;
		rebuild_layout();
		if (zoomModeHandler_) zoomModeHandler_(immersive_zoom());
		if (frame_) frame_->set_cursor(::platform::cursor::size_all);
		invalidate();
	}

	void ImageCanvas::update_quick_zoom(const app::pointi point)
	{
		if (!quickZoom_) return;
		const app::recti bounds = active_view().bounds;
		quickZoomX_ = std::clamp(static_cast<double>(point.x - bounds.x) / (std::max)(1, bounds.width), 0.0, 1.0);
		quickZoomY_ = std::clamp(static_cast<double>(point.y - bounds.y) / (std::max)(1, bounds.height), 0.0, 1.0);
		if (frame_) frame_->set_cursor(::platform::cursor::zoom);
		invalidate();
	}

	void ImageCanvas::cancel_quick_zoom()
	{
		if (!quickZoom_) return;
		quickZoom_ = false;
		rebuild_layout();
		if (zoomModeHandler_) zoomModeHandler_(immersive_zoom());
		if (frame_)
			frame_->set_cursor(immersive_zoom() ? ::platform::cursor::size_all : ::platform::cursor::normal);
		invalidate();
	}

	void ImageCanvas::end_quick_zoom()
	{
		if (frame_) frame_->capture_pointer(false);
		cancel_quick_zoom();
	}

	void ImageCanvas::set_files(std::vector<std::filesystem::path> files)
	{
		std::vector<files::FolderItem> items;
		items.reserve(files.size());
		for (auto& path : files) items.push_back({std::move(path), files::ItemKind::image});
		const size_t total = items.size();
		set_items(std::move(items), total);
	}

	void ImageCanvas::set_items(std::vector<files::FolderItem> items, const size_t totalItemCount)
	{
		std::vector<std::filesystem::path> selectedPaths;
		for (const int index : selection_.selected())
			if (index >= 0 && static_cast<size_t>(index) < files_.size()) selectedPaths.push_back(files_[index]);
		const auto path_at = [this](const int index)
		{
			return index >= 0 && index < static_cast<int>(files_.size()) ? files_[index] : std::filesystem::path{};
		};
		const auto focusedPath = path_at(selection_.focus());
		const auto fullscreenPrimaryPath = path_at(fullscreenSelection_.focus());
		const auto fullscreenSecondaryPath = path_at(fullscreenSelection_.secondary());
		items_ = std::move(items);
		files_.clear();
		files_.reserve(items_.size());
		for (const auto& item : items_) files_.push_back(item.path);
		totalItemCount_ = totalItemCount;
		itemBounds_.assign(files_.size(), {});
		hide_scroll_bubble();
		reset_thumbnail_cache();
		const auto index_of = [this](const std::filesystem::path& value)
		{
			const auto found = std::ranges::find_if(files_, [&value](const std::filesystem::path& candidate)
			{ return paths::equal(candidate, value); });
			return found == files_.end() ? -1 : static_cast<int>(found - files_.begin());
		};
		std::vector<int> selectedIndices;
		for (const auto& selectedPath : selectedPaths)
			if (const int index = index_of(selectedPath); index >= 0) selectedIndices.push_back(index);
		selection_.restore(static_cast<int>(files_.size()), selectedIndices, index_of(focusedPath));
		fullscreenSelection_.reset(static_cast<int>(files_.size()));
		// A refresh in full screen keeps the photo on show, and any comparison, as the selection.
		if (const int primary = index_of(fullscreenPrimaryPath); fullscreen_ && primary >= 0)
		{
			fullscreenSelection_.compare_select(primary, false);
			if (const int secondary = index_of(fullscreenSecondaryPath); secondary >= 0)
				fullscreenSelection_.compare_select(secondary, true);
		}
		// The shown file may have been moved, renamed or deleted; showing it would leave commands
		// acting on a different item from the one on screen.
		if (!path_.empty() && index_of(path_) < 0)
		{
			stop_media();
			std::error_code error;
			if (!std::filesystem::exists(files::native_path(path_), error) && !error) clear_displayed_image();
		}
		rebuild_properties();
		rebuild_collage();
		rebuild_layout();
		if (zoomModeHandler_) zoomModeHandler_(immersive_zoom());
		queue_thumbnails();
		if (progressHandler_) progressHandler_(mode_ == ItemMode::single ? thumbnailTarget_ : 0, thumbnailTarget_);
		invalidate();
	}

	void ImageCanvas::set_mode(const ItemMode mode)
	{
		mode_ = mode;
		rebuild_layout();
		ensure_visible(selection_.focus());
		queue_thumbnails();
		if (zoomModeHandler_) zoomModeHandler_(immersive_zoom());
		if (progressHandler_) progressHandler_(mode_ == ItemMode::single ? thumbnailTarget_ : 0, thumbnailTarget_);
		invalidate();
	}

	void ImageCanvas::set_detail_kinds(const std::uint32_t kinds)
	{
		if (detailKinds_ == kinds) return;
		detailKinds_ = kinds;
		rebuild_layout();
		ensure_visible(selection_.focus());
		queue_thumbnails();
		invalidate();
	}

	void ImageCanvas::set_fullscreen(const bool fullscreen)
	{
		if (fullscreen_ == fullscreen) return;
		// The video or sound on show plays on where full screen shows it too; anything else it shows loads afresh.
		if (fullscreen)
		{
			normalDisplayedPath_ = path_;
			normalZoom_ = primaryView_.zoom;
		}
		fullscreen_ = fullscreen;
		update_screen_saver();
		stripOffset_ = 0;
		comparisonImage_ = {};
		comparisonPath_.clear();
		comparisonView_.sourceWidth = comparisonView_.sourceHeight = 0;
		comparisonView_.zoom.set_source({});
		++comparisonGeneration_;
		pendingComparison_.reset();
		if (fullscreen_)
		{
			fullscreenSelection_.reset(static_cast<int>(files_.size()));
			// What the browser selected goes full screen: its first photo, video or sound, and a pair compared stays
			// compared.
			std::vector<int> shown;
			for (const int index : selection_.selected())
				if (index >= 0 && index < static_cast<int>(items_.size()) && is_viewable(items_[index].kind))
					shown.push_back(index);
			if (shown.empty())
			{
				const auto displayed = std::ranges::find_if(files_, [this](const std::filesystem::path& value)
				{ return paths::equal(value, path_); });
				if (displayed != files_.end() && is_viewable(items_[displayed - files_.begin()].kind))
					shown.push_back(static_cast<int>(displayed - files_.begin()));
			}
			if (shown.empty())
				if (const int first = next_viewable(-1, 1); first >= 0) shown.push_back(first);
			if (!shown.empty())
			{
				fullscreenSelection_.compare_select(shown.front(), false);
				load(files_[shown.front()]);
				if (shown.size() == 2 && display::comparable(items_[shown[0]].kind, items_[shown[1]].kind))
					select_fullscreen_item(shown[1], true);
			}
			else stop_media();
		}
		else
		{
			activeComparison_ = false;
			primaryView_.zoom = normalZoom_;
			if (!normalDisplayedPath_.empty()) load(normalDisplayedPath_);
			show_selection();
		}
		rebuild_properties();
		rebuild_collage();
		rebuild_layout();
		queue_thumbnails();
		if (selectionHandler_) selectionHandler_();
		invalidate();
	}

	void ImageCanvas::set_file_properties_visible(const bool visible)
	{
		if (propertiesExpanded_ == visible && comparisonPropertiesExpanded_ == visible) return;
		propertiesExpanded_ = visible;
		comparisonPropertiesExpanded_ = visible;
		rebuild_layout();
		invalidate();
	}

	void ImageCanvas::set_thumbnail_selector_visible(const bool visible)
	{
		if (thumbnailsExpanded_ == visible) return;
		thumbnailsExpanded_ = visible;
		rebuild_layout();
		queue_thumbnails();
		invalidate();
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

	void ImageCanvas::select_fullscreen_item(const int index, bool secondary)
	{
		if (index < 0 || index >= static_cast<int>(items_.size()) || !is_viewable(items_[index].kind)) return;
		// Only like is compared with like: anything else shown beside the photo replaces it.
		const int primary = fullscreenSelection_.focus();
		if (secondary && (primary < 0 || primary >= static_cast<int>(items_.size()) ||
		                  !display::comparable(items_[primary].kind, items_[index].kind)))
			secondary = false;
		fullscreenSelection_.compare_select(index, secondary);
		if (secondary)
		{
			if (index == fullscreenSelection_.focus())
			{
				comparisonImage_ = {};
				comparisonPath_.clear();
				activeComparison_ = false;
			}
			else
			{
				activeComparison_ = true;
				if (!paths::equal(comparisonPath_, files_[index]))
				{
					comparisonImage_ = {};
					comparisonView_.zoom.set_fit();
					comparisonView_.sourceWidth = comparisonView_.sourceHeight = 0;
					comparisonView_.zoom.set_source({});
				}
				request_comparison_image(index);
			}
		}
		else
		{
			activeComparison_ = false;
			comparisonImage_ = {};
			comparisonPath_.clear();
			comparisonView_.sourceWidth = comparisonView_.sourceHeight = 0;
			comparisonView_.zoom.set_source({});
			load(files_[index]);
		}
		ensure_visible(index);
		notify_selection();
	}

	void ImageCanvas::step_fullscreen_selection(const int direction, const bool secondary)
	{
		int index = secondary ? fullscreenSelection_.secondary() : fullscreenSelection_.focus();
		if (index < 0) index = fullscreenSelection_.focus();
		const int primary = fullscreenSelection_.focus();
		for (int candidate = index + direction; candidate >= 0 && candidate < static_cast<int>(items_.size());
		     candidate += direction)
			if (secondary ? primary >= 0 && display::comparable(items_[primary].kind, items_[candidate].kind)
			              : is_viewable(items_[candidate].kind))
			{
				select_fullscreen_item(candidate, secondary);
				return;
			}
	}

	void ImageCanvas::set_sort(const files::SortField field, const bool ascending)
	{
		sortField_ = field;
		sortAscending_ = ascending;
		invalidate();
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
			if (!work::queue(work::Queue::thumbnail,
			                          [this, alive = std::weak_ptr(alive_), batch = std::move(batch)]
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
					::platform::run_ui([this, alive, result = std::move(result)]() mutable
					{
						if (!alive.expired()) apply_thumbnail(std::move(result));
					});
				}
				// The batch is only re-primed once its results have landed, so each new batch
				// is chosen from the viewport as it stands then rather than as it was.
				::platform::run_ui([this, alive]
				{
					if (alive.expired()) return;
					thumbnailsInFlight_ = false;
					if (mode_ == ItemMode::items && !fullscreen_)
					{
						rebuild_layout();
						invalidate();
					}
					queue_thumbnails();
				});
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
		work::queue(work::Queue::thumbnail,
		                     [this, alive = std::weak_ptr(alive_), generation, requestSize, batch = std::move(batch)]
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
				::platform::run_ui([this, alive, generation, cell, image = std::move(image)]() mutable
				{
					if (!alive.expired()) apply_collage(generation, cell, std::move(image));
				});
			}
			::platform::run_ui([this, alive]
			{
				if (alive.expired()) return;
				collageInFlight_ = false;
				rebuild_layout();
				invalidate();
			});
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
		const auto layoutChanged = target.index >= 0 && update_item_dimensions(
			static_cast<size_t>(target.index), image.originalWidth, image.originalHeight);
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
		work::queue(work::Queue::image,
		                     [this, alive = std::weak_ptr(alive_), request = std::move(*request)]
		{
			ImageResult result;
			static_cast<ImageRequest&>(result) = request;
			try
			{
				// A video compared shows its poster.
				if (files::classify(result.path) == files::ItemKind::video)
					result.image = files::load_thumbnail(result.path, result.width, result.height);
				else
					result.image = result.fullSize
					                   ? files::load_shown_image(result.path, 0, 0)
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
			::platform::run_ui([this, alive, result = std::move(result)]() mutable
			{
				if (!alive.expired()) apply_image(std::move(result));
			});
		});
	}

	void ImageCanvas::pump_metadata(MetadataJob job)
	{
		if (job.generation != metadataGeneration_) return;
		if (informationProgressHandler_) informationProgressHandler_(job.offset, job.paths.size());
		if (job.offset >= job.paths.size())
		{
			apply_metadata(job);
			rebuild_layout();
			invalidate();
			return;
		}
		work::queue(work::Queue::metadata,
		                     [this, alive = std::weak_ptr(alive_), job = std::move(job)]() mutable
		{
			constexpr size_t chunk = 8;
			const size_t end = (std::min)(job.offset + chunk, job.paths.size());
			for (; job.offset < end; ++job.offset)
			{
				files::Metadata value;
				try
				{
					value = files::read_metadata(job.paths[job.offset]);
					value.colourProfile = files::read_colour_profile(job.paths[job.offset]);
				}
				catch (...)
				{
				}
				job.values.push_back(std::move(value));
			}
			::platform::run_ui([this, alive, job = std::move(job)]() mutable
			{
				if (!alive.expired()) pump_metadata(std::move(job));
			});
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
			rebuild_layout();
			queue_thumbnails();
			invalidate();
		}
	}

	void ImageCanvas::set_fit(const bool fit)
	{
		const bool comparison = comparison_active() && activeComparison_;
		// A collage has no one image to scale, and an explicit scale would size the pane to the
		// focused image instead of to the cells.
		if (!comparison && collage_active()) return;
		auto& value = view(comparison);
		if (fit)
		{
			value.zoom.set_fit();
			imageScroll_.offset = 0;
		}
		else
			value.zoom.set_explicit(1.0, value.bounds,
			                        {value.bounds.x + value.bounds.width / 2,
			                         value.bounds.y + value.bounds.height / 2});
		if (!fit)
		{
			if (comparison_active() && activeComparison_) request_comparison_image(comparison_index());
			else request_full_image();
		}
		rebuild_layout();
		if (zoomModeHandler_) zoomModeHandler_(immersive_zoom());
		queue_thumbnails();
		invalidate();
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

	void ImageCanvas::zoom(const double factor)
	{
		const app::recti bounds = active_view().bounds;
		step_zoom(factor >= 1.0 ? 1 : -1, {bounds.x + bounds.width / 2, bounds.y + bounds.height / 2});
	}

	bool ImageCanvas::cancel_transient_state()
	{
		if (quickZoom_)
		{
			end_quick_zoom();
			return true;
		}
		if (selectingZoom_ || panningImage_)
		{
			selectingZoom_ = false;
			panningImage_ = false;
			if (frame_) frame_->capture_pointer(false);
			invalidate();
			return true;
		}
		return false;
	}

	// Escape, as Diffractor unwinds it: what was turned on last comes off first - a press under way, a Commodore 64
	// running, the slideshow, a zoom, full screen - and last what plays pauses.
	bool ImageCanvas::back_out()
	{
		if (cancel_transient_state()) return true;
		if (retro_ && retro_->stop_machine()) return true;
		if (slideshow_)
		{
			set_slideshow(false);
			return true;
		}
		if (!active_view().zoom.is_fit())
		{
			set_fit(true);
			return true;
		}
		if (fullscreen_ && commandHandlers_.leaveFullscreen)
		{
			commandHandlers_.leaveFullscreen();
			return true;
		}
		if (media_playing())
		{
			player_->pause();
			update_transport();
			return true;
		}
		return false;
	}

	void ImageCanvas::on_window_destroy()
	{
		stop_media();
		if (retro_) retro_->clear();
		if (scrollBubble_) scrollBubble_->hide();
		scrollBubble_.reset();
		frame_.reset();
	}

	::platform::drop_effect ImageCanvas::drag_over(const ::platform::clipboard_data& data, ::platform::key_state,
	                                               core::pointi)
	{
		return data.has_drop_files() ? ::platform::drop_effect::copy : ::platform::drop_effect::none;
	}

	::platform::drop_effect ImageCanvas::drag_drop(::platform::clipboard_data& data, ::platform::key_state,
	                                               core::pointi)
	{
		if (!data.has_drop_files()) return ::platform::drop_effect::none;
		std::vector<std::filesystem::path> files;
		for (const auto& path : data.drop_paths()) files.push_back(::platform::to_stream_path(path));
		if (dropHandler_) dropHandler_(files);
		return ::platform::drop_effect::copy;
	}

	bool ImageCanvas::pointer(const InputEvent event, const core::pointi loc, const ::platform::key_state keys,
	                          const int wheel)
	{
		return handle_input(event, ui::mouse_input(frame_, loc, keys, leftButton_, wheel));
	}

	void ImageCanvas::on_pointer_move(const ::platform::pointer_event& e)
	{
		pointer(InputEvent::move, e.loc, ::platform::current_key_state());
	}

	void ImageCanvas::on_pointer_down(const ::platform::pointer_event& e)
	{
		if (e.button == ::platform::pointer_button::left)
		{
			leftButton_ = true;
			pointer(InputEvent::leftButtonDown, e.loc, e.keys);
		}
		else if (e.button == ::platform::pointer_button::right)
		{
			pointer(InputEvent::rightButtonDown, e.loc, e.keys);
		}
	}

	void ImageCanvas::on_pointer_up(const ::platform::pointer_event& e)
	{
		if (e.button == ::platform::pointer_button::left)
		{
			leftButton_ = false;
			pointer(InputEvent::leftButtonUp, e.loc, e.keys);
		}
		else if (e.button == ::platform::pointer_button::right)
		{
			pointer(InputEvent::rightButtonUp, e.loc, e.keys);
		}
	}

	void ImageCanvas::on_double_click(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left) return;
		leftButton_ = true;
		pointer(InputEvent::leftButtonDoubleClick, e.loc, e.keys);
	}

	void ImageCanvas::on_pointer_leave(const ::platform::pointer_event& /*e*/)
	{
		handle_input(InputEvent::leave);
	}

	bool ImageCanvas::on_wheel(const ::platform::wheel_event& e)
	{
		if (e.axis != ::platform::wheel_axis::vertical) return false;
		return pointer(InputEvent::wheel, e.loc, e.keys, e.delta);
	}

	bool ImageCanvas::key_down(const char32_t key, const ::platform::key_state keys)
	{
		return handle_input(InputEvent::keyDown, {}, ui::key_input(key, keys));
	}

	void ImageCanvas::context_menu(const app::pointi screenPoint)
	{
		ui::MouseInput input;
		input.screenPoint = screenPoint;
		input.point = frame_ ? app::pointi(frame_->screen_to_client(screenPoint)) : screenPoint;
		const auto keys = ::platform::current_key_state();
		input.control = keys.control;
		input.shift = keys.shift;
		handle_input(InputEvent::contextMenu, input);
	}

	// A pinch reaches the canvas as how far apart the fingers now are against where they started, on a scale of
	// 480 to the start, as the wheel's detents add up.
	bool ImageCanvas::on_pinch(const core::pointi loc, const int delta, const bool begins)
	{
		if (begins) pinchDistance_ = 480.0;
		else if (pinchDistance_ > 0.0) pinchDistance_ *= std::exp(static_cast<double>(delta) / 480.0);
		const auto handled = pinchDistance_ > 0.0 && !media_preview();
		if (handled)
			gesture_zoom({loc.x, loc.y}, static_cast<std::uint64_t>((std::max)(1.0, std::round(pinchDistance_))),
			             begins);
		return handled;
	}

	void ImageCanvas::pan_start(const core::pointi start)
	{
		gesture_pan({start.x, start.y}, true);
	}

	void ImageCanvas::pan(core::pointi, const core::pointi current)
	{
		gesture_pan({current.x, current.y}, false);
	}

	void ImageCanvas::pan_end(core::pointi, const core::pointi final)
	{
		gesture_pan({final.x, final.y}, false);
	}

	void ImageCanvas::gesture_zoom(const app::pointi point, const std::uint64_t distance, const bool begin)
	{
		if (media_preview()) return;
		if (begin)
		{
			activeComparison_ = comparison_hit(point);
			gestureZoomDistance_ = distance;
			const auto& active = active_view();
			gestureZoomStart_ = active.zoom.effective_scale(active.bounds);
		}
		else if (gestureZoomDistance_)
			set_zoom(gestureZoomStart_ * static_cast<double>(distance) / static_cast<double>(gestureZoomDistance_),
			         point);
	}

	void ImageCanvas::gesture_pan(const app::pointi point, const bool begin)
	{
		if (media_preview()) return;
		if (begin) gesturePanPoint_ = point;
		else if (!active_view().zoom.is_fit())
		{
			pan_by(point.x - gesturePanPoint_.x, point.y - gesturePanPoint_.y);
			gesturePanPoint_ = point;
		}
	}

	void ImageCanvas::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool is_minimized)
	{
		if (is_minimized || !frame_) return;
		set_dpi(ui::frame_dpi(frame_));
		if (splitterPosition_ < 0) splitterPosition_ = ui::unscale_metric(extent.cx * 3 / 5, dpi_);
		rebuild_layout();
		if (transport_ && transport_->is_visible()) transport_->layout(mc, static_cast<core::recti>(mediaControls_));
		queue_thumbnails();
		invalidate();
	}

	void ImageCanvas::visit_elements(const std::function<void(const ::ui::element_ptr&, core::pointi)>& visit)
	{
		if (player_)
			if (const auto& element = player_->element(); element && element->is_visible()) visit(element, {});
		// Offered hidden too, so the frame lets go of a control of it that had the keyboard or the pointer.
		if (transport_) visit(transport_, {});
		if (retro_) retro_->visit(visit);
	}

	bool ImageCanvas::handle_input(const InputEvent event, const ui::MouseInput& mouse, const ui::KeyInput& key)
	{
		switch (event)
		{
		case InputEvent::leftButtonDown:
		{
			if (frame_) frame_->focus();
			const app::pointi point = mouse.point;
			const bool control = mouse.control;
			const bool shift = mouse.shift;
			if (stripSizeBounds_.contains(point))
			{
				draggingStripSize_ = true;
				if (frame_) frame_->capture_pointer(true);
				resize_strip_at(point.x);
				return 1;
			}
			if (stripToggleBounds_.contains(point))
			{
				if (commandHandlers_.toggleThumbnails) commandHandlers_.toggleThumbnails();
				else set_thumbnail_selector_visible(!thumbnailsExpanded_);
				return 0;
			}
			if (propertyHeaderBounds_.contains(point) ||
			    (!fullscreen_ && comparisonPropertyHeaderBounds_.contains(point)))
			{
				if (fullscreen_)
				{
					propertiesExpanded_ = !propertiesExpanded_;
					rebuild_layout();
					invalidate();
				}
				else if (commandHandlers_.toggleProperties) commandHandlers_.toggleProperties();
				else set_file_properties_visible(!file_properties_visible());
				return 0;
			}
			if (comparisonPropertyHeaderBounds_.contains(point))
			{
				comparisonPropertiesExpanded_ = !comparisonPropertiesExpanded_;
				rebuild_layout();
				invalidate();
				return 0;
			}
			if (fullscreen_ && thumbnailScroll_.visible() && thumbnailScroll_.track.contains(point))
			{
				if (thumbnailScroll_.thumb.contains(point))
				{
					scrollDrag_ = ScrollDrag::thumbnails;
					scrollDragOffset_ = point.x - thumbnailScroll_.thumb.x;
					if (frame_) frame_->capture_pointer(true);
				}
				else
				{
					thumbnailScroll_.set_thumb_position(point.x - thumbnailScroll_.thumb.width / 2);
					stripOffset_ = thumbnailScroll_.offset;
					rebuild_layout();
					invalidate();
				}
				return 0;
			}
			if (fullscreen_ && !immersive_zoom())
			{
				const int fullscreenItem = hit_test_item(point);
				if (fullscreenItem >= 0)
				{
					select_fullscreen_item(fullscreenItem, control);
					return 0;
				}
			}
			if (files_.empty() && totalItemCount_ > 0 && itemsViewport_.contains(point) && clearFilterHandler_)
			{
				clearFilterHandler_();
				return 0;
			}
			// A press on the picture of a video or sound plays or pauses it, as a player's does.
			if (media_preview() && mediaPicture_.contains(point))
			{
				play_pause();
				return 0;
			}
			// The frame round what another screen shows is dragged to move what that screen shows.
			if (otherShownDragHandler_ && other_shown_frame().contains(point) && primaryView_.bounds.contains(point))
			{
				draggingOtherShown_ = true;
				otherShownDragStart_ = point;
				otherShownDragHandler_({}, true);
				if (frame_) frame_->capture_pointer(true);
				if (frame_) frame_->set_cursor(::platform::cursor::size_all);
				return 0;
			}
			if (image_hit(point) || comparison_hit(point))
			{
				activeComparison_ = comparison_hit(point);
				if (control)
				{
					selectingZoom_ = true;
					zoomSelectionStart_ = zoomSelectionCurrent_ = point;
					if (frame_) frame_->capture_pointer(true);
				}
				else if (shift) step_zoom(1, point);
				else if (!active_view().zoom.is_fit())
				{
					panningImage_ = true;
					imageDragOrigin_ = point;
					imageDragPoint_ = {};
					if (frame_) frame_->capture_pointer(true);
					if (frame_) frame_->set_cursor(::platform::cursor::size_all);
				}
				else begin_inspect_candidate(point);
				return 0;
			}
			const auto beginScroll = [this, point](ui::VerticalScroll& scroll, const ScrollDrag target)
			{
				if (!scroll.visible() || !scroll.track.contains(point)) return false;
				if (scroll.thumb.contains(point))
				{
					scrollDrag_ = target;
					scrollDragOffset_ = point.y - scroll.thumb.y;
					if (frame_) frame_->capture_pointer(true);
				}
				else
				{
					scroll.scroll_by(point.y < scroll.thumb.y ? -scroll.viewportExtent : scroll.viewportExtent);
					rebuild_layout();
					queue_thumbnails();
					invalidate();
				}
				return true;
			};
			if (beginScroll(imageScroll_, ScrollDrag::image)) return 0;
			if (itemsListed_ && itemsScroller_.can_scroll() &&
			    app::recti(itemsScroller_.scroll_bounds()).contains(point))
			{
				hide_scroll_bubble();
				// A press beside the thumb brings it there, centred under the pointer, and drags it on from there.
				if (!app::recti(itemsScroller_.thumb_bounds()).contains(point))
				{
					const auto track = itemsScroller_.track_bounds();
					const auto extent = itemsScroller_.scroll_extent();
					const int half = extent.cy > 0
					                     ? core::mul_div(itemsScroller_.client_bounds().height(), track.height(), extent.cy) / 2
					                     : 0;
					set_items_offset(itemsScroller_.scrollbar_pos_to_logical(point.y - half));
				}
				scrollDrag_ = ScrollDrag::items;
				scrollDragOffset_ = point.y - itemsScroller_.thumb_origin();
				itemsScroller_.pointer_state(true, true);
				if (frame_) frame_->capture_pointer(true);
				invalidate();
				return 0;
			}
			if (mode_ != ItemMode::single && splitterBounds_.contains(point))
			{
				draggingSplitter_ = true;
				if (frame_) frame_->capture_pointer(true);
				return 0;
			}
			if (itemsListed_ && itemsViewport_.contains(point))
			{
				const auto group = std::ranges::find_if(groups_, [point](const Group& value)
				{ return value.toggle.contains(point) || (value.details && value.columns.contains(point)); });
				if (group != groups_.end() && group->toggle.contains(point))
				{
					// The group turns to details or back where it is, its heading staying under the pointer.
					const auto kind = group->kind;
					const int headerY = group->header.y;
					const std::uint32_t kinds = detailKinds_ ^ (1u << static_cast<unsigned>(kind));
					detailKinds_ = kinds;
					rebuild_layout();
					if (const auto moved = std::ranges::find(groups_, kind, &Group::kind); moved != groups_.end())
						set_items_offset(itemsScroller_.scroll_offset().y + moved->header.y - headerY);
					queue_thumbnails();
					invalidate();
					if (detailKindsHandler_) detailKindsHandler_(kinds);
					return 0;
				}
				if (group != groups_.end())
				{
					for (const auto& cell : detail_cells(group->kind, group->columns, metric(180), metric(84)))
						if (cell.bounds.contains(point) && sortHandler_)
						{
							const auto field = detail_fields[static_cast<size_t>(cell.column)];
							sortHandler_(field, sortField_ == field ? !sortAscending_ : true);
							break;
						}
					return 0;
				}
			}
			const int index = hit_test_item(point);
			pressedIndex_ = index;
			if (index >= 0)
			{
				fileDragStart_ = point;
				deferSingleSelection_ = !control && !shift && active_selection().contains(index) &&
				                        active_selection().size() > 1;
				if (!deferSingleSelection_) active_selection().click(index, control, shift);
				notify_selection();
				if (frame_) frame_->capture_pointer(true);
			}
			else
			{
				draggingMarquee_ = true;
				marqueeStart_ = marqueeCurrent_ = point;
				active_selection().begin_marquee(control || shift);
				active_selection().marquee(itemFlow_.children, {point.x, point.y, 0, 0});
				notify_selection();
				if (frame_) frame_->capture_pointer(true);
			}
			invalidate();
			return 0;
		}
		case InputEvent::leftButtonDoubleClick:
		{
			const int index = hit_test_item(mouse.point);
			if (index >= 0 && activationHandler_) activationHandler_(files_[index]);
			return 0;
		}
		case InputEvent::rightButtonDown:
		{
			const app::pointi point = mouse.point;
			if (mouse.shift && (image_hit(point) || comparison_hit(point)))
			{
				activeComparison_ = comparison_hit(point);
				suppressContextMenu_ = true;
				step_zoom(-1, point);
				return 0;
			}
			const int index = hit_test_item(point);
			if (index >= 0 && !active_selection().contains(index))
			{
				// The context menu acts on this item, so it is the one on show, as after a left click.
				if (fullscreen_) select_fullscreen_item(index, false);
				else
				{
					active_selection().click(index, false, false);
					notify_selection();
				}
				invalidate();
			}
			return 0;
		}
		case InputEvent::rightButtonUp: return 0;
		case InputEvent::move:
		{
			const int x = mouse.point.x;
			const int y = mouse.point.y;
			if (quickZoom_)
			{
				update_quick_zoom({x, y});
				return 0;
			}
			if (draggingOtherShown_)
			{
				const auto destination = photo_destination();
				if (otherShownDragHandler_ && destination.width > 0 && destination.height > 0)
					otherShownDragHandler_({(x - otherShownDragStart_.x) / static_cast<double>(destination.width),
					                        (y - otherShownDragStart_.y) / static_cast<double>(destination.height)},
					                       false);
				if (frame_) frame_->set_cursor(::platform::cursor::size_all);
				return 0;
			}
			if (panningImage_)
			{
				const int ramp = metric(120);
				const app::pointi offset{ui::ZoomModel::accelerated_pan_offset(x - imageDragOrigin_.x, ramp),
				                         ui::ZoomModel::accelerated_pan_offset(y - imageDragOrigin_.y, ramp)};
				pan_by(offset.x - imageDragPoint_.x, offset.y - imageDragPoint_.y);
				imageDragPoint_ = offset;
				if (frame_) frame_->set_cursor(::platform::cursor::size_all);
				return 0;
			}
			if (selectingZoom_)
			{
				zoomSelectionCurrent_ = {x, y};
				invalidate();
				return 0;
			}
			if (pressedIndex_ >= 0 && mouse.leftButton)
			{
				const app::sizei threshold{4, 4};
				if (std::abs(x - fileDragStart_.x) >= threshold.width ||
				    std::abs(y - fileDragStart_.y) >= threshold.height)
					draggingFiles_ = true;
				if (draggingFiles_)
				{
					auto paths = selected_paths();
					draggingFiles_ = false;
					deferSingleSelection_ = false;
					pressedIndex_ = -1;
					if (frame_) frame_->capture_pointer(false);
					if (fileDragHandler_ && !paths.empty()) fileDragHandler_(std::move(paths));
					return 0;
				}
			}
			if (draggingStripSize_)
			{
				resize_strip_at(x);
				return 1;
			}
			if (scrollDrag_ != ScrollDrag::none)
			{
				if (scrollDrag_ == ScrollDrag::thumbnails)
				{
					thumbnailScroll_.set_thumb_position(x - scrollDragOffset_);
					stripOffset_ = thumbnailScroll_.offset;
					rebuild_layout();
					queue_thumbnails();
					invalidate();
					return 0;
				}
				if (scrollDrag_ == ScrollDrag::items)
				{
					set_items_offset(itemsScroller_.scrollbar_pos_to_logical(y - scrollDragOffset_));
					return 0;
				}
				imageScroll_.set_thumb_position(y - scrollDragOffset_);
				rebuild_layout();
				queue_thumbnails();
				invalidate();
				return 0;
			}
			if (draggingSplitter_)
			{
				const app::recti client = frame_ ? ui::client_rect(frame_) : app::recti{};
				const int minimumPane = metric(180);
				const int physicalPosition = std::clamp(x, minimumPane,
				                                        (std::max)(minimumPane, client.width - minimumPane));
				splitterPosition_ = ui::unscale_metric(physicalPosition, dpi_);
				rebuild_layout();
				invalidate();
				return 0;
			}
			if (draggingMarquee_)
			{
				marqueeCurrent_ = {x, y};
				const app::recti area{(std::min)(marqueeStart_.x, marqueeCurrent_.x),
				                      (std::min)(marqueeStart_.y, marqueeCurrent_.y),
				                      std::abs(marqueeCurrent_.x - marqueeStart_.x),
				                      std::abs(marqueeCurrent_.y - marqueeStart_.y)};
				active_selection().marquee(itemFlow_.children, area);
				notify_selection();
				invalidate();
				return 0;
			}
			hoverIndex_ = hit_test_item({x, y});
			hoverToggle_ = -1;
			if (itemsListed_)
				for (size_t index = 0; index < groups_.size(); ++index)
					if (groups_[index].toggle.contains({x, y}))
					{
						hoverToggle_ = static_cast<int>(index);
						break;
					}
			// Over the items' scroll bar its thumb lights and a bubble names the item the pointer is level with.
			const bool overRail = itemsListed_ && itemsScroller_.can_scroll() &&
			                      app::recti(itemsScroller_.scroll_bounds()).contains({x, y});
			if (overRail != scrollHover_)
			{
				scrollHover_ = overRail;
				itemsScroller_.pointer_state(overRail, false);
			}
			if (overRail) show_scroll_bubble({x, y});
			else hide_scroll_bubble();
			const bool splitterHover = mode_ != ItemMode::single && splitterBounds_.contains({x, y});
			if (hoveringSplitter_ != splitterHover) hoveringSplitter_ = splitterHover;
			if (frame_)
			{
				if (splitterHover) frame_->set_cursor(::platform::cursor::left_right);
				else if (hoverToggle_ >= 0) frame_->set_cursor(::platform::cursor::link);
				else if (otherShownDragHandler_ && other_shown_frame().contains({x, y}) &&
				         primaryView_.bounds.contains({x, y}))
					frame_->set_cursor(::platform::cursor::size_all);
				else if (immersive_zoom()) frame_->set_cursor(::platform::cursor::size_all);
				else if (inspect_hit({x, y})) frame_->set_cursor(::platform::cursor::zoom);
				else frame_->set_cursor(::platform::cursor::normal);
			}
			invalidate();
			return 0;
		}
		case InputEvent::leave:
			hoverIndex_ = -1;
			hoverToggle_ = -1;
			hoveringSplitter_ = false;
			if (scrollHover_ && scrollDrag_ != ScrollDrag::items)
			{
				scrollHover_ = false;
				itemsScroller_.pointer_state(false, false);
			}
			hide_scroll_bubble();
			invalidate();
			return 0;
		case InputEvent::leftButtonUp:
			if (quickZoom_)
			{
				end_quick_zoom();
				return 0;
			}
			if (draggingOtherShown_)
			{
				draggingOtherShown_ = false;
				if (frame_) frame_->capture_pointer(false);
				return 0;
			}
			if (panningImage_)
			{
				panningImage_ = false;
				if (frame_) frame_->capture_pointer(false);
				return 0;
			}
			if (selectingZoom_)
			{
				selectingZoom_ = false;
				if (frame_) frame_->capture_pointer(false);
				const app::recti selection{(std::min)(zoomSelectionStart_.x, zoomSelectionCurrent_.x),
				                           (std::min)(zoomSelectionStart_.y, zoomSelectionCurrent_.y),
				                           std::abs(zoomSelectionCurrent_.x - zoomSelectionStart_.x),
				                           std::abs(zoomSelectionCurrent_.y - zoomSelectionStart_.y)};
				if (selection.width >= metric(8) && selection.height >= metric(8))
				{
					const app::pointi center{selection.x + selection.width / 2, selection.y + selection.height / 2};
					const auto& active = active_view();
					const app::recti bounds = active.bounds;
					const double scale = active.zoom.effective_scale(active.bounds) *
					                     (std::min)(static_cast<double>(bounds.width) / selection.width,
					                                static_cast<double>(bounds.height) / selection.height);
					set_zoom(scale, center);
					pan_by(bounds.x + bounds.width / 2 - center.x, bounds.y + bounds.height / 2 - center.y);
				}
				invalidate();
				return 0;
			}
			if (draggingStripSize_)
			{
				resize_strip_at(mouse.point.x);
				draggingStripSize_ = false;
				if (frame_) frame_->capture_pointer(false);
				return 1;
			}
			if (scrollDrag_ != ScrollDrag::none)
			{
				if (scrollDrag_ == ScrollDrag::items)
				{
					scrollHover_ = itemsListed_ && app::recti(itemsScroller_.scroll_bounds()).contains(mouse.point);
					itemsScroller_.pointer_state(scrollHover_, false);
				}
				scrollDrag_ = ScrollDrag::none;
				if (frame_) frame_->capture_pointer(false);
			}
			if (draggingSplitter_)
			{
				draggingSplitter_ = false;
				if (frame_) frame_->capture_pointer(false);
			}
			if (draggingMarquee_)
			{
				draggingMarquee_ = false;
				draggingStripSize_ = false;
				if (frame_) frame_->capture_pointer(false);
			}
			if (deferSingleSelection_ && pressedIndex_ >= 0)
			{
				active_selection().click(pressedIndex_, false, false);
				notify_selection();
			}
			deferSingleSelection_ = false;
			pressedIndex_ = -1;
			if (frame_) frame_->capture_pointer(false);
			invalidate();
			return 0;
		case InputEvent::captureLost:
			if (quickZoom_) end_quick_zoom();
			panningImage_ = false;
			draggingOtherShown_ = false;
			selectingZoom_ = false;
			draggingFiles_ = false;
			draggingSplitter_ = false;
			draggingMarquee_ = false;
			if (scrollDrag_ == ScrollDrag::items) itemsScroller_.pointer_state(scrollHover_, false);
			scrollDrag_ = ScrollDrag::none;
			return 0;
		case InputEvent::wheel:
		{
			const app::pointi point = mouse.point;
			if (fullscreen_ && !immersive_zoom() && itemsViewport_.contains({point.x, point.y}))
			{
				stripOffset_ = std::clamp(stripOffset_ - mouse.wheelDelta / 120 * 96, 0, thumbnailScroll_.maximum());
				rebuild_layout();
				queue_thumbnails();
				invalidate();
				return 0;
			}
			if (quickZoom_)
			{
				quickZoomScale_ = std::clamp(quickZoomScale_ * (mouse.wheelDelta > 0 ? 1.25 : 0.8), 0.05, 16.0);
				update_quick_zoom({point.x, point.y});
				return 0;
			}
			if (mouse.control)
			{
				activeComparison_ = comparison_hit({point.x, point.y});
				step_zoom(mouse.wheelDelta > 0 ? 1 : -1, {point.x, point.y});
				return 0;
			}
			if (immersive_zoom())
			{
				step_focus(mouse.wheelDelta > 0 ? -1 : 1);
				return 0;
			}
			if (image_hit({point.x, point.y}))
			{
				step_focus(mouse.wheelDelta > 0 ? -1 : 1);
				return 0;
			}
			if (point.x < splitter_x() || mode_ == ItemMode::single)
			{
				if (imageScroll_.scroll_by(-mouse.wheelDelta / 120 * 72))
				{
					rebuild_layout();
					queue_thumbnails();
					invalidate();
				}
			}
			else if (itemsListed_)
				set_items_offset(itemsScroller_.scroll_offset().y - mouse.wheelDelta * metric(72) / 120);
			return 0;
		}
		case InputEvent::keyDown:
		{
			const bool control = key.control;
			const bool shift = key.shift;
			const bool plain = !control && !shift && !key.alt;
			const bool activeFit = active_view().zoom.is_effectively_fit(active_view().bounds);
			const app::recti activeBounds = active_view().bounds;
			if (quickZoom_ && plain && key.key == ::platform::keys::SPACE)
			{
				commit_quick_zoom();
				if (frame_) frame_->capture_pointer(false);
				return 1;
			}
			if (!key.alt && fullscreen_ && (control || activeFit) &&
			    (key.key == ::platform::keys::LEFT || key.key == ::platform::keys::RIGHT))
			{
				step_fullscreen_selection(key.key == ::platform::keys::LEFT ? -1 : 1, control);
				return 0;
			}
			if (control && key.key == U'1')
			{
				const app::pointi center{activeBounds.x + activeBounds.width / 2,
				                         activeBounds.y + activeBounds.height / 2};
				set_zoom(1.0, center);
				active_view().zoom.set_center(0.5, 0.5);
				invalidate();
				return 0;
			}
			if (control && key.key == U'0')
			{
				if (active_view().zoom.is_fit())
					set_zoom(active_view().zoom.explicit_scale(),
					         {activeBounds.x + activeBounds.width / 2, activeBounds.y + activeBounds.height / 2});
				else set_fit(true);
				return 0;
			}
			if (control && (key.key == ::platform::keys::ADD || key.key == ::platform::keys::SUBTRACT))
			{
				zoom(key.key == ::platform::keys::ADD ? 1.25 : 0.8);
				return 0;
			}
			if (!activeFit && (key.key == ::platform::keys::LEFT || key.key == ::platform::keys::RIGHT ||
			                   key.key == ::platform::keys::UP || key.key == ::platform::keys::DOWN))
			{
				pan_by(key.key == ::platform::keys::LEFT    ? metric(48)
				       : key.key == ::platform::keys::RIGHT ? -metric(48)
				                                             : 0,
				       key.key == ::platform::keys::UP     ? metric(48)
				       : key.key == ::platform::keys::DOWN ? -metric(48)
				                                            : 0);
				return 0;
			}
			if (!activeFit && (key.key == ::platform::keys::PRIOR || key.key == ::platform::keys::NEXT))
			{
				pan_by(0, key.key == ::platform::keys::PRIOR ? activeBounds.height : -activeBounds.height);
				return 0;
			}
			if (!activeFit && (key.key == ::platform::keys::HOME || key.key == ::platform::keys::END))
			{
				const double edge = key.key == ::platform::keys::HOME ? 0.0 : 1.0;
				active_view().zoom.set_center(edge, edge);
				invalidate();
				return 0;
			}
			if (control && !shift && !key.alt && key.key == ::platform::keys::SPACE &&
			    active_selection().focus() >= 0)
			{
				active_selection().click(active_selection().focus(), true, false);
				notify_selection();
				invalidate();
				return 0;
			}
			// Enter and Space are the window's, as Diffractor's: they open, go full screen, play and pause.
			if (plain && key.key == ::platform::keys::ESCAPE) return back_out() ? 1 : 0;
			if (plain && key.key == U'Z' && displayed_image())
			{
				const auto& zoom = active_view().zoom;
				if (zoom.is_fit())
					set_zoom(zoom.explicit_scale(), {activeBounds.x + activeBounds.width / 2,
					                               activeBounds.y + activeBounds.height / 2});
				else set_fit(true);
				return 1;
			}
			int next = -1;
			if (key.key == ::platform::keys::LEFT) next = spatial_neighbor(active_selection().focus(), -1, 0);
			if (key.key == ::platform::keys::RIGHT) next = spatial_neighbor(active_selection().focus(), 1, 0);
			if (key.key == ::platform::keys::UP) next = spatial_neighbor(active_selection().focus(), 0, -1);
			if (key.key == ::platform::keys::DOWN) next = spatial_neighbor(active_selection().focus(), 0, 1);
			if (key.key == ::platform::keys::HOME && !files_.empty()) next = 0;
			if (key.key == ::platform::keys::END && !files_.empty()) next = static_cast<int>(files_.size()) - 1;
			if (key.key == ::platform::keys::PRIOR) next = spatial_neighbor(active_selection().focus(), 0, -2);
			if (key.key == ::platform::keys::NEXT) next = spatial_neighbor(active_selection().focus(), 0, 2);
			if (next >= 0)
			{
				if (fullscreen_) select_fullscreen_item(next, control);
				else
				{
					active_selection().navigate(next, control, shift);
					ensure_visible(next);
					notify_selection();
				}
				invalidate();
				return 0;
			}
			break;
		}
		case InputEvent::contextMenu:
			if (suppressContextMenu_)
			{
				suppressContextMenu_ = false;
				return 0;
			}
			if (contextMenuHandler_) contextMenuHandler_(mouse.screenPoint);
			return 0;
		}
		return 0;
	}

	void ImageCanvas::on_window_paint(render::draw_context& dc)
	{
		if (!frame_) return;
		// The frame keeps the colours it was made with, so what libdesktop draws here - the scroll bar, the player's
		// controls - takes the theme as it is now, which Settings or the system can change while the window is open.
		const auto colors = theme::frame_colors();
		dc.colors.background = colors.background;
		dc.colors.foreground = colors.foreground;
		dc.colors.selected = colors.selected;
		const ui::CanvasRenderer renderer(dc);
		paint_canvas(renderer);
		// The video is drawn over the canvas, where the player was told it goes, its subtitle over it and its
		// controls under it.
		if (player_ && media_preview())
			if (const auto& element = player_->element(); element && element->is_visible())
			{
				element->layout(dc, static_cast<core::recti>(player_->bounds()));
				element->render(dc, {});
			}
		if (media_preview()) paint_media_overlay(renderer);
		if (fullscreen_ && media_preview() && !immersive_zoom()) paint_properties(renderer);
		if (transport_ && transport_->is_visible())
		{
			transport_->layout(dc, static_cast<core::recti>(mediaControls_));
			transport_->render(dc, {});
		}
		update_presentation();
		update_shown();
	}

	void ImageCanvas::set_presentation_handler(std::function<void(::core::const_surface_ptr, bool)> handler)
	{
		presentationHandler_ = std::move(handler);
		presentedKey_ = ~0ull;
		if (!presentationHandler_) return;
		if (player_ && media_preview() && player_->picture())
		{
			presentedKey_ = 1;
			presentationHandler_(player_->picture(), false);
		}
		else update_presentation();
	}

	void ImageCanvas::set_subtitle_handler(std::function<void(std::wstring_view)> handler)
	{
		subtitleHandler_ = std::move(handler);
		if (subtitleHandler_) subtitleHandler_(shownSubtitle_);
	}

	void ImageCanvas::set_shown_handler(std::function<void(std::optional<::core::rectd>)> handler)
	{
		shownHandler_ = std::move(handler);
		shownTold_.reset();
		if (shownHandler_) shownHandler_(shownTold_);
		update_shown();
	}

	void ImageCanvas::set_other_shown(const std::optional<::core::rectd> part)
	{
		otherShown_ = part;
		invalidate();
	}

	bool ImageCanvas::shows_photo() const
	{
		return displayedKind_ == files::ItemKind::image && displayed_image() && !collage_active() && !media_preview() &&
		       !comparison_active() && !retro_in_place();
	}

	app::recti ImageCanvas::photo_destination() const
	{
		const bool quick = quickZoom_ && !activeComparison_;
		double scale = quick ? quickZoomScale_ : primaryView_.zoom.effective_scale(primaryView_.bounds);
		if (primaryView_.zoom.is_fit() && !quick) scale = fit_scale();
		return image_destination(scale, false);
	}

	app::recti ImageCanvas::other_shown_frame() const
	{
		if (!otherShown_ || !shows_photo()) return {};
		const auto destination = photo_destination();
		const auto& part = *otherShown_;
		const int left = destination.x + static_cast<int>(std::lround(part.X * destination.width));
		const int top = destination.y + static_cast<int>(std::lround(part.Y * destination.height));
		const int right = destination.x + static_cast<int>(std::lround((part.X + part.Width) * destination.width));
		const int bottom = destination.y + static_cast<int>(std::lround((part.Y + part.Height) * destination.height));
		return {left, top, right - left, bottom - top};
	}

	void ImageCanvas::update_shown()
	{
		if (!shownHandler_) return;
		std::optional<::core::rectd> shown;
		if (shows_photo())
		{
			const auto destination = photo_destination();
			const auto& view = primaryView_.bounds;
			const int left = (std::max)(view.x, destination.x);
			const int top = (std::max)(view.y, destination.y);
			const int right = (std::min)(view.right(), destination.right());
			const int bottom = (std::min)(view.bottom(), destination.bottom());
			if (destination.width > 0 && destination.height > 0 &&
			    (right - left < destination.width - 1 || bottom - top < destination.height - 1))
				shown = ::core::rectd{(left - destination.x) / static_cast<double>(destination.width),
				                      (top - destination.y) / static_cast<double>(destination.height),
				                      (std::max)(0, right - left) / static_cast<double>(destination.width),
				                      (std::max)(0, bottom - top) / static_cast<double>(destination.height)};
		}
		const auto same = shown.has_value() == shownTold_.has_value() &&
		                  (!shown || (shown->X == shownTold_->X && shown->Y == shownTold_->Y &&
		                              shown->Width == shownTold_->Width && shown->Height == shownTold_->Height));
		if (same) return;
		shownTold_ = shown;
		shownHandler_(shown);
	}

	void ImageCanvas::update_presentation()
	{
		if (!presentationHandler_) return;
		// A video's frames are told as its player shows them.
		if (media_preview() && player_ && player_->picture()) return;
		// A photo, or a video's poster until it plays; a collage of several, a folder's or a document's icon, none. A
		// photo is shown there from the best of its decodes, which is all of it once that is read, as it can be zoomed
		// there on a screen larger than the window.
		const bool picture = displayedKind_ == files::ItemKind::image || displayedKind_ == files::ItemKind::video;
		const files::DecodedImage* image = nullptr;
		if (picture && !collage_active())
		{
			image = displayed_image();
			if (displayedKind_ == files::ItemKind::image)
				for (const auto* candidate : {&initialImage_, &quarterImage_, &halfImage_, &fullImage_})
					if (!candidate->pixels.empty() &&
					    (!image || static_cast<size_t>(candidate->width) * candidate->height >
					                   static_cast<size_t>(image->width) * image->height))
						image = candidate;
		}
		const std::uint64_t key =
			image && !image->pixels.empty() && image->width > 0 && image->height > 0
				? mix(mix(mix(reinterpret_cast<std::uintptr_t>(image->pixels.data()), image->width), image->height),
				      static_cast<std::int64_t>(imageGeneration_)) |
				      2
				: 0;
		if (key == presentedKey_) return;
		presentedKey_ = key;
		if (!key)
		{
			presentationHandler_(nullptr, false);
			return;
		}
		auto surface = std::make_shared<core::surface>();
		if (surface->assign(core::packed_view(image->pixels.data(), image->width, image->height, core::pixel_format::bgra8)))
			presentationHandler_(std::move(surface), displayedKind_ == files::ItemKind::image);
		// The rest of a photo is read for the other screen, which shows the best of it.
		if (displayedKind_ == files::ItemKind::image && image != &fullImage_) request_full_image();
	}

	void ImageCanvas::paint_canvas(const ui::CanvasRenderer& renderer)
	{
		const app::recti client = ui::client_rect(frame_);
		const int clientWidth = client.width;
		const int clientHeight = client.height;
		rebuild_layout();
		const color panelColor = theme::color_of(theme::Role::window);
		renderer.fill({0, 0, clientWidth, clientHeight}, panelColor);
		renderer.clip(immersive_zoom() ? imagePane_ : imageScroll_.viewport(imagePane_));
		const bool showPrimary = !comparison_active() || !immersive_zoom() || !activeComparison_;
		const bool showCollage = collage_active() && !collage_.empty();
		if (media_preview()) paint_media_preview(renderer);
		else if (showPrimary && showCollage) paint_collage(renderer);
		else if (showPrimary && retro_in_place()) paint_retro(renderer, primaryView_.bounds);
		else if (showPrimary && displayed_image())
		{
			const auto* image = displayed_image();
			const app::recti destination = photo_destination();
			const bool alpha = displayedKind_ != files::ItemKind::image &&
			                   typeIconAlpha_[static_cast<size_t>(displayedKind_)];
			renderer.image({image->width, image->height, image->pixels, alpha, imageGeneration_}, destination);
			// Where another screen shows less than all of the photo, a frame round what it shows, to drag it by.
			if (const auto frame = other_shown_frame(); frame.width > 0 && frame.height > 0 && renderer.context())
				draw_shown_frame(*renderer.context(), static_cast<core::recti>(frame));
		}
		else if (showPrimary)
		{
			if (primaryView_.sourceWidth > 0 && primaryView_.sourceHeight > 0)
			{
				const app::recti placeholder = primaryView_.zoom.destination(primaryView_.bounds);
				renderer.fill(placeholder, theme::color_of(theme::Role::face));
				renderer.outline(placeholder, theme::color_of(theme::Role::shadow));
			}
			const std::wstring_view message = primaryLoading_.failure() == ui::LoadingModel::Failure::unreadable
			                                      ? L"This image could not be read"
			                                  : path_.empty() ? L"Select an item to preview"
			                                                  : L"Loading image...";
			renderer.text(message, primaryView_.bounds, theme::color_of(theme::Role::windowText),
			              ui::TextFormat::center | ui::TextFormat::verticalCenter |
			                  ui::TextFormat::singleLine);
		}
		const bool showComparison = comparison_active() && (!immersive_zoom() || activeComparison_);
		if (showComparison && !comparisonImage_.pixels.empty())
		{
			double scale = quickZoom_ && activeComparison_
			                   ? quickZoomScale_
			                   : comparisonView_.zoom.effective_scale(comparisonView_.bounds);
			if (comparisonView_.zoom.is_fit() && !(quickZoom_ && activeComparison_)) scale = fit_scale(true);
			const app::recti destination = image_destination(scale, true);
			renderer.image({comparisonImage_.width, comparisonImage_.height, comparisonImage_.pixels, false,
			                comparisonGeneration_},
			               destination);
		}
		else if (showComparison && comparisonLoading_.failure() == ui::LoadingModel::Failure::unreadable)
			renderer.text(L"This image could not be read", comparisonView_.bounds,
			              theme::color_of(theme::Role::windowText),
			              ui::TextFormat::center | ui::TextFormat::verticalCenter |
			                  ui::TextFormat::singleLine);
		if (fullscreen_) renderer.reset_clip();
		// Over a video full screen the panel is drawn over the player's picture, after it.
		if (!immersive_zoom() && !(fullscreen_ && media_preview())) paint_properties(renderer);
		if (!fullscreen_) renderer.reset_clip();
		if (!immersive_zoom()) renderer.scrollbar(imageScroll_);
		if (!immersive_zoom() && (fullscreen_ || mode_ != ItemMode::single))
		{
			renderer.fill(splitterBounds_, theme::handle_color(hoveringSplitter_, draggingSplitter_, false));
			paint_items(renderer);
			if (draggingMarquee_)
			{
				renderer.outline({(std::min)(marqueeStart_.x, marqueeCurrent_.x),
				                  (std::min)(marqueeStart_.y, marqueeCurrent_.y),
				                  std::abs(marqueeCurrent_.x - marqueeStart_.x),
				                  std::abs(marqueeCurrent_.y - marqueeStart_.y)},
				                 theme::color_of(theme::Role::highlight));
			}
		}
		if (selectingZoom_)
			renderer.outline({(std::min)(zoomSelectionStart_.x, zoomSelectionCurrent_.x),
			                  (std::min)(zoomSelectionStart_.y, zoomSelectionCurrent_.y),
			                  std::abs(zoomSelectionCurrent_.x - zoomSelectionStart_.x),
			                  std::abs(zoomSelectionCurrent_.y - zoomSelectionStart_.y)},
			                 theme::color_of(theme::Role::highlight));

		const auto& feedbackView = active_view();
		if (media_preview() || retro_in_place() || showCollage || feedbackView.bounds.is_empty() ||
		    feedbackView.sourceWidth <= 0 || feedbackView.sourceHeight <= 0)
			return;
		const bool temporary = quickZoom_;
		const double feedbackScale = effective_scale(activeComparison_);
		const std::wstring zoomText = !temporary && feedbackView.zoom.is_fit() ? L"Fit"
		                              : std::abs(feedbackScale - 1.0) < 0.0005
		                                  ? L"100% (1:1)"
		                                  : std::format(L"{}%", static_cast<int>(std::lround(feedbackScale * 100.0)));
		const app::sizei zoomTextSize = renderer.measure_text(zoomText);
		const int feedbackPadding = metric(7);
		app::recti zoomBadge{feedbackView.bounds.right() - zoomTextSize.width - feedbackPadding * 2 - metric(8),
		                     feedbackView.bounds.y + metric(8), zoomTextSize.width + feedbackPadding * 2,
		                     (std::max)(metric(24), zoomTextSize.height + feedbackPadding)};
		const auto overlay = theme::color_of(theme::Role::face);
		const auto foreground = theme::color_of(theme::Role::windowText);
		renderer.fill(zoomBadge, temporary ? theme::color_of(theme::Role::checked) : overlay);
		renderer.outline(zoomBadge, theme::color_of(theme::Role::shadow));
		renderer.text(zoomText, zoomBadge, foreground,
		              ui::TextFormat::center | ui::TextFormat::verticalCenter |
		                  ui::TextFormat::singleLine);
		const bool provisional = activeComparison_ ? comparisonLoading_.provisional() : primaryLoading_.provisional();
		if (provisional)
		{
			constexpr std::wstring_view improvingText = L"Improving...";
			const int qualityWidth = (std::max)(zoomBadge.width,
			                                    renderer.measure_text(improvingText).width + feedbackPadding * 2);
			const app::recti qualityBadge{zoomBadge.right() - qualityWidth, zoomBadge.bottom() + metric(4),
			                              qualityWidth, metric(22)};
			renderer.fill(qualityBadge, overlay);
			renderer.text(improvingText, qualityBadge, foreground,
			              ui::TextFormat::center | ui::TextFormat::verticalCenter |
			                  ui::TextFormat::singleLine);
		}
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
		const app::recti client = frame_ ? ui::client_rect(frame_) : app::recti{};
		const int width = (std::max)(0, client.width);
		const int height = (std::max)(0, client.height);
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
			image.style.basis = (std::max)(0, split - metric(3));
			image.style.minimum = metric(120);
			ui::Element splitter;
			splitter.id = -11;
			splitter.style.basis = metric(6);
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
			splitterBounds_ = rootElement_.children[1].bounds;
			itemsViewport_ = rootElement_.children[2].bounds;
		}

		if (immersive_zoom())
		{
			imageScroll_.layout(imagePane_, imagePane_.height, 0, metric(12), metric(28));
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
			propertyFlow_ = {};
			thumbnailScroll_ = {};
			layout_media_preview();
			return;
		}

		if (fullscreen_)
		{
			imageScroll_.layout(imagePane_, imagePane_.height, 0, metric(12), metric(28));
			const bool comparing = comparison_active();
			const int halfWidth = comparing ? imagePane_.width / 2 : imagePane_.width;
			primaryView_.bounds = {imagePane_.x, imagePane_.y, halfWidth, (std::max)(0, imagePane_.height - metric(8))};
			comparisonView_.bounds = comparing ? app::recti{imagePane_.x + halfWidth, imagePane_.y,
			                                                (std::max)(0, imagePane_.width - halfWidth),
			                                                (std::max)(0, imagePane_.height - metric(8))}
			                                   : app::recti{};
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

		// Two items compared share the pane, each over its own column of facts.
		const bool comparing = comparison_active();
		const int propertyColumns = comparing ? 1 : (std::max)(1, imagePane_.width / metric(260));
		const int propertyRows = (static_cast<int>(properties_.size()) + propertyColumns - 1) / propertyColumns;
		const int propertyListHeight = properties_.empty() || !propertiesExpanded_
		                                   ? 0
		                                   : metric(8) + propertyRows * metric(26) +
		                                         (std::max)(0, propertyRows - 1) * metric(2);
		const int propertiesHeight = properties_.empty() ? 0 : metric(34) + propertyListHeight;
		const app::recti proposedFitBounds{imagePane_.x + metric(12), imagePane_.y + metric(12),
		                                   (std::max)(0, imagePane_.width - metric(24)),
		                                   (std::max)(0, imagePane_.height - propertiesHeight - metric(24))};
		const int imageSectionHeight = primaryView_.zoom.is_effectively_fit(proposedFitBounds)
		                                   ? (std::max)(metric(220), imagePane_.height - propertiesHeight)
		                                   : (std::max)(metric(220), static_cast<int>(primaryView_.sourceHeight *
		                                                                              primaryView_.zoom.effective_scale(
																						  primaryView_.bounds)) +
		                                                                 metric(32));
		imageContentHeight_ = imageSectionHeight + propertiesHeight;
		imageScroll_.layout(imagePane_, imageContentHeight_, imageScroll_.offset, metric(22), metric(28));
		const app::recti imageViewport = imageScroll_.viewport(imagePane_);
		primaryView_.bounds = {imageViewport.x + metric(12), imagePane_.y - imageScroll_.offset + metric(12),
		                       (std::max)(0, imageViewport.width - metric(24)),
		                       (std::max)(0, imageSectionHeight - metric(24))};
		comparisonView_.bounds = {};
		// Each view at fit, whatever the zoom: a picture zoomed out of fit shortens its section, and measured against
		// that, the fit would stand a fraction above every step of zoom.
		primaryView_.normalBounds = proposedFitBounds;
		comparisonView_.normalBounds = {};
		if (comparing)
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
		}
		layout_media_preview();
		arrange_collage();
		propertyFlow_ = {};
		propertyFlow_.style.padding = metric(12);
		propertyFlow_.style.gap = metric(2);
		for (int index = 0; index < static_cast<int>(properties_.size()); ++index)
		{
			ui::Element row;
			row.id = index;
			propertyFlow_.children.push_back(std::move(row));
		}
		ui::FlexBox::arrange_list(propertyFlow_,
		                          {imageViewport.x,
		                           imagePane_.y - imageScroll_.offset + imageSectionHeight + metric(34),
		                           imageViewport.width, propertyListHeight},
		                          metric(26));
		propertyToggleBounds_ = {imageViewport.right() - metric(34),
		                         imagePane_.y - imageScroll_.offset + imageSectionHeight, metric(34), metric(34)};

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
		return splitterBounds_.x + splitterBounds_.width / 2;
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
		if (frame_ && !bounds.is_empty()) frame_->invalidate(bounds);
	}

	void ImageCanvas::invalidate_image_pane() const
	{
		if (frame_ && !primaryView_.bounds.is_empty()) frame_->invalidate(primaryView_.bounds);
	}

	int ImageCanvas::hit_test_item(const app::pointi point) const
	{
		if ((!fullscreen_ && mode_ == ItemMode::single) || !itemsViewport_.contains(point)) return -1;
		const auto* hit = ui::FlexBox::hit_test(itemFlow_, point);
		return hit && hit->id >= 0 ? hit->id : -1;
	}

	void ImageCanvas::select_index(const int index, const bool extend, const bool toggle)
	{
		active_selection().click(index, toggle, extend);
		ensure_visible(index);
		invalidate();
		notify_selection();
	}

	void ImageCanvas::select_all()
	{
		active_selection().select_all();
		invalidate();
		notify_selection();
	}

	void ImageCanvas::clear_selection()
	{
		active_selection().clear();
		invalidate();
		notify_selection();
	}

	std::vector<std::filesystem::path> ImageCanvas::selected_paths() const
	{
		std::vector<std::filesystem::path> result;
		const auto& selected = active_selection();
		result.reserve(selected.size());
		for (const int index : selected.selected())
			if (index >= 0 && index < static_cast<int>(files_.size())) result.push_back(files_[index]);
		return result;
	}

	void ImageCanvas::ensure_visible(const int index)
	{
		const app::recti item = item_rect(index);
		if (item.is_empty()) return;
		if (fullscreen_)
		{
			if (item.x < itemsViewport_.x) stripOffset_ -= itemsViewport_.x - item.x;
			else if (item.right() > itemsViewport_.right()) stripOffset_ += item.right() - itemsViewport_.right();
			stripOffset_ = std::clamp(stripOffset_, 0, (std::max)(0, stripContentWidth_ - itemsViewport_.width));
			rebuild_layout();
			queue_thumbnails();
			return;
		}
		if (!itemsListed_) return;
		// The first of a group brings its heading with it.
		int top = item.y;
		if (const auto group = std::ranges::find_if(groups_, [index](const Group& value)
		    { return value.first == index; });
		    group != groups_.end())
			top = group->header.y;
		int offset = itemsScroller_.scroll_offset().y;
		if (top < itemsViewport_.y) offset -= itemsViewport_.y - top;
		else if (item.bottom() > itemsViewport_.bottom()) offset += item.bottom() - itemsViewport_.bottom();
		set_items_offset(offset);
	}

	void ImageCanvas::step_focus(const int direction)
	{
		if (files_.empty()) return;
		if (fullscreen_)
		{
			step_fullscreen_selection(direction, false);
			return;
		}
		const int index = active_selection().move_focus(direction);
		ensure_visible(index);
		notify_selection();
	}

	void ImageCanvas::notify_selection()
	{
		// Anything else the user selects ends a slideshow, which moves the selection itself.
		if (slideshow_ && !steppingSlideshow_) set_slideshow(false);
		if (!fullscreen_) show_selection();
		// A video or sound no longer shown alone stops playing.
		if (player_ && !media_preview()) stop_media();
		// So does a Commodore 64, which a comparison or a collage does not show.
		if (retro_ && !retro_in_place()) retro_->stop_machine();
		rebuild_properties();
		rebuild_collage();
		imageScroll_.offset = 0;
		rebuild_layout();
		update_transport();
		if (selectionHandler_) selectionHandler_();
	}

	std::vector<int> ImageCanvas::selected_indices() const
	{
		std::vector<int> result;
		const auto valid = [this](const int index)
		{
			return index >= 0 && index < static_cast<int>(items_.size());
		};
		if (fullscreen_)
		{
			// The item on show first, then the one compared with it.
			if (const int focus = fullscreenSelection_.focus(); valid(focus) && fullscreenSelection_.contains(focus))
				result.push_back(focus);
			if (const int secondary = fullscreenSelection_.secondary(); valid(secondary)) result.push_back(secondary);
			return result;
		}
		// Read up to the last selected, rather than through the whole folder.
		const auto wanted = selection_.size();
		for (int index = 0; index < static_cast<int>(items_.size()) && result.size() < wanted; ++index)
			if (selection_.contains(index)) result.push_back(index);
		return result;
	}

	std::vector<files::ItemKind> ImageCanvas::selected_kinds() const
	{
		std::vector<files::ItemKind> kinds;
		for (const int index : selected_indices()) kinds.push_back(items_[index].kind);
		return kinds;
	}

	display::Form ImageCanvas::display_form() const
	{
		// More than two are a summary whatever they are, which is asked often enough not to look at each.
		if (active_selection().size() > 2) return display::Form::summary;
		auto kinds = selected_kinds();
		// Nothing selected shows what was opened, if anything.
		if (kinds.empty() && !path_.empty()) kinds.push_back(displayedKind_);
		return display::choose(kinds);
	}

	bool ImageCanvas::comparison_active() const
	{
		return display_form() == display::Form::comparison;
	}

	int ImageCanvas::comparison_index() const
	{
		const auto indices = selected_indices();
		return indices.size() == 2 ? indices[1] : -1;
	}

	void ImageCanvas::show_selection()
	{
		const auto indices = selected_indices();
		switch (display_form())
		{
		case display::Form::comparison:
		{
			if (!paths::equal(path_, files_[indices[0]])) load(files_[indices[0]]);
			if (!paths::equal(comparisonPath_, files_[indices[1]]))
			{
				comparisonImage_ = {};
				comparisonView_.zoom.set_fit();
				comparisonView_.sourceWidth = items_[indices[1]].width;
				comparisonView_.sourceHeight = items_[indices[1]].height;
				comparisonView_.zoom.set_source({comparisonView_.sourceWidth, comparisonView_.sourceHeight});
				activeComparison_ = false;
			}
			rebuild_layout();
			request_comparison_image(indices[1]);
			break;
		}
		case display::Form::summary:
		case display::Form::none: break;
		default:
			if (indices.empty()) open_player(plays_on_open());
			else if (!paths::equal(path_, files_[indices.front()])) load(files_[indices.front()]);
			// Back from a comparison to the one item, which shows in the player again.
			else open_player(plays_on_open());
			break;
		}
	}

	void ImageCanvas::select_next()
	{
		if (items_.empty()) return;
		if (fullscreen_)
		{
			step_fullscreen_selection(1, false);
			return;
		}
		const int count = static_cast<int>(items_.size());
		const int focus = selection_.focus();
		const int next = selection_.size() == 0 ? (focus >= 0 && focus < count ? focus : 0)
		                                        : (std::min)(focus + 1, count - 1);
		selection_.navigate(next, false, false);
		ensure_visible(next);
		notify_selection();
		invalidate();
	}

	int ImageCanvas::zoom_percent() const
	{
		const auto& value = active_view();
		return static_cast<int>(std::lround(value.zoom.effective_scale(value.bounds) * 100.0));
	}

	void ImageCanvas::zoom_to_actual_size()
	{
		const auto bounds = active_view().bounds;
		set_zoom(1.0, {bounds.x + bounds.width / 2, bounds.y + bounds.height / 2});
		active_view().zoom.set_center(0.5, 0.5);
		invalidate();
	}

	const files::Metadata* ImageCanvas::cached_metadata(const std::filesystem::path& path) const
	{
		const auto found = metadataCache_.find(path);
		return found == metadataCache_.end() ? nullptr : &found->second;
	}

	int ImageCanvas::spatial_neighbor(const int index, const int horizontal, const int vertical) const
	{
		if (itemFlow_.children.empty()) return -1;
		if (index < 0 || index >= static_cast<int>(itemFlow_.children.size())) return 0;
		if (horizontal)
		{
			const int count = static_cast<int>(itemFlow_.children.size());
			return (index + (horizontal < 0 ? -1 : 1) + count) % count;
		}
		const auto current = item_rect(index);
		const int centerX = current.x + current.width / 2;
		const int centerY = current.y + current.height / 2;
		if (std::abs(vertical) == 2)
		{
			const int targetY = centerY + (vertical < 0 ? -itemsViewport_.height : itemsViewport_.height);
			int best = index;
			int score = INT_MAX;
			for (const auto& candidate : itemFlow_.children)
			{
				const int candidateX = candidate.bounds.x + candidate.bounds.width / 2;
				const int candidateY = candidate.bounds.y + candidate.bounds.height / 2;
				const int value = std::abs(candidateY - targetY) * 4 + std::abs(candidateX - centerX);
				if (value < score)
				{
					score = value;
					best = candidate.id;
				}
			}
			return best;
		}
		int targetRow = vertical < 0 ? INT_MIN : INT_MAX;
		for (const auto& candidate : itemFlow_.children)
		{
			if (candidate.id == index) continue;
			const int row = candidate.bounds.y;
			if (vertical < 0 && row < current.y) targetRow = (std::max)(targetRow, row);
			if (vertical > 0 && row > current.y) targetRow = (std::min)(targetRow, row);
		}
		if (targetRow == INT_MIN || targetRow == INT_MAX) return index;
		int best = index;
		std::int64_t distance = (std::numeric_limits<std::int64_t>::max)();
		for (const auto& candidate : itemFlow_.children)
		{
			if (candidate.bounds.y != targetRow) continue;
			const int candidateX = candidate.bounds.x + candidate.bounds.width / 2;
			const int candidateY = candidate.bounds.y + candidate.bounds.height / 2;
			const auto deltaX = static_cast<std::int64_t>(candidateX) - centerX;
			const auto deltaY = static_cast<std::int64_t>(candidateY) - centerY;
			const auto candidateDistance = deltaX * deltaX + deltaY * deltaY;
			if (candidateDistance < distance)
			{
				distance = candidateDistance;
				best = candidate.id;
			}
		}
		return best;
	}

	void ImageCanvas::rebuild_properties()
	{
		compose_properties();
		// What is not known yet of what is shown is read in the background: the item, both of a pair, or the first of
		// a larger selection.
		constexpr size_t metadataLimit = 64;
		const auto indices = selected_indices();
		std::vector<std::filesystem::path> wanted;
		if (indices.empty())
		{
			if (!path_.empty()) wanted.push_back(path_);
		}
		else
			for (const int index : indices)
			{
				if (wanted.size() >= metadataLimit) break;
				wanted.push_back(files_[index]);
			}
		std::erase_if(wanted, [this](const std::filesystem::path& path) { return cached_metadata(path) != nullptr; });
		queue_metadata(std::move(wanted), indices.size() > 2, indices.size());
	}

	// Diffractor's facts for what is shown: one item's name, grade and the rows display::single states; two compared
	// line by line; or a summary of the selection.
	void ImageCanvas::compose_properties()
	{
		properties_.clear();
		comparisonProperties_.clear();
		propertyTitle_.clear();
		propertyRating_.reset();
		comparison_ = {};
		// Full screen states each item's facts in the panel over it, as it paints.
		if (fullscreen_) return;
		const auto rows_of = [](const display::Panel& panel)
		{
			std::vector<Property> rows;
			rows.reserve(panel.rows.size());
			for (const auto& row : panel.rows) rows.push_back({{}, row.text, 0, 0, row.icon});
			return rows;
		};
		const auto indices = selected_indices();
		if (indices.size() == 2 && comparison_active())
		{
			const auto& first = items_[indices[0]];
			const auto& second = items_[indices[1]];
			comparison_ = display::compare(first, cached_metadata(first.path), second, cached_metadata(second.path));
			for (const auto& line : comparison_.lines)
			{
				properties_.push_back({line.label, line.first});
				comparisonProperties_.push_back({line.label, line.second});
			}
			propertyTitle_ = comparison_.names[0];
			return;
		}
		if (indices.size() > 1)
		{
			std::vector<files::FolderItem> chosen;
			std::vector<const files::Metadata*> known;
			chosen.reserve(indices.size());
			known.reserve(indices.size());
			for (const int index : indices)
			{
				chosen.push_back(items_[index]);
				known.push_back(cached_metadata(items_[index].path));
			}
			const auto panel = display::summary(chosen, known, indices.size());
			propertyTitle_ = panel.title;
			properties_ = rows_of(panel);
			return;
		}
		if (path_.empty()) return;
		files::FolderItem item{path_, displayedKind_};
		if (const auto found = std::ranges::find_if(items_, [this](const files::FolderItem& value)
		{ return paths::equal(value.path, path_); });
		    found != items_.end())
			item = *found;
		if (item.kind == files::ItemKind::image && (item.width <= 0 || item.height <= 0))
		{
			item.width = primaryView_.sourceWidth;
			item.height = primaryView_.sourceHeight;
		}
		const auto panel = display::single(item, cached_metadata(path_));
		propertyTitle_ = panel.title;
		propertyRating_ = panel.rating;
		properties_ = rows_of(panel);
	}

	void ImageCanvas::queue_metadata(std::vector<std::filesystem::path> paths, const bool aggregate,
	                                 const size_t selectionCount)
	{
		const size_t total = paths.size();
		MetadataJob job{++metadataGeneration_, std::move(paths), aggregate, selectionCount};
		job.values.reserve(total);
		if (total == 0)
		{
			if (informationProgressHandler_) informationProgressHandler_(0, 0);
			return;
		}
		pump_metadata(std::move(job));
	}

	void ImageCanvas::apply_metadata(const MetadataJob& result)
	{
		constexpr size_t cacheLimit = 512;
		for (size_t index = 0; index < result.paths.size() && index < result.values.size(); ++index)
		{
			if (!metadataCache_.contains(result.paths[index])) metadataOrder_.push_back(result.paths[index]);
			metadataCache_[result.paths[index]] = result.values[index];
		}
		while (metadataOrder_.size() > cacheLimit)
		{
			metadataCache_.erase(metadataOrder_.front());
			metadataOrder_.pop_front();
		}
		compose_properties();
		update_transport();
	}

	void ImageCanvas::paint_properties(const ui::CanvasRenderer& renderer)
	{
		const auto foreground = theme::color_of(theme::Role::windowText);
		const auto secondary = theme::color_of(theme::Role::grayText);
		const auto heading = [](const std::wstring& title, const std::optional<int>& rating)
		{
			return rating ? title + L"   " + display::stars(*rating) : title;
		};
		const auto paintPanel = [&](const std::wstring& title, const std::vector<Property>& rows,
		                            const app::recti available, const bool rightAligned, const bool expanded,
		                            app::recti& toggle, app::recti& header, const std::uint8_t opacity,
		                            const bool fullWidth = false)
		{
			const int headerHeight = metric(34);
			const int rowHeight = metric(24);
			int contentWidth = renderer.measure_text(title).width + metric(56);
			for (const auto& row : rows)
			{
				const int label = row.name.empty() ? 0 : renderer.measure_text(row.name).width + metric(8);
				contentWidth = (std::max)(contentWidth, label + renderer.measure_text(row.value).width + metric(48));
			}
			const int minimumWidth = metric(150);
			const int panelWidth = fullWidth ? available.width
			                                 : std::clamp(contentWidth, minimumWidth,
			                                              (std::max)(minimumWidth, available.width));
			const int columns = fullWidth ? (std::max)(1, panelWidth / metric(260)) : 1;
			const int rowCount = (static_cast<int>(rows.size()) + columns - 1) / columns;
			const int panelHeight = headerHeight + (expanded ? rowCount * rowHeight + metric(6) : 0);
			const int x = rightAligned ? available.right() - panelWidth : available.x;
			const app::recti panel{x, available.bottom() - panelHeight, panelWidth, panelHeight};
			header = {panel.x, panel.y, panel.width, headerHeight};
			renderer.blend_fill(panel, theme::color_of(theme::Role::face).with_alpha(opacity));
			toggle = {panel.right() - headerHeight, panel.y, headerHeight, headerHeight};
			renderer.text(title, {panel.x + metric(12), panel.y + metric(4), panel.width - metric(52), metric(26)},
			              foreground,
			              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
			                  ui::TextFormat::endEllipsis);
			renderer.icon(expanded ? icon_index::chevron_down : icon_index::chevron_right, toggle, foreground);
			if (!expanded) return;
			const int cellWidth = panel.width / columns;
			for (size_t index = 0; index < rows.size(); ++index)
			{
				const auto& row = rows[index];
				const int column = static_cast<int>(index) % columns;
				const int line = static_cast<int>(index) / columns;
				const int cellX = panel.x + column * cellWidth;
				const int y = panel.y + headerHeight + line * rowHeight;
				int textX = cellX + metric(36);
				if (row.icon != icon_index::none)
					renderer.icon(row.icon, {cellX + metric(8), y, metric(22), rowHeight}, secondary);
				if (!row.name.empty())
				{
					const int labelWidth = renderer.measure_text(row.name).width;
					renderer.text(row.name, {textX - metric(24), y, labelWidth, rowHeight}, secondary,
					              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
					textX += labelWidth - metric(16);
				}
				renderer.text(row.value, {textX, y, (std::max)(0, cellX + cellWidth - textX - metric(8)), rowHeight},
				              foreground,
				              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
				                  ui::TextFormat::endEllipsis);
			}
		};
		if (fullscreen_)
		{
			const auto paintSummary = [&](const int index, const app::recti bounds)
			{
				if (index < 0 || index >= static_cast<int>(items_.size())) return;
				const auto& item = items_[index];
				// Full screen keeps to what describes the subject: when, where, the camera.
				const auto panelFacts = display::single(item, cached_metadata(item.path), true);
				std::vector<Property> rows;
				rows.reserve(panelFacts.rows.size());
				for (const auto& row : panelFacts.rows) rows.push_back({{}, row.text, 0, 0, row.icon});
				const bool primary = index == fullscreenSelection_.focus();
				const bool expanded = primary ? propertiesExpanded_ : comparisonPropertiesExpanded_;
				app::recti& toggle = primary ? propertyToggleBounds_ : comparisonPropertyToggleBounds_;
				app::recti& header = primary ? propertyHeaderBounds_ : comparisonPropertyHeaderBounds_;
				const app::recti client = frame_ ? ui::client_rect(frame_) : app::recti{};
				const bool comparing = comparison_active();
				app::recti available = !thumbnailsExpanded_
				                           ? app::recti{primary ? 0 : client.width / 2, 0,
				                                        comparing ? client.width / 2 : client.width, client.height}
				                           : bounds;
				// The player's controls keep the foot of the picture.
				if (primary && !mediaControls_.is_empty())
					available.height = (std::max)(0, mediaControls_.y - metric(4) - available.y);
				paintPanel(heading(panelFacts.title, panelFacts.rating), rows, available, !primary, expanded, toggle,
				           header, 210);
				if (!thumbnailsExpanded_)
				{
					const int padding = metric(8);
					if (primary)
					{
						const int left = (std::min)(stripHeaderBounds_.right(), header.right() + padding);
						stripHeaderBounds_.width = (std::max)(0, stripHeaderBounds_.right() - left);
						stripHeaderBounds_.x = left;
					}
					else
						stripHeaderBounds_.width = (std::max)(0, (std::max)(stripHeaderBounds_.x, header.x - padding) -
						                                             stripHeaderBounds_.x);
					stripToggleBounds_ = {stripHeaderBounds_.right() - metric(32), stripHeaderBounds_.y, metric(32),
					                      metric(32)};
				}
			};
			const auto shown = selected_indices();
			if (!shown.empty()) paintSummary(shown[0], primaryView_.bounds);
			if (shown.size() == 2 && comparison_active()) paintSummary(shown[1], comparisonView_.bounds);
			return;
		}
		if (properties_.empty()) return;
		const app::recti available{propertyFlow_.bounds.x, propertyFlow_.bounds.y - metric(34),
		                           propertyFlow_.bounds.width, propertyFlow_.bounds.height + metric(34)};
		if (comparison_active())
		{
			// Each item's name over its facts, the second's lined up with the first's.
			const int half = available.width / 2;
			paintPanel(comparison_.names[0], properties_, {available.x, available.y, half, available.height}, false,
			           propertiesExpanded_, propertyToggleBounds_, propertyHeaderBounds_, 220, true);
			paintPanel(comparison_.names[1], comparisonProperties_,
			           {available.x + half, available.y, available.width - half, available.height}, false,
			           propertiesExpanded_, comparisonPropertyToggleBounds_, comparisonPropertyHeaderBounds_, 220,
			           true);
			return;
		}
		paintPanel(heading(propertyTitle_, propertyRating_), properties_, available, false, propertiesExpanded_,
		           propertyToggleBounds_, propertyHeaderBounds_, 220, true);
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
		if (index < 0 || index >= static_cast<int>(items_.size()) || !frame_)
		{
			hide_scroll_bubble();
			return;
		}
		if (index == scrollBubbleItem_ && scrollBubble_ && scrollBubble_->is_visible()) return;
		scrollBubbleItem_ = index;
		auto content = std::make_shared<::ui::elements>();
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
				content->add(std::make_shared<BubblePicture>(std::move(picture)));
		}
		content->add(std::make_shared<::ui::text_element>(desktop::utf8(files_[index].filename().wstring()),
		                                                  render::font_face::dialog,
		                                                  render::text_style::single_line_center,
		                                                  ::ui::element_options{}));
		if (!scrollBubble_) scrollBubble_ = frame_->create_bubble();
		if (!scrollBubble_) return;
		// Beside the scroll bar, level with the pointer, as Diffractor's.
		const app::recti rail(itemsScroller_.scroll_bounds());
		const auto screen = frame_->client_to_screen(core::pointi{rail.x, point.y});
		scrollBubble_->show(content, core::recti{screen.x, screen.y - 1, screen.x + rail.width, screen.y + 1}, -1, 200,
		                    true);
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
		if (auto* dc = renderer.context(); dc && itemsScroller_.can_scroll()) itemsScroller_.draw_scroll(*dc, &itemsMap_);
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
			renderer.icon(group.details ? icon_index::thumbnails : icon_index::details, group.toggle, hover ? text : gray);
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
		app::recti name = nameCell;
		name.x += metric(42);
		name.width = (std::max)(0, name.width - metric(48));
		renderer.text(item.path.filename().wstring(), name, textColor,
		              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
		                  ui::TextFormat::endEllipsis);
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
