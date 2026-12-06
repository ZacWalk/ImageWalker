// ImageWalker by Zac Walker
// Implements Photo Edit: a live draft over a scaled preview, and an explicit save.

#include "TaskEdit.h"

#include "ImageResampler.h"
#include "Paths.h"
#include "Undo.h"
#include <iw/imaging/detail/FileStream.h>
#include <libdesktop/ui/dialogs.h>
#include <libfiles/reader.h>
#include <libfiles/scan.h>
#include "Work.h"
#include "Theme.h"
#include "DesktopServices.h"
#include "DiagnosticLog.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <format>
#include <new>

namespace iw
{
	namespace
	{
		enum ControlId
		{
			idGeometryHeading = 1,
			idStraighten,
			idRotateLeft,
			idRotateRight,
			idAutoStraighten,
			idResetGeometry,
			idColorHeading,
			idBrightness,
			idContrast,
			idDarks,
			idMidtones,
			idLights,
			idSaturation,
			idVibrance,
			idTemperature,
			idTint,
			idAutoColor,
			idResetColor,
			idSaveHeading,
			idHdrNotice,
			idBackup,
			idQuality,
			idWebpQuality,
			idWebpLossless,
			idJxlQuality,
			idJxlLossless,
			idAvifQuality,
			idAvifLossless,
			idPerspective,
			idAutoDocument,
			idCrop,
			idResetCrop,
			idHorizontal,
			idVertical,
			idHistogram,
			idColorDivider,
			idSaveDivider
		};
		constexpr int tones[]{idDarks, idMidtones, idLights};
		constexpr double toneNeutral[]{0.2, 0.5, 0.8};
		constexpr auto single = ui::TextFormat::singleLine | ui::TextFormat::verticalCenter;

		constexpr int previewLimit = 2400;
		// A filmstrip tile and the picture decoded for it, before scaling.
		constexpr int stripTile = 132;
		constexpr int stripPicture = 128;

		std::optional<files::ImageSaveFormat> format_for(const std::filesystem::path& path)
		{
			const auto extension = paths::lowercase_extension(path);
			if (paths::iequals(extension, L".jpg") || paths::iequals(extension, L".jpeg"))
				return files::ImageSaveFormat::jpeg;
			if (paths::iequals(extension, L".png")) return files::ImageSaveFormat::png;
			if (paths::iequals(extension, L".webp")) return files::ImageSaveFormat::webp;
			if (paths::iequals(extension, L".jxl")) return files::ImageSaveFormat::jxl;
			if (paths::iequals(extension, L".avif")) return files::ImageSaveFormat::avif;
			return {};
		}

		bool format_keeps_edits(const std::filesystem::path& path)
		{
			const auto format = format_for(path);
			const auto formats = files::writable_image_formats();
			return format && std::ranges::find(formats, *format) != formats.end();
		}

		bool valid_image(const files::DecodedImage& image)
		{
			return image.width > 0 && image.height > 0 &&
			       static_cast<std::uint64_t>(image.width) * image.height <= image.pixels.size();
		}

		void draw_edge(const ui::CanvasRenderer& renderer, app::pointi from, const app::pointi to, const color value,
		               const int thickness)
		{
			// The renderer facade exposes filled rectangles, not native line primitives.
			// Coalesce Bresenham pixels into horizontal runs to avoid one draw per pixel.
			const int dx = std::abs(to.x - from.x), sx = from.x < to.x ? 1 : -1;
			const int dy = -std::abs(to.y - from.y), sy = from.y < to.y ? 1 : -1;
			int error = dx + dy;
			app::pointi run = from;
			for (;;)
			{
				const auto previous = from;
				if (from == to)
				{
					renderer.fill({(std::min)(run.x, from.x), from.y, std::abs(from.x - run.x) + thickness, thickness},
					              value);
					break;
				}
				const int twice = error * 2;
				if (twice >= dy)
				{
					error += dy;
					from.x += sx;
				}
				if (twice <= dx)
				{
					error += dx;
					from.y += sy;
				}
				if (from.y != previous.y)
				{
					renderer.fill({(std::min)(run.x, previous.x), previous.y, std::abs(previous.x - run.x) + thickness,
					               thickness},
					              value);
					run = from;
				}
			}
		}

	}

	std::filesystem::path proposed_edit_path(const std::filesystem::path& source)
	{
		if (source.empty() || source.filename().empty()) return {};
		const auto extension = source.extension().wstring();
		auto first = source.parent_path() / (source.stem().wstring() + L"-edit" + extension);
		std::error_code error;
		const bool exists = std::filesystem::exists(files::native_path(first), error);
		if (error) return {};
		if (!exists) return first;
		for (int number = 2; number < 4096; ++number)
		{
			auto candidate = source.parent_path() /
			                 std::format(L"{}-edit {}{}", source.stem().wstring(), number, extension);
			error.clear();
			const bool taken = std::filesystem::exists(files::native_path(candidate), error);
			if (error) return {};
			if (!taken) return candidate;
		}
		return {};
	}

	void TaskEdit::set_photo(const std::filesystem::path& path)
	{
		const auto found = std::ranges::find_if(targets_, [&path](const std::filesystem::path& value)
		{ return paths::equal(value, path); });
		index_ = found == targets_.end() ? 0 : static_cast<size_t>(found - targets_.begin());
		path_ = path;
	}

	void TaskEdit::build_controls()
	{
		panel_.set_compact(true);
		const auto slider =
			[this](const int id, const wchar_t* label, const int minimum, const int maximum, const int value)
		{
			ui::Control control;
			control.id = id;
			control.kind = ui::ControlKind::slider;
			control.label = label;
			control.minimum = minimum;
			control.maximum = maximum;
			control.value = value;
			control.changed = [this, id]
			{
				controlGroup_ = id;
				controls_changed();
			};
			panel_.add(std::move(control));
		};
		// Diffractor's tools under each set of sliders: symbols alone, in a centred row, each named in its bubble.
		const auto button = [this](const int id, const wchar_t* label, const icon_index symbol, const int row)
		{
			ui::Control control;
			control.id = id;
			control.kind = ui::ControlKind::button;
			control.label = label;
			control.icon = symbol;
			control.symbolOnly = true;
			control.buttonRow = row;
			panel_.add(std::move(control));
		};
		const auto heading = [this](const int id, const wchar_t* label, const icon_index symbol)
		{
			ui::Control control;
			control.id = id;
			control.kind = ui::ControlKind::heading;
			control.label = label;
			control.icon = symbol;
			panel_.add(std::move(control));
		};
		const auto divider = [this](const int id)
		{
			ui::Control control;
			control.id = id;
			control.kind = ui::ControlKind::separator;
			panel_.add(std::move(control));
		};

		heading(idGeometryHeading, L"Straighten", icon_index::rotate_clockwise);
		slider(idStraighten, L"Angle", -449, 449, 0);
		slider(idHorizontal, L"Horizontal perspective", -60, 60, 0);
		slider(idVertical, L"Vertical perspective", -60, 60, 0);
		button(idRotateLeft, L"Rotate left", icon_index::rotate_anticlockwise, 1);
		button(idRotateRight, L"Rotate right", icon_index::rotate_clockwise, 1);
		button(idAutoStraighten, L"Auto straighten", icon_index::lightbulb, 1);
		button(idAutoDocument, L"Detect document", icon_index::scan_text, 1);
		button(idPerspective, L"Corners", icon_index::corners, 1);
		button(idCrop, L"Crop", icon_index::crop, 1);
		button(idResetCrop, L"Reset crop", icon_index::reset, 1);
		button(idResetGeometry, L"Reset", icon_index::undo, 1);

		divider(idColorDivider);
		heading(idColorHeading, L"Colour", icon_index::color);
		ui::Control histogram;
		histogram.id = idHistogram;
		histogram.kind = ui::ControlKind::custom;
		histogram.draw = [this](const auto& renderer, const auto bounds)
		{
			draw_histogram(renderer, bounds);
		};
		histogram.mouse = [this](const auto message, const auto bounds, const auto point)
		{
			return tone_mouse(message, bounds, point);
		};
		panel_.add(std::move(histogram));
		slider(idVibrance, L"Vibrance", -100, 100, 0);
		slider(idDarks, L"Darks", -100, 100, 0);
		slider(idMidtones, L"Midtones", -100, 100, 0);
		slider(idLights, L"Lights", -100, 100, 0);
		slider(idContrast, L"Contrast", -100, 100, 0);
		slider(idBrightness, L"Brightness", -100, 100, 0);
		slider(idSaturation, L"Saturation", -100, 100, 0);
		slider(idTemperature, L"Temperature", -100, 100, 0);
		slider(idTint, L"Tint", -100, 100, 0);
		button(idAutoColor, L"Auto colour", icon_index::lightbulb, 2);
		button(idResetColor, L"Reset colour", icon_index::undo, 2);

		divider(idSaveDivider);
		heading(idSaveHeading, L"Save options", icon_index::save);
		ui::Control hdrNotice;
		hdrNotice.id = idHdrNotice;
		hdrNotice.kind = ui::ControlKind::label;
		hdrNotice.visible = false;
		panel_.add(std::move(hdrNotice));
		ui::Control backup;
		backup.id = idBackup;
		backup.kind = ui::ControlKind::label;
		backup.label = L"Save keeps the original beside the edited photo. Save as writes a separate file.";
		panel_.add(std::move(backup));
		const auto store = ::platform::settings();
		jpegQuality_ = std::clamp(store->get("Edit", "JpegQuality", 90), 10, 100);
		slider(idQuality, L"JPEG save quality", 10, 100, jpegQuality_);
		if (auto* quality = panel_.find(idQuality))
		{
			quality->suffix = L"%";
			quality->changed = [this]
			{
				persist_options();
			};
		}
		const auto addModernFormat = [&](const wchar_t* sampleName, const int qualityId, const wchar_t* qualityLabel,
		                                 const int losslessId, const wchar_t* losslessLabel, const char* qualityKey,
		                                 const char* losslessKey, int& qualityVar, bool& losslessVar,
		                                 const int defaultQuality)
		{
			if (!format_keeps_edits(sampleName)) return;
			qualityVar = std::clamp(store->get("Edit", qualityKey, defaultQuality), 1, 100);
			losslessVar = store->get("Edit", losslessKey, false);
			slider(qualityId, qualityLabel, 1, 100, qualityVar);
			if (auto* quality = panel_.find(qualityId))
			{
				quality->suffix = L"%";
				quality->changed = [this]
				{
					persist_options();
				};
			}
			ui::Control lossless;
			lossless.id = losslessId;
			lossless.kind = ui::ControlKind::checkBox;
			lossless.label = losslessLabel;
			lossless.checked = losslessVar;
			lossless.changed = [this]
			{
				persist_options();
			};
			panel_.add(std::move(lossless));
			panel_.set_enabled(qualityId, !losslessVar);
		};
		addModernFormat(L"photo.webp", idWebpQuality, L"WebP save quality", idWebpLossless,
		                L"WebP lossless compression", "WebpQuality", "WebpLossless", webpQuality_, webpLossless_, 90);
		addModernFormat(L"photo.jxl", idJxlQuality, L"JPEG XL save quality", idJxlLossless,
		                L"JPEG XL lossless compression", "JxlQuality", "JxlLossless", jxlQuality_, jxlLossless_, 90);
		addModernFormat(L"photo.avif", idAvifQuality, L"AVIF save quality", idAvifLossless,
		                L"AVIF lossless compression", "AvifQuality", "AvifLossless", avifQuality_, avifLossless_, 80);
		if (auto* straighten = panel_.find(idStraighten))
		{
			straighten->readout = [](const int value)
			{
				return std::format(L"{:.1f}", value / 10.0);
			};
			straighten->suffix = L"\u00b0";
		}

		write_controls();
		if (source_.width <= 0) load_photo();
	}

	void TaskEdit::write_controls()
	{
		panel_.set_value(idStraighten, edits_.straighten);
		panel_.set_value(idHorizontal, edits_.perspectiveHorizontal);
		panel_.set_value(idVertical, edits_.perspectiveVertical);
		panel_.set_value(idBrightness, edits_.brightness);
		panel_.set_value(idContrast, edits_.contrast);
		panel_.set_value(idDarks, edits_.darks);
		panel_.set_value(idMidtones, edits_.midtones);
		panel_.set_value(idLights, edits_.lights);
		panel_.set_value(idSaturation, edits_.saturation);
		panel_.set_value(idVibrance, edits_.vibrance);
		panel_.set_value(idTemperature, edits_.temperature);
		panel_.set_value(idTint, edits_.tint);
	}

	void TaskEdit::read_controls()
	{
		const auto value = [this](const int id, int& into)
		{
			if (const auto* control = panel_.find(id)) into = control->value;
		};
		value(idStraighten, edits_.straighten);
		if (controlGroup_ == idHorizontal || controlGroup_ == idVertical)
		{
			value(idHorizontal, edits_.perspectiveHorizontal);
			value(idVertical, edits_.perspectiveVertical);
			const auto inset = [](const int amount)
			{
				return std::abs(amount) / 200.0;
			};
			const auto hor = edits_.perspectiveHorizontal;
			const auto vert = edits_.perspectiveVertical;
			if (!hor && !vert) edits_.perspective.reset();
			else
			{
				const auto hTop = vert > 0 ? inset(vert) : 0.0, hBottom = vert < 0 ? inset(vert) : 0.0;
				const auto vLeft = hor > 0 ? inset(hor) : 0.0, vRight = hor < 0 ? inset(hor) : 0.0;
				edits_.perspective = edits::Quadrilateral{
					{{hTop, vLeft}, {1.0 - hTop, vRight}, {1.0 - hBottom, 1.0 - vRight}, {hBottom, 1.0 - vLeft}}};
			}
			edits_.crop = {};
			perspectiveHandles_ = false;
		}
		value(idBrightness, edits_.brightness);
		value(idContrast, edits_.contrast);
		value(idDarks, edits_.darks);
		value(idMidtones, edits_.midtones);
		value(idLights, edits_.lights);
		value(idSaturation, edits_.saturation);
		value(idVibrance, edits_.vibrance);
		value(idTemperature, edits_.temperature);
		value(idTint, edits_.tint);
	}

	tasks::TaskRunner::AnalyzeFunction TaskEdit::make_analyzer()
	{
		return [](const std::stop_token&, const tasks::ProgressFunction&)
		{
			return tasks::TaskPlan{};
		};
	}

	void TaskEdit::load_photo()
	{
		finish_drag(true);
		dismiss_adjustment(false);
		history_.clear();
		perspectiveHandles_ = false;
		comparing_ = false;
		histogram_ = {};
		comparisonPosition_ = 0.5;
		imageBounds_ = {};
		const auto generation = ++loadGeneration_;
		source_ = {};
		sourceSnapshot_.reset();
		sourceDigest_.reset();
		sourceHdr_ = false;
		sourceGainMap_ = false;
		sourceBitDepth_ = 8;
		update_hdr_notice();
		previewSource_.reset();
		renderedPreview_ = {};
		renderedSourceSize_ = {};
		if (path_.empty() || !files::is_editable_image(path_))
		{
			loading_ = false;
			panel_.set_interactive(false);
			set_status(path_.empty()
			               ? L"No editable photo."
			               : L"This file is no longer an editable photo. It may be read-only, missing or unsupported.");
			refresh_commands();
			invalidate();
			return;
		}
		loading_ = true;
		panel_.set_interactive(false);
		set_status(std::format(L"Loading {}...", path_.filename().wstring()));
		refresh_commands();
		const auto path = path_;
		// Made here, on the UI thread, and called there once the worker has read the photo: nothing once the task has
		// gone, or loads another.
		auto loaded = scope().guard(
			[this, path, generation](files::DecodedImage decoded, std::optional<files::FileSnapshot> snapshot,
		                             std::optional<std::array<unsigned char, 32>> digest, const bool hdr,
		                             const bool gainMap, const int bitDepth)
		{
			if (loadGeneration_ != generation || !paths::equal(path_, path)) return;
			loading_ = false;
			panel_.set_interactive(valid_image(decoded));
			source_ = std::move(decoded);
			sourceSnapshot_ = snapshot;
			sourceDigest_ = digest;
			sourceHdr_ = hdr;
			sourceGainMap_ = gainMap;
			sourceBitDepth_ = bitDepth;
			update_hdr_notice();
			previewSource_.reset();
			set_status_for_photo();
			refresh_commands();
			invalidate();
		});
		if (!work::queue(work::Queue::image, [loaded, path]
		{
			files::DecodedImage decoded;
			std::optional<files::FileSnapshot> snapshot;
			std::optional<std::array<unsigned char, 32>> digest;
			bool hdr = false;
			bool gainMap = false;
			int bitDepth = 8;
			try
			{
				snapshot = files::snapshot_file(path);
				if (snapshot && snapshot->exists && !snapshot->directory && !snapshot->readOnly)
				{
					if (const auto input = imaging::open_file_stream(path))
					{
						try
						{
							libfiles::reader reader(*input);
							const auto scanned = libfiles::scan(reader);
							if (scanned.success)
							{
								hdr = scanned.hdr;
								gainMap = scanned.gain_map;
								if (scanned.picture.bit_depth > 0) bitDepth = static_cast<int>(scanned.picture.bit_depth);
							}
						}
						catch (...)
						{
						}
					}
					decoded = files::load_image_for_area(path, previewLimit, previewLimit);
					if (valid_image(decoded)) digest = files::file_digest(path);
				}
				if (!snapshot || !files::matches_snapshot(path, *snapshot)) decoded = {};
			}
			catch (...)
			{
				decoded = {};
			}
			::platform::run_ui([loaded, snapshot, digest, hdr, gainMap, bitDepth, decoded = std::move(decoded)]() mutable
			{ loaded(std::move(decoded), snapshot, digest, hdr, gainMap, bitDepth); });
		}))
		{
			loading_ = false;
			panel_.set_interactive(true);
			set_status(L"The image worker is unavailable. Close Edit and try again.");
			refresh_commands();
		}
	}

	void TaskEdit::set_status_for_photo()
	{
		if (path_.empty())
		{
			set_status(L"No editable photo.");
			return;
		}
		if (loading_)
		{
			set_status(std::format(L"Loading {}...", path_.filename().wstring()));
			return;
		}
		const app::sizei original{source_.originalWidth > 0 ? source_.originalWidth : source_.width,
		                          source_.originalHeight > 0 ? source_.originalHeight : source_.height};
		const app::sizei frame = edits::transformed_size(original, edits_);
		const app::recti crop = edits::effective_crop(original, edits_);
		set_status(source_.width > 0
		               ? std::format(L"{} - {} of {} - {} x {}{}", path_.filename().wstring(), index_ + 1,
		                             targets_.size(), crop.width ? crop.width : frame.width,
		                             crop.height ? crop.height : frame.height, dirty() ? L" - modified" : L"")
		               : std::format(L"{} could not be decoded.", path_.filename().wstring()));
	}

	void TaskEdit::rebuild_preview(const app::sizei pane)
	{
		const bool swaps = (edits_.rotation % 2) != 0;
		previewSource_.update(source_, swaps ? app::sizei{pane.height, pane.width} : pane);
	}

	void TaskEdit::controls_changed()
	{
		if (loading_ || saving_ || !valid_image(source_)) return;
		const auto previous = edits_;
		read_controls();
		history_.record(previous, edits_, controlGroup_);
		set_status_for_photo();
		refresh_commands();
		invalidate();
	}

	void TaskEdit::control_activated(ui::Control& control)
	{
		if (loading_ || saving_ || !valid_image(source_)) return;
		if (control.kind == ui::ControlKind::slider)
		{
			open_adjustment(control);
			return;
		}
		dismiss_adjustment(true);
		finish_drag();
		const auto previous = edits_;
		switch (control.id)
		{
		case idRotateLeft:
		case idRotateRight:
		{
			const bool right = control.id == idRotateRight;
			const auto size = edits::transformed_size(original_size(), edits_);
			if (edits_.has_crop())
			{
				const app::recti c = edits::effective_crop(original_size(), edits_);
				const auto rotated = right ? app::recti{size.cy - c.bottom(), c.x, c.height, c.width}
				                           : app::recti{c.y, size.cx - c.right(), c.height, c.width};
				edits_.crop = static_cast<::core::recti>(rotated);
			}
			edits_.rotation = (edits_.rotation + (right ? 1 : 3)) % 4;
			perspectiveHandles_ = false;
			break;
		}
		case idPerspective:
			comparing_ = false;
			perspectiveHandles_ = true;
			showResult_ = false;
			set_status(
				L"Drag the four corners on the original photo, clockwise from top-left. Preview shows the corrected result.");
			invalidate();
			refresh_commands();
			return;
		case idCrop:
			comparing_ = false;
			perspectiveHandles_ = false;
			showResult_ = false;
			set_status(
				L"Drag an edge or corner to crop; drag inside to move the crop. Preview shows the saved result.");
			invalidate();
			refresh_commands();
			return;
		case idResetCrop: edits_.crop = {}; break;
		case idAutoDocument:
			if (const auto corners = edits::detect_document(source_))
			{
				if (app::sizei{edits::perspective_size(original_size(), *corners)}.width < 2)
				{
					set_status(
						L"The detected perspective exceeds the supported image size. Adjust the corners manually.");
					return;
				}
				edits_.perspective = corners;
				edits_.perspectiveHorizontal = edits_.perspectiveVertical = 0;
				edits_.crop = {};
				edits_.straighten = 0;
				perspectiveHandles_ = true;
				showResult_ = false;
				write_controls();
			}
			else
			{
				set_status(
					L"No document detected. A complete, contrasting four-sided page is required; adjust perspective corners manually.");
				return;
			}
			break;
		case idAutoStraighten:
		{
			// The preview is what the user is judging, and the tilt it carries is the file's.
			auto geometry = edits_;
			geometry.straighten = 0;
			geometry.crop = {};
			geometry.reset_color();
			try
			{
				const auto current = edits::apply(source_, geometry, false);
				if (!valid_image(current))
				{
					set_status(
						L"The perspective could not be rendered within the image memory limits. The draft has been kept.");
					return;
				}
				auto candidate = edits_;
				if (!edits::auto_straighten(current, candidate))
				{
					set_status(L"This photo has too few straight edges to straighten automatically.");
					return;
				}
				edits_ = candidate;
			}
			catch (const std::bad_alloc&)
			{
				set_status(L"There is not enough memory to straighten this photo. The draft has been kept.");
				return;
			}
			write_controls();
			break;
		}
		case idAutoColor:
			if (!edits::auto_color(source_, edits_))
			{
				set_status(L"This photo has no visible pixels to adjust automatically.");
				return;
			}
			write_controls();
			break;
		case idResetGeometry:
			edits_.reset_geometry();
			perspectiveHandles_ = false;
			write_controls();
			break;
		case idResetColor:
			edits_.reset_color();
			write_controls();
			break;
		default: TaskView::control_activated(control); return;
		}
		history_.record(previous, edits_);
		set_status_for_photo();
		refresh_commands();
		invalidate();
	}

	std::vector<CommandPtr> TaskEdit::commands()
	{
		if (!commands_.empty()) return commands_;
		// The window's bars hold these, and may run or ask them after the task has gone: through the task's scope, they
		// do nothing then.
		const auto run = [this](void (TaskEdit::*action)())
		{
			return scope().guard([this, action] { (this->*action)(); });
		};
		const auto when = [this](bool (TaskEdit::*test)() const)
		{
			return scope().guard([this, test] { return (this->*test)(); });
		};
		// Undo, Redo and Compare, then Diffractor's: Preview, the saves that move on, Save as and Save.
		commands_ = {
			make_command({.id = "edit_undo",
		                  .text = "&Undo",
		                  .icon = icon_index::undo,
		                  .keys = {accelerator(::platform::key::z, true)},
		                  .invoke = run(&TaskEdit::undo_step),
		                  .enabled = when(&TaskEdit::can_undo_step)}),
			make_command({.id = "edit_redo",
		                  .text = "&Redo",
		                  .icon = icon_index::redo,
		                  .keys = {accelerator(::platform::key::y, true)},
		                  .invoke = run(&TaskEdit::redo_step),
		                  .enabled = when(&TaskEdit::can_redo_step)}),
			make_command({.id = "edit_compare",
		                  .text = "&Compare",
		                  .icon = icon_index::compare,
		                  .tooltip = "Compare: the original and the result either side of a divider",
		                  .invoke = run(&TaskEdit::toggle_compare),
		                  .enabled = when(&TaskEdit::can_view),
		                  .checked = when(&TaskEdit::comparing)}),
			make_command({.id = "edit_preview",
		                  .text = "&Preview",
		                  .icon = icon_index::preview,
		                  .tooltip = "Preview: the result beside the original",
		                  .barText = "Preview",
		                  .invoke = run(&TaskEdit::toggle_preview),
		                  .enabled = when(&TaskEdit::can_view),
		                  .checked = when(&TaskEdit::previewing)}),
			make_command({.id = "edit_save_previous",
		                  .text = "Save and open previous",
		                  .icon = icon_index::back_image,
		                  .tooltip = "Save the photo if it has changed, and open the previous one",
		                  .barText = "Save and open previous",
		                  .keys = {accelerator(::platform::key::left, false, false, true)},
		                  .invoke = run(&TaskEdit::previous_photo),
		                  .enabled = when(&TaskEdit::can_step)}),
			make_command({.id = "edit_save_next",
		                  .text = "Save and open next",
		                  .icon = icon_index::next_image,
		                  .tooltip = "Save the photo if it has changed, and open the next one",
		                  .barText = "Save and open next",
		                  .keys = {accelerator(::platform::key::right, false, false, true)},
		                  .invoke = run(&TaskEdit::next_photo),
		                  .enabled = when(&TaskEdit::can_step)}),
			make_command({.id = "edit_save_as",
		                  .text = "Save &as...",
		                  .icon = icon_index::save_copy,
		                  .barText = "Save as",
		                  .keys = {accelerator(::platform::key::s, true, true)},
		                  .invoke = scope().guard([this] { save_as(); }),
		                  .enabled = when(&TaskEdit::can_save_as)}),
			make_command({.id = "edit_save",
		                  .text = "&Save",
		                  .icon = icon_index::save,
		                  .barText = "Save",
		                  .keys = {accelerator(::platform::key::s, true)},
		                  .invoke = scope().guard([this] { save(); }),
		                  .enabled = when(&TaskEdit::can_save)}),
		};
		return commands_;
	}

	void TaskEdit::toggle_preview()
	{
		finish_drag();
		comparing_ = false;
		showResult_ = !showResult_;
		refresh_commands();
		invalidate();
	}

	void TaskEdit::toggle_compare()
	{
		finish_drag();
		comparing_ = !comparing_;
		refresh_commands();
		invalidate();
	}

	bool TaskEdit::can_view() const
	{
		return !loading_ && !saving_ && valid_image(source_);
	}

	bool TaskEdit::previewing() const
	{
		return showResult_ && !comparing_;
	}

	bool TaskEdit::comparing() const
	{
		return comparing_;
	}

	void TaskEdit::undo_step()
	{
		undo(false);
	}

	void TaskEdit::redo_step()
	{
		undo(true);
	}

	bool TaskEdit::can_undo_step() const
	{
		return !saving_ && !loading_ && history_.can_undo();
	}

	bool TaskEdit::can_redo_step() const
	{
		return !saving_ && !loading_ && history_.can_redo();
	}

	void TaskEdit::previous_photo()
	{
		step_photo(-1, true);
	}

	void TaskEdit::next_photo()
	{
		step_photo(1, true);
	}

	bool TaskEdit::can_step() const
	{
		return !saving_ && !loading_ && targets_.size() > 1;
	}

	bool TaskEdit::can_save_as() const
	{
		return !saving_ && !loading_ && valid_image(source_);
	}

	bool TaskEdit::can_save() const
	{
		return !saving_ && !loading_ && dirty() && valid_image(source_);
	}

	void TaskEdit::draw_content(const ui::CanvasRenderer& renderer, const app::recti bounds)
	{
		imageBounds_ = {};
		compareHandleBounds_ = {};
		const color face = theme::color_of(theme::Role::face);
		const color gray = theme::color_of(theme::Role::grayText);
		// The geometry tools show which handles the photo has.
		panel_.set_checked(idPerspective, perspectiveHandles_);
		panel_.set_checked(idCrop, !perspectiveHandles_);

		// Diffractor's filmstrip runs along the foot of the photo, a third of the height at most.
		const int stripHeight = targets_.size() > 1 ? (std::min)(metric(150), bounds.height / 3) : 0;
		photoBounds_ = {bounds.x, bounds.y, bounds.width, (std::max)(0, bounds.height - stripHeight)};
		stripBounds_ = {bounds.x, photoBounds_.bottom() + metric(4), bounds.width,
		                (std::max)(0, stripHeight - metric(4))};
		renderer.fill(photoBounds_, face);
		if (stripHeight > 0) draw_strip(renderer);

		if (source_.width <= 0)
		{
			renderer.text(loading_ ? L"Loading..." : L"No photo to edit.", photoBounds_, gray,
			              ui::TextFormat::center | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
			return;
		}

		const int horizontalPadding = photoBounds_.width >= metric(180) ? metric(38) : metric(8);
		rebuild_preview({photoBounds_.width - 2 * horizontalPadding, photoBounds_.height - metric(16)});
		const auto& preview = previewSource_.image();
		if (preview.width <= 0) return;
		// Preview off keeps the whole straightened frame so the emptied corners stay visible.
		const auto previewEdits = edits::scaled_edits(edits_,
		                                              {source_.originalWidth > 0 ? source_.originalWidth
		                                                                         : source_.width,
		                                               source_.originalHeight > 0 ? source_.originalHeight
		                                                                          : source_.height},
		                                              {preview.width, preview.height});
		const bool showCropped = showResult_ || comparing_ || holdingCompare_;
		const bool selectingCorners = perspectiveHandles_ && !showCropped;
		const files::DecodedImage* rendered = &preview;
		try
		{
			if (!selectingCorners && !previewEdits.empty())
			{
				const app::sizei size{preview.width, preview.height};
				if (renderedSourceSize_ != size || renderedEdits_ != previewEdits || renderedCropped_ != showCropped)
				{
					renderedPreview_ = edits::apply(preview, previewEdits, showCropped);
					renderedSourceSize_ = size;
					renderedEdits_ = previewEdits;
					renderedCropped_ = showCropped;
				}
				rendered = &renderedPreview_;
			}
		}
		catch (const std::bad_alloc&)
		{
			renderer.text(L"Not enough memory to render this draft.", photoBounds_, gray,
			              ui::TextFormat::center | ui::TextFormat::singleLine);
			return;
		}
		const auto& shown = *rendered;
		if (!valid_image(shown))
		{
			renderer.text(L"The perspective exceeds the supported image size or cannot be rendered.", photoBounds_,
			              gray, ui::TextFormat::center | ui::TextFormat::singleLine);
			return;
		}
		const app::recti inset{photoBounds_.x + horizontalPadding, photoBounds_.y + metric(8),
		                       (std::max)(1, photoBounds_.width - 2 * horizontalPadding),
		                       (std::max)(1, photoBounds_.height - metric(16))};
		update_histogram(shown);
		const auto text = theme::color_of(theme::Role::windowText);
		const auto caption = [&](const std::wstring_view label, const app::recti pane)
		{
			const app::recti tag{pane.x + metric(6), pane.y + metric(3), metric(64), metric(26)};
			renderer.fill(tag, face);
			renderer.text(label, tag, text, single | ui::TextFormat::center);
		};
		if (showResult_ && !comparing_ && !holdingCompare_)
		{
			const int half = inset.width / 2;
			const app::recti before{inset.x, inset.y, (std::max)(1, half - metric(3)), inset.height};
			const app::recti after{inset.x + half + metric(3), inset.y, (std::max)(1, half - metric(3)), inset.height};
			renderer.image({preview.width, preview.height, preview.pixels, true, 0},
			               ui::fit_centered({preview.width, preview.height}, before));
			renderer.image({shown.width, shown.height, shown.pixels, true, 0},
			               ui::fit_centered({shown.width, shown.height}, after));
			caption(L"Before", before);
			caption(L"After", after);
			return;
		}
		const app::recti fitted = ui::fit_centered({shown.width, shown.height}, inset);
		renderer.image({shown.width, shown.height, shown.pixels, true, 0}, fitted);
		imageBounds_ = fitted;
		if (comparing_ || holdingCompare_)
		{
			const int x = photoBounds_.x + static_cast<int>(std::lround(photoBounds_.width * comparisonPosition_));
			const app::recti before{photoBounds_.x, photoBounds_.y, x - photoBounds_.x, photoBounds_.height};
			renderer.clip(before);
			renderer.fill(before, face);
			renderer.image({preview.width, preview.height, preview.pixels, true, 0},
			               ui::fit_centered({preview.width, preview.height}, inset));
			renderer.reset_clip();
			renderer.fill({x - 1, photoBounds_.y, 2, photoBounds_.height}, text);
			compareHandleBounds_ = {x - metric(13), photoBounds_.y + photoBounds_.height / 2 - metric(13), metric(26),
			                        metric(26)};
			caption(L"Before", inset);
			caption(L"After", {inset.right() - metric(70), inset.y, metric(70), inset.height});
		}
		else
		{
			const auto x = (std::max)(photoBounds_.x + metric(14), fitted.x - metric(17));
			compareHandleBounds_ = {x - metric(13), photoBounds_.y + photoBounds_.height / 2 - metric(13), metric(26),
			                        metric(26)};
		}
		const auto compareCenter = compareHandleBounds_.x + compareHandleBounds_.width / 2;
		const int compareRadius = compareHandleBounds_.width / 2;
		for (int dy = -compareRadius; dy < compareRadius; ++dy)
		{
			const auto extent = static_cast<int>(std::sqrt(compareRadius * compareRadius - dy * dy));
			renderer.fill({compareCenter - extent, compareHandleBounds_.y + compareRadius + dy, 2 * extent + 1, 1},
			              theme::color_of(theme::Role::highlight));
		}
		renderer.text(L"\u2194", compareHandleBounds_, theme::color_of(theme::Role::highlightText),
		              single | ui::TextFormat::center);
		if (comparing_ || holdingCompare_ || loading_ || saving_) return;
		const auto highlight = theme::color_of(theme::Role::highlight);
		const auto handle = [&](const app::pointi p)
		{
			const int radius = metric(5);
			const app::recti box{p.x - radius, p.y - radius, radius * 2 + 1, radius * 2 + 1};
			renderer.fill(box, theme::color_of(theme::Role::window));
			renderer.outline(box, highlight, metric(2));
		};
		if (selectingCorners)
		{
			const auto corners = edits_.perspective.value_or(edits::whole_picture);
			std::array<app::pointi, 4> points;
			for (size_t i = 0; i < corners.size(); ++i)
				points[i] = {fitted.x + static_cast<int>(std::lround(corners[i].x * (fitted.width - 1))),
				             fitted.y + static_cast<int>(std::lround(corners[i].y * (fitted.height - 1)))};
			for (size_t i = 0; i < points.size(); ++i)
				draw_edge(renderer, points[i], points[(i + 1) % 4], highlight, metric(2));
			for (const auto p : points) handle(p);
			renderer.text(L"Original photo - perspective corners", {fitted.x, photoBounds_.y, fitted.width, metric(22)},
			              gray, ui::TextFormat::center | ui::TextFormat::singleLine);
		}
		else
		{
			const auto crop = displayed_crop();
			if (crop.width < fitted.width || crop.height < fitted.height)
				for (const auto border :
				     {app::recti{fitted.x, fitted.y, fitted.width, crop.y - fitted.y},
				      app::recti{fitted.x, crop.bottom(), fitted.width, fitted.bottom() - crop.bottom()},
				      app::recti{fitted.x, crop.y, crop.x - fitted.x, crop.height},
				      app::recti{crop.right(), crop.y, fitted.right() - crop.right(), crop.height}})
					renderer.blend_fill(border, {0, 0, 0, 125});
			if (cropDrag_ != edits::CropHandle::none)
				for (const int third : {1, 2})
				{
					renderer.blend_fill({crop.x + crop.width * third / 3, crop.y, 1, crop.height},
					                    {255, 255, 255, 145});
					renderer.blend_fill({crop.x, crop.y + crop.height * third / 3, crop.width, 1},
					                    {255, 255, 255, 145});
				}
			renderer.outline(crop, highlight, metric(2));
			for (const int x : {crop.x, crop.x + crop.width / 2, crop.right()})
				for (const int y : {crop.y, crop.y + crop.height / 2, crop.bottom()})
					if (x != crop.x + crop.width / 2 || y != crop.y + crop.height / 2) handle({x, y});
		}
	}

	app::sizei TaskEdit::original_size() const
	{
		return {source_.originalWidth > 0 ? source_.originalWidth : source_.width,
		        source_.originalHeight > 0 ? source_.originalHeight : source_.height};
	}

	size_t TaskEdit::strip_capacity() const
	{
		const int step = metric(stripTile) + metric(4);
		return static_cast<size_t>((std::max)(1, (stripBounds_.width + metric(4)) / step));
	}

	int TaskEdit::strip_item_at(const app::pointi point) const
	{
		if (!stripBounds_.contains(point)) return -1;
		const int step = metric(stripTile) + metric(4);
		const int offset = point.x - stripBounds_.x;
		if (offset % step >= metric(stripTile)) return -1;
		const auto item = stripFirst_ + static_cast<size_t>(offset / step);
		return item < targets_.size() && item < stripFirst_ + strip_capacity() ? static_cast<int>(item) : -1;
	}

	void TaskEdit::request_strip_picture(const size_t item)
	{
		if (item >= stripPictures_.size() || item >= targets_.size() || stripPictures_[item].requested) return;
		stripPictures_[item].requested = true;
		// Made here, on the UI thread, and called there once the worker has read it: nothing once the task has gone, or
		// its strip lists other photos.
		auto shown = scope().guard([this, generation = stripGeneration_, item](files::DecodedImage decoded)
		{
			if (stripGeneration_ != generation || item >= stripPictures_.size()) return;
			auto& picture = stripPictures_[item];
			picture.width = decoded.width;
			picture.height = decoded.height;
			picture.pixels = std::move(decoded.pixels);
			invalidate();
		});
		work::queue(work::Queue::thumbnail, [shown, path = targets_[item]]
		{
			auto decoded = files::load_thumbnail(path, stripPicture, stripPicture);
			if (!valid_image(decoded)) decoded = {};
			::platform::run_ui([shown, decoded = std::move(decoded)]() mutable { shown(std::move(decoded)); });
		});
	}

	void TaskEdit::draw_strip(const ui::CanvasRenderer& renderer)
	{
		if (stripPictures_.size() != targets_.size())
		{
			stripPictures_.assign(targets_.size(), {});
			++stripGeneration_;
			stripShown_ = static_cast<size_t>(-1);
		}
		const auto count = strip_capacity();
		const size_t last = targets_.size() > count ? targets_.size() - count : 0;
		// The photo being edited comes into view when it changes; otherwise the strip stays where it was scrolled.
		if (stripShown_ != index_)
		{
			if (index_ < stripFirst_) stripFirst_ = index_;
			else if (index_ >= stripFirst_ + count) stripFirst_ = index_ + 1 - count;
			stripShown_ = index_;
		}
		stripFirst_ = (std::min)(stripFirst_, last);
		const color text = theme::color_of(theme::Role::windowText);
		const color highlight = theme::color_of(theme::Role::highlight);
		const int lineHeight = (std::max)(metric(16), renderer.measure_text(L"Wg").height);
		const int tile = metric(stripTile);
		const int step = tile + metric(4);
		for (size_t item = stripFirst_; item < targets_.size() && item < stripFirst_ + count; ++item)
		{
			const app::recti cell{stripBounds_.x + static_cast<int>(item - stripFirst_) * step, stripBounds_.y, tile,
			                      stripBounds_.height};
			if (item == index_)
			{
				// The photo being edited, ringed in the accent as Diffractor's selection is.
				renderer.rounded(cell, highlight, metric(6));
				renderer.rounded(cell.inflate(-metric(3)), theme::color_of(theme::Role::window), metric(4));
				renderer.rounded(cell.inflate(-metric(3)), highlight.with_alpha(56), metric(4));
			}
			else if (static_cast<int>(item) == stripHot_)
				renderer.rounded(cell, theme::color_of(theme::Role::hover), metric(6));
			const app::recti picture{cell.x + metric(8), cell.y + metric(8), (std::max)(0, cell.width - metric(16)),
			                         (std::max)(0, cell.height - lineHeight - metric(22))};
			const auto& entry = stripPictures_[item];
			if (!entry.requested) request_strip_picture(item);
			if (entry.width > 0 && entry.height > 0)
				renderer.image({entry.width, entry.height, entry.pixels, true, 0},
				               ui::fit_centered({entry.width, entry.height}, picture));
			else renderer.icon(icon_index::photo, picture, theme::color_of(theme::Role::grayText));
			renderer.text(targets_[item].filename().wstring(),
			              {cell.x + metric(4), picture.bottom() + metric(6), cell.width - metric(8), lineHeight}, text,
			              ui::TextFormat::center | ui::TextFormat::singleLine | ui::TextFormat::endEllipsis);
		}
	}

	app::recti TaskEdit::displayed_crop() const
	{
		const app::sizei frame = edits::transformed_size(original_size(), edits_);
		const app::recti crop = edits::effective_crop(original_size(), edits_);
		if (frame.width <= 0 || frame.height <= 0 || imageBounds_.width <= 0 || imageBounds_.height <= 0) return {};
		const auto x = [&](const int p)
		{
			return imageBounds_.x + static_cast<int>(static_cast<double>(p) * imageBounds_.width / frame.width);
		};
		const auto y = [&](const int p)
		{
			return imageBounds_.y + static_cast<int>(static_cast<double>(p) * imageBounds_.height / frame.height);
		};
		return {x(crop.x), y(crop.y), x(crop.right()) - x(crop.x), y(crop.bottom()) - y(crop.y)};
	}

	void TaskEdit::finish_drag(const bool cancel)
	{
		if (draggingCompare_)
		{
			draggingCompare_ = false;
			if (holdingCompare_ || cancel) comparisonPosition_ = beforeComparisonDrag_;
			holdingCompare_ = false;
			pane_.frame().capture_pointer(false);
			invalidate();
			return;
		}
		if (!content_dragging()) return;
		if (cancel) edits_ = beforeDrag_;
		else history_.record(beforeDrag_, edits_);
		if (cancel) write_controls();
		cropDrag_ = edits::CropHandle::none;
		cornerDrag_ = -1;
		pane_.frame().capture_pointer(false);
		set_status_for_photo();
		refresh_commands();
		invalidate();
	}

	void TaskEdit::undo(const bool redo)
	{
		if (loading_ || saving_) return;
		finish_drag();
		if (!(redo ? history_.redo(edits_) : history_.undo(edits_))) return;
		write_controls();
		set_status_for_photo();
		refresh_commands();
		invalidate();
	}

	bool TaskEdit::content_mouse(const ui::MouseMessage message, const ui::MouseInput& input)
	{
		if (message == ui::MouseMessage::leave)
		{
			stripHot_ = -1;
			finish_drag(true);
			return true;
		}
		if (message == ui::MouseMessage::move)
			if (const int hot = strip_item_at(input.point); hot != stripHot_)
			{
				stripHot_ = hot;
				invalidate();
			}
		if (message == ui::MouseMessage::wheel && stripBounds_.contains(input.point))
		{
			// The wheel scrolls the strip a photo at a time.
			const auto count = strip_capacity();
			const size_t last = targets_.size() > count ? targets_.size() - count : 0;
			if (input.wheelDelta > 0 && stripFirst_ > 0) --stripFirst_;
			else if (input.wheelDelta < 0 && stripFirst_ < last) ++stripFirst_;
			invalidate();
			return true;
		}
		if (draggingCompare_ ||
		    (!saving_ && !loading_ &&
		     ((comparing_ && photoBounds_.contains(input.point)) || compareHandleBounds_.contains(input.point))))
		{
			if (message == ui::MouseMessage::leftButtonDown && photoBounds_.width > 0)
			{
				beforeComparisonDrag_ = comparisonPosition_;
				draggingCompare_ = true;
				holdingCompare_ = !comparing_;
				pane_.frame().capture_pointer(true);
			}
			if (draggingCompare_ && photoBounds_.width > 0)
			{
				comparisonPosition_ = std::clamp(static_cast<double>(input.point.x - photoBounds_.x) /
				                                     photoBounds_.width,
				                                 0.02, 0.98);
				if (message == ui::MouseMessage::leftButtonUp) finish_drag();
				invalidate();
			}
			pane_.frame().set_cursor(::platform::cursor::left_right);
			return true;
		}
		if (content_dragging())
		{
			if (message == ui::MouseMessage::leftButtonUp)
			{
				auto released = input;
				released.leftButton = true;
				content_mouse(ui::MouseMessage::move, released);
				finish_drag();
				return true;
			}
			if (message == ui::MouseMessage::leftButtonDown)
			{
				finish_drag();
			}
			else if (message == ui::MouseMessage::move)
			{
				if (!input.leftButton)
				{
					finish_drag();
					return true;
				}
				if (input.point == dragStart_) edits_ = beforeDrag_;
				else if (cornerDrag_ >= 0 && imageBounds_.width > 1 && imageBounds_.height > 1)
				{
					auto corners = edits_.perspective.value_or(edits::whole_picture);
					corners[static_cast<size_t>(cornerDrag_)] =
						{std::clamp(static_cast<double>(input.point.x - imageBounds_.x) / (imageBounds_.width - 1), 0.0,
					                1.0),
					     std::clamp(static_cast<double>(input.point.y - imageBounds_.y) / (imageBounds_.height - 1),
					                0.0, 1.0)};
					if (edits::valid_quadrilateral(corners) &&
					    app::sizei{edits::perspective_size(original_size(), corners)}.width >= 2)
					{
						edits_.perspective = corners;
						edits_.perspectiveHorizontal = edits_.perspectiveVertical = 0;
						write_controls();
						edits_.crop = {};
					}
				}
				else if (imageBounds_.width > 0 && imageBounds_.height > 0)
				{
					const app::sizei size = edits::transformed_size(original_size(), edits_);
					const app::pointi delta{static_cast<int>(
												std::lround(static_cast<double>(input.point.x - dragStart_.x) *
					                                        size.width / imageBounds_.width)),
					                        static_cast<int>(
												std::lround(static_cast<double>(input.point.y - dragStart_.y) *
					                                        size.height / imageBounds_.height))};
					const auto moved = edits::drag_crop(dragCrop_,
					                                    app::recti{edits::crop_bounds(original_size(), edits_)},
					                                    cropDrag_, delta);
					if (moved == dragCrop_) edits_.crop = beforeDrag_.crop;
					else edits_.crop = static_cast<::core::recti>(moved);
				}
				set_status_for_photo();
				invalidate();
				return true;
			}
		}
		if (message == ui::MouseMessage::leftButtonDown && !loading_ && !saving_ && !showResult_ &&
		    imageBounds_.width > 1 && imageBounds_.height > 1 && valid_image(source_))
		{
			if (perspectiveHandles_)
			{
				const auto corners = edits_.perspective.value_or(edits::whole_picture);
				for (size_t i = 0; i < corners.size(); ++i)
				{
					const app::pointi p{imageBounds_.x +
					                        static_cast<int>(std::lround(corners[i].x * (imageBounds_.width - 1))),
					                    imageBounds_.y +
					                        static_cast<int>(std::lround(corners[i].y * (imageBounds_.height - 1)))};
					if (std::abs(input.point.x - p.x) <= metric(9) && std::abs(input.point.y - p.y) <= metric(9))
					{
						cornerDrag_ = static_cast<int>(i);
						break;
					}
				}
			}
			else cropDrag_ = edits::crop_handle(displayed_crop(), input.point, metric(8));
			if (content_dragging())
			{
				beforeDrag_ = edits_;
				dragStart_ = input.point;
				dragCrop_ = edits::effective_crop(original_size(), edits_);
				pane_.frame().capture_pointer(true);
				return true;
			}
		}
		if (message != ui::MouseMessage::leftButtonDown || !stripBounds_.contains(input.point)) return false;
		if (loading_ || saving_) return true;
		const int item = strip_item_at(input.point);
		if (item < 0 || static_cast<size_t>(item) == index_) return true;
		return step_photo(item - static_cast<int>(index_), false);
	}

	bool TaskEdit::content_key(const ui::KeyInput& input)
	{
		// clang-format off
		if (input.key == ::platform::key::escape && content_dragging()) { finish_drag(true); return true; }
		if (input.alt && !input.control && !input.shift)
		{
			if (input.key == ::platform::key::enter) { save(); return true; }
			if (input.key == ::platform::key::left) { step_photo(-1, true); return true; }
			if (input.key == ::platform::key::right) { step_photo(1, true); return true; }
		}
		if (input.control && input.key == ::platform::key::z) { undo(input.shift); return true; }
		if (input.control && input.key == ::platform::key::y) { undo(true); return true; }
		if (input.control && input.key == ::platform::key::s) { if (input.shift) save_as(); else save(); return true; }
		if (input.key == ::platform::key::left) return step_photo(-1, false);
		if (input.key == ::platform::key::right) return step_photo(1, false);
		// clang-format on
		return false;
	}

	void TaskEdit::update_histogram(const files::DecodedImage& image)
	{
		histogram_ = {};
		const size_t count = static_cast<size_t>(image.width) * image.height;
		const auto step = (std::max)(size_t{1}, (count + 16383) / 16384);
		for (size_t i = 0; i < count; i += step)
		{
			const auto p = image.pixels[i];
			if ((p >> 24) == 0) continue;
			for (size_t channel = 0; channel < histogram_.size(); ++channel)
				++histogram_[channel][(p >> (16 - 8 * channel + 2)) & 63];
		}
	}

	void TaskEdit::draw_histogram(const ui::CanvasRenderer& renderer, const app::recti bounds) const
	{
		const int pad = metric(7);
		const int baseline = bounds.bottom() - metric(19);
		const int width = (std::max)(1, bounds.width - pad * 2);
		const int height = (std::max)(1, baseline - bounds.y - pad);
		const int left = bounds.x + pad;
		// The graph on a shade of its own, its handles under it on the panel, as Diffractor's.
		renderer.rounded({bounds.x, bounds.y, bounds.width, baseline - bounds.y}, color{0, 0, 0, 64}, metric(4));
		unsigned peak = 1;
		for (const auto& channel : histogram_) peak = (std::max)(peak, *std::ranges::max_element(channel));
		constexpr color colors[] = {{234, 73, 82, 153}, {47, 183, 108, 153}, {85, 140, 251, 153}};
		for (size_t channel = 0; channel < histogram_.size(); ++channel)
			for (int bin = 0; bin < 64; ++bin)
			{
				const auto bar = static_cast<int>(height *
				                                  std::sqrt(static_cast<double>(histogram_[channel][bin]) / peak));
				if (bar > 0)
					renderer.blend_fill({left + width * bin / 64, baseline - bar,
					                     (std::max)(1, width * (bin + 1) / 64 - width * bin / 64), bar},
					                    colors[channel]);
			}
		const int radius = metric(6);
		// Each handle is shaded as the tone it moves - dark, mid-grey, light - and lit in the accent while dragged.
		constexpr color shades[] = {{0, 0, 0}, {128, 128, 128}, {255, 255, 255}};
		for (int i = 0; i < 3; ++i)
		{
			const int x = left + static_cast<int>(width * (toneNeutral[i] + panel_.find(tones[i])->value / 1000.0));
			const auto edge = theme::color_of(i == toneHandle_ ? theme::Role::highlight : theme::Role::windowText);
			const int top = baseline + metric(2);
			const int tall = radius * 2;
			for (int row = 0; row < tall; ++row)
			{
				const int half = radius * row / tall;
				renderer.fill({x - half, top + row, half * 2 + 1, 1}, shades[i]);
			}
			draw_edge(renderer, {x - radius, top + tall}, {x, top}, edge, 1);
			draw_edge(renderer, {x, top}, {x + radius, top + tall}, edge, 1);
			renderer.fill({x - radius, top + tall, radius * 2 + 1, 1}, edge);
		}
	}

	bool TaskEdit::tone_mouse(const ui::MouseMessage message, const app::recti bounds, const app::pointi point)
	{
		using Mouse = ui::MouseMessage;
		if (loading_ || saving_ || !valid_image(source_)) return false;
		const int pad = metric(7);
		const auto pos = static_cast<double>(point.x - bounds.x - pad) / (std::max)(1, bounds.width - pad * 2);
		const auto value = [&](const int i)
		{
			return panel_.find(tones[i])->value;
		};
		if (message == Mouse::leftButtonDown || message == Mouse::leftButtonDoubleClick)
		{
			int best = 0;
			for (int i = 1; i < 3; ++i)
				if (std::abs(pos - (toneNeutral[i] + value(i) / 1000.0)) <
				    std::abs(pos - (toneNeutral[best] + value(best) / 1000.0)))
					best = i;
			toneHandle_ = best;
			beforeTone_ = edits_;
		}
		if (toneHandle_ < 0) return false;
		if (message == Mouse::leave) edits_ = beforeTone_;
		else
		{
			controlGroup_ = tones[toneHandle_];
			panel_.set_value(controlGroup_,
			                 message == Mouse::leftButtonDoubleClick
			                     ? 0
			                     : static_cast<int>(std::lround((pos - toneNeutral[toneHandle_]) * 1000)));
			read_controls();
		}
		if (message == Mouse::leave || message == Mouse::leftButtonUp || message == Mouse::leftButtonDoubleClick)
		{
			if (message != Mouse::leave) history_.record(beforeTone_, edits_);
			toneHandle_ = -1;
			write_controls();
		}
		set_status_for_photo();
		refresh_commands();
		invalidate();
		return true;
	}

	void TaskEdit::open_adjustment(ui::Control& control)
	{
		if (!control.showValue) return;
		if (adjustmentId_ != control.id)
		{
			dismiss_adjustment(true);
			// The field is the task's, and calls these while both are there.
			ui::TextField::Options options;
			options.text = control.readout ? control.readout(control.value) : std::to_wstring(control.value);
			options.accepted = [this]
			{
				dismiss_adjustment(true);
			};
			options.escaped = [this]
			{
				dismiss_adjustment(false);
			};
			options.tabbed = [this](const bool reverse)
			{
				dismiss_adjustment(true);
				control_key({.key = ::platform::key::tab, .shift = reverse});
			};
			add_text_field(control.id, std::move(options));
			adjustmentId_ = control.id;
		}
		layout_hosted_controls();
		if (auto* const field = text_field(adjustmentId_)) field->set_focus();
	}

	void TaskEdit::dismiss_adjustment(const bool accept)
	{
		const auto* const field = adjustmentId_ ? text_field(adjustmentId_) : nullptr;
		if (!field) return;
		const auto text = field->text();
		const int id = std::exchange(adjustmentId_, 0);
		remove_text_field(id);
		if (accept) pane_.frame().focus();
		if (auto* control = panel_.find(id); control && accept)
		{
			wchar_t* end{};
			const auto parsed = std::wcstod(text.c_str(), &end);
			if (text.empty() || !end || *end != L'\0' || end == text.c_str() || !std::isfinite(parsed))
				set_status(L"Enter a numeric adjustment value.");
			else
			{
				const auto units = id == idStraighten ? parsed * 10 : parsed;
				panel_.set_value(id,
				                 static_cast<int>(std::lround(std::clamp(units, static_cast<double>(control->minimum),
				                                                         static_cast<double>(control->maximum)))));
				if (control->changed) control->changed();
			}
		}
		invalidate();
	}

	void TaskEdit::layout_hosted_controls()
	{
		auto* const field = adjustmentId_ ? text_field(adjustmentId_) : nullptr;
		if (!field) return;
		if (const auto* control = panel_.find(adjustmentId_))
		{
			const auto bounds = control->valueHit;
			const auto extent = ui::client_rect(pane_.frame());
			const bool visible = bounds.y >= metric(8) && bounds.bottom() <= extent.height - metric(8);
			field->show(visible);
			if (visible) field->set_bounds(bounds);
		}
	}

	void TaskEdit::release_hosted_controls()
	{
		dismiss_adjustment(false);
	}

	TaskEdit::Leaving TaskEdit::ask_about_draft()
	{
		if (!dirty()) return Leaving::discard;
		const int chosen = ask(std::format(L"{} has modifications.", path_.filename().wstring()),
		                       L"Save them before leaving this photo?",
		                       {{1, L"Save"}, {2, L"Don't Save"}, {3, L"Cancel"}}, 1, false);
		if (chosen == 1) return Leaving::save;
		return chosen == 2 ? Leaving::discard : Leaving::cancel;
	}

	void TaskEdit::update_hdr_notice()
	{
		auto* const notice = panel_.find(idHdrNotice);
		if (!notice) return;
		if (sourceHdr_)
		{
			notice->label = L"This photo is HDR. It is shown here in standard range; use Save as to keep the HDR "
			                L"original intact.";
			notice->visible = true;
		}
		else if (sourceGainMap_)
		{
			notice->label = L"This photo carries an HDR gain map. Use Save as to keep the original gain map intact.";
			notice->visible = true;
		}
		else if (sourceBitDepth_ > 8)
		{
			notice->label = std::format(L"This photo is {}-bit. Use Save as to keep the original bit depth intact.",
			                            sourceBitDepth_);
			notice->visible = true;
		}
		else
		{
			notice->label.clear();
			notice->visible = false;
		}
	}

	void TaskEdit::persist_options()
	{
		const auto store = ::platform::settings();
		if (const auto* quality = panel_.find(idQuality)) jpegQuality_ = std::clamp(quality->value, 10, 100);
		store->write("Edit", "JpegQuality", jpegQuality_);
		const auto savePair = [&](const int qualityId, const int losslessId, const char* qualityKey,
		                          const char* losslessKey, int& qualityVar, bool& losslessVar)
		{
			if (const auto* quality = panel_.find(qualityId))
			{
				qualityVar = std::clamp(quality->value, 1, 100);
				store->write("Edit", qualityKey, qualityVar);
			}
			if (const auto* lossless = panel_.find(losslessId))
			{
				losslessVar = lossless->checked;
				store->write("Edit", losslessKey, losslessVar);
				panel_.set_enabled(qualityId, !losslessVar);
			}
		};
		savePair(idWebpQuality, idWebpLossless, "WebpQuality", "WebpLossless", webpQuality_, webpLossless_);
		savePair(idJxlQuality, idJxlLossless, "JxlQuality", "JxlLossless", jxlQuality_, jxlLossless_);
		savePair(idAvifQuality, idAvifLossless, "AvifQuality", "AvifLossless", avifQuality_, avifLossless_);
	}

	bool TaskEdit::save_to(const std::filesystem::path& destination, const bool inPlace)
	{
		finish_drag();
		const ::platform::dispatch_scope dispatching;
		saveError_.clear();
		if (loading_ || saving_ || !valid_image(source_))
		{
			saveError_ = L"The full photo is not available yet. The draft has been kept.";
			return false;
		}
		const auto fail = [this](std::wstring message)
		{
			saveError_ = std::move(message);
			return false;
		};
		if (inPlace && !paths::equal(path_, destination))
			return fail(L"An in-place save must keep the original filename.");
		const auto format = format_for(destination);
		if (!format || !format_keeps_edits(destination))
			return fail(L"Choose an image filename supported by an available encoder.");
		const auto destinationSnapshot = files::snapshot_file(destination);
		if (!destinationSnapshot) return fail(L"The destination could not be checked. Nothing was saved.");
		if (!inPlace && destinationSnapshot->exists)
			return fail(L"Save as does not replace existing files. Choose a new filename.");
		if (inPlace && (!destinationSnapshot->exists || destinationSnapshot->directory ||
		                destinationSnapshot->readOnly || destinationSnapshot->reparse))
			return fail(L"The original is unavailable, read-only or a link. Use Save as to keep it unchanged.");
		if (!sourceSnapshot_ || !files::matches_snapshot(path_, *sourceSnapshot_))
			return fail(
				L"The source photo changed or is no longer available. Nothing was saved; the draft has been kept.");
		if (inPlace && !sourceDigest_)
			return fail(L"The original could not be verified. Use Save as to keep it unchanged.");
		saving_ = true;
		struct SavingGuard
		{
			TaskEdit& task;
			~SavingGuard()
			{
				task.saving_ = false;
				task.panel_.set_interactive(true);
				task.refresh_commands();
			}
		} guard{*this};
		panel_.set_interactive(false);
		refresh_commands();
		set_status(std::format(L"Saving {}...", destination.filename().wstring()));
		try
		{
			files::SaveOptions options;
			switch (*format)
			{
			case files::ImageSaveFormat::webp:
				options.quality = webpQuality_;
				options.lossless = webpLossless_;
				break;
			case files::ImageSaveFormat::jxl:
				options.quality = jxlQuality_;
				options.lossless = jxlLossless_;
				break;
			case files::ImageSaveFormat::avif:
				options.quality = avifQuality_;
				options.lossless = avifLossless_;
				break;
			default: options.quality = jpegQuality_; break;
			}
			options.metadataSource = path_;
			options.carry = files::CarryMetadata::all;
			const auto workerError = std::make_shared<std::wstring>();
			const bool saved = work::run_waiting(
				[source = path_, sourceSnapshot = *sourceSnapshot_, digest = sourceDigest_, destination,
			     destinationSnapshot = *destinationSnapshot, inPlace, value = edits_, options, format = *format,
			     workerError]
			{
				const auto unchanged = [&]
				{
					if (!files::matches_snapshot(source, sourceSnapshot))
					{
						*workerError =
							L"The source photo changed while saving. Nothing was saved; the draft has been kept.";
						return false;
					}
					if (!files::matches_snapshot(destination, destinationSnapshot))
					{
						*workerError = L"The destination changed while saving. Nothing was replaced.";
						return false;
					}
					return true;
				};
				if (!unchanged()) return false;
				if (inPlace)
				{
					*workerError = files::in_place_edit_block_reason(source, format);
					if (!workerError->empty()) return false;
				}
				// Never substitute the scaled preview when the full-resolution decode fails.
				const auto full = files::load_image(source);
				if (!valid_image(full))
				{
					*workerError = L"The full-resolution photo could not be decoded. Nothing was saved.";
					return false;
				}
				const auto rendered = edits::apply(full, value);
				if (!valid_image(rendered))
				{
					*workerError = L"These edits leave no usable image. Adjust or reset the geometry.";
					return false;
				}
				if (!unchanged()) return false;
				auto journal = undo::history().begin(L"Photo Edit");
				if (!journal->protect({destination}, *workerError)) return false;
				std::filesystem::path originalLocation;
				const bool written = files::save_image(rendered, destination, format, options, inPlace, [&]
				{
					if (!unchanged() || !journal->validate_before({destination}, *workerError)) return false;
					if (inPlace && files::file_digest(source) != digest)
					{
						*workerError = L"The original contents changed. Nothing was saved; the draft has been kept.";
						return false;
					}
					return true;
				}, destinationSnapshot, &originalLocation);
				if (!written && !originalLocation.empty())
					*workerError = L"The edit could not be published. Your original was kept at " +
					               originalLocation.wstring() + L". The draft has been kept.";
				std::wstring recordError;
				if (written && !journal->completed({destination}, recordError))
					*workerError = L"The photo was saved, but Undo recording failed. " + recordError;
				if (!journal->finish(recordError))
				{
					if (!workerError->empty()) *workerError += L" ";
					*workerError += written ? L"The photo was saved. " : L"Nothing was saved. ";
					*workerError += recordError;
				}
				return written;
			});
			if (!saved)
				return fail(workerError->empty() ? L"The photo could not be saved. The draft has been kept."
				                                 : std::move(*workerError));
			if (!workerError->empty())
			{
				diagnostics::write(*workerError);
				::ui::show_message_box(pane_.frame(), desktop::utf8(*workerError), "Photo Edit recovery",
				                       {::platform::message_box_buttons::ok, ::platform::message_box_icon::error});
			}
			return saved;
		}
		catch (...)
		{
			return fail(L"The photo could not be saved. The draft has been kept.");
		}
	}

	void TaskEdit::report_save_error()
	{
		set_status_for_photo();
		if (!saveError_.empty()) show_error(saveError_);
	}

	void TaskEdit::saved_as(const std::filesystem::path& destination)
	{
		edits_ = {};
		history_.clear();
		write_controls();
		persist_options();
		if (host_.saved)
		{
			closingAfterSave_ = true;
			++loadGeneration_;
			scope().run_ui([this, destination] { host_.saved(destination, true); });
		}
		else
		{
			targets_ = {destination};
			set_photo(destination);
			load_photo();
		}
	}

	bool TaskEdit::save_as_fallback()
	{
		const bool asAvif = (sourceHdr_ || sourceGainMap_ || sourceBitDepth_ > 8) && format_keeps_edits(L"photo.avif");
		const wchar_t* formatName = asAvif ? L"AVIF" : L"JPEG";
		const wchar_t* buttonText = asAvif ? L"As AVIF" : L"As JPEG";
		const wchar_t* extension = asAvif ? L".avif" : L".jpg";
		const wchar_t* filter = asAvif ? L"*.avif" : L"*.jpg;*.jpeg";
		const wchar_t* description = asAvif ? L"AVIF image" : L"JPEG image";
		const auto expectedFormat = asAvif ? files::ImageSaveFormat::avif : files::ImageSaveFormat::jpeg;

		if (ask(std::format(L"{} cannot store these changes.", path_.extension().wstring()),
		        std::format(L"The photo must be saved as a {} file instead. Choose a new filename.", formatName),
		        {{1, buttonText}, {2, L"Cancel"}}, 1, false) != 1)
			return false;
		auto candidate = path_;
		candidate.replace_extension(extension);
		const auto proposed = proposed_edit_path(candidate);
		if (proposed.empty())
		{
			show_error(std::format(L"A free {} filename could not be found.", formatName));
			return false;
		}
		const auto chosen = choose_save_path(description, filter, proposed);
		if (!chosen) return false;
		if (format_for(*chosen) != expectedFormat)
		{
			show_error(asAvif ? L"Choose an .avif filename for an AVIF image."
			                  : L"Choose a .jpg or .jpeg filename for a JPEG image.");
			return false;
		}
		if (!save_to(*chosen, false))
		{
			report_save_error();
			return false;
		}
		saved_as(*chosen);
		return true;
	}

	bool TaskEdit::save()
	{
		if (saving_) return false;
		dismiss_adjustment(true);
		finish_drag();
		if (!dirty()) return true;
		if (loading_ || !valid_image(source_)) return false;
		if (!format_keeps_edits(path_)) return save_as_fallback();
		if (!save_to(path_, true))
		{
			report_save_error();
			return false;
		}
		edits_ = {};
		write_controls();
		persist_options();
		if (host_.saved) scope().run_ui([this, path = path_] { host_.saved(path, false); });
		load_photo();
		return true;
	}

	bool TaskEdit::save_as()
	{
		if (saving_ || loading_ || !valid_image(source_)) return false;
		dismiss_adjustment(true);
		if (!format_keeps_edits(path_)) return save_as_fallback();
		const auto proposed = proposed_edit_path(path_);
		if (proposed.empty())
		{
			show_error(L"A free Save as filename could not be found.");
			return false;
		}
		std::wstring filter = L"*.jpg;*.jpeg;*.png";
		if (format_keeps_edits(L"photo.webp")) filter += L";*.webp";
		if (format_keeps_edits(L"photo.jxl")) filter += L";*.jxl";
		if (format_keeps_edits(L"photo.avif")) filter += L";*.avif";
		const auto chosen = choose_save_path(L"Image", filter, proposed);
		if (!chosen) return false;
		if (sourceHdr_ || sourceGainMap_)
		{
			const auto ext = chosen->extension().wstring();
			const std::wstring warning =
				sourceHdr_
					? std::format(L"{} files saved here will be standard range (SDR), discarding HDR. Save it anyway?",
			                      ext)
					: std::format(
						  L"{} files saved here will not keep the HDR gain map. Save it anyway?", ext);
			if (ask(L"HDR information will not be kept", warning, {{1, L"Save"}, {2, L"Cancel"}}, 1, false) != 1)
				return false;
		}
		if (!save_to(*chosen, false))
		{
			report_save_error();
			return false;
		}
		// The original is left exactly as it was, and the new file becomes the edit target.
		saved_as(*chosen);
		return true;
	}

	bool TaskEdit::step_photo(const int direction, const bool saveFirst)
	{
		if (loading_ || saving_ || targets_.size() < 2) return false;
		finish_drag();
		if (dirty())
		{
			// Save changes target only after a successful write; Cancel keeps both.
			if (saveFirst)
			{
				if (!save()) return false;
			}
			else switch (ask_about_draft())
				{
				case Leaving::save:
					if (!save()) return false;
					break;
				case Leaving::cancel: return true;
				default:
					edits_ = {};
					write_controls();
					break;
				}
		}
		// A format conversion follows Save as semantics and leaves this task through the host.
		if (closingAfterSave_) return true;
		if (targets_.empty()) return false;
		const auto count = static_cast<int>(targets_.size());
		index_ = static_cast<size_t>(((static_cast<int>(index_) + direction) % count + count) % count);
		path_ = targets_[index_];
		edits_ = {};
		write_controls();
		load_photo();
		invalidate();
		return true;
	}

	bool TaskEdit::request_close()
	{
		if (saving_) return false;
		dismiss_adjustment(true);
		finish_drag();
		switch (ask_about_draft())
		{
		case Leaving::save: return save();
		case Leaving::cancel: return false;
		default: return true;
		}
	}
}
