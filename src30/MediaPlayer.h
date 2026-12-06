// ImageWalker by Zac Walker
// The media player, after Diffractor's: each stream of the file decoded on a worker thread of its own - the pictures
// into a short queue, the sound into the audio output chosen - the sound's clock the one the pictures keep to, and each
// picture shown at its time on a third; seeks found exactly, or as fast as frames come while a scrubber drags; the
// subtitles of one of the file's streams or of a file beside it; the position kept to resume from. The pictures are
// drawn in the owner's pane.

#pragma once

#include "AudioScope.h"
#include "Geometry.h"
#include "Media.h"

#include <libdesktop/ui.h>

#include <optional>

namespace iw::media
{
	enum class PlaybackState
	{
		closed,
		opening,
		ready,
		playing,
		paused,
		stopped,
		ended,
		error
	};

	// One of the streams the file plays, and whether it plays now. A subtitle file beside a video is offered as a
	// subtitle stream numbered from subtitleFileIndex, past any number a container gives its own.
	struct PlayableStream
	{
		StreamKind kind{StreamKind::video};
		int index{-1};
		std::wstring name;
		bool selected{};
		std::filesystem::path file;

		friend bool operator==(const PlayableStream&, const PlayableStream&) = default;
	};

	inline constexpr int subtitleFileIndex = 0x10000;

	// Diffractor's loudest volume, 200%: the output at its full volume, and the sound made louder still in its
	// samples, by up to eight times as Diffractor's is, which lifts a quiet film well above a loud one; a sample that
	// would go past full scale is held there.
	inline constexpr float loudestVolume = 2.0f;

	struct PlaybackStatus
	{
		PlaybackState state{PlaybackState::closed};
		std::int64_t position{};
		std::int64_t duration{};
		float volume{1.0f};
		bool muted{};
		bool hasDuration{};
		bool canSeek{};
		bool hasVideo{};
		bool hasAudio{};
		// A drag of the scrubber is showing frames.
		bool scrubbing{};
		std::wstring error;
		std::wstring notice;
		// The file's videos, sounds and subtitles a player can choose between.
		std::vector<PlayableStream> streams;
		// The audio output the sound plays through, once it plays: an id platform::list_audio_playback_devices gives.
		std::string audioOutput;
	};

	inline bool can_play(const PlaybackState state)
	{
		return state == PlaybackState::ready || state == PlaybackState::paused || state == PlaybackState::stopped ||
		       state == PlaybackState::ended;
	}

	inline std::int64_t seek_position(const int fraction, const std::int64_t duration)
	{
		if (fraction <= 0 || duration <= 0) return 0;
		if (fraction >= 1000) return duration;
		// Split before multiplying so even malformed near-INT64_MAX durations are safe.
		return (duration / 1000) * fraction + (duration % 1000) * fraction / 1000;
	}

	// Diffractor's rule: resume only media longer than ten seconds, only when the position saved is more than two
	// seconds from the start and five from the end - neither barely begun nor as good as finished.
	inline bool should_resume_at(const std::int64_t duration, const std::int64_t saved)
	{
		return duration > 10 * ticksPerSecond && saved > 2 * ticksPerSecond && saved < duration - 5 * ticksPerSecond;
	}

	// Where each file played last stopped, for this run: the most recent hundred.
	class ResumePositions
	{
	public:
		void remember(const std::filesystem::path& path, std::int64_t position, std::int64_t duration);
		// The position to start from: the one saved, where should_resume_at allows it, else none.
		std::optional<std::int64_t> resume_at(const std::filesystem::path& path, std::int64_t duration) const;
		void forget(const std::filesystem::path& path);
		size_t size() const { return saved_.size(); }

	private:
		struct Saved
		{
			std::filesystem::path path;
			std::int64_t position{};
		};
		std::vector<Saved> saved_;
	};

	ResumePositions& resume_positions();

	struct OpenOptions
	{
		bool autoplay{true};
		// Where to start; the start where none, or where should_resume_at refuses it.
		std::optional<std::int64_t> start;
		// With no start, start where the file last stopped this run, as should_resume_at allows.
		bool resume{};
		// The container's numbers for the streams to play: -1 for the file's own choice, and for subtitles none.
		int video{-1};
		int audio{-1};
		int subtitle{-1};
		// A subtitle file beside the video to show, in place of any of its own subtitle streams.
		std::filesystem::path subtitleFile;
		// With neither a subtitle stream nor a file asked for, the subtitles Diffractor shows by themselves, as
		// choose_subtitles finds them among the video's own and the files beside it.
		bool chooseSubtitles{};
	};

	class Player final
	{
	public:
		struct Impl;
		explicit Player(std::unique_ptr<Impl> state) noexcept;
		~Player();

		Player(const Player&) = delete;
		Player& operator=(const Player&) = delete;

		void open(const std::filesystem::path& path, bool autoplay = true);
		void open(const std::filesystem::path& path, const OpenOptions& options);
		void play();
		void pause();
		void stop();
		// A seek, found exactly; scrubbing, the frames a drag passes as fast as they come, silently, until a seek that
		// is not ends the drag.
		void seek(std::int64_t ticks, bool scrubbing = false);
		// From 0, silent, to loudestVolume.
		void volume(float value);
		void mute(bool muted);
		// The audio output to play through: an id platform::list_audio_playback_devices gives, or none for the system's
		// default. Sound that plays moves to it from where it is.
		void audio_output(const std::string& id);
		void turn(int clockwiseQuarterTurns);
		// Plays another of the file's streams from where playback is; a subtitle index of -1 shows none, and one from
		// subtitleFileIndex the subtitle file offered under it.
		void select_stream(StreamKind kind, int index);
		void close();
		// Where the video is drawn in the owner's frame, fitted inside and letterboxed.
		void bounds(app::recti bounds);
		app::recti bounds() const;
		// What draws the video: the owner's pane lays it out at bounds, draws it over its own drawing while it shows,
		// and offers it among its elements.
		::ui::element* element() const;
		const PlaybackStatus& status() const;
		// The video frame shown now; null before the first, and for sound alone.
		::core::const_surface_ptr picture() const;
		// Told each picture as it is shown, turned as it is drawn: for another screen that shows the video too.
		void set_picture_handler(std::function<void(const ::core::const_surface_ptr&)> handler);
		// The subtitle on show now - each line on show, where more than one is - or nothing.
		std::wstring subtitle() const;
		const std::filesystem::path& path() const;
		// Where playback is now by the clock the pictures and the sound keep: finer than status's, which is reported a
		// few times a second.
		std::int64_t now() const;
		// The bars of the sound as it is heard, which the player feeds as it plays: the same through its life.
		const std::shared_ptr<AudioScope>& scope() const;

	private:
		std::unique_ptr<Impl> impl_;
	};

	using StatusHandler = std::function<void(const PlaybackStatus&)>;
	// Status changes reach changed on the UI thread. The video is drawn in frame, its owner's, which outlives it; a
	// frame libdesktop does not draw - a test's - leaves the video undrawn but decoded.
	std::unique_ptr<Player> create_player(::ui::frame& frame, StatusHandler changed);
}
