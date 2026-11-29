// ImageWalker by Zac Walker
// A serial executor for each queue, made when first asked, dropping what is left when the application closes.

#include "Work.h"

#include <array>
#include <chrono>
#include <future>
#include <mutex>
#include <string_view>
#include <utility>

namespace iw::work
{
	namespace
	{
		constexpr std::array<std::string_view, 7> queueNames{"image work",  "thumbnail work", "metadata work",
		                                                     "folder work", "shell work",     "task work",
		                                                     "tools work"};

		struct Queues
		{
			std::mutex mutex;
			std::array<::platform::serial_executor_ptr, queueNames.size()> serial;
			bool shutDown{};

			~Queues()
			{
				for (const auto& executor : serial)
					if (executor) executor->stop(::platform::pending_work::drop);
			}
		};

		Queues& queues()
		{
			static Queues all;
			return all;
		}

		std::stop_source& exit_request()
		{
			static std::stop_source source;
			return source;
		}
	}

	bool queue(const Queue queue, std::function<void()> work)
	{
		if (!work) return false;
		auto& all = queues();
		const std::scoped_lock lock(all.mutex);
		if (all.shutDown) return false;
		const auto index = static_cast<size_t>(queue);
		auto& serial = all.serial[index];
		// COM's multithreaded apartment on Windows, for the codecs and the shell; SDL's thread state on Linux.
		if (!serial) serial = ::platform::create_serial_executor(queueNames[index], ::platform::thread_purpose::worker);
		return serial && serial->post(std::move(work));
	}

	::platform::executor executor(const Queue queue)
	{
		return {[queue](std::function<void()> work) { return work::queue(queue, std::move(work)); },
		        [](std::function<void()> work) { return ::platform::run_ui(std::move(work)); }};
	}

	std::stop_token exit_token()
	{
		return exit_request().get_token();
	}

	void shutdown()
	{
		exit_request().request_stop();
		decltype(Queues::serial) stopping;
		{
			auto& all = queues();
			const std::scoped_lock lock(all.mutex);
			all.shutDown = true;
			stopping.swap(all.serial);
		}
		// Each joins the item it is running and drops what waits behind it. An item that asks for a queue meanwhile is
		// refused.
		for (const auto& serial : stopping)
			if (serial) serial->stop(::platform::pending_work::drop);
	}

	bool run_waiting(std::function<bool()> work)
	{
		auto completion = std::make_shared<std::promise<bool>>();
		auto result = completion->get_future();
		const bool taken = ::platform::run_async([work = std::move(work), completion]() mutable
		{
			try
			{
				completion->set_value(work ? work() : false);
			}
			catch (...)
			{
				completion->set_value(false);
			}
		});
		if (!taken) return false;
		while (result.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready)
			::platform::pump_ui_tasks(std::chrono::milliseconds(10));
		return result.get();
	}
}
