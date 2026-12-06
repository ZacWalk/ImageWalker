// ImageWalker by Zac Walker
// The background queues work runs on, each a serial executor taking its items one at a time in the order they came, and
// the token a long item polls so a closed application need not wait for the rest of its batch.

#pragma once

#include <libdesktop/platform.h>

#include <functional>
#include <stop_token>

namespace iw::work
{
	// Items sharing a queue never run at once. task is for batch work minutes long, which must not sit in front of a
	// folder scan, and tools for the search of the tools' folders, which must not sit in front of the folder tree's
	// listings.
	enum class Queue
	{
		image,
		thumbnail,
		metadata,
		folder,
		shell,
		task,
		tools,
		web
	};

	// Runs work on a queue's thread, started when first asked. Callable from any thread; false once shut down.
	bool queue(Queue queue, core::move_only_function<void()> work);

	// Where code that is handed an executor runs its work: in the background on a queue's thread, and in the
	// foreground on the UI thread.
	::platform::executor executor(Queue queue);

	// Requested when the window closes, before the queues are joined. A work item that loops over several things
	// polls it, so a closed application waits for one of them rather than the whole batch.
	std::stop_token exit_token();

	// Requests exit_token, then stops each queue's thread, dropping what is queued and joining the item running.
	void shutdown();

	// Runs work on a worker and waits for it on the UI thread, running the tasks queued for the UI meanwhile so the
	// window keeps painting: the work's answer, or false where it threw or no worker took it.
	bool run_waiting(std::function<bool()> work);
}
