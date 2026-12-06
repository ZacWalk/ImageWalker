// ImageWalker by Zac Walker
// Takes the window's own pixels, which libdesktop captures on every system, as a PNG: the timed screenshot
// --screenshot saves.

#include "Screenshot.h"
#include "DesktopServices.h"
#include "DiagnosticLog.h"
#include "Paths.h"

#include <libfiles/encode.h>

#include <chrono>
#include <cstdint>
#include <format>
#include <utility>
#include <vector>

namespace iw::capture
{
	namespace
	{
		void report(const std::wstring_view text, const std::filesystem::path& output)
		{
			diagnostics::write(
				std::format(L"ImageWalker screenshot: {}{}{}\n", text, output.empty() ? L"" : L" ", output.wstring()));
		}

		// The window as it is drawn, as a PNG file's bytes; empty where it cannot be captured.
		std::vector<std::uint8_t> window_png(const ::ui::frame& frame)
		{
			const auto surface = ::platform::capture_window_surface(frame.handle());
			if (!surface) return {};
			const auto size = surface->dimensions();
			if (size.cx <= 0 || size.cy <= 0 || static_cast<std::uint64_t>(size.cx) * size.cy > 40'000'000) return {};
			static_assert(std::to_underlying(::core::pixel_format::bgra8) ==
			              std::to_underlying(libfiles::pixel_format::bgra8));
			static_assert(std::to_underlying(::core::pixel_format::bgrx8) ==
			              std::to_underlying(libfiles::pixel_format::bgrx8));
			auto view = ::core::view_as<libfiles::image_view>(surface->view());
			// A window is opaque: its picture is kept as colour alone, with no alpha channel.
			if (view.format == libfiles::pixel_format::bgra8) view.format = libfiles::pixel_format::bgrx8;
			auto png = libfiles::encode_png(view, {});
			return png ? std::move(png->data) : std::vector<std::uint8_t>{};
		}

		bool save(const ::ui::frame& frame, const std::filesystem::path& output)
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
		Request request;
		bool attempted{};
		bool saved{};
		::platform::work_queue queue{"screenshot timer"};
		::platform::worker_ptr strand;
		// Declared last, so it goes first.
		::platform::ui_scope scope;
	};

	Timer::Timer(const Request& request) : impl_(std::make_unique<Impl>())
	{
		impl_->request = request;
	}

	Timer::~Timer() = default;

	bool Timer::start(const ::ui::window_frame& frame)
	{
		auto& d = *impl_;
		if (!d.request.enabled) return true;
		if (&frame == &::ui::no_frame()) return false;
		if (!d.strand)
		{
			::platform::strand_options options;
			options.name = "screenshot timer";
			options.priority = ::platform::task_priority::background;
			d.strand = ::platform::start_strand({&d.queue}, std::move(options));
		}
		if (!d.strand) return false;
		// Ten seconds - unless the timer is let go first - then the window, found by its id where it is still there, is
		// saved and closed on the UI thread.
		auto capture = d.scope.guard([&d, window = frame.id()]
		{
			auto* const target = ::ui::find_window_frame(window);
			if (!target) return;
			d.attempted = true;
			d.saved = save(*target, d.request.output);
			report(d.saved ? L"saved:" : L"could not capture or write a new PNG:", d.request.output);
			target->close();
		});
		return d.queue.replace_after(std::chrono::seconds(10),
		                             [capture = std::move(capture)] { ::platform::run_ui(capture); });
	}

	int Timer::result(const int code) const
	{
		const auto& d = *impl_;
		if (!d.request.enabled || code != 0 || d.saved) return code;
		if (!d.attempted) report(L"the window closed before a screenshot was saved.");
		return 1;
	}
}
