// ImageWalker by Zac Walker
// Local media probing, poster decoding and playback; no network or downloaded codecs.

#pragma once

#include "Files.h"

#include <libdesktop/core.h>

#include <memory>

namespace iw::media
{
	inline constexpr std::int64_t ticksPerSecond = 10000000;

	enum class StreamKind
	{
		video,
		audio,
		subtitle
	};

	// One of a file's streams: the container's number for it, how a menu names it, whether the file plays it unless
	// asked otherwise, and whether this build can play or show it; the language its tags give - eng, fr - and whether
	// it is forced, translating only what is said in another language.
	struct StreamInfo
	{
		StreamKind kind{StreamKind::video};
		int index{-1};
		std::wstring name;
		bool isDefault{};
		bool playable{};
		std::wstring language;
		bool forced{};

		friend bool operator==(const StreamInfo&, const StreamInfo&) = default;
	};

	// A subtitle's text and when it shows, in 100-nanosecond ticks on the media's timeline.
	struct SubtitleEvent
	{
		std::int64_t start{};
		std::int64_t end{};
		std::wstring text;

		friend bool operator==(const SubtitleEvent&, const SubtitleEvent&) = default;
	};

	struct Info
	{
		std::int64_t duration{};
		int width{};
		int height{};
		double frameRate{};
		std::wstring codec;
		std::wstring error;
		bool hasDuration{};
		bool hasVideo{};
		bool hasAudio{};
		// Every stream a player could choose between: its videos, its sounds and the subtitles it can show.
		std::vector<StreamInfo> streams;
	};

	// What follows a video or sound played to its end, as Diffractor's Repeat choices say: the end of a sequence, the
	// first item again after the last, or the same item again.
	enum class Repeat
	{
		none,
		all,
		one
	};

	// Diffractor's playback options: how loud - a percentage, louder than the sound itself past 100 - and whether
	// muted; whether a video or sound plays as it is selected; whether the next item follows one that ends; whether a
	// file resumes where it last stopped; what repeats; and the audio output, an id
	// platform::list_audio_playback_devices gives, or none for the system's default.
	struct PlaybackOptions
	{
		int volume{100};
		bool muted{};
		bool autoPlay{};
		bool autoAdvance{};
		bool resume{true};
		Repeat repeat{Repeat::none};
		std::string audioOutput;

		friend bool operator==(const PlaybackOptions&, const PlaybackOptions&) = default;
	};

	// What follows the item shown once it has ended - a video or sound played through, or a photo's time up in a
	// slideshow - as Diffractor decides it.
	enum class Advance
	{
		// Nothing has ended.
		none,
		// The sequence ends.
		stop,
		// The item shown again: played from its start, or a photo held for another delay.
		hold,
		// On to the next item.
		advance
	};

	// What the decision rests on. The caller finds the items it could go on to: the next photo, video or sound after
	// the one shown, and going round to the first after the last, and whether either is the one shown.
	struct SequenceEnd
	{
		bool slideshow{};
		bool photo{};
		bool playable{};
		bool mediaEnded{};
		bool photoElapsed{};
		// There is a list of items to go on in.
		bool canNext{};
		bool hasNext{};
		bool nextIsCurrent{};
		bool hasWrapped{};
		bool wrappedIsCurrent{};
		Repeat repeat{Repeat::none};
		bool autoAdvance{};
	};

	inline Advance advance(const SequenceEnd& end)
	{
		// A slideshow on something that can neither play nor time out would stall, so it ends.
		if (end.slideshow && !end.photo && !end.playable) return Advance::stop;
		if (!(end.photo ? end.photoElapsed : end.mediaEnded)) return Advance::none;
		if (!end.canNext) return Advance::stop;
		// Repeat one holds on the item, a photo for another delay.
		if (end.repeat == Repeat::one) return Advance::hold;
		// Going on while browsing is a choice; a slideshow always goes on, as that is what it is.
		if (!end.slideshow && !end.autoAdvance) return Advance::stop;
		if (end.hasNext) return end.nextIsCurrent ? Advance::hold : Advance::advance;
		// Only Repeat all goes round to the first item after the last.
		if (end.repeat == Repeat::all && end.hasWrapped) return end.wrappedIsCurrent ? Advance::hold : Advance::advance;
		return Advance::stop;
	}

	bool is_media(files::ItemKind kind);
	std::wstring duration_text(std::int64_t ticks);
	double frame_rate(std::uint32_t numerator, std::uint32_t denominator);
	Info probe(const std::filesystem::path& path, const std::stop_token& stop = {});
	files::DecodedImage poster(const std::filesystem::path& path, int maximumWidth, int maximumHeight,
	                           const std::stop_token& stop = {});

	enum class SampleFormat
	{
		float32,
		int16,
		int32
	};

	// Interleaved PCM: an audio output's own mix format.
	struct AudioFormat
	{
		std::uint32_t sampleRate{};
		std::uint32_t channels{};
		std::uint64_t channelMask{};
		SampleFormat format{SampleFormat::float32};

		std::uint32_t frame_bytes() const { return channels * (format == SampleFormat::int16 ? 2u : 4u); }
	};

	// A picture of opaque RGB rows, top down, shown from time for duration; times are 100-nanosecond ticks.
	struct VideoFrame
	{
		std::int64_t time{};
		std::int64_t duration{};
		::core::surface_ptr picture;
		// Shown at once as a seek's first sight of where it goes, before the exact frame there is found.
		bool early{};
	};

	struct AudioBlock
	{
		std::int64_t time{};
		std::vector<std::uint8_t> samples;
	};

	enum class ReadResult
	{
		sample,
		end,
		failed
	};

	// Decodes one local file for playback on the thread that opened it: video as opaque RGB32 pictures with
	// square pixels, and audio as interleaved PCM in the format asked for. A seek lands at or before the time
	// asked for, so what comes before it is the caller's to skip.
	class Decoder
	{
	public:
		Decoder();
		~Decoder();
		Decoder(const Decoder&) = delete;
		Decoder& operator=(const Decoder&) = delete;

		bool open(const std::filesystem::path& path, const std::stop_token& stop = {});
		// Converts the audio to format, resampling it; false leaves the file silent.
		bool decode_audio(const AudioFormat& format);
		const std::wstring& error() const;

		bool has_video() const;
		// The file has sound, decoded or not.
		bool has_audio() const;
		const std::wstring& notice() const;
		bool can_seek() const;
		std::optional<std::int64_t> duration() const;

		// frame.picture is written over when nothing else holds it and it is the right size.
		ReadResult read_video(VideoFrame& frame);
		ReadResult read_audio(AudioBlock& block);
		bool seek(std::int64_t time);

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};
}
