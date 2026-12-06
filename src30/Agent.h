// ImageWalker by Zac Walker
// ImageWalker 3.0's agent session, served by libdesktop's agent host (libdesktop/ui/agent.h, as Diffractor's is): what
// the host asks of the window - its commands and what each needs of the session, what it shows, what keeps it busy,
// and the parts it draws itself, which the host lists among the controls a session works - and ImageWalker's own tools
// beside the host's: navigate, select, task_state and task_set.

#pragma once

#include "Commands.h"

#include <libdesktop/ui/agent.h>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace iw
{
	class MainWindow;

	// What a command needs of a session beyond reading, and why: changing files or the clipboard needs write, opening
	// another program or a folder on the desktop needs launch, and Exit, which would end the session, is not run.
	::ui::agent_command agent_command_of(const CommandPtr& command);

	class Agent final : public ::ui::agent_app
	{
	public:
		// The application's window, which the application keeps, declared before the agent so it outlives it: null
		// until init makes it, and again once it has gone.
		explicit Agent(const std::unique_ptr<MainWindow>& window) : window_(window) {}

		// The settings folder the session keeps to itself, which status names; the user's own where empty.
		void profile(std::filesystem::path folder) { profile_ = std::move(folder); }
		// ImageWalker's own tools, beside the host's.
		void add_tools(::ui::agent_host& host);

		::core::mcp::server_info agent_info() override;
		::ui::window_frame& agent_window() override;
		::ui::frame_host* agent_window_host() override;
		std::vector<std::pair<std::string, std::string>> agent_help() override;
		std::vector<::ui::agent_command> agent_commands() override;
		std::vector<std::string> agent_busy() override;
		void agent_update() override;
		std::string agent_status(::core::json::writer& json) override;
		void agent_window_status(::core::json::writer& json) override;
		std::string agent_view(::core::json::writer& json, size_t listed) override;
		void agent_targets(::ui::agent_walk& walk) override;

	private:
		// The view's name, as ui_state gives it: details, thumbnails or matrix.
		static std::string_view view_name(const MainWindow& window);
		// The task open, as task_state reads it; an error where there is none.
		::core::mcp::tool_result task_state(size_t offset = 0, size_t limit = 100) const;

		std::filesystem::path profile_;
		// The window the session drives, reached through its owner's member as each call needs it.
		const std::unique_ptr<MainWindow>& window_;
	};
}
