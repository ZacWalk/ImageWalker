// ImageWalker by Zac Walker
// Shared internal helpers used across the ImageCanvas implementation translation units.

#pragma once

#include "AppLayout.h"
#include "Files.h"
#include "Media.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace iw::canvas_detail
{
	inline bool has_thumbnail(const files::ItemKind kind)
	{
		return kind == files::ItemKind::image || kind == files::ItemKind::video;
	}

	// What full screen and a slideshow show: photos, videos and sounds.
	inline bool is_viewable(const files::ItemKind kind)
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

	inline constexpr std::array detail_labels{L"Name", L"Date modified", L"Type", L"Size", L"Dimensions", L"Duration"};
	inline constexpr std::array detail_fields{files::SortField::name,       files::SortField::modified,
	                                          files::SortField::type,       files::SortField::size,
	                                          files::SortField::dimensions, files::SortField::duration};
	inline constexpr std::array detail_weights{28, 20, 14, 12, 14, 12};

	// The columns a group's details show, as Diffractor chooses them for a kind: what tells one of the kind from
	// another first, so a narrow list keeps those.
	inline std::span<const DetailColumn> detail_columns(const files::ItemKind kind)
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

	// As many of a group's columns as the width gives the name and each other column its least, each a share of the
	// width by its weight.
	inline std::vector<DetailCell> detail_cells(const files::ItemKind kind, const app::recti bounds,
	                                            const int nameLeast, const int least)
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
	inline constexpr std::uint64_t mix(const std::uint64_t key, const std::int64_t value)
	{
		return (key ^ static_cast<std::uint64_t>(value)) * 1099511628211ull;
	}
}
