// ImageWalker by Zac Walker
// Makes the window's commands and keeps their state up to date.

#include "Commands.h"

#include <libdesktop/ui/elements.h>

namespace iw
{
	std::string without_mnemonic(const std::string_view text)
	{
		std::string result;
		result.reserve(text.size());
		for (size_t i = 0; i < text.size(); ++i)
		{
			if (text[i] == '&' && i + 1 < text.size())
			{
				if (text[i + 1] == '&')
				{
					result += '&';
					++i;
				}
				continue;
			}
			result += text[i];
		}
		return result;
	}

	Command::Command(CommandSpec spec) : spec_(std::move(spec)), command_(std::make_shared<::ui::command>())
	{
		command_->id = spec_.id;
		command_->text = spec_.text;
		command_->icon = spec_.icon;
		command_->toolbar_text = spec_.barText;
		command_->tooltip_text = spec_.tooltip.empty() ? without_mnemonic(spec_.text) : spec_.tooltip;
		command_->highlight = spec_.highlight;
		command_->accelerators = spec_.keys;
		command_->invoke = spec_.invoke;
		command_->checkable = static_cast<bool>(spec_.checked);
		command_->text_can_change = spec_.label || spec_.name;
		command_->icon_can_change = static_cast<bool>(spec_.iconOf);
		if (spec_.menu) command_->menu = spec_.menu;
		// The hook keeps its own copies of what it asks, as a bar may hold the command after this has gone.
		command_->update = [enabled = spec_.enabled, checked = spec_.checked, visible = spec_.visible,
		                    label = spec_.label, name = spec_.name, tooltipOf = spec_.tooltipOf,
		                    blocked = spec_.blocked, iconOf = spec_.iconOf](::ui::command& command)
		{
			command.enable = !enabled || enabled();
			command.checked = checked && checked();
			command.visible = !visible || visible();
			if (label) command.toolbar_text = label();
			if (name) command.text = name();
			if (tooltipOf) command.tooltip_text = tooltipOf();
			if (iconOf) command.icon = iconOf();
			command.disabled_reason = command.enable || !blocked ? std::string{} : blocked();
		};
		refresh();
	}

	void Command::refresh() const
	{
		::ui::update_command(*command_);
	}

	CommandPtr make_command(CommandSpec spec)
	{
		return std::make_shared<Command>(std::move(spec));
	}

	::platform::keyboard_accelerator_t accelerator(const ::platform::key key, const bool control, const bool shift,
	                                               const bool alt)
	{
		::platform::keyboard_accelerator_t result;
		result.key = key;
		if (control) result.key_state |= ::platform::keyboard_accelerator_t::primary;
		if (shift) result.key_state |= ::platform::keyboard_accelerator_t::shift;
		if (alt) result.key_state |= ::platform::keyboard_accelerator_t::alt;
		return result;
	}

	std::vector<::ui::command_ptr> menu_rows(const std::vector<CommandPtr>& commands)
	{
		std::vector<::ui::command_ptr> rows;
		rows.reserve(commands.size());
		for (const auto& command : commands)
		{
			if (!command)
			{
				rows.push_back(nullptr);
				continue;
			}
			command->refresh();
			if (command->command()->visible) rows.push_back(command->command());
		}
		return rows;
	}

	::ui::command_ptr submenu(std::string text, std::function<std::vector<::ui::command_ptr>()> rows,
	                          const icon_index icon)
	{
		auto result = std::make_shared<::ui::command>();
		result->text = std::move(text);
		result->icon = icon;
		result->menu = std::move(rows);
		return result;
	}

	::ui::command_ptr button_row(std::string text, std::vector<::ui::command_ptr> buttons)
	{
		auto result = std::make_shared<::ui::command>();
		result->text = std::move(text);
		std::erase(buttons, nullptr);
		result->buttons = std::move(buttons);
		return result;
	}

	::ui::command_ptr menu_heading(std::string text)
	{
		auto result = std::make_shared<::ui::command>();
		auto label = std::make_unique<::ui::text_element>(text, render::font_face::dialog,
		                                                  render::text_style::single_line, ::ui::element_options{});
		label->foreground_color(::ui::style::colors.menu_shortcut_text);
		result->text = std::move(text);
		result->content = std::move(label);
		return result;
	}
}
