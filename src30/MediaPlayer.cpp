// ImageWalker by Zac Walker
// Plays a file's pictures and sound through libdesktop's renderer and audio output: a thread decodes the pictures
// into a short queue, another decodes the sound into the output and keeps the clock by what it has played, and a
// third shows each picture when the clock reaches it. The subtitles shown are read beside the pictures from one of the
// file's streams, or whole from a file beside it.

#include "MediaPlayer.h"
#include "DiagnosticLog.h"
#include "Files.h"
#include "MediaDecode.h"
#include "MediaSystem.h"
#include "Paths.h"
#include "Subtitles.h"
#include "Work.h"

#include <libdesktop/platform/media.h>
#include <libdesktop/ui/shell.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>

namespace iw::media
{
	namespace
	{
		using SteadyClock = std::chrono::steady_clock;
		using Ticks = std::chrono::duration<std::int64_t, std::ratio<1, ticksPerSecond>>;

		// Pictures decoded ahead of the one on show, and the pool they are decoded into.
		constexpr size_t framesAhead = 6;
		constexpr size_t pooledPictures = framesAhead + 4;
		// Sound decoded ahead of what the output holds, and what it holds before it starts, so it does not run dry.
		constexpr std::int64_t soundAhead = ticksPerSecond / 4;
		constexpr std::int64_t soundPrimed = ticksPerSecond / 5;
		// Silence put before sound that starts after the picture, so the clock keeps to media time.
		constexpr std::int64_t longestLeadIn = ticksPerSecond * 5;
		constexpr double ringSeconds = 0.25;
		constexpr auto statusInterval = std::chrono::milliseconds(100);
		constexpr auto idleWait = std::chrono::milliseconds(250);
		// A scrub to a time no further than this ahead of the pictures being decoded walks on to it, rather than
		// starting the decoder again from a key frame behind it.
		constexpr std::int64_t scrubWalk = 2 * ticksPerSecond;
		// The gain loudestVolume gives the samples, Diffractor's: none to full volume, rising to eight times.
		constexpr float loudestGain = 8.0f;

		float gain_of(const float volume)
		{
			return volume <= 1.0f ? 1.0f : 1.0f + ((std::min)(volume, loudestVolume) - 1.0f) * (loudestGain - 1.0f);
		}

		// Makes interleaved samples louder, holding each at full scale rather than letting it wrap.
		void amplify(const std::span<std::uint8_t> samples, const SampleFormat format, const float gain)
		{
			const auto scale = [samples]<class Sample>(Sample, const auto louder)
			{
				for (size_t at = 0; at + sizeof(Sample) <= samples.size(); at += sizeof(Sample))
				{
					Sample value;
					std::memcpy(&value, samples.data() + at, sizeof(value));
					value = louder(value);
					std::memcpy(samples.data() + at, &value, sizeof(value));
				}
			};
			switch (format)
			{
			case SampleFormat::float32:
				scale(0.0f, [gain](const float value) { return std::clamp(value * gain, -1.0f, 1.0f); });
				break;
			case SampleFormat::int16:
				scale(std::int16_t{}, [gain](const std::int16_t value)
				{ return static_cast<std::int16_t>(std::clamp(value * gain, -32768.0f, 32767.0f)); });
				break;
			case SampleFormat::int32:
				scale(std::int32_t{}, [gain](const std::int32_t value) {
					return static_cast<std::int32_t>(
						std::clamp(static_cast<double>(value) * gain, -2147483648.0, 2147483647.0));
				});
				break;
			}
		}

		// The language spoken in the sound that plays: the stream asked for, else the file's default, else its first.
		std::wstring speech_language(const Info& info, const int audio)
		{
			const StreamInfo* first = nullptr;
			for (const auto& stream : info.streams)
			{
				if (stream.kind != StreamKind::audio || !stream.playable) continue;
				if (audio >= 0 ? stream.index == audio : stream.isDefault) return stream.language;
				if (!first) first = &stream;
			}
			return first ? first->language : std::wstring{};
		}

		std::optional<AudioFormat> pcm_format(const ::platform::audio_output_format& output)
		{
			AudioFormat format;
			format.sampleRate = output.sample_rate;
			format.channels = output.channels;
			format.channelMask = output.channel_mask;
			switch (output.sample_format)
			{
			case ::platform::audio_sample_format::float32: format.format = SampleFormat::float32; break;
			case ::platform::audio_sample_format::int16: format.format = SampleFormat::int16; break;
			case ::platform::audio_sample_format::int32: format.format = SampleFormat::int32; break;
			default: return std::nullopt;
			}
			if (!format.sampleRate || !format.channels) return std::nullopt;
			return format;
		}

		// Where playback is in media time, anchored to a moment of the steady clock and running from it while it
		// runs. The sound thread anchors it to what the output has played, so the pictures keep to the sound.
		class Clock
		{
		public:
			std::int64_t now() const
			{
				const std::scoped_lock lock(mutex_);
				if (!running_) return media_;
				return media_ + std::chrono::duration_cast<Ticks>(SteadyClock::now() - at_).count();
			}

			void set(const std::int64_t media, const bool running)
			{
				const std::scoped_lock lock(mutex_);
				media_ = media;
				at_ = SteadyClock::now();
				running_ = running;
			}

			// Holds or runs on from where it is now.
			void run(const bool running)
			{
				const auto media = now();
				set(media, running);
			}

			bool running() const
			{
				const std::scoped_lock lock(mutex_);
				return running_;
			}

		private:
			mutable std::mutex mutex_;
			std::int64_t media_{};
			SteadyClock::time_point at_{SteadyClock::now()};
			bool running_{};
		};

		// What the threads decode from: the bundled decoders, or the system's where they cannot.
		class VideoSource
		{
		public:
			virtual ~VideoSource() = default;
			virtual ReadResult read(VideoFrame& frame) = 0;
			virtual bool seek(std::int64_t time) = 0;
			virtual const std::wstring& error() const = 0;
			virtual std::vector<SubtitleEvent> subtitles() { return {}; }
		};

		class AudioSource
		{
		public:
			virtual ~AudioSource() = default;
			virtual bool convert(const AudioFormat& format) = 0;
			virtual ReadResult read(AudioBlock& block) = 0;
			virtual bool seek(std::int64_t time) = 0;
			virtual const std::wstring& error() const = 0;
		};

		class BundledVideo final : public VideoSource
		{
		public:
			VideoReader reader;
			ReadResult read(VideoFrame& frame) override { return reader.read(frame); }
			bool seek(const std::int64_t time) override { return reader.seek(time); }
			const std::wstring& error() const override { return reader.error(); }
			std::vector<SubtitleEvent> subtitles() override { return reader.take_subtitles(); }
		};

		class BundledAudio final : public AudioSource
		{
		public:
			AudioReader reader;
			bool convert(const AudioFormat& format) override { return reader.decode_audio(format); }
			ReadResult read(AudioBlock& block) override { return reader.read(block); }
			bool seek(const std::int64_t time) override { return reader.seek(time); }
			const std::wstring& error() const override { return reader.error(); }
		};

		class SystemVideo final : public VideoSource
		{
		public:
			explicit SystemVideo(std::unique_ptr<system::Decoder> source) : decoder(std::move(source)) {}
			std::unique_ptr<system::Decoder> decoder;
			ReadResult read(VideoFrame& frame) override { return decoder->read_video(frame); }
			bool seek(const std::int64_t time) override { return decoder->seek(time); }
			const std::wstring& error() const override { return decoder->error(); }
		};

		class SystemAudio final : public AudioSource
		{
		public:
			explicit SystemAudio(std::unique_ptr<system::Decoder> source) : decoder(std::move(source)) {}
			std::unique_ptr<system::Decoder> decoder;
			bool convert(const AudioFormat& format) override { return decoder->decode_audio(format); }
			ReadResult read(AudioBlock& block) override { return decoder->read_audio(block); }
			bool seek(const std::int64_t time) override { return decoder->seek(time); }
			const std::wstring& error() const override { return decoder->error(); }
		};

		struct Sources
		{
			std::unique_ptr<VideoSource> video;
			std::unique_ptr<AudioSource> audio;
			bool canSeek{};
			std::optional<std::int64_t> duration;
			std::vector<PlayableStream> streams;
			// The lines of the subtitle file shown, which seeks keep, as they are read whole.
			std::vector<SubtitleEvent> fileLines;
			std::wstring notice;
			std::wstring error;
		};

		// Opens the file's streams, each with a decoder of its own: the bundled ones, or the system's for a file they
		// cannot open, or a picture they cannot decode. A video's subtitles are those asked for - one of its own
		// streams, or a file beside it - or those Diffractor shows by themselves.
		Sources open_sources(const std::filesystem::path& path, const OpenOptions& options, const std::stop_token& stop)
		{
			Sources result;
			const auto info = probe_software(path, stop);
			if (stop.stop_requested()) return result;
			const auto files = info.hasVideo ? subtitle_files(path, stop) : std::vector<SubtitleFile>{};
			auto subtitle = options.subtitle;
			auto subtitleFile = options.subtitleFile;
			if (subtitle < 0 && subtitleFile.empty() && options.chooseSubtitles)
			{
				std::vector<SubtitleOffer> offers;
				for (const auto& stream : info.streams)
					if (stream.kind == StreamKind::subtitle && stream.playable)
						offers.push_back({stream.index, {}, stream.language, stream.forced});
				for (const auto& file : files) offers.push_back({-1, file.path, file.language, file.forced});
				if (const auto chosen = choose_subtitles(offers, speech_language(info, options.audio)))
				{
					subtitle = chosen->stream;
					subtitleFile = chosen->file;
				}
			}
			int videoIndex = -1, audioIndex = -1, subtitleIndex = -1;
			if (info.hasVideo)
			{
				auto video = std::make_unique<BundledVideo>();
				if (video->reader.open(path, stop, options.video, subtitleFile.empty() ? subtitle : -1))
				{
					videoIndex = video->reader.stream_index();
					subtitleIndex = video->reader.subtitle_index();
					result.video = std::move(video);
				}
			}
			if (info.hasAudio && !stop.stop_requested())
			{
				auto audio = std::make_unique<BundledAudio>();
				if (audio->reader.open(path, stop, options.audio))
				{
					audioIndex = audio->reader.stream_index();
					result.audio = std::move(audio);
				}
			}
			if (stop.stop_requested()) return result;
			result.canSeek = info.hasDuration;
			if (info.hasDuration) result.duration = info.duration;
			const bool missingVideo = info.hasVideo && !result.video;
			if ((!result.video && !result.audio) || missingVideo)
			{
				if (auto video = system::open(path, true); video && (!missingVideo || video->has_video()))
				{
					result.canSeek = video->can_seek();
					result.duration = video->duration();
					const bool systemSound = video->has_audio() && !result.audio;
					if (video->has_video()) result.video = std::make_unique<SystemVideo>(std::move(video));
					if (systemSound)
						if (auto sound = system::open(path, false); sound && sound->has_audio())
							result.audio = std::make_unique<SystemAudio>(std::move(sound));
					videoIndex = audioIndex = subtitleIndex = -1;
				}
			}
			if (!result.video && !result.audio)
			{
				result.error = !info.error.empty() ? info.error : std::wstring(L"No supported track could be decoded.");
				return result;
			}
			if (info.hasVideo && !result.video) result.notice = L"The video codec is unavailable; playing sound only.";
			else if (info.hasAudio && !result.audio)
				result.notice = L"The audio codec is unavailable; playing video without sound.";
			if (!subtitleFile.empty() && result.video)
			{
				result.fileLines = read_subtitle_file(subtitleFile, info.frameRate, stop);
				if (result.fileLines.empty() && result.notice.empty())
					result.notice = L"The subtitle file could not be read.";
			}
			for (const auto& stream : info.streams)
			{
				if (!stream.playable) continue;
				const bool selected = stream.kind == StreamKind::video   ? stream.index == videoIndex
				                      : stream.kind == StreamKind::audio ? stream.index == audioIndex
				                                                         : stream.index == subtitleIndex;
				// Only what the bundled decoders read can be chosen between.
				if (videoIndex < 0 && audioIndex < 0) continue;
				if (stream.kind == StreamKind::subtitle && videoIndex < 0) continue;
				result.streams.push_back({stream.kind, stream.index, stream.name, selected, {}});
			}
			// A subtitle file is read whole and timed by the clock, so it shows whichever decoder reads the pictures.
			if (result.video)
				for (size_t n = 0; n < files.size(); ++n)
					result.streams.push_back(
						{StreamKind::subtitle, subtitleFileIndex + static_cast<int>(n), subtitle_file_name(files[n]),
					     !result.fileLines.empty() && paths::equal(files[n].path, subtitleFile), files[n].path});
			return result;
		}

		class ReaderPlayer;

		// The player a session reports to, until that player closes or opens another file.
		struct Link
		{
			ReaderPlayer* player{};
		};

		// One opened file and the threads playing it. The UI thread sends it commands and takes its pictures; the
		// threads report back through run_ui.
		class Session
		{
		public:
			Session(std::filesystem::path path, std::weak_ptr<Link> link, OpenOptions options, const float volume,
			        const bool muted, std::string output, std::shared_ptr<AudioScope> scope) :
				path_(std::move(path)), link_(std::move(link)), options_(std::move(options)),
				output_(std::move(output)), scope_(std::move(scope)), volume_(volume), muted_(muted),
				playing_(options_.autoplay)
			{
				// Held while the decoder starts, so its handle is in place before the threads it starts can wake it.
				const std::scoped_lock lock(mutex_);
				video_ = ::platform::start_thread("media video", [this](auto& self) { run_video(self); });
				if (!video_) report_failure(L"Media playback could not start.");
			}

			~Session()
			{
				// An open under way gives up. Then each thread is asked to end and joined: the decoder first, as it
				// starts the other two, and the sound last; asking it to end also ends its wait on its output.
				stop_.request_stop();
				end(video_);
				end(presenter_);
				end(audio_);
			}

			Session(const Session&) = delete;
			Session& operator=(const Session&) = delete;

			void play()
			{
				const std::scoped_lock lock(mutex_);
				if (state_ == PlaybackState::ended) restart(0);
				playing_ = true;
				state_ = PlaybackState::playing;
				// The sound thread runs the clock on once the output has started again, and without sound the
				// presenter does once the picture to start from shows.
				if (!soundClock_ && (presented_ || !hasVideo_)) clock_.run(true);
				reportNow_ = true;
				wake_all();
			}

			void pause()
			{
				const std::scoped_lock lock(mutex_);
				if (!playing_) return;
				playing_ = false;
				state_ = PlaybackState::paused;
				clock_.run(false);
				reportNow_ = true;
				wake_all();
			}

			void stop()
			{
				const std::scoped_lock lock(mutex_);
				playing_ = false;
				restart(0);
				state_ = PlaybackState::stopped;
				reportNow_ = true;
				wake_all();
			}

			void seek(const std::int64_t time, const bool scrubbing)
			{
				const std::scoped_lock lock(mutex_);
				if (!canSeek_) return;
				restart(hasDuration_ ? std::clamp(time, std::int64_t{0}, duration_)
				                     : (std::max)(std::int64_t{0}, time));
				scrubbing_ = scrubbing;
				if (state_ == PlaybackState::ended) state_ = PlaybackState::paused;
				reportNow_ = true;
				wake_all();
			}

			void volume(const float value, const bool muted)
			{
				const std::scoped_lock lock(mutex_);
				volume_ = value;
				muted_ = muted;
				wake_sound();
			}

			// The picture the presenter last showed, once for each report of one.
			::core::const_surface_ptr take_picture()
			{
				picturePosted_ = false;
				const std::scoped_lock lock(pictureMutex_);
				return std::exchange(picture_, {});
			}

			// The lines on show now, from one of the video's own streams or the subtitle file shown.
			std::wstring subtitle() const
			{
				const auto now = clock_.now();
				const std::scoped_lock lock(mutex_);
				std::wstring shown;
				const auto show = [&shown, now](const SubtitleEvent& event)
				{
					if (event.start > now || now >= event.end) return;
					if (!shown.empty()) shown += L'\n';
					shown += event.text;
				};
				for (const auto& event : subtitles_) show(event);
				for (const auto& event : fileLines_)
				{
					if (event.start > now) break;
					show(event);
				}
				return shown;
			}

			std::int64_t position() const { return clock_.now(); }

		private:
			// Under mutex_: a seek to time, which each thread starts again from.
			void restart(const std::int64_t time)
			{
				++generation_;
				target_ = time;
				scrubbing_ = false;
				frames_.clear();
				videoEnded_ = !hasVideo_;
				targetQueued_ = false;
				presented_ = false;
				audioEnded_ = !hasSound_;
				shownUntil_ = time;
				// Held until the sound plays from there, or without sound until the picture there shows.
				clock_.set(time, false);
			}

			// Under mutex_: each thread woken to look again at what it is to do. The sound's waits on its output while it
			// plays, which its thread's wake ends as well, and on its thread otherwise.
			void wake_video() const
			{
				if (video_) video_->wake();
			}

			void wake_presenter() const
			{
				if (presenter_) presenter_->wake();
			}

			void wake_sound() const
			{
				if (audio_) audio_->wake();
			}

			void wake_all()
			{
				wake_video();
				wake_presenter();
				wake_sound();
			}

			// Takes a thread from where the others wake it, then asks it to end and joins it.
			void end(::platform::worker_thread_ptr& thread)
			{
				::platform::worker_thread_ptr ending;
				{
					const std::scoped_lock lock(mutex_);
					ending = std::move(thread);
				}
				if (ending) ending->stop();
			}

			template <class Action> void post(Action action) const
			{
				::platform::run_ui([link = link_, action = std::move(action)]
				{
					if (const auto target = link.lock(); target && target->player) action(*target->player);
				});
			}

			void report(const PlaybackStatus& status) const;
			void report_failure(std::wstring error) const;
			void report_picture() const;

			PlaybackStatus status_locked() const
			{
				PlaybackStatus status;
				status.state = state_;
				status.duration = duration_;
				status.hasDuration = hasDuration_;
				status.canSeek = canSeek_;
				status.hasVideo = hasVideo_;
				status.hasAudio = hasSound_;
				status.scrubbing = scrubbing_;
				status.notice = notice_;
				status.streams = streams_;
				status.volume = volume_;
				status.muted = muted_;
				status.audioOutput = audioOutput_;
				const auto position = scrubbing_ ? target_ : (std::max)(std::int64_t{0}, clock_.now());
				status.position = hasDuration_ ? (std::min)(position, duration_) : position;
				if (state_ == PlaybackState::ended && hasDuration_) status.position = duration_;
				return status;
			}

			void run_video(::platform::worker_thread& self)
			{
				try
				{
					play_video(self);
				}
				catch (const std::exception&)
				{
					report_failure(L"Media playback stopped on an unexpected error.");
				}
			}

			void play_video(::platform::worker_thread& self)
			{
				const auto stop = stop_.get_token();
				const std::stop_callback exit(work::exit_token(), [this] { stop_.request_stop(); });
				auto sources = open_sources(path_, options_, stop);
				if (stop.stop_requested() || self.stopping()) return;
				if (!sources.error.empty())
				{
					report_failure(std::move(sources.error));
					return;
				}
				std::unique_ptr<VideoSource> video = std::move(sources.video);
				std::shared_ptr<AudioSource> sound = std::move(sources.audio);
				auto start = options_.start;
				if (!start && options_.resume && sources.duration)
					start = resume_positions().resume_at(path_, *sources.duration);
				{
					const std::scoped_lock lock(mutex_);
					hasVideo_ = video != nullptr;
					hasSound_ = sound != nullptr;
					soundClock_ = hasSound_;
					canSeek_ = sources.canSeek;
					hasDuration_ = sources.duration.has_value();
					duration_ = sources.duration.value_or(0);
					streams_ = std::move(sources.streams);
					notice_ = std::move(sources.notice);
					fileLines_ = std::move(sources.fileLines);
					restart(start && canSeek_ ? *start : 0);
					state_ = playing_ ? PlaybackState::playing : PlaybackState::ready;
					reportNow_ = true;
					// Started under the lock, which each takes first, so their handles are in place before they run.
					if (sound)
						audio_ = ::platform::start_thread("media sound", [this, sound = std::move(sound)](auto& thread)
						{ run_audio(thread, *sound); });
					presenter_ = ::platform::start_thread("media presenter",
					                                      [this](auto& thread) { run_presenter(thread); });
					if (!presenter_ || (hasSound_ && !audio_))
						throw std::runtime_error("A media playback thread could not be started.");
				}
				if (video) decode_video(self, *video);
			}

			// Under mutex_: the decoder has a picture to decode - ahead of the clock while playing, and while paused or
			// scrubbing only until the one at the time sought is queued.
			bool wants_picture() const
			{
				if (videoEnded_) return false;
				return playing_ && !scrubbing_ ? frames_.size() < framesAhead : !targetQueued_;
			}

			// Decodes pictures into the queue: ahead of the clock while playing, and while paused or scrubbing only
			// until the one at the time sought is in it.
			void decode_video(::platform::worker_thread& self, VideoSource& video)
			{
				std::uint64_t decoded = 0;
				std::int64_t target = 0;
				bool scrubbing = false;
				// Where the decoder is, for a scrub that can walk on to its target rather than seek.
				std::optional<std::int64_t> reached;
				std::optional<VideoFrame> skipped;
				bool feedback = false;
				for (;;)
				{
					std::unique_lock lock(mutex_);
					while (!self.stopping() && generation_ == decoded && !wants_picture())
					{
						lock.unlock();
						self.wait(std::chrono::milliseconds::max());
						lock.lock();
					}
					if (self.stopping()) return;
					if (generation_ != decoded)
					{
						decoded = generation_;
						target = target_;
						scrubbing = scrubbing_;
						lock.unlock();
						const bool walk = scrubbing && reached && target >= *reached && target - *reached <= scrubWalk;
						skipped.reset();
						feedback = scrubbing && !walk;
						if (!walk)
						{
							reached.reset();
							if (!video.seek(target))
							{
								lock.lock();
								notice_ = L"Could not seek to that position.";
								reportNow_ = true;
								continue;
							}
							const std::scoped_lock again(mutex_);
							subtitles_.clear();
						}
						continue;
					}
					lock.unlock();

					VideoFrame frame;
					frame.picture = free_picture();
					const auto read = video.read(frame);
					auto lines = video.subtitles();

					lock.lock();
					if (!lines.empty())
						subtitles_.insert(subtitles_.end(), std::make_move_iterator(lines.begin()),
						                  std::make_move_iterator(lines.end()));
					if (generation_ != decoded) continue;
					if (read == ReadResult::failed)
					{
						if (!hasSound_)
						{
							lock.unlock();
							report_failure(video.error());
							return;
						}
						notice_ = video.error() + L". Continuing with sound.";
						videoEnded_ = true;
						targetQueued_ = true;
						reportNow_ = true;
						wake_presenter();
						continue;
					}
					if (read == ReadResult::end)
					{
						videoEnded_ = true;
						// A seek past the last frame still shows it.
						if (!targetQueued_ && skipped) frames_.push_back(std::move(*skipped));
						skipped.reset();
						targetQueued_ = true;
						wake_presenter();
						continue;
					}
					reached = frame.time + (std::max)(frame.duration, std::int64_t{1});
					if (*reached <= target)
					{
						// A scrub shows the first picture its seek lands on at once, while the decoder walks on.
						if (feedback)
						{
							feedback = false;
							frame.early = true;
							frames_.push_back(std::move(frame));
							wake_presenter();
						}
						else skipped = std::move(frame);
						continue;
					}
					skipped.reset();
					targetQueued_ = true;
					frames_.push_back(std::move(frame));
					wake_presenter();
				}
			}

			::core::surface_ptr free_picture()
			{
				// A pooled picture nothing else holds - not queued, presented or drawn - is written over, once the
				// fence orders the UI thread's last reads of it before the writes.
				for (const auto& picture : pictures_)
				{
					if (picture.use_count() != 1) continue;
					std::atomic_thread_fence(std::memory_order_acquire);
					return picture;
				}
				auto picture = std::make_shared<::core::surface>();
				if (pictures_.size() < pooledPictures) pictures_.push_back(picture);
				return picture;
			}

			// Shows each picture when the clock reaches it, and reports where playback is.
			void run_presenter(::platform::worker_thread& self)
			{
				auto reported = SteadyClock::now();
				for (;;)
				{
					std::unique_lock lock(mutex_);
					if (self.stopping()) return;
					auto wait = playing_ ? std::chrono::milliseconds(20) : idleWait;
					if (!frames_.empty())
					{
						auto& front = frames_.front();
						const bool immediate = !presented_ || front.early || scrubbing_;
						if (immediate)
						{
							auto frame = std::move(front);
							frames_.pop_front();
							if (!frame.early && !presented_)
							{
								presented_ = true;
								if (!soundClock_ && playing_ && !scrubbing_) clock_.set(target_, true);
							}
							show(frame);
							continue;
						}
						if (playing_)
						{
							const auto now = clock_.now();
							// A picture whose successor is already due is dropped rather than shown late.
							while (frames_.size() > 1 && frames_[1].time <= now) frames_.pop_front();
							if (frames_.front().time <= now)
							{
								auto frame = std::move(frames_.front());
								frames_.pop_front();
								show(frame);
								wake_video();
								continue;
							}
							const auto due = std::chrono::duration_cast<std::chrono::milliseconds>(
								Ticks(frames_.front().time - now));
							wait = std::clamp(due, std::chrono::milliseconds(1), wait);
						}
					}
					if (playing_ && finished()) finish();
					const auto now = SteadyClock::now();
					if (reportNow_ || (playing_ && now - reported >= statusInterval))
					{
						reportNow_ = false;
						reported = now;
						report(status_locked());
					}
					lock.unlock();
					self.wait(wait);
				}
			}

			// Under mutex_: puts a picture where the UI thread takes it.
			void show(VideoFrame& frame)
			{
				shownUntil_ = frame.time + (std::max)(frame.duration, std::int64_t{0});
				{
					const std::scoped_lock lock(pictureMutex_);
					picture_ = std::move(frame.picture);
				}
				if (!picturePosted_.exchange(true)) report_picture();
			}

			// Under mutex_: the last picture has had its time and the output has played all the sound it was given.
			bool finished() const
			{
				if (!videoEnded_ || !frames_.empty() || !audioEnded_) return false;
				const auto now = clock_.now();
				return now >= shownUntil_ && (!hasSound_ || now >= soundEnd_);
			}

			void finish()
			{
				playing_ = false;
				state_ = PlaybackState::ended;
				clock_.set(hasDuration_ ? duration_ : clock_.now(), false);
				reportNow_ = true;
				wake_sound();
			}

			void run_audio(::platform::worker_thread& self, AudioSource& sound)
			{
				try
				{
					play_sound(self, sound);
				}
				catch (const std::exception&)
				{
					lose_sound(L"The sound stopped on an unexpected error.");
				}
			}

			// The sound is gone - no output, or it failed - and the pictures carry on by the steady clock.
			void lose_sound(std::wstring reason)
			{
				diagnostics::write(reason + L"\n");
				std::unique_lock lock(mutex_);
				if (!hasVideo_)
				{
					lock.unlock();
					report_failure(std::move(reason));
					return;
				}
				notice_ = std::move(reason) + L" Continuing without sound.";
				hasSound_ = false;
				soundClock_ = false;
				audioEnded_ = true;
				clock_.run(playing_ && !scrubbing_);
				reportNow_ = true;
				wake_presenter();
			}

			void play_sound(::platform::worker_thread& self, AudioSource& sound)
			{
				const auto output = ::platform::create_audio_output(output_, ringSeconds);
				const auto format = output ? pcm_format(output->format()) : std::nullopt;
				if (!format || !sound.convert(*format))
				{
					lose_sound(!format ? L"No usable audio output. Check that speakers or headphones are enabled."
					                   : L"The sound cannot be converted to the audio output's format.");
					return;
				}
				{
					const std::scoped_lock lock(mutex_);
					audioOutput_ = output->id();
					reportNow_ = true;
				}
				const auto frameBytes = format->frame_bytes();
				const auto rate = static_cast<std::int64_t>(format->sampleRate);
				std::uint64_t generation = 0;
				std::int64_t base = 0;
				std::int64_t skipBefore = 0;
				std::uint64_t framesWritten = 0;
				std::vector<std::uint8_t> pending;
				size_t pendingOffset = 0;
				bool decodedToEnd = false;
				bool soundQueued = false;
				bool running = false;
				const auto pendingTicks = [&]
				{
					return static_cast<std::int64_t>((pending.size() - pendingOffset) / frameBytes) * ticksPerSecond /
					       rate;
				};
				for (;;)
				{
					bool playing = false;
					// Past full volume the samples are made louder, as the output goes no louder than full.
					float gain = 1.0f;
					{
						const std::scoped_lock lock(mutex_);
						if (self.stopping()) break;
						output->set_volume(muted_ ? 0.0f : std::clamp(volume_, 0.0f, 1.0f));
						gain = muted_ ? 1.0f : gain_of(volume_);
						if (generation_ != generation)
						{
							generation = generation_;
							skipBefore = base = target_;
							output->reset();
							scope_->reset();
							running = false;
							pending.clear();
							pendingOffset = 0;
							framesWritten = 0;
							decodedToEnd = false;
							soundQueued = false;
							audioEnded_ = false;
							if (!sound.seek(target_))
							{
								decodedToEnd = true;
								notice_ = L"Could not seek the sound to that position.";
							}
						}
						playing = playing_ && !scrubbing_ && state_ != PlaybackState::ended;
					}
					if (output->is_device_lost())
					{
						lose_sound(L"The audio output was disconnected.");
						break;
					}
					if (!playing)
					{
						if (running)
						{
							// Stopped, the output's clock stands still with what it holds, so playing on drifts not at all.
							output->stop();
							running = false;
						}
						self.wait(idleWait);
						continue;
					}
					for (int reads = 0; reads < 16 && !decodedToEnd && pendingTicks() < soundAhead; ++reads)
					{
						AudioBlock block;
						const auto read = sound.read(block);
						if (read == ReadResult::failed)
						{
							lose_sound(sound.error());
							output->stop();
							return;
						}
						if (read == ReadResult::end)
						{
							decodedToEnd = true;
							break;
						}
						const auto frames = static_cast<std::int64_t>(block.samples.size() / frameBytes);
						auto time = block.time;
						std::int64_t skip = 0;
						// Sound from before a seek's target is cut away, to the frame.
						if (time < skipBefore) skip = (std::min)(frames, (skipBefore - time) * rate / ticksPerSecond);
						if (skip >= frames) continue;
						time += skip * ticksPerSecond / rate;
						if (pendingOffset)
						{
							pending.erase(pending.begin(),
							              pending.begin() + static_cast<std::ptrdiff_t>(pendingOffset));
							pendingOffset = 0;
						}
						if (!soundQueued)
						{
							soundQueued = true;
							const auto gap = time - base;
							if (gap > 0)
								pending.resize(pending.size() + static_cast<size_t>((std::min)(gap, longestLeadIn) *
								                                                    rate / ticksPerSecond) *
								                                    frameBytes);
							else base = time;
						}
						const auto first = block.samples.begin() + static_cast<std::ptrdiff_t>(skip * frameBytes);
						const auto from = pending.size();
						pending.insert(pending.end(), first,
						               first + static_cast<std::ptrdiff_t>((frames - skip) * frameBytes));
						scope_->feed({pending.data() + from, pending.size() - from}, *format, time);
						if (gain != 1.0f) amplify({pending.data() + from, pending.size() - from}, format->format, gain);
					}
					if (pendingOffset < pending.size())
					{
						const auto taken = output->write(
							{pending.data() + pendingOffset, pending.size() - pendingOffset});
						pendingOffset += taken;
						framesWritten += taken / frameBytes;
						if (pendingOffset == pending.size())
						{
							pending.clear();
							pendingOffset = 0;
						}
					}
					else if (decodedToEnd && running)
					{
						// An output that runs dry plays its ring again; silence carries the clock on to the picture's end.
						output->write_silence();
					}
					const auto written = static_cast<std::int64_t>(framesWritten) * ticksPerSecond / rate;
					if (!running && (written >= soundPrimed || (decodedToEnd && pending.empty())))
					{
						output->start();
						if (output->is_stopped() && framesWritten > 0)
						{
							lose_sound(L"The audio output could not start.");
							return;
						}
						running = true;
					}
					{
						const std::scoped_lock lock(mutex_);
						if (generation == generation_ && soundClock_)
						{
							if (running)
								clock_.set(base +
								               static_cast<std::int64_t>(std::llround(output->time() * ticksPerSecond)),
								           true);
							if (decodedToEnd && pending.empty())
							{
								audioEnded_ = true;
								soundEnd_ = base + written;
							}
						}
					}
					output->wait_for_buffer(self.wake_event(), std::chrono::milliseconds(20));
					// A wake stays set until the thread's own wait takes it: taken here, the next wait can sleep.
					self.wait({});
				}
				output->stop();
			}

			const std::filesystem::path path_;
			const std::weak_ptr<Link> link_;
			const OpenOptions options_;
			// The audio output asked for: an id, or none for the system's default.
			const std::string output_;
			// Fed the sound as it goes to the output, for the visualizer.
			const std::shared_ptr<AudioScope> scope_;
			std::stop_source stop_;

			mutable std::mutex mutex_;
			Clock clock_;
			float volume_{1.0f};
			bool muted_{};
			bool playing_{};
			bool scrubbing_{};
			PlaybackState state_{PlaybackState::opening};
			std::uint64_t generation_{};
			std::int64_t target_{};
			bool hasVideo_{};
			bool hasSound_{};
			// The sound's output keeps the clock: it runs only while the output plays.
			bool soundClock_{};
			bool canSeek_{};
			bool hasDuration_{};
			std::int64_t duration_{};
			std::vector<PlayableStream> streams_;
			std::wstring notice_;
			// The output the sound plays through, once it plays.
			std::string audioOutput_;
			std::deque<VideoFrame> frames_;
			bool videoEnded_{true};
			bool targetQueued_{};
			bool presented_{};
			std::int64_t shownUntil_{};
			bool audioEnded_{true};
			std::int64_t soundEnd_{};
			bool reportNow_{};
			// The lines read beside the pictures from one of the video's own streams, which a seek reads again, and
			// those of the subtitle file shown, read whole as the file opened.
			std::vector<SubtitleEvent> subtitles_;
			std::vector<SubtitleEvent> fileLines_;
			std::vector<::core::surface_ptr> pictures_;

			std::mutex pictureMutex_;
			::core::const_surface_ptr picture_;
			std::atomic_bool picturePosted_{};

			// Under mutex_, where each thread wakes the others: the decoder, which starts the other two once the file
			// is open, the presenter and the sound.
			::platform::worker_thread_ptr video_;
			::platform::worker_thread_ptr presenter_;
			::platform::worker_thread_ptr audio_;
		};

		class ReaderPlayer final
		{
		public:
			ReaderPlayer(::ui::frame& frame, StatusHandler changed) : changed_(std::move(changed)), frame_(frame)
			{
				::ui::surface_element::style style;
				style.sampler = render::texture_sampler::bilinear;
				// Beside the picture its owner's ground shows: black full screen, the pane's in a window.
				style.background = core::color(0.0f, 0.0f, 0.0f, 0.0f);
				surface_ = std::make_unique<::ui::surface_element>(style);
				surface_->is_visible(false);
			}

			~ReaderPlayer()
			{
				changed_ = {};
				close();
			}

			ReaderPlayer(const ReaderPlayer&) = delete;
			ReaderPlayer& operator=(const ReaderPlayer&) = delete;

			void open(const std::filesystem::path& path, const bool autoplay = true)
			{
				OpenOptions options;
				options.autoplay = autoplay;
				open(path, options);
			}

			void open(const std::filesystem::path& path, const OpenOptions& options)
			{
				close();
				path_ = path;
				options_ = options;
				status_ = {};
				status_.volume = volume_;
				status_.muted = muted_;
				status_.state = PlaybackState::opening;
				notify();
				std::error_code error;
				if (!std::filesystem::is_regular_file(files::native_path(path), error))
				{
					fail(L"The media file is not available.");
					return;
				}
				link_ = std::make_shared<Link>(Link{this});
				session_ = std::make_unique<Session>(path, link_, options, volume_, muted_, output_, scope_);
			}

			void play()
			{
				if (status_.state == PlaybackState::stopped && !session_)
				{
					open(path_, options_);
					return;
				}
				// Asked while the file is still opening, it plays once it is open.
				if (session_ && (can_play(status_.state) || status_.state == PlaybackState::opening)) session_->play();
			}

			void pause()
			{
				if (session_ && (status_.state == PlaybackState::playing || status_.state == PlaybackState::opening))
					session_->pause();
			}

			void stop()
			{
				if (status_.state == PlaybackState::opening)
				{
					close();
					status_.state = PlaybackState::stopped;
					notify();
					return;
				}
				if (session_ && status_.state != PlaybackState::stopped) session_->stop();
			}

			void seek(const std::int64_t ticks, const bool scrubbing)
			{
				if (!session_ || !status_.canSeek || status_.state == PlaybackState::opening ||
				    status_.state == PlaybackState::error)
					return;
				const auto target = status_.hasDuration ? std::clamp(ticks, std::int64_t{0}, status_.duration)
				                                        : (std::max)(std::int64_t{0}, ticks);
				status_.position = target;
				status_.scrubbing = scrubbing;
				session_->seek(target, scrubbing);
			}

			void volume(const float value)
			{
				if (!std::isfinite(value)) return;
				volume_ = std::clamp(value, 0.0f, loudestVolume);
				status_.volume = volume_;
				if (session_) session_->volume(volume_, muted_);
				notify();
			}

			void mute(const bool muted)
			{
				muted_ = muted;
				status_.muted = muted;
				if (session_) session_->volume(volume_, muted_);
				notify();
			}

			void audio_output(const std::string& id)
			{
				if (id == output_) return;
				output_ = id;
				if (!session_ || status_.state == PlaybackState::error) return;
				// The file opens again through the output: from the start still opening, else from where it plays.
				if (status_.state == PlaybackState::opening) open(path_, options_);
				else if (status_.hasAudio) reopen(options_);
			}

			void select_stream(const StreamKind kind, const int index)
			{
				if (!session_ || status_.state == PlaybackState::opening || status_.state == PlaybackState::error)
					return;
				// What plays now plays on, but for the kind chosen.
				auto options = options_;
				options.chooseSubtitles = false;
				if (kind != StreamKind::subtitle)
				{
					options.subtitle = -1;
					options.subtitleFile.clear();
				}
				for (const auto& stream : status_.streams)
				{
					if (!stream.selected || stream.kind == kind) continue;
					if (stream.kind == StreamKind::video) options.video = stream.index;
					else if (stream.kind == StreamKind::audio) options.audio = stream.index;
					else if (!stream.file.empty()) options.subtitleFile = stream.file;
					else options.subtitle = stream.index;
				}
				if (kind == StreamKind::video) options.video = index;
				else if (kind == StreamKind::audio) options.audio = index;
				else
				{
					const auto chosen = std::ranges::find_if(status_.streams, [index](const PlayableStream& stream)
					{ return stream.kind == StreamKind::subtitle && stream.index == index; });
					options.subtitleFile = chosen != status_.streams.end() ? chosen->file : std::filesystem::path{};
					options.subtitle = options.subtitleFile.empty() ? index : -1;
				}
				reopen(std::move(options));
			}

			void close()
			{
				remember();
				shutdown();
				status_.state = PlaybackState::closed;
				status_.position = 0;
				status_.canSeek = false;
				status_.hasVideo = false;
			}

			void turn(const int clockwiseQuarterTurns)
			{
				turn_ = clockwiseQuarterTurns;
				present_picture();
			}

			void bounds(const app::recti bounds)
			{
				// Laid out again with every paint of its pane, it is drawn again only where it moved.
				if (bounds.x == bounds_.x && bounds.y == bounds_.y && bounds.width == bounds_.width &&
				    bounds.height == bounds_.height)
					return;
				bounds_ = bounds;
				surface_->bounds = static_cast<core::recti>(bounds);
				if (surface_->is_visible()) frame_.invalidate();
			}

			app::recti bounds() const { return bounds_; }

			::ui::element* element() const { return surface_.get(); }

			const PlaybackStatus& status() const { return status_; }

			::core::const_surface_ptr picture() const { return picture_; }

			void set_picture_handler(std::function<void(const ::core::const_surface_ptr&)> handler)
			{
				pictureHandler_ = std::move(handler);
			}

			std::wstring subtitle() const { return session_ ? session_->subtitle() : std::wstring{}; }

			const std::filesystem::path& path() const { return path_; }

			std::int64_t now() const { return session_ ? session_->position() : status_.position; }

			const std::shared_ptr<AudioScope>& scope() const { return scope_; }

			void reported(const PlaybackStatus& status)
			{
				status_ = status;
				status_.volume = volume_;
				status_.muted = muted_;
				notify();
			}

			void failed(std::wstring error) { fail(std::move(error)); }

			void show_picture()
			{
				auto picture = session_ ? session_->take_picture() : nullptr;
				if (!picture) return;
				picture_ = std::move(picture);
				present_picture();
			}

		private:
			// The file opened again from where it plays, playing or not as it was: for another stream, or another
			// output.
			void reopen(OpenOptions options)
			{
				options.autoplay = status_.state == PlaybackState::playing;
				options.start = session_->position();
				options.resume = false;
				const auto keep = picture_;
				open(path_, options);
				// The picture stays until the session opened shows its own.
				picture_ = keep;
			}

			// Where playback stopped, to resume from next time.
			void remember() const
			{
				if (session_ && status_.canSeek && status_.hasDuration && status_.state != PlaybackState::error &&
				    status_.state != PlaybackState::opening)
					resume_positions().remember(path_,
					                            status_.state == PlaybackState::ended ? status_.duration
					                                                                  : status_.position,
					                            status_.duration);
			}

			void present_picture()
			{
				if (!picture_) return;
				constexpr ::core::simple_transform turns[]{::core::simple_transform::none,
				                                           ::core::simple_transform::rot_270,
				                                           ::core::simple_transform::rot_180,
				                                           ::core::simple_transform::rot_90};
				const auto shown = turn_ == 0 ? picture_ : picture_->transform(turns[std::clamp(turn_, 0, 3)]);
				if (!shown) return;
				if (pictureHandler_) pictureHandler_(shown);
				const bool appearing = !surface_->is_visible();
				surface_->is_visible(true);
				surface_->present(shown, frame_);
				// The picture is drawn with its pane's elements, which the pane draws again to show it the first time.
				if (appearing) frame_.invalidate();
			}

			void shutdown()
			{
				link_.reset();
				session_.reset();
				picture_.reset();
				if (surface_->is_visible())
				{
					surface_->is_visible(false);
					frame_.invalidate();
				}
			}

			void fail(std::wstring message)
			{
				shutdown();
				status_.state = PlaybackState::error;
				status_.hasVideo = false;
				status_.canSeek = false;
				status_.error = std::move(message);
				diagnostics::write(status_.error + L"\n");
				notify();
			}

			void notify() const
			{
				if (const auto changed = changed_) changed(status_);
			}

			StatusHandler changed_;
			PlaybackStatus status_;
			std::filesystem::path path_;
			OpenOptions options_;
			float volume_{1.0f};
			bool muted_{};
			// The audio output asked for, which each session plays through.
			std::string output_;
			int turn_{};
			// The frame the video is drawn in: its owner's, which outlives the player.
			::ui::frame& frame_;
			std::unique_ptr<::ui::surface_element> surface_;
			app::recti bounds_;
			std::shared_ptr<Link> link_;
			std::unique_ptr<Session> session_;
			// Kept across the sessions a file opens again in - for another stream or output - so the bars carry on.
			std::shared_ptr<AudioScope> scope_ = std::make_shared<AudioScope>();
			::core::const_surface_ptr picture_;
			std::function<void(const ::core::const_surface_ptr&)> pictureHandler_;
		};

		void Session::report(const PlaybackStatus& status) const
		{
			post([status](ReaderPlayer& player) { player.reported(status); });
		}

		void Session::report_failure(std::wstring error) const
		{
			post([error = std::move(error)](ReaderPlayer& player) { player.failed(error); });
		}

		void Session::report_picture() const
		{
			post([](ReaderPlayer& player) { player.show_picture(); });
		}

		std::mutex resumeMutex;
	}

	void ResumePositions::remember(const std::filesystem::path& path, const std::int64_t position,
	                               const std::int64_t duration)
	{
		constexpr size_t kept = 100;
		const std::scoped_lock lock(resumeMutex);
		std::erase_if(saved_, [&path](const Saved& saved) { return paths::equal(saved.path, path); });
		if (!should_resume_at(duration, position)) return;
		saved_.push_back({path, position});
		if (saved_.size() > kept) saved_.erase(saved_.begin());
	}

	std::optional<std::int64_t> ResumePositions::resume_at(const std::filesystem::path& path,
	                                                       const std::int64_t duration) const
	{
		const std::scoped_lock lock(resumeMutex);
		const auto found = std::ranges::find_if(saved_,
		                                        [&path](const Saved& saved) { return paths::equal(saved.path, path); });
		if (found == saved_.end() || !should_resume_at(duration, found->position)) return std::nullopt;
		return found->position;
	}

	void ResumePositions::forget(const std::filesystem::path& path)
	{
		const std::scoped_lock lock(resumeMutex);
		std::erase_if(saved_, [&path](const Saved& saved) { return paths::equal(saved.path, path); });
	}

	ResumePositions& resume_positions()
	{
		static ResumePositions positions;
		return positions;
	}

	struct Player::Impl
	{
		ReaderPlayer reader;
		Impl(::ui::frame& frame, StatusHandler changed) : reader(frame, std::move(changed)) {}
	};

	Player::Player(std::unique_ptr<Impl> state) noexcept : impl_(std::move(state))
	{
	}
	Player::~Player() = default;
	void Player::open(const std::filesystem::path& path, const bool autoplay)
	{
		impl_->reader.open(path, autoplay);
	}
	void Player::open(const std::filesystem::path& path, const OpenOptions& options)
	{
		impl_->reader.open(path, options);
	}
	void Player::play()
	{
		impl_->reader.play();
	}
	void Player::pause()
	{
		impl_->reader.pause();
	}
	void Player::stop()
	{
		impl_->reader.stop();
	}
	void Player::seek(const std::int64_t ticks, const bool scrubbing)
	{
		impl_->reader.seek(ticks, scrubbing);
	}
	void Player::volume(const float value)
	{
		impl_->reader.volume(value);
	}
	void Player::mute(const bool muted)
	{
		impl_->reader.mute(muted);
	}
	void Player::audio_output(const std::string& id)
	{
		impl_->reader.audio_output(id);
	}
	void Player::turn(const int clockwiseQuarterTurns)
	{
		impl_->reader.turn(clockwiseQuarterTurns);
	}
	void Player::select_stream(const StreamKind kind, const int index)
	{
		impl_->reader.select_stream(kind, index);
	}
	void Player::close()
	{
		impl_->reader.close();
	}
	void Player::bounds(const app::recti bounds)
	{
		impl_->reader.bounds(bounds);
	}
	app::recti Player::bounds() const
	{
		return impl_->reader.bounds();
	}
	::ui::element* Player::element() const
	{
		return impl_->reader.element();
	}
	const PlaybackStatus& Player::status() const
	{
		return impl_->reader.status();
	}
	::core::const_surface_ptr Player::picture() const
	{
		return impl_->reader.picture();
	}
	void Player::set_picture_handler(std::function<void(const ::core::const_surface_ptr&)> handler)
	{
		impl_->reader.set_picture_handler(std::move(handler));
	}
	std::wstring Player::subtitle() const
	{
		return impl_->reader.subtitle();
	}
	const std::filesystem::path& Player::path() const
	{
		return impl_->reader.path();
	}
	std::int64_t Player::now() const
	{
		return impl_->reader.now();
	}
	const std::shared_ptr<AudioScope>& Player::scope() const
	{
		return impl_->reader.scope();
	}

	std::unique_ptr<Player> create_player(::ui::frame& frame, StatusHandler changed)
	{
		return std::make_unique<Player>(std::make_unique<Player::Impl>(frame, std::move(changed)));
	}
}
