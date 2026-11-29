// ImageWalker by Zac Walker
// Implements the choice of what a selection is shown as and the facts each form states.

#include "Display.h"

#include "Format.h"
#include "Media.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwctype>
#include <format>
#include <map>

namespace iw::display
{
	namespace
	{
		std::wstring join(std::initializer_list<std::wstring> parts, const std::wstring_view separator = L" \u00b7 ")
		{
			std::wstring result;
			for (const auto& part : parts)
			{
				if (part.empty()) continue;
				if (!result.empty()) result += separator;
				result += part;
			}
			return result;
		}

		void add(std::vector<Row>& rows, const icon_index icon, std::wstring text)
		{
			if (!text.empty()) rows.push_back({icon, std::move(text)});
		}

		std::wstring day_text(const std::int64_t seconds)
		{
			return std::format(L"{:%Y-%m-%d}", std::chrono::floor<std::chrono::days>(
												   std::chrono::sys_seconds{std::chrono::seconds{seconds}}));
		}

		std::wstring modified_text(const files::FolderItem& item, const files::Metadata* metadata)
		{
			if (metadata && metadata->hasModified) return format::modified(metadata->modified);
			return item.hasModified ? format::modified(item.modified) : std::wstring{};
		}

		std::wstring size_text(const files::FolderItem& item, const files::Metadata* metadata)
		{
			if (item.kind == files::ItemKind::folder) return {};
			if (metadata && metadata->hasSize) return format::size(metadata->size);
			return item.hasSize ? format::size(item.size) : std::wstring{};
		}

		std::pair<int, int> pixels_of(const files::FolderItem& item, const files::Metadata* metadata)
		{
			if (metadata && metadata->width > 0 && metadata->height > 0) return {metadata->width, metadata->height};
			if (metadata && metadata->videoWidth > 0 && metadata->videoHeight > 0)
				return {metadata->videoWidth, metadata->videoHeight};
			return {item.width, item.height};
		}

		std::wstring pixels_text(const files::FolderItem& item, const files::Metadata* metadata)
		{
			const auto [width, height] = pixels_of(item, metadata);
			if (width <= 0 || height <= 0) return {};
			const auto megapixels = static_cast<double>(width) * height / 1e6;
			return item.kind == files::ItemKind::image && megapixels >= 0.1
			           ? std::format(L"{} ({:.1f} MP)", format::dimensions(width, height), megapixels)
			           : format::dimensions(width, height);
		}

		std::wstring duration_of(const files::FolderItem& item, const files::Metadata* metadata)
		{
			if (metadata && metadata->hasDuration) return media::duration_text(metadata->duration);
			return item.hasDuration ? media::duration_text(item.duration) : std::wstring{};
		}

		std::wstring place_text(const files::Metadata& metadata)
		{
			return join({metadata.place, metadata.latitude && metadata.longitude
			                                 ? position_text(*metadata.latitude, *metadata.longitude)
			                                 : std::wstring{}});
		}

		std::wstring tags_text(const files::Metadata& metadata)
		{
			constexpr size_t shown = 6;
			std::wstring result;
			for (size_t index = 0; index < metadata.keywords.size() && index < shown; ++index)
				result += (result.empty() ? L"" : L", ") + metadata.keywords[index];
			if (metadata.keywords.size() > shown) result += std::format(L" +{}", metadata.keywords.size() - shown);
			return result;
		}

		std::wstring music_text(const files::Metadata& metadata)
		{
			return join({metadata.artist, metadata.album, metadata.genre,
			             metadata.year > 0 ? std::to_wstring(metadata.year) : std::wstring{}});
		}

		std::wstring extension_of(const std::filesystem::path& path)
		{
			auto extension = path.extension().wstring();
			std::ranges::transform(extension, extension.begin(), towupper);
			return extension.empty() ? std::wstring(L"Other") : extension.substr(1);
		}

		std::wstring counted(const size_t count, const std::wstring_view one, const std::wstring_view many)
		{
			return count ? std::format(L"{} {}", count, count == 1 ? one : many) : std::wstring{};
		}
	}

	icon_index kind_icon(const files::ItemKind kind)
	{
		switch (kind)
		{
		case files::ItemKind::folder: return icon_index::folder;
		case files::ItemKind::image: return icon_index::photo;
		case files::ItemKind::video: return icon_index::video;
		case files::ItemKind::audio: return icon_index::audio;
		default: return icon_index::document;
		}
	}

	bool comparable(const files::ItemKind first, const files::ItemKind second)
	{
		return first == second && (first == files::ItemKind::image || first == files::ItemKind::video);
	}

	Form choose(const std::span<const files::ItemKind> selected)
	{
		if (selected.empty()) return Form::none;
		if (selected.size() == 1)
		{
			switch (selected.front())
			{
			case files::ItemKind::image: return Form::photo;
			case files::ItemKind::video:
			case files::ItemKind::audio: return Form::media;
			case files::ItemKind::folder: return Form::folder;
			default: return Form::file;
			}
		}
		if (selected.size() == 2 && comparable(selected[0], selected[1])) return Form::comparison;
		return Form::summary;
	}

	bool all_media(const std::span<const files::ItemKind> selected)
	{
		return !selected.empty() && std::ranges::all_of(selected, [](const files::ItemKind kind)
		{ return kind == files::ItemKind::image || media::is_media(kind); });
	}

	Enter enter_action(const std::span<const files::ItemKind> selected, const bool fullscreen)
	{
		if (selected.empty()) return Enter::selectNext;
		if (selected.size() == 1 && selected.front() == files::ItemKind::folder) return Enter::openFolder;
		if (std::ranges::find(selected, files::ItemKind::folder) != selected.end()) return Enter::nothing;
		if (all_media(selected)) return fullscreen ? Enter::nextItem : Enter::fullscreen;
		return Enter::openWithSystem;
	}

	std::wstring title_of(const files::FolderItem& item, const files::Metadata* metadata)
	{
		if (metadata && !metadata->title.empty()) return metadata->title;
		auto name = item.path.filename().wstring();
		return name.empty() ? item.path.wstring() : name;
	}

	std::wstring stars(const int rating)
	{
		if (rating < 0) return L"Rejected";
		const int filled = (std::min)(rating, 5);
		if (filled == 0) return {};
		return std::wstring(static_cast<size_t>(filled), L'\u2605') +
		       std::wstring(static_cast<size_t>(5 - filled), L'\u2606');
	}

	std::wstring taken_text(const std::int64_t seconds)
	{
		if (seconds == 0) return {};
		return std::format(L"{:%Y-%m-%d %H:%M}", std::chrono::floor<std::chrono::minutes>(
													 std::chrono::sys_seconds{std::chrono::seconds{seconds}}));
	}

	std::wstring exposure_text(const files::Metadata& metadata)
	{
		return join({metadata.exposure, metadata.aperture, metadata.iso, metadata.focalLength});
	}

	std::wstring position_text(const double latitude, const double longitude)
	{
		if (!std::isfinite(latitude) || !std::isfinite(longitude)) return {};
		return std::format(L"{:.4f}\u00b0 {}, {:.4f}\u00b0 {}", std::abs(latitude), latitude < 0 ? L'S' : L'N',
		                   std::abs(longitude), longitude < 0 ? L'W' : L'E');
	}

	Panel single(const files::FolderItem& item, const files::Metadata* metadata, const bool compact)
	{
		Panel panel;
		panel.title = title_of(item, metadata);
		if (metadata && metadata->rating && *metadata->rating != 0) panel.rating = metadata->rating;
		auto& rows = panel.rows;
		const auto name = item.path.filename().wstring();
		const auto taken = metadata ? taken_text(metadata->taken) : std::wstring{};
		const auto modified = modified_text(item, metadata);

		if (item.kind == files::ItemKind::folder)
		{
			add(rows, icon_index::folder, item.path.parent_path().wstring());
			if (!modified.empty()) add(rows, icon_index::time, L"Modified " + modified);
			return panel;
		}
		if (compact)
		{
			add(rows, icon_index::time, !taken.empty() ? taken : modified);
			if (metadata)
			{
				add(rows, icon_index::camera, join({metadata->camera, exposure_text(*metadata)}));
				if (media::is_media(item.kind)) add(rows, icon_index::music, music_text(*metadata));
				add(rows, icon_index::location, place_text(*metadata));
			}
			add(rows, kind_icon(item.kind), join({pixels_text(item, metadata), duration_of(item, metadata)}));
			return panel;
		}

		add(rows, kind_icon(item.kind),
		    join({panel.title == name ? std::wstring{} : name,
		          item.kind == files::ItemKind::image || media::is_media(item.kind) ? std::wstring{}
		                                                                            : format::item_type(item),
		          size_text(item, metadata)}));
		add(rows, icon_index::time,
		    join({taken.empty() ? std::wstring{} : L"Taken " + taken,
		          modified.empty() ? std::wstring{} : L"Modified " + modified}));
		if (item.kind == files::ItemKind::image)
			add(rows, icon_index::dimensions,
			    join({pixels_text(item, metadata), metadata ? metadata->colourProfile : L""}));
		else if (media::is_media(item.kind))
			add(rows, icon_index::dimensions,
			    join({pixels_text(item, metadata), duration_of(item, metadata),
			          metadata && metadata->frameRate > 0 ? std::format(L"{:.3g} fps", metadata->frameRate)
			                                              : std::wstring{},
			          metadata ? metadata->codec : L""}));
		if (metadata)
		{
			add(rows, icon_index::camera, join({metadata->camera, metadata->lens, exposure_text(*metadata)}));
			// A recording's artist, album, genre and year; a photo's year is when it was taken, said above.
			if (media::is_media(item.kind)) add(rows, icon_index::music, music_text(*metadata));
			add(rows, icon_index::location, place_text(*metadata));
			add(rows, icon_index::tag, tags_text(*metadata));
			add(rows, icon_index::info, metadata->description);
			add(rows, icon_index::error, metadata->mediaError);
		}
		return panel;
	}

	Comparison compare(const files::FolderItem& first, const files::Metadata* firstMetadata,
	                   const files::FolderItem& second, const files::Metadata* secondMetadata)
	{
		Comparison result;
		result.names = {title_of(first, firstMetadata), title_of(second, secondMetadata)};
		const auto line = [&result](std::wstring label, std::wstring a, std::wstring b, const bool alwaysBoth)
		{
			if (a.empty() && b.empty()) return;
			if (!alwaysBoth && !a.empty() && a == b) b = L"=";
			result.lines.push_back({std::move(label), std::move(a), std::move(b)});
		};
		const auto text = [&](const auto& read)
		{
			return std::pair{firstMetadata ? read(*firstMetadata) : std::wstring{},
			                 secondMetadata ? read(*secondMetadata) : std::wstring{}};
		};
		line(L"Size", size_text(first, firstMetadata), size_text(second, secondMetadata), true);
		const auto [takenFirst, takenSecond] = text([](const files::Metadata& m) { return taken_text(m.taken); });
		line(L"Taken", takenFirst, takenSecond, true);
		line(L"Modified", modified_text(first, firstMetadata), modified_text(second, secondMetadata), true);
		line(L"Dimensions", pixels_text(first, firstMetadata), pixels_text(second, secondMetadata), true);
		line(L"Duration", duration_of(first, firstMetadata), duration_of(second, secondMetadata), true);
		const auto field = [&](std::wstring label, const auto& read)
		{
			auto [a, b] = text(read);
			line(std::move(label), std::move(a), std::move(b), false);
		};
		field(L"Rating", [](const files::Metadata& m) { return m.rating ? stars(*m.rating) : std::wstring{}; });
		field(L"Camera", [](const files::Metadata& m) { return m.camera; });
		field(L"Lens", [](const files::Metadata& m) { return m.lens; });
		field(L"Exposure", [](const files::Metadata& m) { return exposure_text(m); });
		field(L"Codec", [](const files::Metadata& m) { return m.codec; });
		field(L"Location", [](const files::Metadata& m) { return place_text(m); });
		field(L"Tags", [](const files::Metadata& m) { return tags_text(m); });
		return result;
	}

	Panel summary(const std::span<const files::FolderItem> items,
	              const std::span<const files::Metadata* const> metadata, const size_t selected)
	{
		Panel panel;
		panel.title = std::format(L"{} items selected", selected);
		std::map<files::ItemKind, size_t> kinds;
		std::map<std::wstring, size_t> types;
		std::uintmax_t bytes = 0;
		std::int64_t firstTaken = 0, lastTaken = 0;
		std::optional<std::filesystem::file_time_type> firstModified, lastModified;
		for (size_t index = 0; index < items.size(); ++index)
		{
			const auto& item = items[index];
			++kinds[item.kind];
			if (item.kind == files::ItemKind::folder) continue;
			++types[extension_of(item.path)];
			if (item.hasSize) bytes += item.size;
			if (const auto* known = index < metadata.size() ? metadata[index] : nullptr; known && known->taken)
			{
				firstTaken = firstTaken ? (std::min)(firstTaken, known->taken) : known->taken;
				lastTaken = (std::max)(lastTaken, known->taken);
			}
			if (item.hasModified)
			{
				if (!firstModified || item.modified < *firstModified) firstModified = item.modified;
				if (!lastModified || item.modified > *lastModified) lastModified = item.modified;
			}
		}
		const auto of = [&kinds](const files::ItemKind kind)
		{
			return kinds.contains(kind) ? kinds[kind] : 0;
		};
		add(panel.rows, icon_index::selection,
		    join({counted(of(files::ItemKind::image), L"photo", L"photos"),
		          counted(of(files::ItemKind::video), L"video", L"videos"),
		          counted(of(files::ItemKind::audio), L"sound", L"sounds"),
		          counted(of(files::ItemKind::document) + of(files::ItemKind::other), L"other file", L"other files"),
		          counted(of(files::ItemKind::folder), L"folder", L"folders")},
		         L", "));
		std::vector<std::pair<std::wstring, size_t>> ordered(types.begin(), types.end());
		std::ranges::stable_sort(ordered, std::greater{}, &std::pair<std::wstring, size_t>::second);
		std::wstring typeText;
		for (const auto& [type, count] : ordered)
			typeText += (typeText.empty() ? L"" : L", ") + std::format(L"{} {}", count, type);
		add(panel.rows, icon_index::document,
		    join({typeText, bytes || !types.empty()
		                        ? format::size(bytes) + (items.size() < selected
		                                                     ? std::format(L" across the first {}", items.size())
		                                                     : std::wstring(L" in all"))
		                        : std::wstring{}}));
		if (firstTaken)
			add(panel.rows, icon_index::time,
			    firstTaken / 86400 == lastTaken / 86400
			        ? L"Taken " + day_text(firstTaken)
			        : L"Taken " + day_text(firstTaken) + L" to " + day_text(lastTaken));
		else if (firstModified)
		{
			const auto first = format::modified(*firstModified).substr(0, 10);
			const auto last = format::modified(*lastModified).substr(0, 10);
			add(panel.rows, icon_index::time,
			    first == last ? L"Modified " + first : L"Modified " + first + L" to " + last);
		}
		return panel;
	}
}
