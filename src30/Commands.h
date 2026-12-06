// ImageWalker by Zac Walker
// The window's commands: each a libdesktop command - shown in the menu, on a bar, and run by an agent by its id - with
// how its state is worked out now. libdesktop's command keeps its state, which its update brings up to date as a menu
// shows it, a bar snapshots it or it runs, and refresh whenever the window asks.

#pragma once

#include "Icons.h"

#include <libdesktop/ui.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace iw
{
	// Every member has its default, so a command is made naming only the members it sets.
	struct CommandSpec
	{
		// How an agent names it, and the libdesktop command's id: open_folder, convert, view_details.
		std::string id{};
		// Its name in a menu, & marking its mnemonic.
		std::string text{};
		icon_index icon{icon_index::none};
		// What its bubble says on a bar; its name, without the mnemonic, where empty.
		std::string tooltip{};
		// What a bar shows beside its icon: nothing for an icon alone.
		std::string barText{};
		// Paints the toolbar button with the accent fill so it stands out.
		bool highlight{};
		std::vector<::platform::keyboard_accelerator_t> keys{};
		std::function<void()> invoke{};
		std::function<bool()> enabled{};
		std::function<bool()> checked{};
		// What the bar shows now, where it changes: "By name".
		std::function<std::string()> label{};
		// What its row and button are called now, where that changes: the zoom, "38%".
		std::function<std::string()> name{};
		// What its bubble says now, where that changes: the available update version.
		std::function<std::string()> tooltipOf{};
		// What its icon is now, where that changes: an arrow turned to the screen it shows on.
		std::function<icon_index()> iconOf{};
		// Why it is dimmed now, which its bubble says.
		std::function<std::string()> blocked{};
		// A menu it drops down, as a bar button or a menu row.
		std::function<std::vector<::ui::command_ptr>()> menu{};
		// Whether it is offered now at all.
		std::function<bool()> visible{};
	};

	class Command
	{
	public:
		explicit Command(CommandSpec spec);

		const std::string& id() const { return spec_.id; }
		const ::ui::command_ptr& command() const { return command_; }
		const CommandSpec& spec() const { return spec_; }
		// Brings the libdesktop command's state up to date: whether it can run, is checked, is shown, and what it says.
		void refresh() const;
		bool enabled() const { return command_->enable; }

	private:
		CommandSpec spec_;
		::ui::command_ptr command_;
	};

	using CommandPtr = std::shared_ptr<Command>;

	CommandPtr make_command(CommandSpec spec);

	// A key with the modifiers held, as an accelerator.
	::platform::keyboard_accelerator_t accelerator(::platform::key key, bool control = false, bool shift = false,
	                                               bool alt = false);

	// A menu's rows: its commands' libdesktop commands, a null command for a separator.
	std::vector<::ui::command_ptr> menu_rows(const std::vector<CommandPtr>& commands);
	// A submenu: a row named text that opens rows.
	::ui::command_ptr submenu(std::string text, std::function<std::vector<::ui::command_ptr>()> rows,
	                          icon_index icon = icon_index::none);
	// A row of buttons side by side, each its name under its icon, as a menu shows Cut, Copy and Paste; the row is
	// named text for whoever reads the menu rather than sees it.
	::ui::command_ptr button_row(std::string text, std::vector<::ui::command_ptr> buttons);
	// A heading over the rows that follow it in a menu: shown, not chosen.
	::ui::command_ptr menu_heading(std::string text);

	// The name a menu row shows, without its & marker: "&Open folder..." is "Open folder...".
	std::string without_mnemonic(std::string_view text);
}
