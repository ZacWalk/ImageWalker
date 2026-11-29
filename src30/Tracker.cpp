// ImageWalker by Zac Walker
// Tracker modules rendered directly by libopenmpt, as Diffractor's av_tracker renders them: a few seconds of what was
// rendered kept so a read that goes back a little costs nothing, a seek placed at its sample exactly, and a snapshot of
// the patterns published for every hundredth of a second rendered.

#include "Tracker.h"
#include "DesktopServices.h"
#include "Paths.h"

#include "libopenmpt/libopenmpt_ext.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <sstream>

namespace iw::media
{
	namespace
	{
		constexpr size_t maximumModuleBytes = size_t{64} * 1024 * 1024;
		constexpr std::uint64_t cacheFrames = trackerSampleRate * 4;
		constexpr size_t snapshotFrames = trackerSampleRate / 100;
		// The most a seek plays unheard to reach the moment it asked for from the row libopenmpt placed it at: a row of
		// the slowest tempo lasts a few seconds.
		constexpr double maximumPlaceSeconds = 30.0;

		// The formats Diffractor plays as tracker modules, which libopenmpt reads.
		constexpr std::array trackerExtensions{L"669",  L"amf", L"ams", L"dbm",   L"digi", L"dmf",  L"dsm",
		                                       L"dtm",  L"far", L"gdm", L"ice",   L"imf",  L"it",   L"j2b",
		                                       L"m15",  L"mdl", L"med", L"mmcmp", L"mms",  L"mo3",  L"mod",
		                                       L"mptm", L"mt2", L"mtm", L"nst",   L"okt",  L"plm",  L"psm",
		                                       L"pt36", L"ptm", L"s3m", L"sfx",   L"sfx2", L"st26", L"stk",
		                                       L"stm",  L"stp", L"ult", L"umx",   L"wow",  L"xm",   L"xpk"};
	}

	class TrackerDecoder
	{
	public:
		std::ostringstream log;
		openmpt::module_ext module;
		openmpt::ext::interactive* interactive;

		explicit TrackerDecoder(const ::core::blob& bytes) :
			module(bytes.data(), bytes.size(), log,
		           {{"load.skip_plugins", "1"}, {"dither", "0"}, {"seek.sync_samples", "1"}, {"play.at_end", "stop"}}),
			interactive(static_cast<openmpt::ext::interactive*>(module.get_interface(openmpt::ext::interactive_id)))
		{
			module.set_repeat_count(0);
		}
	};

	bool is_tracker_extension(std::wstring_view extension)
	{
		if (!extension.empty() && extension.front() == L'.') extension.remove_prefix(1);
		return std::ranges::any_of(trackerExtensions, [extension](const wchar_t* candidate)
		{ return paths::iequals(extension, candidate); });
	}

	TrackerRender::TrackerRender(std::filesystem::path path) : path_(std::move(path))
	{
	}

	TrackerRender::~TrackerRender() = default;

	::core::file_path TrackerRender::path() const
	{
		return desktop::file_path(path_);
	}

	bool TrackerRender::load()
	{
		std::scoped_lock renderLock(renderMutex_);
		if (loaded_) return ok_;
		loaded_ = true;

		const auto bytes = ::platform::blob_head_from_file(desktop::file_path(path_), maximumModuleBytes);
		if (bytes.empty() || bytes.size() >= maximumModuleBytes)
		{
			::core::log(__FUNCTION__, "could not read the tracker module, or it exceeds 64 MiB");
			return false;
		}

		try
		{
			auto decoder = std::make_unique<TrackerDecoder>(bytes);
			auto& module = decoder->module;
			auto details = std::make_shared<TrackerDetails>();
			details->title = module.get_metadata("title");
			details->artist = module.get_metadata("artist");
			details->type = module.get_metadata("type_long");
			details->tracker = module.get_metadata("tracker");
			// The song message alone: "message" stands the sample and instrument names in for a module that has none.
			details->message = module.get_metadata("message_raw");
			details->duration = module.get_duration_seconds();
			details->channels = module.get_channel_names();
			details->samples = module.get_sample_names();
			details->instruments = module.get_instrument_names();
			details->patterns = module.get_num_patterns();
			details->orders = module.get_num_orders();
			for (int p = 0; p < details->patterns && details->cell.empty(); ++p)
				if (module.get_pattern_num_rows(p) > 0) details->cell = module.format_pattern_row_channel(p, 0, 0);

			if (!std::isfinite(details->duration) || details->duration <= 0 ||
			    details->duration * trackerSampleRate > (UINT32_MAX - 36) / (2 * sizeof(float)) ||
			    details->channels.empty() || !decoder->interactive)
			{
				::core::log(__FUNCTION__, "the tracker module has no finite playable timeline or channel interface");
				return false;
			}

			pcm_.resize(static_cast<size_t>(cacheFrames) * 2);
			decoder_ = std::move(decoder);
			{
				std::scoped_lock dataLock(dataMutex_);
				details_ = std::move(details);
			}
			ok_ = true;
			return true;
		}
		catch (const openmpt::exception& e)
		{
			::core::log(__FUNCTION__, std::format("could not load the tracker module: {}", e.what()));
			return false;
		}
	}

	std::uint64_t TrackerRender::sample_count() const
	{
		const auto d = details();
		return d ? static_cast<std::uint64_t>(std::ceil(d->duration * trackerSampleRate)) : 0;
	}

	std::shared_ptr<const TrackerDetails> TrackerRender::details() const
	{
		std::scoped_lock dataLock(dataMutex_);
		return details_;
	}

	void TrackerRender::mix(const TrackerMix& mix)
	{
		std::scoped_lock dataLock(dataMutex_);
		mix_ = mix;
	}

	TrackerMix TrackerRender::mix() const
	{
		std::scoped_lock dataLock(dataMutex_);
		return mix_;
	}

	size_t TrackerRender::read(const std::uint64_t first, float* out, const size_t count)
	{
		if (!load()) return 0;
		std::scoped_lock renderLock(renderMutex_);
		if (!ok_) return 0;
		const auto total = sample_count();
		if (first >= total || count == 0) return 0;
		const auto end = first + (std::min)(static_cast<std::uint64_t>(count), total - first);

		try
		{
			TrackerMix mix;
			{
				std::scoped_lock dataLock(dataMutex_);
				mix = mix_;
			}
			if (mix != appliedMix_)
			{
				for (int c = 0; c < decoder_->module.get_num_channels(); ++c)
					decoder_->interactive->set_channel_mute_status(c, mix.is_silent(c));
				appliedMix_ = std::move(mix);
				// What was rendered before is still to be heard as it was, but nothing of it is reused.
				cacheStart_ = nextSample_;
			}

			if (first < cacheStart_ || first > nextSample_)
			{
				place(first);
				cacheStart_ = nextSample_ = first;
				pattern_.reset();
				std::scoped_lock dataLock(dataMutex_);
				frames_.clear();
				++revision_;
			}

			size_t copied = 0;
			while (first + copied < end)
			{
				const auto at = first + copied;
				if (at < nextSample_)
				{
					const auto n = static_cast<size_t>((std::min)(nextSample_ - at, end - at));
					for (size_t i = 0; i < n; ++i)
						for (size_t c = 0; c < 2; ++c)
							out[(copied + i) * 2 + c] = pcm_[static_cast<size_t>((at + i) % cacheFrames) * 2 + c];
					copied += n;
					continue;
				}

				const auto wanted = static_cast<size_t>(
					(std::min)(static_cast<std::uint64_t>(snapshotFrames), end - at));
				const auto got = decoder_->module.read_interleaved_stereo(trackerSampleRate, wanted, out + copied * 2);
				if (got == 0) break;
				for (size_t i = 0; i < got; ++i)
					for (size_t c = 0; c < 2; ++c)
						pcm_[static_cast<size_t>((at + i) % cacheFrames) * 2 + c] = out[(copied + i) * 2 + c];
				nextSample_ += got;
				cacheStart_ = (std::max)(cacheStart_, nextSample_ > cacheFrames ? nextSample_ - cacheFrames : 0);
				publish(at, nextSample_);
				copied += got;
			}
			return copied;
		}
		catch (const openmpt::exception& e)
		{
			ok_ = false;
			::core::log(__FUNCTION__, std::format("tracker playback failed: {}", e.what()));
			return 0;
		}
	}

	void TrackerRender::place(const std::uint64_t first)
	{
		auto& module = decoder_->module;
		const auto target = static_cast<double>(first) / trackerSampleRate;

		// libopenmpt places a module at the start of a row: one at or before the moment is found, stepping further back
		// while the row found starts after it, and the module is played on from there to the moment unheard.
		auto back = 0.0;
		auto placed = module.set_position_seconds(target);
		while (placed > target && target - back > 0.0)
		{
			back = back > 0.0 ? back * 2.0 : 0.25;
			placed = module.set_position_seconds((std::max)(0.0, target - back));
		}

		auto skip = static_cast<std::uint64_t>(
			std::llround(std::clamp(target - placed, 0.0, maximumPlaceSeconds) * trackerSampleRate));
		std::vector<float> unheard(snapshotFrames * 2);
		while (skip > 0)
		{
			const auto got = module.read_interleaved_stereo(trackerSampleRate,
			                                                static_cast<size_t>(
																(std::min)(skip,
			                                                               static_cast<std::uint64_t>(snapshotFrames))),
			                                                unheard.data());
			if (got == 0) break;
			skip -= got;
		}
	}

	std::shared_ptr<const TrackerPattern> TrackerRender::formatted(const int index)
	{
		if (const auto found = formatted_.find(index); found != formatted_.end()) return found->second;

		auto& module = decoder_->module;
		if (index < 0 || index >= module.get_num_patterns()) return {};

		auto pattern = std::make_shared<TrackerPattern>();
		pattern->index = index;
		pattern->rows = module.get_pattern_num_rows(index);
		pattern->channels = module.get_num_channels();
		pattern->cells.reserve(static_cast<size_t>(pattern->rows) * static_cast<size_t>(pattern->channels));
		for (int r = 0; r < pattern->rows; ++r)
			for (int c = 0; c < pattern->channels; ++c)
				pattern->cells.push_back({module.format_pattern_row_channel(index, r, c),
				                          module.highlight_pattern_row_channel(index, r, c)});

		formatted_.emplace(index, pattern);
		return pattern;
	}

	void TrackerRender::publish(const std::uint64_t first, const std::uint64_t end)
	{
		auto& module = decoder_->module;
		const auto index = module.get_current_pattern();
		if (!pattern_ || pattern_->index != index)
		{
			pattern_ = formatted(index);
			// Only the pattern playing stays formatted.
			std::erase_if(formatted_, [this](const auto& entry) { return entry.second != pattern_; });
		}

		TrackerFrame frame;
		frame.order = module.get_current_order();
		frame.row = module.get_current_row();
		frame.speed = module.get_current_speed();
		frame.tempo = module.get_current_tempo2();
		frame.pattern = pattern_;
		frame.levels.reserve(static_cast<size_t>(module.get_num_channels()));
		for (int c = 0; c < module.get_num_channels(); ++c)
			frame.levels.push_back(module.get_current_channel_vu_mono(c));

		std::scoped_lock dataLock(dataMutex_);
		frames_.push_back({first, end, std::move(frame)});
		++revision_;
		// Only what played longer ago than the cache holds is let go.
		const auto oldest = nextSample_ > cacheFrames ? nextSample_ - cacheFrames : 0;
		while (!frames_.empty() && frames_.front().end < oldest) frames_.pop_front();
	}

	bool TrackerRender::frame_at(const double seconds, TrackerFrame& out) const
	{
		if (!std::isfinite(seconds) || seconds < 0) return false;
		const auto sample = static_cast<std::uint64_t>(seconds * trackerSampleRate);
		std::scoped_lock dataLock(dataMutex_);
		const auto next = std::ranges::upper_bound(frames_, sample, {}, &Snapshot::first);
		if (next == frames_.begin()) return false;
		const auto at = std::prev(next);
		if (sample >= at->end) return false;
		out = at->frame;

		// How far through its row the moment is: from the row's first snapshot to the next row's, or, while that is
		// still to be rendered, for as long as the row lasts at its speed and tempo - a tick is 2.5 / tempo seconds.
		const auto sameRow = [&at](const Snapshot& s)
		{
			return s.frame.order == at->frame.order && s.frame.row == at->frame.row;
		};
		auto start = at;
		while (start != frames_.begin() && sameRow(*std::prev(start))) --start;
		auto stop = next;
		while (stop != frames_.end() && sameRow(*stop)) ++stop;
		const auto rowStart = static_cast<double>(start->first);
		const auto rowSamples = stop != frames_.end() ? static_cast<double>(stop->first) - rowStart
		                        : out.tempo > 0.0     ? out.speed * 2.5 / out.tempo * trackerSampleRate
		                                              : 0.0;
		out.rowProgress = rowSamples > 0.0 ? std::clamp((static_cast<double>(sample) - rowStart) / rowSamples, 0.0, 1.0)
		                                   : 0.0;
		return true;
	}

	std::uint64_t TrackerRender::revision() const
	{
		std::scoped_lock dataLock(dataMutex_);
		return revision_;
	}
}
