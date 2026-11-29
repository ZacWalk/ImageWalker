// ImageWalker by Zac Walker
// Implements the drawn mode strip and folder shortcut bar at the left edge.

#include "ModeBar.h"

#include "DesktopServices.h"
#include "Icons.h"
#include "Theme.h"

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
			case ModeBar::Glyph::pin: return icon_index::pin;
			case ModeBar::Glyph::pictures: return icon_index::photos;
			case ModeBar::Glyph::videos: return icon_index::video;
			case ModeBar::Glyph::music: return icon_index::music;
			case ModeBar::Glyph::documents: return icon_index::document;
			case ModeBar::Glyph::desktop: return icon_index::desktop;
			case ModeBar::Glyph::downloads: return icon_index::download;
			}
			return icon_index::none;
		}
	}

	ModeBar::~ModeBar()
	{
		if (frame_) frame_->destroy();
	}

	bool ModeBar::create(const ::ui::frame_ptr& parent)
	{
		if (!parent) return false;
		auto style = theme::pane_style();
		style.can_drop = false;
		style.timer = std::chrono::milliseconds{0};
		frame_ = parent->create_frame(weak_from_this(), style);
		if (!frame_ || frame_ == ::ui::no_frame())
		{
			frame_.reset();
			return false;
		}
		dpi_ = ui::frame_dpi(frame_);
		return true;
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

	void ModeBar::set_checked(const int id)
	{
		bool changed = false;
		for (auto& mode : modes_)
		{
			// Folders is a toggle, not a mode, so it keeps whatever state it was given.
			if (mode.glyph == Glyph::folders || mode.glyph == Glyph::fullscreen) continue;
			const bool checked = mode.id == id;
			if (mode.checked == checked) continue;
			mode.checked = checked;
			changed = true;
		}
		if (changed) invalidate();
	}

	void ModeBar::set_enabled(const int id, const bool enabled)
	{
		for (auto& mode : modes_)
		{
			if (mode.id != id || mode.enabled == enabled) continue;
			mode.enabled = enabled;
			invalidate();
			return;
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
		const ui::CanvasRenderer renderer(mc);
		int widest = 0;
		for (const auto& mode : modes_) widest = (std::max)(widest, renderer.measure_text(mode.caption).width);
		captionWidth_ = widest;
	}

	void ModeBar::invalidate()
	{
		if (frame_) frame_->invalidate();
	}

	void ModeBar::layout()
	{
		modeBounds_.clear();
		shortcutBounds_.clear();
		const int edge = metric(buttonEdge);
		// The buttons fill the bar's width, which the window sets from width().
		const int buttonWidth = (std::max)(0, extent_.width - metric(4));
		const int left = (extent_.width - buttonWidth) / 2;
		int y = metric(4);
		modeBounds_.reserve(modes_.size());
		for (size_t index = 0; index < modes_.size(); ++index)
		{
			modeBounds_.push_back({left, y, buttonWidth, edge});
			y += edge;
		}
		separatorY_ = y + metric(4);
		y = separatorY_ + metric(5);
		shortcutBounds_.reserve(shortcuts_.size());
		for (size_t index = 0; index < shortcuts_.size(); ++index)
		{
			// The shortcut list is as long as the user's, so it clips rather than scrolls.
			if (y + edge > extent_.height) break;
			shortcutBounds_.push_back({left, y, buttonWidth, edge});
			y += edge;
		}
	}

	void ModeBar::draw_button(const ui::CanvasRenderer& renderer, const Button& button, const app::recti bounds,
	                          const bool hot) const
	{
		const int captionHeight = (std::max)(metric(12), renderer.measure_text(L"Wg").height);
		const auto inner = app::recti{bounds.x + metric(3), bounds.y + metric(2), bounds.width - metric(6),
		                              bounds.height - metric(4)};
		if (button.checked) renderer.rounded(inner, theme::color_of(theme::Role::checked), metric(4));
		else if (hot) renderer.rounded(inner, theme::color_of(theme::Role::hover), metric(4));
		if (button.checked)
			renderer.fill({inner.x, inner.y + metric(10), metric(3), inner.height - metric(20)},
			              theme::color_of(theme::Role::highlight));
		const color foreground = button.enabled ? theme::color_of(theme::Role::buttonText)
		                                        : theme::color_of(theme::Role::grayText);
		const int glyphEdge = metric(28);
		renderer.icon(glyph_icon(button.glyph),
		              {bounds.x + (bounds.width - glyphEdge) / 2,
		               bounds.y + (bounds.height - captionHeight - glyphEdge) / 2, glyphEdge, glyphEdge},
		              foreground);
		renderer.text(button.caption,
		              {bounds.x + metric(2), bounds.bottom() - captionHeight - metric(6), bounds.width - metric(4),
		               captionHeight},
		              foreground, ui::TextFormat::center | ui::TextFormat::singleLine | ui::TextFormat::endEllipsis);
	}

	void ModeBar::on_window_layout(render::measure_context&, const core::sizei extent, const bool is_minimized)
	{
		if (is_minimized) return;
		extent_ = {extent.cx, extent.cy};
		dpi_ = ui::frame_dpi(frame_);
		layout();
	}

	void ModeBar::on_window_paint(render::draw_context& dc)
	{
		const ui::CanvasRenderer renderer(dc);
		const app::recti client{0, 0, extent_.width, extent_.height};
		renderer.fill(client, theme::color_of(theme::Role::face));
		for (size_t index = 0; index < modeBounds_.size(); ++index)
			draw_button(renderer, modes_[index], modeBounds_[index], modes_[index].id == hotId_);
		if (!shortcutBounds_.empty() || !modeBounds_.empty())
			renderer.fill({metric(10), separatorY_, client.width - metric(20), 1},
			              theme::color_of(theme::Role::shadow));
		for (size_t index = 0; index < shortcutBounds_.size(); ++index)
			draw_button(renderer, shortcuts_[index], shortcutBounds_[index], shortcuts_[index].id == hotId_);
	}

	const ModeBar::Button* ModeBar::button_at(const app::pointi point) const
	{
		for (size_t index = 0; index < modeBounds_.size(); ++index)
			if (modeBounds_[index].contains(point)) return &modes_[index];
		for (size_t index = 0; index < shortcutBounds_.size(); ++index)
			if (shortcutBounds_[index].contains(point)) return &shortcuts_[index];
		return nullptr;
	}

	void ModeBar::on_pointer_move(const ::platform::pointer_event& e)
	{
		const auto* button = button_at({e.loc.x, e.loc.y});
		const int hot = button && button->enabled ? button->id : 0;
		if (hot == hotId_) return;
		hotId_ = hot;
		invalidate();
	}

	void ModeBar::on_pointer_leave(const ::platform::pointer_event& /*e*/)
	{
		if (!hotId_) return;
		hotId_ = 0;
		invalidate();
	}

	bool ModeBar::press(const app::pointi point)
	{
		const auto* button = button_at(point);
		if (!button || !button->enabled || !commandHandler_) return false;
		// Copy first: the handler may rebuild the vector this points into.
		const Button chosen = *button;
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

	std::vector<::ui::command_ptr> ModeBar::context_menu(const app::pointi point)
	{
		const auto* button = button_at(point);
		if (!button || !button->removable || !removeHandler_) return {};
		auto remove = std::make_shared<::ui::command>();
		remove->text = "&Remove " + desktop::utf8(button->caption) + " from the bar";
		remove->icon = icon_index::del;
		remove->invoke = [weak = weak_from_this(), chosen = *button]
		{
			if (const auto self = weak.lock(); self && self->removeHandler_) self->removeHandler_(chosen);
		};
		return {remove};
	}
}
