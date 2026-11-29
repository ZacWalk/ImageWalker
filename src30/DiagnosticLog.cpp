// ImageWalker by Zac Walker
// Writes ImageWalker's diagnostics to libdesktop's log of the run and to an attached console.

#include "DiagnosticLog.h"
#include "DesktopServices.h"

#include <atomic>
#include <cstdio>
#include <string>

namespace iw::diagnostics
{
	namespace
	{
		std::atomic_bool consoleToStderr{};
	}

	void console_to_stderr(const bool stderrOnly)
	{
		consoleToStderr = stderrOnly;
	}

	void write(const std::wstring_view text)
	{
		auto value = desktop::utf8(text);
		while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) value.pop_back();
		for (size_t start = 0;;)
		{
			const auto end = value.find('\n', start);
			auto line = std::string_view(value).substr(start, end == std::string::npos ? std::string::npos : end - start);
			if (line.ends_with('\r')) line.remove_suffix(1);
			::core::log("imagewalker", line);
			if (end == std::string::npos) break;
			start = end + 1;
		}
		value.push_back('\n');
		if (consoleToStderr) std::fputs(value.c_str(), stderr);
		else ::platform::write_stdout(value);
	}
}
