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
		constexpr std::array<std::string_view, 8> queueNames{"image work",  "thumbnail work", "metadata work",
		                                                     "folder work", "shell work",     "task work",
		                                                     "tools work",  "web work"};

		struct Queues
		{
			std::mutex mutex;
			std::array<std::unique_ptr<::platform::work_queue>, queueNames.size()> workQueues;
			std::array<::platform::worker_ptr, queueNames.size()> strands;
			bool shutDown{};

			~Queues()
			{
				for (const auto& strand : strands)
					if (strand) strand->stop();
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

		::platform::task_priority queue_priority(const Queue q) noexcept
		{
			switch (q)
			{
			case Queue::image: return ::platform::task_priority::interactive;
			case Queue::thumbnail:
			case Queue::metadata:
			case Queue::folder:
			case Queue::shell: return ::platform::task_priority::normal;
			case Queue::task:
			case Queue::tools:
			case Queue::web: return ::platform::task_priority::background;
			}
			return ::platform::task_priority::normal;
		}
	}

	bool queue(const Queue queue, core::move_only_function<void()> work)
	{
		if (!work) return false;
		auto& all = queues();
		const std::scoped_lock lock(all.mutex);
		if (all.shutDown) return false;
		const auto index = static_cast<size_t>(queue);
		auto& wq = all.workQueues[index];
		auto& strand = all.strands[index];
		if (!wq)
		{
			wq = std::make_unique<::platform::work_queue>(std::string(queueNames[index]));
			::platform::strand_options opts;
			opts.name = std::string(queueNames[index]);
			opts.priority = queue_priority(queue);
			opts.purpose = (queue == Queue::shell) ? ::platform::thread_purpose::shell
			                                       : ::platform::thread_purpose::worker;
			strand = ::platform::start_strand({wq.get()}, std::move(opts));
		}
		return strand && wq->post(std::move(work));
	}

	::platform::executor executor(const Queue queue)
	{
		return {[queue](core::move_only_function<void()> work) { return work::queue(queue, std::move(work)); },
		        [](core::move_only_function<void()> work) { return ::platform::run_ui(std::move(work)); }};
	}

	std::stop_token exit_token()
	{
		return exit_request().get_token();
	}

	void shutdown()
	{
		exit_request().request_stop();
		decltype(Queues::strands) stopping;
		{
			auto& all = queues();
			const std::scoped_lock lock(all.mutex);
			all.shutDown = true;
			stopping.swap(all.strands);
		}
		for (const auto& strand : stopping)
			if (strand) strand->stop();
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
