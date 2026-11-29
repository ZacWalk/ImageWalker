// ImageWalker by Zac Walker
// The system's own media decoders, which the bundled ones fall back to: Media Foundation on Windows. Linux has no
// system codec API, so there nothing answers.

#pragma once

#include "Media.h"

#include <memory>
#include <optional>

namespace iw::media::system
{
	// What the system reads of a file; nothing where it cannot.
	Info probe(const std::filesystem::path& path, const std::stop_token& stop);
	files::DecodedImage poster(const std::filesystem::path& path, int maximumWidth, int maximumHeight,
	                           const std::stop_token& stop);

	class Decoder
	{
	public:
		virtual ~Decoder() = default;
		virtual const std::wstring& error() const = 0;
		virtual bool has_video() const = 0;
		// The file has sound, decoded or not.
		virtual bool has_audio() const = 0;
		virtual bool can_seek() const = 0;
		virtual std::optional<std::int64_t> duration() const = 0;
		virtual bool decode_audio(const AudioFormat& format) = 0;
		virtual ReadResult read_video(VideoFrame& frame) = 0;
		virtual ReadResult read_audio(AudioBlock& block) = 0;
		virtual bool seek(std::int64_t time) = 0;
	};

	// The file opened for playback; null where the system cannot open it or has no media API. Without video, a decoder
	// that reads its sound alone, as the player's sound thread does.
	std::unique_ptr<Decoder> open(const std::filesystem::path& path, bool video = true);
}
