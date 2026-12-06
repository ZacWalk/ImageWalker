// ImageWalker by Zac Walker
// Implements the drawn icon-only activity bar and folder shortcut strip at the left edge.

#include "ModeBar.h"

#include "DesktopServices.h"
#include "Icons.h"
#include "Theme.h"

#include <libdesktop/ui/controls.h>
#include <libdesktop/ui/elements.h>

#include <algorithm>

namespace iw
{
	namespace
	{
		icon_index glyph_icon(const ModeBar::Glyph glyph)
		{
			switch (glyph)
			{
			case ModeBar::Glyph::browse: return icon_index::thumbnails;
			case ModeBar::Glyph::folders: return icon_index::folder_tree;
			case ModeBar::Glyph::convert: return icon_index::convert;
			case ModeBar::Glyph::rename: return icon_index::rename;
			case ModeBar::Glyph::edit: return icon_index::edit;
			case ModeBar::Glyph::fullscreen: return icon_index::fullscreen;
			case ModeBar::Glyph::folder: return icon_index::folder;
			case ModeBar::Glyph::more: return icon_index::more;
			case ModeBar::Glyph::pictures: return icon_index::photos;
			case ModeBar::Glyph::videos: return icon_index::video;
			case ModeBar::Glyph::music: return icon_index::music;
			case ModeBar::Glyph::documents: return icon_index::document;
			case ModeBar::Glyph::desktop: return icon_index::desktop;
			case ModeBar::Glyph::downloads: return icon_index::download;
			}
			return icon_index::none;
		}

		bool is_toggle_glyph(const ModeBar::Glyph glyph)
		{
			return glyph == ModeBar::Glyph::folders || glyph == ModeBar::Glyph::fullscreen;
		}

		::ui::command_ptr make_tooltip_command(const ModeBar::Button& button)
		{
			auto command = std::make_shared<::ui::command>();
			const auto heading = desktop::utf8(button.tooltip.empty() ? button.caption : button.tooltip);
			command->text = heading;
			command->enable = button.enabled;
			command->accelerators = button.keys;
			if (!button.enabled && !button.detail.empty())
			{
				command->tooltip_text = heading;
				command->disabled_reason = desktop::utf8(button.detail);
			}
			else if (!button.detail.empty()) command->tooltip_text = heading + "\n" + desktop::utf8(button.detail);
			else command->tooltip_text = heading;
			return command;
		}
	}

	ModeBar::ModeBar(::ui::pane& pane) : pane_(pane)
	{
	}

	ModeBar::~ModeBar() = default;

	::ui::frame_style ModeBar::pane_style()
	{
		auto style = theme::pane_style();
		style.can_drop = false;
		style.timer = std::chrono::milliseconds{0};
		return style;
	}

	void ModeBar::set_modes(std::vector<Button> modes)
	{
		modes_ = std::move(modes);
		layout();
		invalidate();
	}

	void ModeBar::set_shortcuts(std::vector<Button> shortcuts)
	{
		shortcuts_ = std::move(shortcuts);
		layout();
		invalidate();
	}

	void ModeBar::set_footer(std::vector<Button> footer)
	{
		footer_ = std::move(footer);
		layout();
		invalidate();
	}

	void ModeBar::set_checked(const int id)
	{
		bool changed = false;
		for (auto& mode : modes_)
		{
			// Toggle actions keep whatever state they were given.
			if (is_toggle_glyph(mode.glyph)) continue;
			const bool checked = mode.id == id;
			if (mode.checked == checked) continue;
			mode.checked = checked;
			changed = true;
		}
		if (changed) invalidate();
	}

	void ModeBar::set_enabled(const int id, const bool enabled)
	{
		for (auto* list : {&modes_, &footer_})
		{
			for (auto& button : *list)
			{
				if (button.id != id || button.enabled == enabled) continue;
				button.enabled = enabled;
				invalidate();
				return;
			}
		}
	}

	void ModeBar::set_dpi(const unsigned int dpi)
	{
		dpi_ = dpi ? dpi : ui::default_dpi;
		layout();
		invalidate();
	}

	void ModeBar::measure(render::measure_context& mc)
	{
		dpi_ = ui::measure_dpi(mc);
	}

	void ModeBar::invalidate()
	{
		pane_.frame().invalidate();
	}

	void ModeBar::layout()
	{
		modeBounds_.clear();
		shortcutBounds_.clear();
		footerBounds_.clear();
		modeSeparators_.clear();
		overflowBounds_ = {};
		overflowIndex_ = shortcuts_.size();
		separatorY_ = 0;
		footerSeparatorY_ = 0;

		const int step = metric(buttonHeight);
		const int sepHeight = metric(9);
		const int padY = metric(4);
		// Leave 1 px on the right for the crisp vertical divider separating the bar from the tree or canvas.
		const int buttonWidth = (std::max)(0, extent_.width - (std::max)(1, metric(1)));

		// Reserve the bottom-anchored utility buttons first.
		int shortcutBottomLimit = extent_.height - padY;
		if (!footer_.empty() && step > 0)
		{
			const int totalFooter = static_cast<int>(footer_.size()) * step;
			if (extent_.height >= totalFooter + padY * 2)
			{
				int fy = extent_.height - padY - totalFooter;
				footerSeparatorY_ = fy - metric(5);
				shortcutBottomLimit = footerSeparatorY_ - metric(4);
				footerBounds_.reserve(footer_.size());
				for (size_t index = 0; index < footer_.size(); ++index)
				{
					footerBounds_.push_back({0, fy, buttonWidth, step});
					fy += step;
				}
			}
		}

		int y = padY;
		modeBounds_.reserve(modes_.size());
		for (size_t index = 0; index < modes_.size(); ++index)
		{
			if (y + step > shortcutBottomLimit) break;
			modeBounds_.push_back({0, y, buttonWidth, step});
			y += step;
			if (modes_[index].separatorAfter && index + 1 < modes_.size() && y + sepHeight <= shortcutBottomLimit)
			{
				modeSeparators_.push_back(y + metric(4));
				y += sepHeight;
			}
		}

		if (!shortcuts_.empty())
		{
			if (!modeBounds_.empty())
			{
				separatorY_ = y + metric(4);
				y = separatorY_ + metric(5);
			}
			const int available = (std::max)(0, shortcutBottomLimit - y);
			const size_t capacity = step > 0 ? static_cast<size_t>(available / step) : 0;
			if (shortcuts_.size() <= capacity)
			{
				shortcutBounds_.reserve(shortcuts_.size());
				for (size_t index = 0; index < shortcuts_.size(); ++index)
				{
					shortcutBounds_.push_back({0, y, buttonWidth, step});
					y += step;
				}
				overflowIndex_ = shortcuts_.size();
			}
			else if (capacity >= 1)
			{
				const size_t direct = capacity - 1;
				shortcutBounds_.reserve(direct);
				for (size_t index = 0; index < direct; ++index)
				{
					shortcutBounds_.push_back({0, y, buttonWidth, step});
					y += step;
				}
				overflowIndex_ = direct;
				overflowBounds_ = {0, y, buttonWidth, step};
			}
			else overflowIndex_ = 0;
		}
	}

	void ModeBar::draw_button(const ui::CanvasRenderer& renderer, const Button& button, const app::recti bounds,
	                          const bool hot) const
	{
		const auto inner = app::recti{bounds.x + metric(5), bounds.y + metric(3),
		                              (std::max)(0, bounds.width - metric(10)),
		                              (std::max)(0, bounds.height - metric(6))};
		if (button.checked) renderer.rounded(inner, theme::color_of(theme::Role::checked), metric(4));
		else if (hot && button.enabled) renderer.rounded(inner, theme::color_of(theme::Role::hover), metric(4));
		if (button.checked)
			renderer.fill({bounds.x, bounds.y + metric(7), metric(3), (std::max)(0, bounds.height - metric(14))},
			              theme::color_of(theme::Role::highlight));
		const color foreground = !button.enabled  ? theme::color_of(theme::Role::grayText)
		                         : button.checked ? theme::color_of(theme::Role::windowText)
		                                          : theme::color_of(theme::Role::buttonText);
		const int glyphEdge = metric(20);
		renderer.icon(glyph_icon(button.glyph),
		              {bounds.x + (bounds.width - glyphEdge) / 2, bounds.y + (bounds.height - glyphEdge) / 2, glyphEdge,
		               glyphEdge},
		              foreground);
	}

	void ModeBar::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool is_minimized)
	{
		if (is_minimized) return;
		extent_ = {extent.cx, extent.cy};
		dpi_ = ui::measure_dpi(mc);
		layout();
	}

	void ModeBar::on_window_paint(render::draw_context& dc)
	{
		const ui::CanvasRenderer renderer(dc);
		const app::recti client{0, 0, extent_.width, extent_.height};
		renderer.fill(client, theme::color_of(theme::Role::face));
		const int border = (std::max)(1, metric(1));
		const int dividerWidth = (std::max)(0, client.width - border - metric(20));
		const color dividerColor = theme::color_of(theme::Role::shadow);
		if (client.width > border) renderer.fill({client.width - border, 0, border, client.height}, dividerColor);

		for (size_t index = 0; index < modeBounds_.size(); ++index)
			draw_button(renderer, modes_[index], modeBounds_[index], modes_[index].id == hotId_);
		for (const int sepY : modeSeparators_) renderer.fill({metric(10), sepY, dividerWidth, 1}, dividerColor);
		if (separatorY_ > 0 && (!shortcutBounds_.empty() || !overflowBounds_.is_empty()))
			renderer.fill({metric(10), separatorY_, dividerWidth, 1}, dividerColor);
		for (size_t index = 0; index < shortcutBounds_.size(); ++index)
			draw_button(renderer, shortcuts_[index], shortcutBounds_[index], shortcuts_[index].id == hotId_);
		if (!overflowBounds_.is_empty())
		{
			Button more;
			more.id = overflowId;
			more.glyph = Glyph::more;
			more.caption = L"More places";
			draw_button(renderer, more, overflowBounds_, hotId_ == overflowId);
		}
		if (footerSeparatorY_ > 0 && !footerBounds_.empty())
		{
			const int aboveBottom = !overflowBounds_.is_empty() ? overflowBounds_.bottom()
			                        : !shortcutBounds_.empty()  ? shortcutBounds_.back().bottom()
			                        : !modeBounds_.empty()      ? modeBounds_.back().bottom()
			                                                    : 0;
			// Only draw a footer divider when the items above sit close to the bottom-anchored group.
			if (footerSeparatorY_ - aboveBottom <= metric(16))
				renderer.fill({metric(10), footerSeparatorY_, dividerWidth, 1}, dividerColor);
		}
		for (size_t index = 0; index < footerBounds_.size(); ++index)
			draw_button(renderer, footer_[index], footerBounds_[index], footer_[index].id == hotId_);
	}

	ModeBar::Hit ModeBar::hit_test(const app::pointi point) const
	{
		for (size_t index = 0; index < modeBounds_.size(); ++index)
			if (modeBounds_[index].contains(point)) return {&modes_[index], modeBounds_[index], false};
		for (size_t index = 0; index < shortcutBounds_.size(); ++index)
			if (shortcutBounds_[index].contains(point)) return {&shortcuts_[index], shortcutBounds_[index], false};
		if (!overflowBounds_.is_empty() && overflowBounds_.contains(point)) return {nullptr, overflowBounds_, true};
		for (size_t index = 0; index < footerBounds_.size(); ++index)
			if (footerBounds_[index].contains(point)) return {&footer_[index], footerBounds_[index], false};
		return {};
	}

	const ModeBar::Button* ModeBar::button_at(const app::pointi point) const
	{
		return hit_test(point).button;
	}

	void ModeBar::report_hover(const Hit& hit)
	{
		if (!hoverHandler_) return;
		if (!hit.button && !hit.overflow)
		{
			hoverHandler_(nullptr, {});
			return;
		}
		::ui::command_ptr command;
		if (hit.overflow)
		{
			command = std::make_shared<::ui::command>();
			command->text = "More places and pinned folders";
			command->tooltip_text = command->text;
		}
		else command = make_tooltip_command(*hit.button);
		const auto topLeft = pane_.frame().client_to_screen({hit.bounds.x, hit.bounds.y});
		const core::recti screenBounds{topLeft.x, topLeft.y, topLeft.x + hit.bounds.width,
		                               topLeft.y + hit.bounds.height};
		hoverHandler_(command, screenBounds);
	}

	void ModeBar::clear_hover()
	{
		const bool repainted = hotId_ != 0;
		hotId_ = 0;
		if (hoveredId_ != 0)
		{
			hoveredId_ = 0;
			if (hoverHandler_) hoverHandler_(nullptr, {});
		}
		if (repainted) invalidate();
	}

	void ModeBar::on_pointer_move(const ::platform::pointer_event& e)
	{
		const auto hit = hit_test({e.loc.x, e.loc.y});
		const int hot = hit.overflow ? overflowId : (hit.button && hit.button->enabled ? hit.button->id : 0);
		const int hovered = hit.overflow ? overflowId : (hit.button ? hit.button->id : 0);
		if (hovered != hoveredId_)
		{
			hoveredId_ = hovered;
			report_hover(hit);
		}
		if (hot == hotId_) return;
		hotId_ = hot;
		invalidate();
	}

	void ModeBar::on_pointer_leave(const ::platform::pointer_event& /*e*/)
	{
		clear_hover();
	}

	std::vector<::ui::command_ptr> ModeBar::overflow_menu()
	{
		std::vector<::ui::command_ptr> rows;
		for (size_t index = overflowIndex_; index < shortcuts_.size(); ++index)
		{
			const auto& item = shortcuts_[index];
			auto row = std::make_shared<::ui::command>();
			row->text = ::ui::escape_mnemonic(desktop::utf8(item.tooltip.empty() ? item.caption : item.tooltip));
			row->icon = glyph_icon(item.glyph);
			row->enable = item.enabled;
			if (item.checked)
			{
				row->checkable = true;
				row->checked = true;
			}
			row->invoke = scope_.guard([this, chosen = item]
			{
				if (commandHandler_) commandHandler_(chosen);
			});
			rows.push_back(std::move(row));
		}
		return rows;
	}

	bool ModeBar::press(const app::pointi point)
	{
		const auto hit = hit_test(point);
		if (hit.overflow)
		{
			clear_hover();
			const auto menu = overflow_menu();
			if (menu.empty()) return false;
			const auto topLeft = pane_.frame().client_to_screen({hit.bounds.x, hit.bounds.y});
			pane_.frame().track_menu({topLeft.x, topLeft.y, topLeft.x + hit.bounds.width,
			                          topLeft.y + hit.bounds.height},
			                         menu);
			return true;
		}
		if (!hit.button || !hit.button->enabled || !commandHandler_) return false;
		clear_hover();
		// Copy first: the handler may rebuild the vector this points into.
		const Button chosen = *hit.button;
		commandHandler_(chosen);
		return true;
	}

	void ModeBar::on_pointer_down(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left) return;
		press({e.loc.x, e.loc.y});
	}

	void ModeBar::on_double_click(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left) return;
		press({e.loc.x, e.loc.y});
	}

	bool ModeBar::on_event(const ::ui::frame_event& event)
	{
		return ::ui::dispatch(event, [this](const ::ui::pointer_move_event& e) { on_pointer_move(e); },
		                      [this](const ::ui::pointer_leave_event& e) { on_pointer_leave(e); },
		                      [this](const ::ui::pointer_down_event& e) { on_pointer_down(e); },
		                      [this](const ::ui::double_click_event& e) { on_double_click(e); });
	}

	std::vector<::ui::command_ptr> ModeBar::context_menu(const app::pointi point)
	{
		const auto* button = button_at(point);
		if (!button || !button->removable || !removeHandler_) return {};
		auto remove = std::make_shared<::ui::command>();
		remove->text = "&Remove " + ::ui::escape_mnemonic(desktop::utf8(button->caption)) + " from the bar";
		remove->icon = icon_index::del;
		remove->invoke = scope_.guard([this, chosen = *button]
		{
			if (removeHandler_) removeHandler_(chosen);
		});
		return {remove};
	}
}
