// ImageWalker by Zac Walker
// Which of a folder's files ImageWalker shows as Diffractor does, and the tunes it renders: the tune the canvas shows is
// scanned once for how long it lasts, through lib64's host library, and every stream the player opens of it shares one
// render, so the stream ends where the tune does and what the panel shows is what is heard.

#include "Retro.h"
#include "DesktopServices.h"
#include "Paths.h"

#include <lib64/media.h>
#include <lib64/sid.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

namespace iw::retro
{
	namespace
	{
		// A .sid file holds at most 64K of C64 memory and its header.
		constexpr size_t maximumSidBytes = 128 * 1024;
		// How many tracker renders of the tune shown are kept track of: the player's, and a probe's or two beside it.
		constexpr size_t trackedRenders = 4;

		constexpr std::array commodoreExtensions{L".d64", L".d71", L".d81", L".t64", L".crt", L".prg", L".p00"};

		// A tune's render as the player reads it: lib64's samples, one channel at its rate.
		class SidAudio final : public media::RenderedAudio<std::int16_t>
		{
		public:
			explicit SidAudio(std::shared_ptr<lib64::host::sid_tune_render> render) : render_(std::move(render)) {}

			bool load() override { return render_->load(); }
			int sample_rate() const override { return lib64::host::sid_sample_rate; }
			int channels() const override { return 1; }
			std::uint64_t sample_count() const override { return render_->sample_count(); }
			size_t read(const std::uint64_t first, std::int16_t* out, const size_t count) override
			{
				return render_->read(first, out, count);
			}
			::core::file_path path() const override { return render_->path(); }

		private:
			const std::shared_ptr<lib64::host::sid_tune_render> render_;
		};

		// The tune the canvas shows: which, the SID render every stream of it shares once a scan has said how long it
		// lasts, and the tracker renders made of it.
		struct Shown
		{
			std::filesystem::path path;
			int song{};
			std::shared_ptr<lib64::host::sid_tune_render> sid;
			bool scanning{};
			std::vector<std::weak_ptr<media::TrackerRender>> trackers;
		};

		std::mutex shownMutex;
		std::condition_variable shownChanged;
		Shown shown;
		// Rises as the tune shown changes, so a scan for one no longer shown stops.
		std::atomic<std::uint64_t> shownGeneration{};

		::platform::file_ptr sid_stream(const std::shared_ptr<lib64::host::sid_tune_render>& render)
		{
			return media::open_rendered_stream(std::make_shared<SidAudio>(render));
		}

		::platform::file_ptr shown_sid_stream(const std::filesystem::path& path, const std::stop_token& stop)
		{
			std::unique_lock lock(shownMutex);
			const auto generation = shownGeneration.load();
			const auto current = [&]
			{
				return shownGeneration.load() == generation && paths::equal(shown.path, path);
			};
			// Another stream of the tune is being opened, and the scan it runs is this one's too.
			while (current() && !shown.sid && shown.scanning && !stop.stop_requested())
				shownChanged.wait_for(lock, std::chrono::milliseconds(20));
			if (stop.stop_requested()) return {};
			if (current() && shown.sid) return sid_stream(shown.sid);
			// The canvas has moved on while this waited: the stream is the span every tune is given.
			if (!current())
				return sid_stream(std::make_shared<lib64::host::sid_tune_render>(desktop::file_path(path), 0,
				                                                                 lib64::host::sid_tune_seconds));
			shown.scanning = true;
			const auto song = shown.song;
			lock.unlock();

			const auto file = desktop::file_path(path);
			const auto length = lib64::host::find_sid_tune_length(file, song, [&]
			{ return stop.stop_requested() || shownGeneration.load() != generation; });
			auto render = std::make_shared<lib64::host::sid_tune_render>(file, song,
			                                                             lib64::host::sid_heard_seconds(length));
			render->set_length(length);

			lock.lock();
			if (current()) shown.scanning = false;
			const bool kept = current() && !stop.stop_requested();
			if (kept) shown.sid = render;
			lock.unlock();
			shownChanged.notify_all();
			return kept ? sid_stream(render) : ::platform::file_ptr{};
		}

		// "1987 System 3": a release field usually leads with its year.
		int release_year(const std::string_view released)
		{
			if (released.size() < 4 ||
			    !std::all_of(released.begin(), released.begin() + 4, [](const char c) { return c >= '0' && c <= '9'; }))
				return 0;
			const int year = (released[0] - '0') * 1000 + (released[1] - '0') * 100 + (released[2] - '0') * 10 +
			                 (released[3] - '0');
			return year >= 1980 && year < 2100 ? year : 0;
		}
	}

	bool is_sid(const std::filesystem::path& path)
	{
		return paths::lowercase_extension(path) == L".sid";
	}

	bool is_tracker(const std::filesystem::path& path)
	{
		return media::is_tracker_extension(paths::lowercase_extension(path));
	}

	bool is_commodore(const std::filesystem::path& path)
	{
		return std::ranges::find(commodoreExtensions, paths::lowercase_extension(path)) != commodoreExtensions.end();
	}

	bool is_rendered(const std::filesystem::path& path)
	{
		return is_sid(path) || is_tracker(path);
	}

	Preview preview_of(const std::filesystem::path& path, const files::ItemKind kind)
	{
		switch (kind)
		{
		case files::ItemKind::audio:
			return is_sid(path) ? Preview::sid : is_tracker(path) ? Preview::tracker : Preview::none;
		case files::ItemKind::document:
		case files::ItemKind::other: return is_commodore(path) ? Preview::commodore : Preview::document;
		default: return Preview::none;
		}
	}

	void show_tune(const std::filesystem::path& path, const int song)
	{
		{
			std::scoped_lock lock(shownMutex);
			if (paths::equal(shown.path, path) && shown.song == song) return;
			++shownGeneration;
			shown = {};
			shown.path = path;
			shown.song = song;
		}
		shownChanged.notify_all();
	}

	void forget_tune()
	{
		{
			std::scoped_lock lock(shownMutex);
			++shownGeneration;
			shown = {};
		}
		shownChanged.notify_all();
	}

	int shown_song(const std::filesystem::path& path)
	{
		std::scoped_lock lock(shownMutex);
		return paths::equal(shown.path, path) ? shown.song : 0;
	}

	std::shared_ptr<lib64::host::sid_tune_render> playing_sid(const std::filesystem::path& path)
	{
		std::scoped_lock lock(shownMutex);
		return paths::equal(shown.path, path) ? shown.sid : nullptr;
	}

	std::shared_ptr<media::TrackerRender> playing_tracker(const std::filesystem::path& path)
	{
		std::scoped_lock lock(shownMutex);
		if (!paths::equal(shown.path, path)) return {};
		// The one the player reads has rendered furthest: a probe reads only the stream's start, and goes.
		std::shared_ptr<media::TrackerRender> playing;
		for (const auto& weak : shown.trackers)
			if (auto render = weak.lock(); render && (!playing || render->revision() > playing->revision()))
				playing = std::move(render);
		return playing;
	}

	::platform::file_ptr rendered_stream(const std::filesystem::path& path, const std::stop_token& stop)
	{
		if (is_sid(path))
		{
			bool isShown = false;
			{
				std::scoped_lock lock(shownMutex);
				isShown = paths::equal(shown.path, path);
			}
			if (isShown) return shown_sid_stream(path, stop);
			return sid_stream(std::make_shared<lib64::host::sid_tune_render>(desktop::file_path(path), 0,
			                                                                 lib64::host::sid_tune_seconds));
		}
		if (is_tracker(path))
		{
			auto render = std::make_shared<media::TrackerRender>(path);
			{
				std::scoped_lock lock(shownMutex);
				if (paths::equal(shown.path, path))
				{
					std::erase_if(shown.trackers, [](const auto& weak) { return weak.expired(); });
					if (shown.trackers.size() >= trackedRenders) shown.trackers.erase(shown.trackers.begin());
					shown.trackers.push_back(render);
				}
			}
			return media::open_rendered_stream(std::move(render));
		}
		return {};
	}

	void describe(const std::filesystem::path& path, files::Metadata& metadata)
	{
		if (is_sid(path))
		{
			const auto bytes = ::platform::blob_head_from_file(desktop::file_path(path), maximumSidBytes);
			const auto tune = lib64::read_sid_tune({bytes.data(), bytes.size()});
			if (!tune) return;
			const auto texts = lib64::host::read_sid_header_texts(bytes);
			if (!texts.title.empty()) metadata.title = desktop::wide(texts.title);
			if (!texts.author.empty()) metadata.artist = desktop::wide(texts.author);
			if (const auto year = release_year(texts.released)) metadata.year = year;
			metadata.codec = desktop::wide(lib64::host::sid_chip_name(tune->chip_8580));
			return;
		}
		if (is_tracker(path))
		{
			media::TrackerRender render(path);
			if (!render.load()) return;
			const auto details = render.details();
			if (!details) return;
			if (!details->title.empty()) metadata.title = desktop::wide(details->title);
			if (!details->artist.empty()) metadata.artist = desktop::wide(details->artist);
			if (!details->type.empty()) metadata.codec = desktop::wide(details->type);
		}
	}
}
