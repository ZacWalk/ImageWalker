// ImageWalker by Zac Walker
// The timed screenshot --screenshot takes: the window's own pixels, which libdesktop captures on every system, saved as
// a PNG.

#pragma once

#include <libdesktop/ui.h>

#include <filesystem>
#include <memory>
#include <string_view>

namespace iw::capture
{
	struct Request
	{
		bool enabled{};
		std::filesystem::path output;
		std::filesystem::path input;
	};

	// What the command line asks for - --screenshot <new PNG file> [existing folder or image] - enabled without an
	// output when its arguments are wrong.
	Request command_line();
	void report(std::wstring_view text);
	void report_usage();

	// Ten seconds after it starts, saves the window as a new PNG and closes the window.
	class Timer
	{
	public:
		explicit Timer(const Request& request);
		~Timer();
		Timer(const Timer&) = delete;
		Timer& operator=(const Timer&) = delete;

		// The window's frame, found by its id when the time comes; the timer starts nothing for no_frame().
		bool start(const ::ui::window_frame& frame);
		// The process's exit code: a failure when a screenshot was asked for and not saved.
		int result(int code) const;

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};
}
