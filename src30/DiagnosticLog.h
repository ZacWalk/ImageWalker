// ImageWalker by Zac Walker
// ImageWalker's diagnostics: lines in libdesktop's log of the run, which it keeps beside the executable with the last
// run's as .previous.log, and on an attached console.

#pragma once

#include <string_view>

namespace iw::diagnostics
{
	// Writes text to the run's log, a line of the log for each of its lines, and to an attached console: stdout, or
	// stderr while an agent session keeps stdout for its protocol.
	void write(std::wstring_view text);
	void console_to_stderr(bool stderrOnly);
}
