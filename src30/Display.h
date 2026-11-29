// ImageWalker by Zac Walker
// What a selection is shown as, as Diffractor decides it: one photo is the photo, one video or sound the player, two
// files of a kind side by side, and anything else a summary; what Enter does with it; and the facts each form states
// beside it - the name, the grade, when and how big, the pixels and the camera, where - laid out as rows a view draws.

#pragma once

#include "Files.h"
#include "Icons.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace iw::display
{
	enum class Form
	{
		// Nothing selected: nothing is shown.
		none,
		photo,
		// A video or a sound, which the player plays.
		media,
		// A file that is neither: its name and facts.
		file,
		folder,
		// Two files of a kind, side by side.
		comparison,
		// Any other selection: what it holds, in a collage and in numbers.
		summary
	};

	// Two files compare when they are like with like: two photos, or two videos.
	bool comparable(files::ItemKind first, files::ItemKind second);
	// The symbol a kind of file goes by: on its rows of facts, and heading its group on the list's scroll bar.
	icon_index kind_icon(files::ItemKind kind);
	Form choose(std::span<const files::ItemKind> selected);
	bool all_media(std::span<const files::ItemKind> selected);

	// What Enter does: a folder selected alone opens; nothing selected selects the next item, and what that is then
	// decides as below; a selection of photos, videos and sounds goes full screen, or full screen moves on to the next
	// item; anything else opens in the system's own application for it.
	enum class Enter
	{
		nothing,
		openFolder,
		selectNext,
		fullscreen,
		nextItem,
		openWithSystem
	};

	Enter enter_action(std::span<const files::ItemKind> selected, bool fullscreen);

	// One line of facts: a symbol naming what they are, and the facts, joined.
	struct Row
	{
		icon_index icon{icon_index::none};
		std::wstring text;

		friend bool operator==(const Row&, const Row&) = default;
	};

	// What a single item or a summary states: a heading - its name, and for a photo its grade - then the rows.
	struct Panel
	{
		std::wstring title;
		std::optional<int> rating;
		std::vector<Row> rows;
	};

	// Two items side by side: their names over aligned rows. A fact the same in both is said once, the second column
	// saying "=", except sizes, dates and dimensions, which are always both shown.
	struct Comparison
	{
		std::array<std::wstring, 2> names;
		struct Line
		{
			std::wstring label;
			std::wstring first;
			std::wstring second;

			friend bool operator==(const Line&, const Line&) = default;
		};
		std::vector<Line> lines;
	};

	// The name a file goes by: its own title where it has one, else its file name.
	std::wstring title_of(const files::FolderItem& item, const files::Metadata* metadata);
	// Stars for a rating, "★★★☆☆", or "Rejected"; nothing for none.
	std::wstring stars(int rating);
	std::wstring taken_text(std::int64_t seconds);
	std::wstring exposure_text(const files::Metadata& metadata);
	std::wstring position_text(double latitude, double longitude);

	// One item: the photo, the recording, the folder or the file. Compact keeps what describes the subject - when,
	// where, the camera - and drops what describes the file, as Diffractor's full screen does.
	Panel single(const files::FolderItem& item, const files::Metadata* metadata, bool compact = false);
	Comparison compare(const files::FolderItem& first, const files::Metadata* firstMetadata,
	                   const files::FolderItem& second, const files::Metadata* secondMetadata);
	// What a selection holds: how many of each kind, how big, the dates it spans and the folders it is in. The
	// metadata goes with the items it is known for, and selected counts the whole selection where items is a sample.
	Panel summary(std::span<const files::FolderItem> items, std::span<const files::Metadata* const> metadata,
	              size_t selected);
}
