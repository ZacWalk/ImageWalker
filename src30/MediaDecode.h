// ImageWalker by Zac Walker
// Bundled FFmpeg playback decoders, independent of the window and audio device: a video reader and an audio reader,
// each reading its own stream of a file through a demuxer of its own, so each can run on a thread of its own.

#pragma once

#include "Media.h"

#include <span>
#include <string_view>

namespace iw::media
{
	// Decodes one video stream to opaque BGRA pictures with square pixels, upright, and the text of a subtitle stream
	// beside it; on whichever one thread uses it.
	class VideoReader
	{
	public:
		VideoReader();
		~VideoReader();
		VideoReader(const VideoReader&) = delete;
		VideoReader& operator=(const VideoReader&) = delete;

		// stream is the container's number for the video, or -1 for the file's own choice; subtitle the text stream
		// to read beside it, or -1 for none.
		bool open(const std::filesystem::path& path, const std::stop_token& stop = {}, int stream = -1,
		          int subtitle = -1);
		const Info& info() const;
		const std::wstring& error() const;
		// The container's numbers for the video read, and for the subtitles read beside it or -1.
		int stream_index() const;
		int subtitle_index() const;
		// frame.picture is written over when nothing else holds it and it is the right size.
		ReadResult read(VideoFrame& frame, ::core::sizei limit = {1920, 1080});
		bool seek(std::int64_t time);
		// The subtitles read since asked last, in the order they show.
		std::vector<SubtitleEvent> take_subtitles();

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};

	// Decodes one audio stream to interleaved PCM in the format asked for; on whichever one thread uses it.
	class AudioReader
	{
	public:
		AudioReader();
		~AudioReader();
		AudioReader(const AudioReader&) = delete;
		AudioReader& operator=(const AudioReader&) = delete;

		bool open(const std::filesystem::path& path, const std::stop_token& stop = {}, int stream = -1);
		const Info& info() const;
		const std::wstring& error() const;
		// The container's number for the sound read.
		int stream_index() const;
		// Converts the audio to format, resampling it.
		bool decode_audio(const AudioFormat& format);
		ReadResult read(AudioBlock& block);
		bool seek(std::int64_t time);

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};

	// Both of a file's playing streams, for a caller on one thread: the media tests and the poster.
	class SoftwareDecoder
	{
	public:
		SoftwareDecoder();
		~SoftwareDecoder();
		SoftwareDecoder(SoftwareDecoder&&) noexcept;
		SoftwareDecoder& operator=(SoftwareDecoder&&) noexcept;
		bool open(const std::filesystem::path& path, const std::stop_token& stop = {}, bool videoOnly = false);
		const Info& info() const;
		bool has_video() const;
		bool has_audio() const;
		bool decode_audio(const AudioFormat& format);
		ReadResult read_video(VideoFrame& frame, ::core::sizei limit = {1920, 1080});
		ReadResult read_audio(AudioBlock& block);
		bool seek(std::int64_t time);
		const std::wstring& error() const;

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};

	Info probe_software(const std::filesystem::path& path, const std::stop_token& stop);

	// The picture showing at a time, as a player finds it after a seek - read on from the keyframe before it - no
	// larger than limit: the last picture for a time after it, and none where the file cannot be read there or stop is
	// asked.
	::core::surface_ptr picture_at(VideoReader& reader, std::int64_t time, ::core::sizei limit,
	                               const std::stop_token& stop = {});

	// Takes FFmpeg's log from its default, stderr: a debugger sees its warnings in a debug build, and a release
	// build drops them, as what goes wrong with a file reaches the user as the error its decoder returns.
	void install_ffmpeg_log();

	// The text a subtitle packet of a text codec carries, its markup taken out: SubRip's tags, ASS's fields and
	// overrides, MPEG-4 timed text's length. Empty for a codec it does not read.
	std::wstring subtitle_text(std::string_view codec, std::span<const std::uint8_t> packet);
}
