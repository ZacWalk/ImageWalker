// ImageWalker by Zac Walker
// Implements layout, drawing, and hit testing for the drawn controls panel.

#include "ControlPanel.h"
#include "Theme.h"

#include <algorithm>
#include <format>
#include <utility>

namespace iw::ui
{
	namespace
	{
		constexpr int rowSpacing = 6;
		constexpr int checkSize = 15;
		constexpr int sliderHeight = 20;
		constexpr int buttonHeight = 24;
		constexpr int fieldHeight = 24;
		constexpr int indentStep = 18;
		constexpr int symbolSize = 20;

		// The renderer draws one line at a time, so wrapping is the panel's own job.
		std::vector<std::wstring> wrap(const CanvasRenderer& renderer, const std::wstring_view text, const int width)
		{
			std::vector<std::wstring> lines;
			if (text.empty() || width <= 0) return lines;
			// A label lists one folder per line, so an explicit break always starts a new line.
			for (size_t start = 0; start <= text.size();)
			{
				const size_t newline = text.find(L'\n', start);
				const auto paragraph = text.substr(start, newline == std::wstring_view::npos ? std::wstring_view::npos
				                                                                             : newline - start);
				std::wstring line;
				for (size_t index = 0; index <= paragraph.size();)
				{
					const size_t space = paragraph.find(L' ', index);
					const auto word = paragraph.substr(index, space == std::wstring_view::npos ? std::wstring_view::npos
					                                                                           : space - index);
					std::wstring candidate = line.empty() ? std::wstring(word) : line + L" " + std::wstring(word);
					if (!line.empty() && renderer.measure_text(candidate, ui::TextFormat::singleLine).width > width)
					{
						lines.push_back(std::move(line));
						line.assign(word);
					}
					else line = std::move(candidate);
					if (space == std::wstring_view::npos) break;
					index = space + 1;
				}
				lines.push_back(std::move(line));
				if (newline == std::wstring_view::npos) break;
				start = newline + 1;
			}
			return lines;
		}

		// Part of the way from one colour to another, as libdesktop's slider shades its handle from what it stands on.
		iw::color mix(const iw::color from, const iw::color to, const int percent)
		{
			const auto channel = [percent](const std::uint8_t a, const std::uint8_t b)
			{
				return static_cast<std::uint8_t>(a + (b - a) * percent / 100);
			};
			return {channel(from.r, to.r), channel(from.g, to.g), channel(from.b, to.b)};
		}

		bool has_field_button(const Control& control)
		{
			return control.kind == ControlKind::text && control.icon != icon_index::none;
		}

		// A label that begins with this is a bullet point.
		constexpr std::wstring_view bullet = L"\u2022  ";

		// How far a bullet's text stands from it, or none for a label that is not a bullet.
		int bullet_indent(const Control& control, const CanvasRenderer& renderer)
		{
			return control.label.starts_with(bullet) ? renderer.measure_text(bullet).width : 0;
		}
	}

	iw::color accent_text()
	{
		if (theme::look() != theme::Look::dark) return theme::color_of(theme::Role::highlight);
		return iw::color::from_packed(::ui::style::tone_text(::ui::style::tone::accent));
	}

	iw::color panel_background()
	{
		return iw::color::from_packed(::ui::style::colors.dialog_background);
	}

	Control& ControlPanel::add(Control control)
	{
		controls_.push_back(std::move(control));
		return controls_.back();
	}

	Control* ControlPanel::find(const int id)
	{
		const auto found = std::ranges::find(controls_, id, &Control::id);
		return found == controls_.end() ? nullptr : &*found;
	}

	const Control* ControlPanel::find(const int id) const
	{
		const auto found = std::ranges::find(controls_, id, &Control::id);
		return found == controls_.end() ? nullptr : &*found;
	}

	ControlPanel::CardParts ControlPanel::card_parts(const Control& control, const app::recti bounds,
	                                                 const CanvasRenderer& renderer) const
	{
		const int inset = metric(12);
		const int gap = metric(4);
		const int inner = (std::max)(1, bounds.width - inset * 2);
		// The symbol's square goes when the card is too narrow for it beside the name.
		const int badge = control.icon != icon_index::none && inner >= metric(symbolSize) * 4
		                      ? metric(symbolSize) + gap * 2
		                      : 0;
		const int indent = badge ? badge + metric(8) : 0;
		const int titleHeight = renderer.measure_text(L"Wg", render::font_face::title).height;
		const int head = (std::max)(badge, titleHeight);
		const int lineHeight = (std::max)(metric(16), renderer.measure_text(L"Wg").height);
		const int body = static_cast<int>(control.wrapped.size()) * lineHeight;
		CardParts parts;
		if (badge) parts.badge = {bounds.x + inset, bounds.y + inset + (head - badge) / 2, badge, badge};
		parts.title = {bounds.x + inset + indent, bounds.y + inset, (std::max)(0, inner - indent), head};
		parts.textTop = bounds.y + inset + head + (body ? gap : 0);
		parts.height = inset + head + (body ? gap + body : 0) + inset;
		return parts;
	}

	int ControlPanel::layout_button_row(const std::vector<size_t>& members, const int left, const int width, int y,
	                                    const CanvasRenderer& renderer)
	{
		if (members.empty()) return y;
		const bool symbols = std::ranges::all_of(members,
		                                         [this](const size_t index) { return controls_[index].symbolOnly; });
		const int gap = metric(symbols ? 6 : 4);
		const int height = metric(symbols ? 30 : 27);
		std::vector<int> widths;
		widths.reserve(members.size());
		for (const auto index : members)
		{
			const auto& control = controls_[index];
			const int content = symbols ? metric(34)
			                            : renderer.measure_text(control.label).width + metric(20) +
			                                  (control.icon != icon_index::none ? metric(symbolSize + 6) : 0);
			widths.push_back((std::min)(width, content));
		}
		for (size_t first = 0; first < members.size();)
		{
			size_t last = first;
			int lineWidth = widths[first];
			while (last + 1 < members.size() && lineWidth + gap + widths[last + 1] <= width)
				lineWidth += gap + widths[++last];
			// Symbols sit centred under what they act on, as Diffractor's toolbars under its sliders.
			int x = symbols ? left + (width - lineWidth) / 2 : left;
			for (size_t index = first; index <= last; ++index)
			{
				auto& button = controls_[members[index]];
				button.bounds = button.hit = {x, y, widths[index], height};
				x += widths[index] + gap;
			}
			y += height + (last + 1 < members.size() ? gap : 0);
			first = last + 1;
		}
		return y;
	}

	void ControlPanel::layout(const app::recti bounds, const CanvasRenderer& renderer)
	{
		const int lineHeight = (std::max)(metric(16), renderer.measure_text(L"Wg").height);
		const int titleHeight = (std::max)(lineHeight, renderer.measure_text(L"Wg", render::font_face::title).height);
		const int controlHeight = lineHeight + metric(8);
		// The sliders' labels share a column, so their tracks line up, as Diffractor's do.
		int labelColumn = 0;
		if (compact_)
			for (const auto& control : controls_)
				if (control.visible && control.kind == ControlKind::slider && !control.label.empty())
					labelColumn = (std::max)(labelColumn, renderer.measure_text(control.label).width);
		int y = bounds.y;
		for (size_t i = 0; i < controls_.size(); ++i)
		{
			auto& control = controls_[i];
			control.valueHit = {};
			if (!control.visible)
			{
				control.bounds = control.hit = {};
				continue;
			}
			const int left = bounds.x + control.indent * metric(indentStep);
			const int width = (std::max)(0, bounds.right() - left);
			if (control.kind == ControlKind::button && control.buttonRow)
			{
				std::vector<size_t> members;
				size_t end = i;
				for (; end < controls_.size(); ++end)
				{
					auto& member = controls_[end];
					if (member.kind != ControlKind::button || member.buttonRow != control.buttonRow) break;
					member.valueHit = {};
					if (member.visible) members.push_back(end);
					else member.bounds = member.hit = {};
				}
				y = layout_button_row(members, left, width, y, renderer) + metric(8);
				i = end - 1;
				continue;
			}
			int height = 0;
			const int valueWidth = compact_ && control.showValue ? (std::min)(metric(48), width / 2) : 0;
			// A label wider than its share of the row goes above its slider, as Diffractor's does.
			const int trackRight = width - valueWidth - (valueWidth ? metric(4) : 0);
			const int labelLimit = (std::max)(0, trackRight - controlHeight * 2 - metric(4));
			const int labelWidth = control.label.empty() ? 0 : renderer.measure_text(control.label).width;
			const bool inlineSlider = compact_ && labelWidth <= labelLimit;
			const int fieldLabel = control.inlineLabel && !control.label.empty()
			                           ? (std::min)(width / 2, labelWidth + metric(8))
			                           : 0;
			switch (control.kind)
			{
			case ControlKind::heading: height = titleHeight + metric(4); break;
			case ControlKind::label:
			{
				// A bullet's lines hang beside it, as Diffractor's bullets do.
				const auto hang = bullet_indent(control, renderer);
				control.wrapped = wrap(renderer, std::wstring_view(control.label).substr(hang ? bullet.size() : 0),
				                       (std::max)(1, width - hang));
				height = lineHeight * static_cast<int>((std::max<size_t>)(1, control.wrapped.size()));
				break;
			}
			case ControlKind::card:
				control.wrapped = wrap(renderer, control.text, (std::max)(1, width - metric(24)));
				height = card_parts(control, {left, y, width, 0}, renderer).height;
				break;
			case ControlKind::checkBox:
			case ControlKind::radio: height = (std::max)(lineHeight, metric(checkSize + 3)) + metric(6); break;
			case ControlKind::slider:
				if (!compact_) height = lineHeight + metric(sliderHeight);
				else
				{
					if (!inlineSlider) control.wrapped = wrap(renderer, control.label, width);
					height = controlHeight +
					         (inlineSlider ? 0 : lineHeight * static_cast<int>(control.wrapped.size()) + metric(2));
				}
				break;
			case ControlKind::choice: height = lineHeight + metric(fieldHeight); break;
			case ControlKind::folder: height = lineHeight + metric(fieldHeight); break;
			case ControlKind::text: height = (control.inlineLabel ? 0 : lineHeight) + metric(fieldHeight); break;
			case ControlKind::button: height = metric(buttonHeight); break;
			case ControlKind::link: height = lineHeight; break;
			case ControlKind::separator: height = metric(rowSpacing) * 3; break;
			case ControlKind::custom: height = metric(control.height ? control.height : 98); break;
			}
			control.bounds = {left, y, width, height};
			switch (control.kind)
			{
			case ControlKind::checkBox:
			case ControlKind::radio:
			case ControlKind::link:
			case ControlKind::button:
			case ControlKind::custom: control.hit = control.bounds; break;
			case ControlKind::slider:
				if (!compact_) control.hit = {left, y + lineHeight, width, metric(sliderHeight)};
				else if (inlineSlider)
				{
					const int column = labelWidth ? (std::min)(labelColumn, labelLimit) + metric(4) : 0;
					control.hit = {left + column, y, (std::max)(0, trackRight - column), controlHeight};
				}
				else
					control.hit = {left, control.bounds.bottom() - controlHeight, (std::max)(0, trackRight),
					               controlHeight};
				if (valueWidth > 0)
					control.valueHit = {left + width - valueWidth, control.hit.y + metric(2), valueWidth,
					                    controlHeight - metric(4)};
				break;
			case ControlKind::choice: control.hit = {left, y + lineHeight, width, metric(fieldHeight)}; break;
			case ControlKind::folder:
			{
				const int browse = (std::min)(width, control.icon != icon_index::none ? metric(30) : metric(72));
				control.hit = {left + width - browse, y + lineHeight, browse, metric(fieldHeight)};
				break;
			}
			case ControlKind::text:
			{
				const int top = control.inlineLabel ? y : y + lineHeight;
				const int button = has_field_button(control) ? metric(30) : 0;
				control.hit = {left + fieldLabel, top,
				               (std::max)(0, width - fieldLabel - (button ? button + metric(4) : 0)),
				               metric(fieldHeight)};
				if (button) control.valueHit = {control.hit.right() + metric(4), top, button, metric(fieldHeight)};
				break;
			}
			default: control.hit = {}; break;
			}
			const int spacing = !compact_                                ? rowSpacing
			                    : control.kind == ControlKind::separator ? 0
			                    : control.kind == ControlKind::slider    ? 4
			                    : control.kind == ControlKind::card      ? 12
			                                                             : 7;
			y += height + metric(spacing);
		}
		contentHeight_ = y - bounds.y;
	}

	app::recti ControlPanel::text_bounds(const int id) const
	{
		const auto* control = find(id);
		if (!control) return {};
		if (control->kind == ControlKind::text) return control->hit;
		if (control->kind != ControlKind::folder) return {};
		return {control->bounds.x, control->hit.y, (std::max)(0, control->hit.x - control->bounds.x - metric(4)),
		        control->hit.height};
	}

	void ControlPanel::draw(const CanvasRenderer& renderer) const
	{
		const color text = theme::color_of(theme::Role::windowText);
		const color disabled = theme::color_of(theme::Role::grayText);
		const color face = theme::color_of(theme::Role::face);
		const color shadow = theme::color_of(theme::Role::shadow);
		const color highlight = theme::color_of(theme::Role::highlight);
		const color highlightText = theme::color_of(theme::Role::highlightText);
		const color ground = panel_background();
		const int lineHeight = (std::max)(metric(16), renderer.measure_text(L"Wg").height);
		const auto single = ui::TextFormat::singleLine | ui::TextFormat::verticalCenter;

		for (const auto& control : controls_)
		{
			if (!control.visible) continue;
			const bool enabled = interactive_ && control.enabled;
			const color foreground = enabled ? text : disabled;
			const bool hot = enabled && control.id == hotId_;
			const bool pressed = hot && control.id == pressedId_;
			// The flat face of a symbol or field button: none at rest, lit under the pointer, the accent when pressed.
			const auto flat_button = [&](const app::recti bounds, const icon_index symbol, const bool checked)
			{
				if (pressed) renderer.rounded(bounds, highlight, metric(4));
				else if (hot) renderer.rounded(bounds, theme::color_of(theme::Role::hover), metric(4));
				else if (checked) renderer.rounded(bounds, theme::color_of(theme::Role::checked), metric(4));
				renderer.icon(symbol, bounds, pressed ? highlightText : foreground);
			};
			switch (control.kind)
			{
			case ControlKind::card:
			{
				const auto parts = card_parts(control, control.bounds, renderer);
				const auto look = theme::look();
				renderer.rounded(control.bounds,
				                 look == theme::Look::dark    ? color{0, 0, 0, 112}
				                 : look == theme::Look::light ? color{0, 0, 0, 14}
				                                              : theme::color_of(theme::Role::window),
				                 metric(4));
				if (look == theme::Look::contrast) renderer.outline(control.bounds, text);
				if (!parts.badge.is_empty())
				{
					renderer.rounded(parts.badge, highlight.with_alpha(77), metric(4));
					renderer.icon(control.icon, parts.badge, text);
				}
				renderer.text(control.label, parts.title, text,
				              ui::TextFormat::left | single | ui::TextFormat::endEllipsis, render::font_face::title);
				const int inset = metric(12);
				for (size_t line = 0; line < control.wrapped.size(); ++line)
					renderer.text(control.wrapped[line],
					              {control.bounds.x + inset, parts.textTop + static_cast<int>(line) * lineHeight,
					               control.bounds.width - inset * 2, lineHeight},
					              text, ui::TextFormat::left | ui::TextFormat::singleLine);
				break;
			}

			case ControlKind::heading:
			{
				// A section's title, as Diffractor's: its symbol, then its name in the title font.
				auto title = control.bounds;
				if (control.icon != icon_index::none)
				{
					const int symbol = metric(symbolSize);
					renderer.icon(control.icon, {title.x, title.y, symbol, title.height}, foreground);
					title.x += symbol + metric(8);
					title.width -= symbol + metric(8);
				}
				renderer.text(control.label, title, foreground,
				              ui::TextFormat::left | single | ui::TextFormat::endEllipsis, render::font_face::title);
				break;
			}

			case ControlKind::label:
			{
				const auto hang = bullet_indent(control, renderer);
				if (hang)
					renderer.text(bullet, {control.bounds.x, control.bounds.y, hang, lineHeight}, foreground,
					              ui::TextFormat::left | ui::TextFormat::singleLine);
				for (size_t line = 0; line < control.wrapped.size(); ++line)
					renderer.text(control.wrapped[line],
					              {control.bounds.x + hang, control.bounds.y + static_cast<int>(line) * lineHeight,
					               control.bounds.width - hang, lineHeight},
					              foreground, ui::TextFormat::left | ui::TextFormat::singleLine);
				break;
			}

			case ControlKind::separator:
				renderer.fill({control.bounds.x, control.bounds.y + control.bounds.height / 2, control.bounds.width,
				               (std::max)(1, metric(1))},
				              text.with_alpha(56));
				break;

			case ControlKind::checkBox:
			case ControlKind::radio:
			{
				const int box = metric(checkSize + 3);
				const app::recti mark{control.bounds.x, control.bounds.y + (control.bounds.height - box) / 2, box, box};
				const auto symbol = control.kind == ControlKind::radio
				                        ? (control.checked ? icon_index::radio_on : icon_index::radio_off)
				                        : (control.checked ? icon_index::checkbox_on : icon_index::checkbox_off);
				// Chosen, the mark stands on the accent, as libdesktop draws Diffractor's.
				if (control.checked) renderer.fill(mark, enabled ? highlight : disabled);
				renderer.icon(symbol, mark, control.checked ? highlightText : foreground);
				renderer.text(control.label,
				              {mark.right() + metric(8), control.bounds.y, control.bounds.width - box - metric(8),
				               control.bounds.height},
				              foreground, ui::TextFormat::left | single | ui::TextFormat::endEllipsis);
				break;
			}

			case ControlKind::slider:
			{
				const auto number = control.readout ? control.readout(control.value) : std::to_wstring(control.value);
				if (!compact_)
				{
					const auto readout = control.showValue ? std::format(L"{}{}{}", control.label.empty() ? L"" : L" ",
					                                                     number, control.suffix)
					                                       : std::wstring{};
					renderer.text(control.label + readout,
					              {control.bounds.x, control.bounds.y, control.bounds.width, lineHeight}, foreground,
					              ui::TextFormat::left | single | ui::TextFormat::endEllipsis);
				}
				else if (control.hit.y == control.bounds.y)
					renderer.text(control.label,
					              {control.bounds.x, control.bounds.y, control.hit.x - control.bounds.x,
					               control.hit.height},
					              foreground, ui::TextFormat::left | single | ui::TextFormat::endEllipsis);
				else
					for (size_t line = 0; line < control.wrapped.size(); ++line)
						renderer.text(control.wrapped[line],
						              {control.bounds.x, control.bounds.y + static_cast<int>(line) * lineHeight,
						               control.bounds.width, lineHeight},
						              foreground, ui::TextFormat::left | ui::TextFormat::singleLine);
				if (compact_ && control.showValue && !control.valueHit.is_empty())
				{
					// The number is a field, as Diffractor's: a click on it types a value.
					renderer.rounded(control.valueHit, iw::color::from_packed(::ui::style::colors.edit_background),
					                 metric(2));
					renderer.outline(control.valueHit, hot ? highlight : shadow);
					renderer.text(number + control.suffix, control.valueHit,
					              enabled ? iw::color::from_packed(::ui::style::colors.edit_text) : disabled,
					              ui::TextFormat::center | single | ui::TextFormat::endEllipsis);
				}
				// libdesktop's slider: a shaded track and a rounded handle drawn from the panel's own colours.
				const int handle = (std::min)(metric(12), (std::max)(1, control.hit.width / 2));
				const app::recti track{control.hit.x + handle / 2, control.hit.y + control.hit.height / 2 - metric(2),
				                       (std::max)(0, control.hit.width - handle), metric(4)};
				renderer.rounded(track, color{0, 0, 0, 77}, metric(2));
				const auto span = (std::max)(1LL, static_cast<long long>(control.maximum) - control.minimum);
				const int travel = (std::max)(0, control.hit.width - handle);
				const int offset = static_cast<int>(
					travel * std::clamp(static_cast<long long>(control.value) - control.minimum, 0LL, span) / span);
				const app::recti thumb{control.hit.x + offset, control.hit.y + (control.hit.height - handle) / 2,
				                       handle, handle};
				const bool dragged = dragging_ && control.id == pressedId_;
				const auto thumbColor = !enabled                           ? mix(ground, text, 25)
				                        : dragged                          ? mix(ground, text, 80)
				                        : control.id == focusedId_ && !hot ? highlight
				                        : hot                              ? mix(ground, text, 60)
				                                                           : mix(ground, text, 40);
				renderer.rounded(thumb, thumbColor, metric(4));
				break;
			}

			case ControlKind::choice:
			{
				renderer.text(control.label, {control.bounds.x, control.bounds.y, control.bounds.width, lineHeight},
				              foreground, ui::TextFormat::left | ui::TextFormat::singleLine);
				renderer.rounded(control.hit, theme::color_of(hot ? theme::Role::hover : theme::Role::button),
				                 metric(4));
				const auto value = control.value >= 0 && static_cast<size_t>(control.value) < control.choices.size()
				                       ? control.choices[static_cast<size_t>(control.value)]
				                       : std::wstring{};
				renderer.text(value,
				              {control.hit.x + metric(6), control.hit.y, control.hit.width - metric(24),
				               control.hit.height},
				              foreground, ui::TextFormat::left | single | ui::TextFormat::endEllipsis);
				renderer.icon(icon_index::chevron_down,
				              {control.hit.right() - metric(22), control.hit.y, metric(18), control.hit.height},
				              foreground, render::font_face::small_icons);
				break;
			}

			case ControlKind::folder:
			case ControlKind::text:
			{
				const auto field = text_bounds(control.id);
				if (control.inlineLabel && control.kind == ControlKind::text)
					renderer.text(control.label,
					              {control.bounds.x, field.y, (std::max)(0, field.x - control.bounds.x), field.height},
					              foreground, ui::TextFormat::left | single | ui::TextFormat::endEllipsis);
				else
					renderer.text(control.label, {control.bounds.x, control.bounds.y, control.bounds.width, lineHeight},
					              foreground, ui::TextFormat::left | ui::TextFormat::singleLine);
				// The folder button is the only way to change a folder, so its field is drawn read-only, and a
				// long path keeps the chosen folder's own name in view.
				const bool folder = control.kind == ControlKind::folder;
				renderer.fill(field, folder ? face : theme::color_of(theme::Role::window));
				renderer.outline(field, enabled ? shadow : disabled);
				renderer.text(control.text,
				              {field.x + metric(4), field.y, (std::max)(0, field.width - metric(8)), field.height},
				              foreground,
				              ui::TextFormat::left | single |
				                  (folder ? ui::TextFormat::pathEllipsis : ui::TextFormat::endEllipsis));
				if (has_field_button(control))
				{
					const bool buttonHot = enabled && control.id == hotId_ && !control.valueHit.is_empty();
					if (buttonHot) renderer.rounded(control.valueHit, theme::color_of(theme::Role::hover), metric(4));
					renderer.icon(control.icon, control.valueHit, foreground);
				}
				if (!folder) break;
				if (control.icon != icon_index::none) flat_button(control.hit, control.icon, false);
				else
				{
					renderer.rounded(control.hit, theme::color_of(hot ? theme::Role::hover : theme::Role::button),
					                 metric(4));
					renderer.text(L"Browse...", control.hit, foreground, ui::TextFormat::center | single);
				}
				break;
			}

			case ControlKind::button:
			{
				if (control.symbolOnly)
				{
					flat_button(control.hit, control.icon, control.checked);
					break;
				}
				// A button is a rounded face, as libdesktop draws its own, lit while the pointer is over it.
				const auto faceColor = pressed ? highlight
				                       : hot   ? theme::color_of(theme::Role::hover)
				                               : theme::color_of(theme::Role::button);
				renderer.rounded(control.hit, faceColor, metric(4));
				const auto ink = pressed ? highlightText : foreground;
				if (control.icon == icon_index::none)
				{
					renderer.text(control.label, control.hit, ink,
					              ui::TextFormat::center | single | ui::TextFormat::endEllipsis);
					break;
				}
				const int symbol = metric(symbolSize);
				const int labelWidth = control.label.empty() ? 0 : renderer.measure_text(control.label).width;
				const int gap = labelWidth ? metric(6) : 0;
				const int content = (std::min)(control.hit.width - metric(8), symbol + gap + labelWidth);
				int x = control.hit.x + (control.hit.width - content) / 2;
				renderer.icon(control.icon, {x, control.hit.y, symbol, control.hit.height}, ink);
				x += symbol + gap;
				if (labelWidth)
					renderer.text(control.label,
					              {x, control.hit.y, control.hit.right() - x - metric(4), control.hit.height}, ink,
					              ui::TextFormat::left | single | ui::TextFormat::endEllipsis);
				break;
			}

			case ControlKind::custom:
				if (control.draw) control.draw(renderer, control.bounds);
				break;

			case ControlKind::link:
				renderer.text(control.label, control.bounds, enabled ? accent_text() : disabled,
				              ui::TextFormat::left | single);
				break;
			}
			if (enabled && control.id == focusedId_) renderer.outline(control.hit, highlight);
		}
	}

	Control* ControlPanel::control_at(const app::pointi point)
	{
		if (!interactive_) return nullptr;
		for (auto& control : controls_)
		{
			if (!control.visible || !control.enabled || control.hit.width <= 0) continue;
			if (control.hit.contains(point) || control.valueHit.contains(point)) return &control;
		}
		return nullptr;
	}

	void ControlPanel::apply_radio(const Control& chosen)
	{
		if (!chosen.group) return;
		for (auto& control : controls_)
			if (control.kind == ControlKind::radio && control.group == chosen.group && control.id != chosen.id)
				control.checked = false;
	}

	int ControlPanel::slider_value_at(const Control& control, const int x) const
	{
		const int handle = (std::min)(metric(12), (std::max)(1, control.hit.width / 2));
		const int travel = (std::max)(1, control.hit.width - handle);
		const int offset = std::clamp(x - control.hit.x - handle / 2, 0, travel);
		const auto span = static_cast<long long>((std::max)(control.minimum, control.maximum)) - control.minimum;
		return static_cast<int>(control.minimum + (offset * span + travel / 2) / travel);
	}

	bool ControlPanel::focusable(const Control& control)
	{
		return control.enabled && control.visible && control.id != 0 && control.kind != ControlKind::heading &&
		       control.kind != ControlKind::label && control.kind != ControlKind::separator &&
		       control.kind != ControlKind::custom && control.kind != ControlKind::card;
	}

	void ControlPanel::notify_changed(const Control& control) const
	{
		// A callback may rebuild the entire panel, including the std::function being invoked.
		const auto changed = control.changed;
		const auto invalidate = invalidate_;
		if (invalidate) invalidate();
		if (changed) changed();
	}

	bool ControlPanel::focus(const int id)
	{
		const auto* control = find(id);
		if (id && (!interactive_ || !control || !focusable(*control))) return false;
		focusedId_ = id;
		if (invalidate_) invalidate_();
		return true;
	}

	bool ControlPanel::focus_next(const bool reverse)
	{
		if (!interactive_) return false;
		const auto current = std::ranges::find(controls_, focusedId_, &Control::id);
		auto index = current == controls_.end() ? (reverse ? static_cast<std::ptrdiff_t>(controls_.size()) : -1)
		                                        : std::distance(controls_.begin(), current);
		for (index += reverse ? -1 : 1; index >= 0 && index < static_cast<std::ptrdiff_t>(controls_.size());
		     index += reverse ? -1 : 1)
		{
			if (focusable(controls_[static_cast<size_t>(index)]))
				return focus(controls_[static_cast<size_t>(index)].id);
		}
		focus(0);
		return false;
	}

	bool ControlPanel::key(const ui::KeyInput& input)
	{
		if (!interactive_ || input.control || input.alt) return false;
		auto* control = find(focusedId_);
		if (!control || !focusable(*control)) return false;
		if (control->kind == ControlKind::radio &&
		    (input.key == ::platform::keys::LEFT || input.key == ::platform::keys::RIGHT ||
		     input.key == ::platform::keys::UP || input.key == ::platform::keys::DOWN))
		{
			if (!control->group) return true;
			const bool reverse = input.key == ::platform::keys::LEFT || input.key == ::platform::keys::UP;
			const auto origin = static_cast<size_t>(control - controls_.data());
			for (size_t step = 1; step < controls_.size(); ++step)
			{
				const auto index = reverse ? (origin + controls_.size() - step) % controls_.size()
				                           : (origin + step) % controls_.size();
				auto& next = controls_[index];
				if (!next.enabled || next.kind != ControlKind::radio || next.group != control->group) continue;
				focusedId_ = next.id;
				next.checked = true;
				apply_radio(next);
				notify_changed(next);
				break;
			}
			return true;
		}
		if (control->kind == ControlKind::slider || control->kind == ControlKind::choice)
		{
			const int minimum = control->kind == ControlKind::choice ? 0 : control->minimum;
			const int maximum = control->kind == ControlKind::choice
			                        ? (std::max)(0, static_cast<int>(control->choices.size()) - 1)
			                        : (std::max)(minimum, control->maximum);
			const auto step = (std::max)(1LL, (static_cast<long long>(maximum) - minimum) / 10);
			long long value = control->value;
			namespace keys = ::platform::keys;
			const auto choice = control->kind == ControlKind::choice;
			if (input.key == keys::LEFT) --value;
			else if (input.key == keys::RIGHT) ++value;
			else if (input.key == keys::DOWN) value += choice ? 1 : -1;
			else if (input.key == keys::UP) value += choice ? -1 : 1;
			else if (input.key == keys::HOME) value = minimum;
			else if (input.key == keys::END) value = maximum;
			else if (input.key == keys::NEXT) value += choice ? step : -step;
			else if (input.key == keys::PRIOR) value += choice ? -step : step;
			const int next = static_cast<int>(
				std::clamp(value, static_cast<long long>(minimum), static_cast<long long>(maximum)));
			if (next != control->value)
			{
				control->value = next;
				notify_changed(*control);
				return true;
			}
			if (input.key == ::platform::keys::LEFT || input.key == ::platform::keys::RIGHT ||
			    input.key == ::platform::keys::UP || input.key == ::platform::keys::DOWN ||
			    input.key == ::platform::keys::HOME || input.key == ::platform::keys::END ||
			    input.key == ::platform::keys::PRIOR || input.key == ::platform::keys::NEXT)
				return true;
		}
		if (input.key != ::platform::keys::SPACE && input.key != ::platform::keys::RETURN) return false;
		if (control->kind == ControlKind::checkBox)
		{
			control->checked = !control->checked;
			notify_changed(*control);
		}
		else if (control->kind == ControlKind::radio)
		{
			if (control->checked) return true;
			control->checked = true;
			apply_radio(*control);
			notify_changed(*control);
		}
		else
		{
			const auto activate = activate_;
			if (activate) activate(*control);
		}
		return true;
	}

	void ControlPanel::set_interactive(const bool enabled)
	{
		interactive_ = enabled;
		if (!enabled)
		{
			dragging_ = false;
			pressedId_ = hotId_ = focusedId_ = 0;
		}
		if (invalidate_) invalidate_();
	}

	bool ControlPanel::mouse_move(const app::pointi point)
	{
		if (dragging_)
		{
			auto* control = find(pressedId_);
			if (interactive_ && control && control->enabled && control->kind == ControlKind::custom && control->mouse)
				control->mouse(ui::MouseMessage::move, control->bounds, point);
			else if (interactive_ && control && control->enabled && control->kind == ControlKind::slider)
			{
				const int value = slider_value_at(*control, point.x);
				if (value != control->value)
				{
					control->value = value;
					notify_changed(*control);
				}
			}
			return true;
		}
		const auto* control = control_at(point);
		const int hot = control ? control->id : 0;
		if (hot == hotId_) return control != nullptr;
		hotId_ = hot;
		if (invalidate_) invalidate_();
		return control != nullptr;
	}

	bool ControlPanel::mouse_down(const app::pointi point)
	{
		auto* control = control_at(point);
		if (!control) return false;
		focusedId_ = control->id;
		pressedId_ = control->id;
		switch (control->kind)
		{
		case ControlKind::checkBox:
			control->checked = !control->checked;
			notify_changed(*control);
			return true;

		case ControlKind::radio:
			if (control->checked) return true;
			control->checked = true;
			apply_radio(*control);
			notify_changed(*control);
			return true;

		case ControlKind::slider:
		{
			if (control->valueHit.contains(point))
			{
				if (const auto activate = activate_) activate(*control);
				return true;
			}
			dragging_ = true;
			dragValue_ = control->value;
			const int value = slider_value_at(*control, point.x);
			if (value != control->value)
			{
				control->value = value;
				notify_changed(*control);
			}
			return true;
		}

		case ControlKind::custom:
			dragging_ = control->mouse && control->mouse(ui::MouseMessage::leftButtonDown, control->bounds, point);
			if (!dragging_) pressedId_ = 0;
			return dragging_;

		case ControlKind::text:
			if (control->valueHit.contains(point))
			{
				// The button ending the field: its own action, which may rebuild the panel.
				const auto pressed = control->pressed;
				if (invalidate_) invalidate_();
				if (pressed) pressed();
				return true;
			}
			[[fallthrough]];
		case ControlKind::choice:
		case ControlKind::folder:
		case ControlKind::button:
		case ControlKind::link:
		{
			const auto activate = activate_;
			const auto invalidate = invalidate_;
			if (invalidate) invalidate();
			if (activate) activate(*control);
			return true;
		}

		default: return false;
		}
	}

	bool ControlPanel::mouse_up(const app::pointi point)
	{
		const bool wasDragging = dragging_ || pressedId_ != 0;
		const auto id = std::exchange(pressedId_, 0);
		const bool captured = dragging_;
		dragging_ = false;
		if (auto* control = find(id); captured && control && control->kind == ControlKind::custom && control->mouse)
			control->mouse(ui::MouseMessage::leftButtonUp, control->bounds, point);
		if (invalidate_) invalidate_();
		return wasDragging;
	}

	bool ControlPanel::cancel_drag()
	{
		if (!dragging_) return false;
		const auto id = std::exchange(pressedId_, 0);
		dragging_ = false;
		if (auto* control = find(id))
		{
			if (control->kind == ControlKind::custom && control->mouse)
				control->mouse(ui::MouseMessage::leave, control->bounds, {});
			else if (control->value != dragValue_)
			{
				control->value = dragValue_;
				notify_changed(*control);
			}
		}
		if (invalidate_) invalidate_();
		return true;
	}

	bool ControlPanel::double_click(const app::pointi point)
	{
		auto* control = control_at(point);
		if (!control || control->kind != ControlKind::custom || !control->mouse) return false;
		return control->mouse(ui::MouseMessage::leftButtonDoubleClick, control->bounds, point);
	}

	void ControlPanel::mouse_leave()
	{
		if (!hotId_) return;
		hotId_ = 0;
		if (invalidate_) invalidate_();
	}

	void ControlPanel::set_checked(const int id, const bool checked)
	{
		if (auto* control = find(id))
		{
			control->checked = checked;
			if (checked) apply_radio(*control);
		}
	}

	void ControlPanel::set_value(const int id, const int value)
	{
		if (auto* control = find(id))
			control->value = std::clamp(value, control->minimum, (std::max)(control->minimum, control->maximum));
	}

	void ControlPanel::set_enabled(const int id, const bool enabled)
	{
		if (auto* control = find(id)) control->enabled = enabled;
		if (!enabled)
		{
			if (focusedId_ == id) focusedId_ = 0;
			if (hotId_ == id) hotId_ = 0;
			if (pressedId_ == id)
			{
				pressedId_ = 0;
				dragging_ = false;
			}
		}
	}

	void ControlPanel::set_visible(const int id, const bool visible)
	{
		auto* control = find(id);
		if (!control || control->visible == visible) return;
		control->visible = visible;
		if (visible) return;
		// A hidden control keeps none of the keyboard, the pointer or a drag.
		if (focusedId_ == id) focusedId_ = 0;
		if (hotId_ == id) hotId_ = 0;
		if (pressedId_ == id)
		{
			pressedId_ = 0;
			dragging_ = false;
		}
	}

	void ControlPanel::set_text(const int id, std::wstring text)
	{
		if (auto* control = find(id)) control->text = std::move(text);
	}
}
