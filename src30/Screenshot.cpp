// ImageWalker by Zac Walker
// Takes the window's own pixels, which libdesktop captures on every system, as a PNG: the timed screenshot
// --screenshot saves.

#include "Screenshot.h"
#include "DesktopServices.h"
#include "DiagnosticLog.h"
#include "Paths.h"

#include <libfiles/encode.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <vector>

namespace iw::capture
{
	namespace
	{
		void report(const std::wstring_view text, const std::filesystem::path& output)
		{
			diagnostics::write(std::format(L"ImageWalker screenshot: {}{}{}\n", text, output.empty() ? L"" : L" ",
			                               output.wstring()));
		}

		// The window as it is drawn, as a PNG file's bytes; empty where it cannot be captured.
		std::vector<std::uint8_t> window_png(const ::ui::frame_ptr& frame)
		{
			const auto surface = frame ? ::platform::capture_window_surface(frame->handle()) : nullptr;
			if (!surface) return {};
			const auto size = surface->dimensions();
			if (size.cx <= 0 || size.cy <= 0 || static_cast<std::uint64_t>(size.cx) * size.cy > 40'000'000) return {};
			auto view = ::core::view_as<libfiles::image_view>(surface->view());
			// A window is opaque: its picture is kept as colour alone, with no alpha channel.
			if (view.format == libfiles::pixel_format::bgra8) view.format = libfiles::pixel_format::bgrx8;
			auto png = libfiles::encode_png(view, {});
			return png ? std::move(png->data) : std::vector<std::uint8_t>{};
		}

		bool save(const ::ui::frame_ptr& frame, const std::filesystem::path& output)
		{
			const auto png = window_png(frame);
			if (png.empty()) return false;
			const auto saved = ::platform::write_file_atomically(desktop::file_path(output), png,
			                                                     ::platform::atomic_commit::no_replace);
			if (!saved) ::core::log("screenshot", saved.error_message);
			return saved.success();
		}
	}

	Request command_line()
	{
		const auto arguments = ::platform::command_line_arguments();
		if (arguments.size() < 2 || arguments[1] != "--screenshot") return {};
		Request request;
		request.enabled = true;
		if ((arguments.size() != 3 && arguments.size() != 4) || arguments[2].empty()) return request;
		std::error_code error;
		const auto output = std::filesystem::absolute(desktop::path_from_utf8(arguments[2]), error);
		if (error || paths::lowercase_extension(output) != L".png") return request;
		if (arguments.size() == 4)
		{
			if (arguments[3].empty()) return request;
			request.input = std::filesystem::absolute(desktop::path_from_utf8(arguments[3]), error);
			if (error || (!std::filesystem::is_directory(request.input, error) &&
			              !std::filesystem::is_regular_file(request.input, error)))
				return request;
		}
		request.output = output;
		return request;
	}

	void report(const std::wstring_view text)
	{
		report(text, {});
	}

	void report_usage()
	{
		report(L"usage: --screenshot <new PNG file> [existing folder or image]");
	}

	struct Timer::Impl
	{
		struct State
		{
			std::atomic<bool> attempted{};
			std::atomic<bool> saved{};
		};

		Request request;
		std::shared_ptr<State> state = std::make_shared<State>();
		::platform::worker_thread_ptr waiter;
	};

	Timer::Timer(const Request& request) : impl_(std::make_unique<Impl>())
	{
		impl_->request = request;
	}

	Timer::~Timer() = default;

	bool Timer::start(const ::ui::window_frame_ptr& frame)
	{
		auto& d = *impl_;
		if (!d.request.enabled) return true;
		if (!frame) return false;
		// Ten seconds - unless the timer is let go first - then the window is saved and closed on the UI thread.
		auto countdown =
			[state = d.state, output = d.request.output, window = std::weak_ptr<::ui::window_frame>(frame)](auto& self)
		{
			self.wait(std::chrono::seconds(10));
			if (self.stopping()) return;
			::platform::run_ui([state, output, window]
			{
				const auto frame = window.lock();
				if (!frame) return;
				state->attempted = true;
				state->saved = save(frame, output);
				report(state->saved ? L"saved:" : L"could not capture or write a new PNG:", output);
				frame->close();
			});
		};
		d.waiter = ::platform::start_thread("screenshot timer", std::move(countdown));
		return d.waiter != nullptr;
	}

	int Timer::result(const int code) const
	{
		const auto& d = *impl_;
		if (!d.request.enabled || code != 0 || d.state->saved) return code;
		if (!d.state->attempted) report(L"the window closed before a screenshot was saved.");
		return 1;
	}
}
