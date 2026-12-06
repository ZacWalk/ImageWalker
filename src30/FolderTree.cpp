// ImageWalker by Zac Walker
// Implements the folder tree's lazily listed model and draws it through libdesktop's render context.

#include "FolderTree.h"
#include "DesktopServices.h"
#include "DiagnosticLog.h"
#include "Icons.h"
#include "Paths.h"
#include "Theme.h"
#include "Work.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>

namespace iw::folders
{
	struct FolderTreeModel::Node
	{
		enum class Listing
		{
			unknown,
			pending,
			listed
		};

		Folder folder;
		Node* parent{};
		std::vector<std::unique_ptr<Node>> children;
		Listing listing{Listing::unknown};
		bool expanded{};
	};

	namespace
	{
		using Node = FolderTreeModel::Node;

		// Windows names a folder without regard to case or a separator after it, but a drive's root keeps one.
		std::basic_string_view<std::filesystem::path::value_type> trimmed(const std::filesystem::path& path)
		{
			std::basic_string_view<std::filesystem::path::value_type> text = path.native();
			while (text.size() > 1 &&
			       (text.back() == std::filesystem::path::preferred_separator || text.back() == '/') &&
			       !(text.size() == 3 && text[1] == ':'))
				text.remove_suffix(1);
			return text;
		}

		bool same_folder(const std::filesystem::path& left, const std::filesystem::path& right)
		{
			return paths::equal_native(trimmed(left), trimmed(right));
		}

		bool holds(const std::filesystem::path& folder, const std::filesystem::path& candidate)
		{
			return same_folder(folder, candidate) || paths::contains(folder, candidate);
		}

		bool has_subfolders(const Node& node)
		{
			return node.listing != Node::Listing::listed || !node.children.empty();
		}

		bool is_open(const Node& node)
		{
			return node.expanded && has_subfolders(node);
		}

		std::unique_ptr<Node> make_node(Folder folder, Node* parent)
		{
			auto node = std::make_unique<Node>();
			node->folder = std::move(folder);
			node->parent = parent;
			return node;
		}
	}

	FolderTreeModel::FolderTreeModel(ListRequest request) : request_(std::move(request))
	{
	}

	FolderTreeModel::~FolderTreeModel() = default;

	void FolderTreeModel::set_roots(std::vector<Folder> roots)
	{
		auto target = !reveal_.empty() ? reveal_ : selected_ ? selected_->folder.path : std::filesystem::path{};
		selected_ = nullptr;
		reveal_.clear();
		roots_.clear();
		for (auto& folder : roots) roots_.push_back(make_node(std::move(folder), nullptr));
		rebuild();
		if (!target.empty()) reveal(target);
	}

	void FolderTreeModel::listed(const std::filesystem::path& folder, std::vector<Folder> subfolders)
	{
		auto* node = find_listing(roots_, folder);
		if (!node) return;
		node->children.clear();
		for (auto& subfolder : subfolders) node->children.push_back(make_node(std::move(subfolder), node));
		node->listing = Node::Listing::listed;
		rebuild();
		continue_reveal();
	}

	std::optional<size_t> FolderTreeModel::selected_row() const
	{
		if (!selected_) return {};
		const auto found = std::ranges::find(rowNodes_, selected_);
		if (found == rowNodes_.end()) return {};
		return static_cast<size_t>(found - rowNodes_.begin());
	}

	std::optional<std::filesystem::path> FolderTreeModel::selected_path() const
	{
		if (!selected_) return {};
		return selected_->folder.path;
	}

	bool FolderTreeModel::select(const size_t row)
	{
		reveal_.clear();
		if (row >= rowNodes_.size() || rowNodes_[row] == selected_) return false;
		selected_ = rowNodes_[row];
		return true;
	}

	bool FolderTreeModel::expand(const size_t row)
	{
		reveal_.clear();
		if (row >= rowNodes_.size()) return false;
		auto& node = *rowNodes_[row];
		if (is_open(node) || !has_subfolders(node)) return false;
		open(node);
		rebuild();
		return true;
	}

	bool FolderTreeModel::collapse(const size_t row)
	{
		reveal_.clear();
		if (row >= rowNodes_.size()) return false;
		auto& node = *rowNodes_[row];
		if (!is_open(node)) return false;
		node.expanded = false;
		// A selection the folder now hides moves up to it, as a native tree's does.
		for (const auto* above = selected_; above; above = above->parent)
		{
			if (above != &node) continue;
			selected_ = &node;
			break;
		}
		rebuild();
		return true;
	}

	bool FolderTreeModel::toggle(const size_t row)
	{
		if (row >= rowNodes_.size()) return false;
		return is_open(*rowNodes_[row]) ? collapse(row) : expand(row);
	}

	bool FolderTreeModel::move(const Move move, const size_t page)
	{
		reveal_.clear();
		if (rowNodes_.empty()) return false;
		const auto last = rowNodes_.size() - 1;
		const auto current = selected_row();
		if (!current) return select(move == Move::end ? last : 0);
		const auto row = *current;
		const auto step = (std::max)(size_t{1}, page);
		switch (move)
		{
		case Move::up: return select(row > 0 ? row - 1 : 0);
		case Move::down: return select((std::min)(row + 1, last));
		case Move::home: return select(0);
		case Move::end: return select(last);
		case Move::pageUp: return select(row > step ? row - step : 0);
		case Move::pageDown: return select((std::min)(row + step, last));
		case Move::left:
		{
			const auto& node = *rowNodes_[row];
			if (is_open(node))
			{
				collapse(row);
				return false;
			}
			const auto parent = std::ranges::find(rowNodes_, node.parent);
			return node.parent && parent != rowNodes_.end() && select(static_cast<size_t>(parent - rowNodes_.begin()));
		}
		case Move::right:
		{
			const auto& node = *rowNodes_[row];
			if (!is_open(node))
			{
				expand(row);
				return false;
			}
			return node.listing == Node::Listing::listed && select(row + 1);
		}
		}
		return false;
	}

	void FolderTreeModel::reveal(const std::filesystem::path& path)
	{
		reveal_ = path;
		continue_reveal();
	}

	void FolderTreeModel::rebuild()
	{
		rows_.clear();
		rowNodes_.clear();
		for (const auto& root : roots_) add_rows(*root, 0);
	}

	void FolderTreeModel::add_rows(Node& node, const int depth)
	{
		rows_.push_back(
			{&node.folder, depth, has_subfolders(node), is_open(node), node.listing == Node::Listing::pending});
		rowNodes_.push_back(&node);
		if (!is_open(node)) return;
		for (const auto& child : node.children) add_rows(*child, depth + 1);
	}

	void FolderTreeModel::open(Node& node)
	{
		node.expanded = true;
		if (node.listing != Node::Listing::unknown) return;
		node.listing = Node::Listing::pending;
		if (request_) request_(node.folder.path);
	}

	void FolderTreeModel::continue_reveal()
	{
		// The roots arrive after the first folder is shown, which waits for them.
		if (reveal_.empty() || roots_.empty()) return;
		const auto target = reveal_;
		auto* nodes = &roots_;
		for (;;)
		{
			const auto next = std::ranges::find_if(*nodes, [&target](const auto& child)
			{ return holds(child->folder.path, target); });
			if (next == nodes->end()) break;
			auto& node = **next;
			if (same_folder(node.folder.path, target))
			{
				reveal_.clear();
				selected_ = &node;
				rebuild();
				return;
			}
			if (node.listing != Node::Listing::listed)
			{
				// listed() carries on from here once the subfolders arrive.
				open(node);
				rebuild();
				return;
			}
			node.expanded = true;
			nodes = &node.children;
		}
		reveal_.clear();
		selected_ = nullptr;
		rebuild();
	}

	FolderTreeModel::Node* FolderTreeModel::find_listing(std::vector<std::unique_ptr<Node>>& nodes,
	                                                     const std::filesystem::path& folder) const
	{
		for (const auto& node : nodes)
		{
			if (!holds(node->folder.path, folder)) continue;
			if (node->listing == Node::Listing::pending && same_folder(node->folder.path, folder)) return node.get();
			if (auto* found = find_listing(node->children, folder)) return found;
		}
		return nullptr;
	}

	namespace
	{
		::ui::view_theme& tree_theme()
		{
			static auto theme = []
			{
				::ui::view_theme value;
				// The tree fills its own ground in the window's colour.
				value.window_background = 0;
				return value;
			}();
			return theme;
		}

		core::color to_core(const color value)
		{
			return core::color(core::rgba(value.r, value.g, value.b, value.a));
		}

		std::wstring fitted_label(render::draw_context& dc, const render::font_face font, const std::wstring& label,
		                          const int width)
		{
			const auto measure = [&dc, font](const std::wstring_view text)
			{
				return dc
				    .measure_text(desktop::utf8(text), font, render::text_style::single_line,
				                  (std::numeric_limits<int>::max)() / 4)
				    .cx;
			};
			if (measure(label) <= width) return label;
			constexpr std::wstring_view dots = L"...";
			const int available = width - measure(dots);
			size_t low = 0, high = label.size();
			while (low < high)
			{
				const size_t middle = low + (high - low + 1) / 2;
				if (measure(std::wstring_view(label).substr(0, middle)) <= available) low = middle;
				else high = middle - 1;
			}
			// Never end between the halves of a surrogate pair.
			if (low > 0 && low < label.size() && label[low - 1] >= 0xd800 && label[low - 1] <= 0xdbff) --low;
			return label.substr(0, low) + std::wstring(dots);
		}
	}

	FolderTreeView::FolderTreeView(Events events) :
		view_base(tree_theme()), model_(
									 [this](const std::filesystem::path& folder)
	{
		if (const auto list = events_.list) list(folder);
	}),
		events_(std::move(events))
	{
	}

	void FolderTreeView::set_roots(std::vector<Folder> roots)
	{
		model_.set_roots(std::move(roots));
		hot_ = -1;
		_scroll_offset = {};
		rows_changed();
		if (const auto row = model_.selected_row()) ensure_visible(*row);
	}

	void FolderTreeView::listed(const std::filesystem::path& folder, std::vector<Folder> subfolders)
	{
		const bool revealing = model_.revealing();
		model_.listed(folder, std::move(subfolders));
		rows_changed();
		if (revealing && !model_.revealing())
			if (const auto row = model_.selected_row()) ensure_visible(*row);
	}

	void FolderTreeView::reveal(const std::filesystem::path& path)
	{
		model_.reveal(path);
		rows_changed();
		if (!model_.revealing())
			if (const auto row = model_.selected_row()) ensure_visible(*row);
	}

	std::optional<std::filesystem::path> FolderTreeView::folder_at(const core::pointi loc) const
	{
		const auto hit = hit_test(loc);
		if (hit.part == Part::none) return {};
		return model_.rows()[hit.row].folder->path;
	}

	core::recti FolderTreeView::row_bounds(const size_t row) const
	{
		const auto& rows = model_.rows();
		if (row >= rows.size()) return {};
		const int top = padding_ + static_cast<int>(row) * rowHeight_ - _scroll_offset.y;
		// Past the expander, where a press selects the folder rather than opening or closing it.
		const int left = (std::min)(_view_extent.cx - 1, padding_ + (rows[row].depth + 1) * indent_);
		return {left, top, _view_extent.cx, top + rowHeight_};
	}

	void FolderTreeView::paint(render::draw_context& dc, const bool focused) const
	{
		const auto client = client_rect();
		const auto background = to_core(theme::color_of(theme::Role::window));
		auto& theme = tree_theme();
		theme.handle = theme::color_of(theme::Role::scrollbar).pack();
		theme.handle_hover = theme::color_of(theme::Role::shadow).pack();
		theme.handle_tracking = theme::color_of(theme::Role::highlight).pack();
		dc.draw_rect(client, background);
		const auto& rows = model_.rows();
		if (rowHeight_ <= 0 || rows.empty())
		{
			if (!externalScrollbar_) draw_scrollbars(dc);
			return;
		}
		const auto selected = model_.selected_row();
		const auto text = to_core(theme::color_of(theme::Role::windowText));
		const auto highlightText = to_core(theme::color_of(theme::Role::highlightText));
		const auto expander = to_core(theme::color_of(theme::Role::grayText));
		const int lineHeight = dc.text_line_height(font_);
		const int textRight = client.right - padding_ -
		                      (!externalScrollbar_ && _vscroll.can_scroll()
		                           ? _vscroll.thumb_thickness() + _vscroll.edge_margin() * 2
		                           : 0);
		const auto first = static_cast<size_t>((std::max)(0, _scroll_offset.y - padding_) / rowHeight_);
		for (size_t index = first; index < rows.size(); ++index)
		{
			const int top = padding_ + static_cast<int>(index) * rowHeight_ - _scroll_offset.y;
			if (top >= client.bottom) break;
			const auto& row = rows[index];
			const core::recti line{client.left, top, client.right, top + rowHeight_};
			const bool isSelected = selected && *selected == index;
			const bool emphasised = isSelected && focused;
			if (isSelected)
				dc.draw_rect(line,
				             to_core(theme::color_of(emphasised ? theme::Role::highlight : theme::Role::checked)));
			else if (static_cast<int>(index) == hot_) dc.draw_rect(line, to_core(theme::color_of(theme::Role::hover)));

			const int x = padding_ + row.depth * indent_;
			const int middle = top + rowHeight_ / 2;
			if (row.expandable)
			{
				const double centre = x + indent_ / 2.0;
				const double arm = 3.5 * scale_;
				const auto open = row.expanded;
				const std::array points = open ? std::array{core::pointd(centre - arm, middle - arm / 2),
				                                            core::pointd(centre, middle + arm / 2),
				                                            core::pointd(centre + arm, middle - arm / 2)}
				                               : std::array{core::pointd(centre - arm / 2, middle - arm),
				                                            core::pointd(centre + arm / 2, middle),
				                                            core::pointd(centre - arm / 2, middle + arm)};
				dc.draw_polyline(points, emphasised ? highlightText : expander, (std::max)(1.0, 1.4 * scale_));
			}

			const core::recti icon{x + indent_, middle - iconSize_ / 2, x + indent_ + iconSize_,
			                       middle - iconSize_ / 2 + iconSize_};
			const auto glyph = ::ui::icon_to_utf8(row.folder->drive ? icon_index::hard_drive
			                                      : row.expanded    ? icon_index::folder_open
			                                                        : icon_index::folder);
			const auto glyphExtent = dc.measure_text(glyph, render::font_face::icons, render::text_style::single_line,
			                                         icon.width() * 2);
			const core::pointi glyphAt{icon.left + (icon.width() - glyphExtent.cx) / 2,
			                           icon.top + (icon.height() - glyphExtent.cy) / 2};
			dc.draw_text(glyph, {glyphAt.x, glyphAt.y, glyphAt.x + glyphExtent.cx, glyphAt.y + glyphExtent.cy},
			             render::font_face::icons, render::text_style::single_line, emphasised ? highlightText : text,
			             core::color(0, 0, 0, 0));

			const int left = icon.right + padding_;
			if (left >= textRight) continue;
			const auto label = fitted_label(dc, font_, row.folder->label, textRight - left);
			const int textTop = middle - lineHeight / 2;
			dc.draw_text(desktop::utf8(label), {left, textTop, textRight, textTop + lineHeight}, font_,
			             render::text_style::single_line, emphasised ? highlightText : text, core::color(0, 0, 0, 0));
		}
		if (!externalScrollbar_) draw_scrollbars(dc);
	}

	bool FolderTreeView::on_event(const ::ui::control_event& event)
	{
		return ::ui::dispatch_or(event, [this](const ::ui::control_event& e) { return view_base::on_event(e); },
		                         [this](const ::ui::placed_event& e)
		{
			update_metrics(e.mc());
			view_base::on_event(e);
			rows_changed();
			if (const auto row = model_.selected_row(); row && !model_.revealing()) ensure_visible(*row);
		},
		                         [this](const ::ui::key_event& e) -> bool
		{
			if (e.keys.has_command_modifier()) return false;
			using Move = FolderTreeModel::Move;
			using key = ::platform::key;
			const auto before = model_.selected_path();
			const auto page = static_cast<size_t>((std::max)(1, _view_extent.cy / (std::max)(1, rowHeight_)));
			const auto selected = model_.selected_row();
			// clang-format off
			if (e.key == key::up) model_.move(Move::up);
			else if (e.key == key::down) model_.move(Move::down);
			else if (e.key == key::left) model_.move(Move::left);
			else if (e.key == key::right) model_.move(Move::right);
			else if (e.key == key::home) model_.move(Move::home);
			else if (e.key == key::end) model_.move(Move::end);
			else if (e.key == key::page_up) model_.move(Move::pageUp, page);
			else if (e.key == key::page_down) model_.move(Move::pageDown, page);
			else if (e.key == key::enter) { if (selected) model_.toggle(*selected); }
			else if (e.key == key::numpad_add) { if (selected) model_.expand(*selected); }
			else if (e.key == key::numpad_subtract) { if (selected) model_.collapse(*selected); }
			else return false;
			// clang-format on
			rows_changed();
			if (const auto row = model_.selected_row()) ensure_visible(*row);
			report_if_changed(before);
			return true;
		},
		                         [this](const ::ui::pointer_down_event& e)
		{
			if (!externalScrollbar_ && _vscroll.can_scroll() &&
			    e.loc.x >= _view_extent.cx - _vscroll.thumb_thickness() - _vscroll.edge_margin() * 2)
			{
				view_base::on_event(e);
				return;
			}
			const auto hit = hit_test(e.loc);
			if (hit.part == Part::none) return;
			const auto before = model_.selected_path();
			if (hit.part == Part::expander) model_.toggle(hit.row);
			else model_.select(hit.row);
			rows_changed();
			report_if_changed(before);
		},
		                         [this](const ::ui::pointer_move_event& e)
		{
			if (!externalScrollbar_) view_base::on_event(e);
			if (_vscroll.tracking) return;
			const auto hit = hit_test(e.loc);
			const int hot = hit.part == Part::none ? -1 : static_cast<int>(hit.row);
			if (hot == hot_) return;
			hot_ = hot;
			invalidate();
		},
		                         [this](const ::ui::double_click_event& e)
		{
			const auto hit = hit_test(e.loc);
			if (hit.part != Part::folder)
			{
				on_event(::ui::pointer_down_event{e});
				return;
			}
			const auto before = model_.selected_path();
			model_.select(hit.row);
			model_.toggle(hit.row);
			rows_changed();
			report_if_changed(before);
		},
		                         [this](const ::ui::pointer_leave_event& e)
		{
			if (!externalScrollbar_) view_base::on_event(e);
			if (hot_ < 0) return;
			hot_ = -1;
			invalidate();
		},
		                         [this](const ::ui::wheel_event& e) -> bool
		{
			if (e.delta == 0 || !_vscroll.can_scroll()) return false;
			const auto before = _scroll_offset;
			// Three rows a notch, as a native tree scrolls.
			scroll_to({0, _scroll_offset.y - e.delta * 3 * rowHeight_ / 120});
			if (_scroll_offset == before) return false;
			notify_scroll_changed();
			return true;
		}, [this](const ::ui::scale_changed_event& e)
		{
			view_base::on_event(e);
			if (auto* const mc = metrics()) update_metrics(*mc);
			rows_changed();
		});
	}

	void FolderTreeView::update_metrics(render::measure_context& mc)
	{
		scale_ = mc.scale_factor > 0 ? mc.scale_factor : 1.0;
		const auto scaled = [this](const double value)
		{
			return (std::max)(1, static_cast<int>(std::lround(value * scale_)));
		};
		font_ = render::font_face::dialog;
		iconSize_ = scaled(16);
		indent_ = scaled(16);
		padding_ = scaled(4);
		rowHeight_ = (std::max)(mc.text_line_height(font_), iconSize_) + scaled(6);
	}

	void FolderTreeView::rows_changed()
	{
		const auto count = static_cast<int>(model_.rows().size());
		if (hot_ >= count) hot_ = -1;
		_content_extent = {_view_extent.cx, count * rowHeight_ + padding_ * 2};
		clamp_scroll_offset();
		invalidate();
		notify_scroll_changed();
	}

	void FolderTreeView::ensure_visible(const size_t row)
	{
		if (_view_extent.cy <= 0) return;
		const int top = padding_ + static_cast<int>(row) * rowHeight_;
		auto offset = _scroll_offset;
		if (top - padding_ < offset.y) offset.y = top - padding_;
		else if (top + rowHeight_ + padding_ > offset.y + _view_extent.cy)
			offset.y = top + rowHeight_ + padding_ - _view_extent.cy;
		const auto before = _scroll_offset;
		scroll_to(offset);
		if (_scroll_offset != before) notify_scroll_changed();
	}

	void FolderTreeView::set_scroll_y(const int y)
	{
		const auto before = _scroll_offset;
		scroll_to({0, y});
		if (_scroll_offset != before) notify_scroll_changed();
	}

	std::vector<int> FolderTreeView::selection_marks() const
	{
		if (const auto selected = model_.selected_row(); selected && rowHeight_ > 0)
			return {padding_ + static_cast<int>(*selected) * rowHeight_ + rowHeight_ / 2};
		return {};
	}

	void FolderTreeView::notify_scroll_changed() const
	{
		if (scrollChanged_) scrollChanged_();
	}

	FolderTreeView::Hit FolderTreeView::hit_test(const core::pointi loc) const
	{
		const auto& rows = model_.rows();
		if (rowHeight_ <= 0 || loc.x < 0 || loc.y < 0 || loc.x >= _view_extent.cx || loc.y >= _view_extent.cy)
			return {};
		const int y = loc.y + _scroll_offset.y - padding_;
		if (y < 0) return {};
		const auto row = static_cast<size_t>(y / rowHeight_);
		if (row >= rows.size()) return {};
		const int x = padding_ + rows[row].depth * indent_;
		if (rows[row].expandable && loc.x >= x && loc.x < x + indent_) return {row, Part::expander};
		return {row, Part::folder};
	}

	void FolderTreeView::report_if_changed(const std::optional<std::filesystem::path>& before)
	{
		const auto after = model_.selected_path();
		if (!after || (before && same_folder(*before, *after))) return;
		if (const auto selected = events_.selected) selected(*after);
	}

	std::vector<Folder> folder_roots()
	{
		std::vector<Folder> result;
		// Windows' drives hold everything; elsewhere the home folder comes first and the root last.
		constexpr bool driveLetters = std::filesystem::path::preferred_separator == L'\\';
		if constexpr (!driveLetters)
		{
			const auto home = ::platform::known_path(::platform::known_folder::home);
			if (!home.is_empty()) result.push_back({::platform::to_stream_path(home), L"Home", true});
		}
		bool root = false;
		for (const auto& drive : ::platform::scan_drives())
		{
			if (drive.name == "/")
			{
				root = true;
				continue;
			}
			auto path = ::platform::to_stream_path(core::folder_path(drive.name));
			if (!result.empty() && paths::equal(path, result.front().path)) continue;
			std::wstring label;
			if constexpr (driveLetters)
			{
				const auto letter = path.root_name().wstring();
				label = drive.vol_name.empty() ? letter
				                               : std::format(L"{} ({})", desktop::wide(drive.vol_name), letter);
			}
			else label = desktop::wide(drive.vol_name.empty() ? drive.name : drive.vol_name);
			result.push_back({std::move(path), std::move(label), true});
		}
		if (root) result.push_back({std::filesystem::path("/"), L"File System", true});
		return result;
	}

	std::optional<std::vector<Folder>> list_subfolders(const std::filesystem::path& folder, const std::stop_token& stop)
	{
		const auto contents = ::platform::iterate_file_items(desktop::folder_path(folder), false);
		if (!contents.success) return std::nullopt;
		std::vector<Folder> result;
		for (const auto& entry : contents.folders)
		{
			if (stop.stop_requested()) return std::nullopt;
			if (entry.attributes.is_hidden) continue;
			auto name = desktop::wide(entry.name.sv());
			result.push_back({folder / name, std::move(name), false});
		}
		std::ranges::sort(result, [](const auto& left, const auto& right)
		{ return paths::icompare(left.label, right.label) < 0; });
		return result;
	}

	FolderTree::FolderTree(::ui::pane& /*pane*/, Events events) : events_(std::move(events)), view_(tree_events())
	{
	}

	::ui::frame_style FolderTree::pane_style()
	{
		auto style = theme::pane_style();
		style.can_focus = false;
		return style;
	}

	FolderTreeView::Events FolderTree::tree_events()
	{
		// The view is the tree's, so what it calls back may reach the tree.
		FolderTreeView::Events events;
		events.selected = [this](const std::filesystem::path& folder)
		{
			if (const auto selected = events_.selected) selected(folder);
		};
		events.list = [this](const std::filesystem::path& folder)
		{
			list(folder);
		};
		return events;
	}

	FolderTree::~FolderTree() = default;

	void FolderTree::reveal(const std::filesystem::path& path)
	{
		if (!path.empty()) view_.reveal(path);
	}

	void FolderTree::refresh()
	{
		const auto generation = ++rootsGeneration_;
		// Made here, on the UI thread, and called there with the drives the worker lists: nothing once the tree has
		// gone, or has listed them again since.
		auto listed = scope_.guard([this, generation](std::vector<Folder> drives)
		{
			if (generation == rootsGeneration_) view_.set_roots(std::move(drives));
		});
		work::queue(work::Queue::shell, [listed]
		{
			auto drives = folder_roots();
			::platform::run_ui([listed, drives = std::move(drives)]() mutable { listed(std::move(drives)); });
		});
	}

	bool FolderTree::has_focus() const
	{
		return view_.has_focus();
	}

	void FolderTree::focus()
	{
		view_.focus();
	}

	void FolderTree::list(const std::filesystem::path& folder)
	{
		auto listed = scope_.guard([this, folder](std::vector<Folder> subfolders)
		{ view_.listed(folder, std::move(subfolders)); });
		work::queue(work::Queue::shell, [listed, folder]
		{
			const auto exiting = work::exit_token();
			auto subfolders = list_subfolders(folder, exiting);
			if (exiting.stop_requested()) return;
			if (!subfolders) diagnostics::write(std::format(L"The folder tree could not list {}.\n", folder.wstring()));
			::platform::run_ui([listed, subfolders = std::move(subfolders).value_or(std::vector<Folder>{})]() mutable
			{ listed(std::move(subfolders)); });
		});
	}

	void FolderTree::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool is_minimized)
	{
		if (is_minimized) return;
		view_.layout(mc, core::recti(extent));
	}

	void FolderTree::on_window_paint(render::draw_context& dc)
	{
		dc.clear(to_core(theme::color_of(theme::Role::window)));
		view_.render(dc, {});
	}

	void FolderTree::visit_elements(core::function_ref<void(::ui::element&, core::pointi)> visit)
	{
		visit(view_, {});
	}

	std::optional<std::filesystem::path> FolderTree::drop_target(const core::pointi loc) const
	{
		// The selected folder takes a drop below the last one.
		auto target = view_.folder_at(loc);
		if (!target) target = view_.model().selected_path();
		return target;
	}

	::platform::drop_effect FolderTree::drag_over(const ::platform::clipboard_data& data,
	                                              const ::platform::key_state keys, const core::pointi loc)
	{
		if (!data.has_drop_files() || !drop_target(loc)) return ::platform::drop_effect::none;
		return keys.shift ? ::platform::drop_effect::move : ::platform::drop_effect::copy;
	}

	::platform::drop_effect FolderTree::drag_drop(::platform::clipboard_data& data, const ::platform::key_state keys,
	                                              const core::pointi loc)
	{
		const auto target = drop_target(loc);
		if (!data.has_drop_files() || !target) return ::platform::drop_effect::none;
		std::vector<std::filesystem::path> files;
		for (const auto& path : data.drop_paths()) files.push_back(::platform::to_stream_path(path));
		files = paths::outside_folder(files, *target);
		if (files.empty()) return ::platform::drop_effect::none;
		if (const auto dropped = events_.dropped) dropped(std::move(files), *target, keys.shift);
		return keys.shift ? ::platform::drop_effect::move : ::platform::drop_effect::copy;
	}
}
