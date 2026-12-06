// ImageWalker by Zac Walker
// Draws the breadcrumbs in the title bar's address box and opens the folders and menus they name.

#include "Breadcrumbs.h"

#include "DesktopServices.h"
#include "Paths.h"

#include <libdesktop/ui/text/table_layout.h>

#include <algorithm>

namespace iw
{
	namespace
	{
		// A name's & is its own in a menu, not a mnemonic.
		std::string menu_text(const std::wstring_view label)
		{
			std::string result;
			for (const auto character : desktop::utf8(label))
			{
				if (character == '&') result += '&';
				result += character;
			}
			return result;
		}

		// The palette's colours carry no alpha of their own.
		core::color solid(const core::color32 value)
		{
			return core::color(value, 1.0f);
		}
	}

	Breadcrumbs::Breadcrumbs(Events events) : events_(std::move(events))
	{
		// A press here opens a folder or a menu and leaves the keyboard where it was.
		traits.focus_on_click = false;
	}

	void Breadcrumbs::folder(const std::filesystem::path& path)
	{
		if (folder_ == path) return;
		folder_ = path;
		hot_ = -1;
		if (auto* const mc = metrics()) arrange(*mc);
		invalidate();
	}

	std::vector<Breadcrumbs::Part> Breadcrumbs::parts() const
	{
		std::vector<Part> result;
		auto current = folder_.root_path();
		if (!current.empty())
		{
			auto label = folder_.root_name().wstring();
			if (label.empty()) label = current.wstring();
			result.push_back({current, std::move(label)});
		}
		for (const auto& component : folder_.relative_path())
		{
			if (component.empty()) continue;
			current /= component;
			result.push_back({current, component.wstring()});
		}
		return result;
	}

	core::sizei Breadcrumbs::measure_content(render::measure_context& mc, const int width_limit) const
	{
		return {width_limit, mc.text_line_height(render::font_face::dialog) + mc.padding2 * 2};
	}

	void Breadcrumbs::arrange(render::measure_context& mc)
	{
		crumbs_.clear();
		overflow_ = {};
		hidden_ = 0;
		const auto gap = mc.padding2;
		icon_ = core::recti(bounds.left + gap / 2, bounds.top, bounds.left + gap / 2 + mc.icon_cxy + gap,
		                    bounds.bottom);
		const auto all = parts();
		if (all.empty() || bounds.is_empty()) return;

		const auto chevron = mc.icon_cxy;
		std::vector<int> widths;
		widths.reserve(all.size());
		auto total = 0;
		for (const auto& part : all)
		{
			widths.push_back(mc.measure_text(desktop::utf8(part.label), render::font_face::dialog,
			                                 render::text_style::single_line, 10000)
			                     .cx +
			                 gap);
			total += widths.back() + chevron;
		}

		// The folders nearest the root give way first, behind a part that lists them, so the one shown always shows.
		const auto left = icon_.right;
		const auto right = bounds.right - gap / 2;
		const auto space = right - left;
		const auto overflow = chevron + gap;
		while (hidden_ + 1 < all.size() && total > space - (hidden_ ? overflow : 0))
		{
			total -= widths[hidden_] + chevron;
			++hidden_;
		}

		const auto top = bounds.top + 2;
		const auto bottom = bounds.bottom - 2;
		auto x = left;
		if (hidden_)
		{
			overflow_ = core::recti(x, top, x + overflow, bottom);
			x = overflow_.right;
		}
		for (auto index = hidden_; index < all.size() && x < right; ++index)
		{
			Crumb crumb;
			crumb.path = all[index].path;
			crumb.label = all[index].label;
			const auto width = std::min(widths[index], std::max(0, right - x - chevron));
			crumb.bounds = core::recti(x, top, x + width, bottom);
			x = crumb.bounds.right;
			crumb.chevron = core::recti(x, top, std::min(right, x + chevron), bottom);
			x = crumb.chevron.right;
			crumbs_.push_back(std::move(crumb));
		}
	}

	void Breadcrumbs::paint(render::draw_context& dc, bool) const
	{
		const auto background = ::ui::style::colors.edit_background;
		const auto text = ::ui::style::colors.edit_text;
		const auto secondary = core::average(text, background);
		const auto hover = core::average(core::average(text, background), background);
		dc.draw_rounded_rect(bounds, solid(background), dc.padding1);
		::ui::draw_icon(dc, icon_index::folder, icon_, solid(secondary), {});

		if (!overflow_.is_empty())
		{
			if (hot_ == -2) dc.draw_rounded_rect(overflow_, solid(hover), dc.padding1);
			::ui::draw_icon(dc, icon_index::more, overflow_, solid(secondary), {});
		}

		for (size_t index = 0; index < crumbs_.size(); ++index)
		{
			const auto& crumb = crumbs_[index];
			const bool hot = hot_ == static_cast<int>(index);
			if (hot) dc.draw_rounded_rect(hotChevron_ ? crumb.chevron : crumb.bounds, solid(hover), dc.padding1);
			if (crumb.bounds.width() > dc.padding2)
			{
				const auto shown = ::ui::table_layout::fit_text(dc, desktop::utf8(crumb.label), crumb.bounds.width());
				const auto line = dc.text_line_height(render::font_face::dialog);
				const auto top = crumb.bounds.top + (crumb.bounds.height() - line) / 2;
				dc.draw_text(shown, core::recti(crumb.bounds.left, top, crumb.bounds.right, top + line),
				             render::font_face::dialog, render::text_style::single_line_center, solid(text), {});
			}
			if (!crumb.chevron.is_empty())
				::ui::draw_icon(dc, icon_index::chevron_right, crumb.chevron, solid(secondary), {},
				                render::font_face::small_icons);
		}
	}

	bool Breadcrumbs::on_event(const ::ui::control_event& event)
	{
		return ::ui::dispatch(event, [this](const ::ui::placed_event& e) { arrange(e.mc()); },
		                      [this](const ::ui::pointer_move_event& e)
		{
			auto hot = -1;
			auto chevron = false;
			if (overflow_.contains(e.loc)) hot = -2;
			for (size_t index = 0; index < crumbs_.size() && hot == -1; ++index)
			{
				if (crumbs_[index].bounds.contains(e.loc)) hot = static_cast<int>(index);
				else if (crumbs_[index].chevron.contains(e.loc))
				{
					hot = static_cast<int>(index);
					chevron = true;
				}
			}
			if (hot == hot_ && chevron == hotChevron_) return;
			hot_ = hot;
			hotChevron_ = chevron;
			invalidate();
		}, [this](const ::ui::pointer_leave_event&)
		{
			if (hot_ == -1) return;
			hot_ = -1;
			invalidate();
		}, [this](const ::ui::pointer_down_event& e) { press(e.loc); });
	}

	::platform::cursor Breadcrumbs::cursor_at(const core::pointi loc) const
	{
		const auto onPart = overflow_.contains(loc) || std::ranges::any_of(crumbs_, [&loc](const Crumb& crumb)
		{ return crumb.bounds.contains(loc) || crumb.chevron.contains(loc); });
		return onPart ? ::platform::cursor::normal : ::platform::cursor::text_select;
	}

	void Breadcrumbs::press(const core::pointi loc)
	{
		if (overflow_.contains(loc))
		{
			show_hidden();
			return;
		}
		for (size_t index = 0; index < crumbs_.size(); ++index)
		{
			if (crumbs_[index].bounds.contains(loc))
			{
				const auto path = crumbs_[index].path;
				if (!paths::equal(path, folder_) && events_.open) events_.open(path);
				return;
			}
			if (crumbs_[index].chevron.contains(loc))
			{
				show_subfolders(index);
				return;
			}
		}
		if (events_.edit) events_.edit();
	}

	void Breadcrumbs::show_menu(const std::vector<::ui::command_ptr>& rows, const core::recti anchor)
	{
		if (rows.empty()) return;
		if (const auto input = this->input()) input->track_menu(anchor.offset(screen_offset()), rows);
	}

	void Breadcrumbs::show_subfolders(const size_t index)
	{
		const auto folder = crumbs_[index].path;
		const auto next = index + 1 < crumbs_.size() ? crumbs_[index + 1].path : std::filesystem::path{};
		const auto children = events_.list ? events_.list(folder) : std::nullopt;
		std::vector<::ui::command_ptr> rows;
		if (children)
			for (const auto& child : *children)
			{
				auto row = std::make_shared<::ui::command>();
				row->text = menu_text(child.label);
				row->icon = icon_index::folder;
				row->checkable = true;
				row->checked = !next.empty() && paths::equal(next, child.path);
				row->invoke = [open = events_.open, path = child.path]
				{
					if (open) open(path);
				};
				rows.push_back(std::move(row));
				if (rows.size() >= 200) break;
			}
		if (rows.empty())
		{
			auto none = std::make_shared<::ui::command>();
			none->text = children ? "No folders" : "The folder could not be read";
			none->enable = false;
			rows.push_back(std::move(none));
		}
		show_menu(rows, crumbs_[index].chevron);
	}

	void Breadcrumbs::show_hidden()
	{
		const auto all = parts();
		std::vector<::ui::command_ptr> rows;
		for (size_t index = 0; index < hidden_ && index < all.size(); ++index)
		{
			auto row = std::make_shared<::ui::command>();
			row->text = menu_text(all[index].label);
			row->icon = icon_index::folder;
			row->invoke = [open = events_.open, path = all[index].path]
			{
				if (open) open(path);
			};
			rows.push_back(std::move(row));
		}
		show_menu(rows, overflow_);
	}
}
