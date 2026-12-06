// ImageWalker by Zac Walker
// Implements Convert or Resize: originals are kept and new files are written to a destination.

#include "TaskConvert.h"

#include "DesktopServices.h"
#include "ImageResampler.h"
#include "Paths.h"

#include <algorithm>
#include <format>
#include <limits>
#include <stdexcept>

namespace iw
{
	namespace
	{
		enum ControlId
		{
			idDestination = 1,
			idJpeg,
			idPng,
			idWebp,
			idJxl,
			idAvif,
			idFormatDivider,
			idLimit,
			idLimitValue,
			idLimitDivider,
			idCollision,
			// The collision choice takes the three ids after its question.
			idOptionsDivider = idCollision + 4,
			idQuality,
			idJpegNote,
			idPngNote,
			idWebpQuality,
			idWebpLossless,
			idWebpNote,
			idJxlQuality,
			idJxlLossless,
			idJxlNote,
			idAvifQuality,
			idAvifLossless,
			idAvifNote
		};

		constexpr int formatGroup = 1;

		bool is_webp(const files::ImageSaveFormat format)
		{
			return format == files::ImageSaveFormat::webp;
		}

		bool is_jxl(const files::ImageSaveFormat format)
		{
			return format == files::ImageSaveFormat::jxl;
		}

		bool is_avif(const files::ImageSaveFormat format)
		{
			return format == files::ImageSaveFormat::avif;
		}
	}
	app::sizei limited_output_size(const int width, const int height, const int limit)
	{
		if (limit <= 0 || width <= 0 || height <= 0) return {width, height};
		const int longest = (std::max)(width, height);
		// Only ever smaller: a photo already inside the limit is left alone.
		if (longest <= limit) return {width, height};
		const auto scale = static_cast<double>(limit) / longest;
		return {(std::max)(1, static_cast<int>(width * scale + 0.5)),
		        (std::max)(1, static_cast<int>(height * scale + 0.5))};
	}

	void TaskConvert::set_initial_destination(std::filesystem::path folder)
	{
		destination_ = std::move(folder);
	}

	std::wstring TaskConvert::description() const
	{
		return L"Convert the selected photos to another format and optionally limit their size. The originals are "
			   L"kept and new files are written to the destination folder.";
	}

	std::wstring TaskConvert::selection_summary() const
	{
		if (targets_.size() == 1)
			return std::format(L"{} will be converted and copied to a folder.", targets_.front().filename().wstring());
		return std::format(L"{} items will be converted and copied to a folder.", targets_.size());
	}

	void TaskConvert::build_controls()
	{
		panel_.set_compact(true);
		formats_ = files::writable_image_formats();
		std::erase(formats_, files::ImageSaveFormat::bmp);

		const auto changed = [this]
		{
			refresh_changes();
			controls_changed();
		};
		const auto redraw = [this]
		{
			refresh_changes();
		};
		const auto divider = [this](const int id)
		{
			ui::Control control;
			control.id = id;
			control.kind = ui::ControlKind::separator;
			panel_.add(std::move(control));
		};

		ui::Control destination;
		destination.id = idDestination;
		destination.kind = ui::ControlKind::folder;
		destination.label = L"Destination folder:";
		destination.icon = icon_index::folder_open;
		destination.text = destination_.wstring();
		destination.changed = [this]
		{
			if (const auto* control = panel_.find(idDestination)) destination_ = control->text;
			controls_changed();
		};
		panel_.add(std::move(destination));

		const auto hasFormat = [this](const files::ImageSaveFormat format)
		{
			return std::ranges::find(formats_, format) != formats_.end();
		};
		const auto format = [&](const int id, const wchar_t* label)
		{
			ui::Control control;
			control.id = id;
			control.kind = ui::ControlKind::radio;
			control.label = label;
			control.group = formatGroup;
			// The first format offered is chosen.
			control.checked = std::ranges::none_of(panel_.controls(), [](const ui::Control& other)
			{ return other.group == formatGroup && other.checked; });
			control.changed = changed;
			panel_.add(std::move(control));
		};
		if (hasFormat(files::ImageSaveFormat::jpeg)) format(idJpeg, L"JPEG - Best compression for photos");
		if (hasFormat(files::ImageSaveFormat::png)) format(idPng, L"PNG - Best for non photos");
		if (hasFormat(files::ImageSaveFormat::webp)) format(idWebp, L"WEBP - Best for the web");
		if (hasFormat(files::ImageSaveFormat::jxl)) format(idJxl, L"JPEG XL - Smallest files for photos");
		if (hasFormat(files::ImageSaveFormat::avif)) format(idAvif, L"AVIF - Small files, widely supported");
		divider(idFormatDivider);

		ui::Control limit;
		limit.id = idLimit;
		limit.kind = ui::ControlKind::checkBox;
		limit.label = L"Limit output to a maximum dimension (in pixels).";
		limit.changed = redraw;
		panel_.add(std::move(limit));

		ui::Control limitValue;
		limitValue.id = idLimitValue;
		limitValue.kind = ui::ControlKind::text;
		limitValue.label = L"Longest side:";
		limitValue.inlineLabel = true;
		limitValue.suffix = L" px";
		limitValue.minimum = 0;
		limitValue.maximum = 65535;
		limitValue.value = 1920;
		limitValue.text = L"1920";
		limitValue.indent = 1;
		limitValue.enabled = false;
		limitValue.changed = redraw;
		panel_.add(std::move(limitValue));
		divider(idLimitDivider);

		add_collision_controls(idCollision, changed);

		// The chosen format's own options follow, as Diffractor's do, and only its own.
		const auto store = ::platform::settings();
		const auto addNote = [&](const int id, const wchar_t* text, const bool visible)
		{
			ui::Control note;
			note.id = id;
			note.kind = ui::ControlKind::label;
			note.label = text;
			note.visible = visible;
			panel_.add(std::move(note));
		};
		const auto* jpegChoice = panel_.find(idJpeg);
		const auto* pngChoice = panel_.find(idPng);
		const auto* webpChoice = panel_.find(idWebp);
		const auto* jxlChoice = panel_.find(idJxl);
		const auto* avifChoice = panel_.find(idAvif);
		const bool jpegChosen = jpegChoice && jpegChoice->checked;
		const bool pngChosen = pngChoice && pngChoice->checked;
		const bool webpChosen = webpChoice && webpChoice->checked;
		const bool jxlChosen = jxlChoice && jxlChoice->checked;
		const bool avifChosen = avifChoice && avifChoice->checked;
		divider(idOptionsDivider);
		panel_.set_visible(idOptionsDivider, true);
		if (jpegChoice)
		{
			ui::Control quality;
			quality.id = idQuality;
			quality.kind = ui::ControlKind::slider;
			quality.label = L"Quality";
			quality.suffix = L"%";
			quality.minimum = 1;
			quality.maximum = 100;
			quality.value = std::clamp(store->get("Convert", "JpegQuality", 85), 1, 100);
			quality.changed = redraw;
			quality.visible = jpegChosen;
			panel_.add(std::move(quality));
			addNote(idJpegNote, L"HDR photos are written in standard range; gain maps are not copied.", jpegChosen);
		}
		if (pngChoice)
		{
			addNote(idPngNote, L"HDR photos are written in standard range; gain maps are left out.", pngChosen);
		}
		const auto addLossyLossless = [&](const bool present, const bool chosen, const int qualityId,
		                                  const wchar_t* qualityLabel, const int losslessId, const int noteId,
		                                  const wchar_t* noteText, const char* qualityKey, const char* losslessKey,
		                                  const int defaultQuality)
		{
			if (!present) return;
			const int initialQuality = std::clamp(store->get("Convert", qualityKey, defaultQuality), 1, 100);
			const bool initialLossless = store->get("Convert", losslessKey, false);
			ui::Control quality;
			quality.id = qualityId;
			quality.kind = ui::ControlKind::slider;
			quality.label = qualityLabel;
			quality.suffix = L"%";
			quality.minimum = 1;
			quality.maximum = 100;
			quality.value = initialQuality;
			quality.changed = redraw;
			quality.visible = chosen;
			quality.enabled = !initialLossless;
			panel_.add(std::move(quality));

			ui::Control lossless;
			lossless.id = losslessId;
			lossless.kind = ui::ControlKind::checkBox;
			lossless.label = L"Lossless compression";
			lossless.checked = initialLossless;
			lossless.changed = redraw;
			lossless.visible = chosen;
			panel_.add(std::move(lossless));
			addNote(noteId, noteText, chosen);
		};
		addLossyLossless(webpChoice != nullptr, webpChosen, idWebpQuality, L"WebP quality", idWebpLossless, idWebpNote,
		                 L"HDR photos, and those with a gain map, are written in standard range.", "WebpQuality",
		                 "WebpLossless", 85);
		addLossyLossless(jxlChoice != nullptr, jxlChosen, idJxlQuality, L"JPEG XL quality", idJxlLossless, idJxlNote,
		                 L"HDR photos are written in standard range; gain maps are left out.", "JxlQuality",
		                 "JxlLossless", 85);
		addLossyLossless(avifChoice != nullptr, avifChosen, idAvifQuality, L"AVIF quality", idAvifLossless, idAvifNote,
		                 L"AVIF outputs are written as standard-range copies, keeping originals intact.", "AvifQuality",
		                 "AvifLossless", 80);

		if (!text_field(idLimitValue))
		{
			ui::TextField::Options options;
			options.text = L"1920";
			options.cueBanner = L"Maximum dimension in pixels";
			options.changed = [this](const std::wstring& text)
			{
				if (auto* control = panel_.find(idLimitValue)) control->text = text;
				refresh_changes();
			};
			add_text_field(idLimitValue, std::move(options));
		}
	}

	std::vector<TaskView::Column> TaskConvert::review_columns() const
	{
		return {{L"Source", true}, {L"Destination", true}, {finished_ ? L"Status" : L"Changes"}};
	}

	convert::Settings TaskConvert::read_settings() const
	{
		convert::Settings settings;
		settings.destination = destination_;
		if (const auto* jpeg = panel_.find(idJpeg); jpeg && jpeg->checked)
			settings.format = files::ImageSaveFormat::jpeg;
		else if (const auto* png = panel_.find(idPng); png && png->checked)
			settings.format = files::ImageSaveFormat::png;
		else if (const auto* webp = panel_.find(idWebp); webp && webp->checked)
			settings.format = files::ImageSaveFormat::webp;
		else if (const auto* jxl = panel_.find(idJxl); jxl && jxl->checked)
			settings.format = files::ImageSaveFormat::jxl;
		else if (const auto* avif = panel_.find(idAvif); avif && avif->checked)
			settings.format = files::ImageSaveFormat::avif;
		else if (!formats_.empty()) settings.format = formats_.front();
		if (const auto* quality = panel_.find(idQuality)) settings.quality = quality->value;
		if (is_webp(settings.format))
		{
			if (const auto* quality = panel_.find(idWebpQuality)) settings.quality = quality->value;
			if (const auto* lossless = panel_.find(idWebpLossless)) settings.lossless = lossless->checked;
		}
		else if (is_jxl(settings.format))
		{
			if (const auto* quality = panel_.find(idJxlQuality)) settings.quality = quality->value;
			if (const auto* lossless = panel_.find(idJxlLossless)) settings.lossless = lossless->checked;
		}
		else if (is_avif(settings.format))
		{
			if (const auto* quality = panel_.find(idAvifQuality)) settings.quality = quality->value;
			if (const auto* lossless = panel_.find(idAvifLossless)) settings.lossless = lossless->checked;
		}
		if (const auto* limit = panel_.find(idLimit); limit && limit->checked)
		{
			settings.limitEnabled = true;
			if (const auto* value = panel_.find(idLimitValue))
			{
				const auto* const input = text_field(idLimitValue);
				const auto text = input ? input->text() : value->text;
				settings.maximumDimension = 0;
				for (const auto digit : text)
				{
					if (digit < L'0' || digit > L'9' ||
					    settings.maximumDimension > ((std::numeric_limits<int>::max)() - (digit - L'0')) / 10)
					{
						settings.maximumDimension = -1;
						break;
					}
					settings.maximumDimension = settings.maximumDimension * 10 + digit - L'0';
				}
			}
		}
		settings.policy = collision_policy(idCollision);
		return settings;
	}

	tasks::TaskRunner::AnalyzeFunction TaskConvert::make_analyzer()
	{
		const auto settings = read_settings();
		auto sources = targets();
		return [settings, sources = std::move(sources)](const std::stop_token& stop,
		                                                const tasks::ProgressFunction& progress)
		{
			return convert::analyze(sources, settings, stop, progress);
		};
	}

	void TaskConvert::refresh_changes()
	{
		const auto settings = read_settings();
		const bool jpeg = settings.format == files::ImageSaveFormat::jpeg;
		const bool png = settings.format == files::ImageSaveFormat::png;
		const bool webp = is_webp(settings.format);
		const bool jxl = is_jxl(settings.format);
		const bool avif = is_avif(settings.format);
		panel_.set_visible(idQuality, jpeg);
		panel_.set_visible(idJpegNote, jpeg);
		panel_.set_visible(idPngNote, png);
		panel_.set_visible(idWebpQuality, webp);
		panel_.set_visible(idWebpLossless, webp);
		panel_.set_visible(idWebpNote, webp);
		panel_.set_visible(idJxlQuality, jxl);
		panel_.set_visible(idJxlLossless, jxl);
		panel_.set_visible(idJxlNote, jxl);
		panel_.set_visible(idAvifQuality, avif);
		panel_.set_visible(idAvifLossless, avif);
		panel_.set_visible(idAvifNote, avif);
		panel_.set_visible(idOptionsDivider, jpeg || png || webp || jxl || avif);
		panel_.set_enabled(idWebpQuality, webp && !settings.lossless);
		panel_.set_enabled(idJxlQuality, jxl && !settings.lossless);
		panel_.set_enabled(idAvifQuality, avif && !settings.lossless);
		panel_.set_enabled(idLimitValue, settings.limitEnabled);
		const auto store = ::platform::settings();
		if (const auto* q = panel_.find(idQuality)) store->write("Convert", "JpegQuality", q->value);
		if (const auto* q = panel_.find(idWebpQuality)) store->write("Convert", "WebpQuality", q->value);
		if (const auto* l = panel_.find(idWebpLossless)) store->write("Convert", "WebpLossless", l->checked);
		if (const auto* q = panel_.find(idJxlQuality)) store->write("Convert", "JxlQuality", q->value);
		if (const auto* l = panel_.find(idJxlLossless)) store->write("Convert", "JxlLossless", l->checked);
		if (const auto* q = panel_.find(idAvifQuality)) store->write("Convert", "AvifQuality", q->value);
		if (const auto* l = panel_.find(idAvifLossless)) store->write("Convert", "AvifLossless", l->checked);
		refresh_commands();
		invalidate();
	}

	std::wstring TaskConvert::review_cell(const tasks::TaskRow& row, const size_t column) const
	{
		if (column == 0) return row.source.wstring();
		if (column == 1) return row.destination.wstring();
		if (column == 2 && !finished_ &&
		    (row.state == tasks::RowState::ready || row.state == tasks::RowState::blocked ||
		     row.state == tasks::RowState::skipped))
			return convert::describe_changes(row, read_settings());
		return TaskView::review_cell(row, column);
	}

	std::wstring TaskConvert::run_block_reason() const
	{
		if (formats_.empty()) return L"No supported output image encoder is installed.";
		return convert::settings_problem(read_settings());
	}

	void TaskConvert::control_activated(ui::Control& control)
	{
		if (auto* const input = text_field(idLimitValue); control.id == idLimitValue && input && control.enabled)
		{
			input->set_focus();
			return;
		}
		TaskView::control_activated(control);
	}

	void TaskConvert::layout_hosted_controls()
	{
		auto* const input = text_field(idLimitValue);
		if (!input) return;
		const auto bounds = panel_.text_bounds(idLimitValue);
		const bool visible = bounds.width > 0 && bounds.height > 0 && panel_.interactive() &&
		                     read_settings().limitEnabled;
		input->show(visible);
		if (visible) input->set_bounds(bounds);
	}

	void TaskConvert::release_hosted_controls()
	{
		remove_text_field(idLimitValue);
	}

	void TaskConvert::work_state_changed(const bool busy)
	{
		if (auto* const input = text_field(idLimitValue); input && busy) input->show(false);
		if (!busy) layout_hosted_controls();
	}

	tasks::RunOptions TaskConvert::build_run_options()
	{
		return convert::run_options(read_settings(), targets());
	}
}

namespace iw::tasks
{
	struct ConvertReviewed
	{
		int width{};
		int height{};
		std::filesystem::path parent;
		files::FileSnapshot source{};
		bool sourceKnown{};
		std::optional<files::FileSnapshot> destination;
	};
}

namespace iw::convert
{
	namespace
	{
		using Reviewed = tasks::ConvertReviewed;

		bool file_information(const std::filesystem::path& path, files::FileSnapshot& snapshot)
		{
			const auto current = files::snapshot_file(path);
			if (!current || !current->exists || current->directory || current->reparse) return false;
			snapshot = *current;
			return true;
		}

		bool unchanged_source(const std::filesystem::path& path, const Reviewed& reviewed)
		{
			const auto& original = reviewed.source;
			files::FileSnapshot current;
			return reviewed.sourceKnown && file_information(path, current) && current == original;
		}

		std::filesystem::path resolved_path(const std::filesystem::path& path)
		{
			std::error_code error;
			const auto result = std::filesystem::weakly_canonical(files::native_path(path), error);
			if (error) throw std::runtime_error("The destination path cannot be accessed.");
			return result;
		}

		bool is_original(const std::filesystem::path& destination, const std::vector<std::filesystem::path>& originals)
		{
			const auto normalized = resolved_path(destination);
			for (const auto& source : originals)
			{
				if (paths::equal(normalized, resolved_path(source))) return true;
				std::error_code error;
				if (std::filesystem::equivalent(files::native_path(source), files::native_path(destination), error))
					return true;
			}
			return false;
		}
	}

	std::wstring settings_problem(const Settings& settings)
	{
		if (settings.destination.empty()) return L"Choose a destination folder.";
		if (settings.limitEnabled && settings.maximumDimension < 1)
			return L"The maximum dimension must be at least one pixel.";
		return {};
	}

	std::wstring describe_changes(const tasks::TaskRow& row, const Settings& settings)
	{
		if (row.state == tasks::RowState::blocked || row.state == tasks::RowState::skipped) return row.change;
		const auto reviewed = tasks::row_context<Reviewed>(row.context);
		const auto extension = files::image_save_extension(settings.format);
		auto result = std::format(L"Converted to {}", extension);
		if (reviewed && reviewed->width > 0 && reviewed->height > 0)
		{
			const auto size = limited_output_size(reviewed->width, reviewed->height,
			                                      settings.limitEnabled ? settings.maximumDimension : 0);
			result = std::format(L"{} x {} {}", size.width, size.height, extension);
		}
		if (settings.format == files::ImageSaveFormat::jpeg) result += std::format(L", quality {}%", settings.quality);
		if (is_webp(settings.format) || is_jxl(settings.format) || is_avif(settings.format))
			result += settings.lossless ? L", lossless" : std::format(L", quality {}%", settings.quality);
		if (row.replace) result += L" - Replace";
		else if (row.change.starts_with(L"Renamed")) result += L" - " + row.change;
		return result;
	}

	tasks::TaskPlan analyze(const std::vector<std::filesystem::path>& sources, const Settings& settings,
	                        const std::stop_token& stop, const tasks::ProgressFunction& progress)
	{
		tasks::TaskPlan plan;
		if (settings.destination.empty())
		{
			plan.blockReason = settings_problem(settings);
			return plan;
		}
		// Dimensions are an execution option, not part of destination occupancy. The view supplies
		// that blocker separately so correcting an invalid value can reuse this exact snapshot.
		std::error_code error;
		const auto parent = resolved_path(settings.destination);
		if (std::filesystem::exists(parent, error) && !std::filesystem::is_directory(parent, error))
		{
			plan.blockReason = L"The destination must be a folder.";
			return plan;
		}
		if (error)
		{
			plan.blockReason = L"The destination folder cannot be accessed.";
			return plan;
		}
		plan.rows.reserve(sources.size());
		for (const auto& source : sources)
		{
			if (stop.stop_requested()) break;
			tasks::TaskRow row;
			row.source = source;
			row.destination = settings.destination /
			                  (source.stem().wstring() + files::image_save_extension(settings.format));
			error.clear();
			if (!files::is_supported_image(source) ||
			    !std::filesystem::is_regular_file(files::native_path(source), error))
			{
				row.state = tasks::RowState::blocked;
				row.change = L"Select only local photo files that can be read.";
			}
			auto reviewed = std::make_shared<Reviewed>();
			reviewed->parent = parent;
			reviewed->sourceKnown = file_information(source, reviewed->source);
			if (!reviewed->sourceKnown)
			{
				row.state = tasks::RowState::blocked;
				row.change = L"The source photo cannot be read as a local regular file.";
			}
			files::read_dimensions(source, reviewed->width, reviewed->height);
			if (reviewed->sourceKnown && !unchanged_source(source, *reviewed))
			{
				row.state = tasks::RowState::blocked;
				row.change = L"The source changed during analysis. Refresh to review it again.";
			}
			row.context = std::move(reviewed);
			plan.rows.push_back(std::move(row));
			if (progress) progress(plan.rows.size(), sources.size());
		}
		const auto policy = settings.policy == tasks::CollisionPolicy::replace ? tasks::CollisionPolicy::block
		                                                                       : settings.policy;
		tasks::resolve_collisions(plan, policy, [](const std::filesystem::path& path)
		{
			std::error_code ec;
			const auto status = std::filesystem::symlink_status(files::native_path(path), ec);
			return (ec && ec != std::errc::no_such_file_or_directory) || std::filesystem::exists(status);
		}, [](const std::filesystem::path& proposed, const tasks::ExistsFunction& taken) {
			return files::unique_destination(proposed, taken);
		});
		for (auto& row : plan.rows)
		{
			if (row.state != tasks::RowState::ready) continue;
			auto reviewed = std::make_shared<Reviewed>(*tasks::row_context<Reviewed>(row.context));
			reviewed->destination = files::snapshot_file(row.destination);
			row.context = reviewed;
			if (!reviewed->destination || reviewed->destination->exists)
			{
				row.state = tasks::RowState::blocked;
				row.change =
					L"The destination changed during analysis or cannot be accessed. Refresh to review it again.";
				plan.blockReason = row.change;
				continue;
			}
			if (is_original(row.destination, sources))
			{
				row.state = tasks::RowState::blocked;
				row.change = L"An original photo cannot be replaced. Choose another folder or Auto-rename.";
				plan.blockReason = row.change;
			}
		}
		return plan;
	}

	tasks::RunOptions run_options(const Settings& settings, const std::vector<std::filesystem::path>& originals)
	{
		tasks::RunOptions options;
		options.undoLabel = L"Convert or Resize";
		options.undoPaths = [](const tasks::TaskRow& row)
		{
			return std::vector<std::filesystem::path>{row.destination};
		};
		options.revalidate = [settings, originals](tasks::TaskRow& row)
		{
			if (const auto reason = settings_problem(settings); !reason.empty())
			{
				row.detail = reason;
				return false;
			}
			if (is_original(row.destination, originals))
			{
				row.detail = L"An original photo cannot be replaced.";
				return false;
			}
			const auto reviewed = tasks::row_context<Reviewed>(row.context);
			if (reviewed && !unchanged_source(row.source, *reviewed))
			{
				row.detail = L"The source photo changed after Review. Analyze again.";
				return false;
			}
			if (row.replace)
			{
				row.detail = L"Convert writes new files only. Analyze again and choose unused names.";
				return false;
			}
			if (reviewed && !paths::equal(resolved_path(row.destination.parent_path()), reviewed->parent))
			{
				row.detail = L"The destination folder changed after Review. Analyze again.";
				return false;
			}
			std::error_code error;
			if (!std::filesystem::is_regular_file(files::native_path(row.source), error) || error)
			{
				row.detail = L"The source photo is no longer a readable local file. Analyze again.";
				return false;
			}
			return true;
		};
		options.act = [settings, originals](tasks::TaskRow& row)
		{
			if (row.replace)
			{
				row.state = tasks::RowState::failed;
				row.detail = L"Convert writes new files only.";
				return;
			}
			std::error_code error;
			// A destination reviewed as free is checked again: an unreviewed file is never replaced.
			if (std::filesystem::exists(files::native_path(row.destination), error))
			{
				row.state = tasks::RowState::skipped;
				row.change = L"Skipped - the destination appeared after review";
				return;
			}
			error.clear();
			std::filesystem::create_directories(files::native_path(row.destination.parent_path()), error);
			if (error) throw std::runtime_error("The destination folder could not be created.");
			auto image = files::load_image(row.source);
			if (image.width <= 0 || image.height <= 0 || image.pixels.empty())
				throw std::runtime_error("The photo could not be decoded.");
			const auto reviewed = tasks::row_context<Reviewed>(row.context);
			if (reviewed && !unchanged_source(row.source, *reviewed))
				throw std::runtime_error("The source photo changed while it was being decoded. Analyze again.");
			const auto size = limited_output_size(image.width, image.height,
			                                      settings.limitEnabled ? settings.maximumDimension : 0);
			if (size.width != image.width || size.height != image.height)
			{
				auto scaled = ui::resample_bgra(image.pixels, {image.width, image.height},
				                                {0.0, 0.0, static_cast<double>(image.width),
				                                 static_cast<double>(image.height)},
				                                size);
				if (scaled.empty()) throw std::runtime_error("The photo could not be resized.");
				image.pixels = std::move(scaled);
				image.width = size.width;
				image.height = size.height;
			}
			if (is_original(row.destination, originals) ||
			    (reviewed && !paths::equal(resolved_path(row.destination.parent_path()), reviewed->parent)))
				throw std::runtime_error("The destination changed while preparing the output. Analyze again.");
			// Upright pixels and the colour profile keep the photo's appearance; descriptive
			// metadata such as GPS is deliberately not copied into converted output.
			if (!files::save_image(image, row.destination, settings.format,
			                       {settings.quality, settings.lossless, row.source, files::CarryMetadata::profile},
			                       false, [&]
			{
				if (is_original(row.destination, originals) ||
				    (reviewed && (!unchanged_source(row.source, *reviewed) ||
				                  !paths::equal(resolved_path(row.destination.parent_path()), reviewed->parent))))
					throw std::runtime_error(
						"The source or destination changed before the output was committed. Analyze again.");
				return true;
			}))
			{
				error.clear();
				if (std::filesystem::exists(files::native_path(row.destination), error))
				{
					row.state = tasks::RowState::skipped;
					row.change = L"Skipped - the destination appeared after review";
					return;
				}
				throw std::runtime_error("The new file could not be written.");
			}
			row.change = std::format(L"{} x {}", image.width, image.height);
		};
		return options;
	}
}
