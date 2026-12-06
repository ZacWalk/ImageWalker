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

	class Decoder final
	{
	public:
		struct Impl;
		explicit Decoder(std::unique_ptr<Impl> state) noexcept;
		~Decoder();

		Decoder(const Decoder&) = delete;
		Decoder& operator=(const Decoder&) = delete;

		const std::wstring& error() const;
		bool has_video() const;
		// The file has sound, decoded or not.
		bool has_audio() const;
		bool can_seek() const;
		std::optional<std::int64_t> duration() const;
		bool decode_audio(const AudioFormat& format);
		ReadResult read_video(VideoFrame& frame);
		ReadResult read_audio(AudioBlock& block);
		bool seek(std::int64_t time);

	private:
		std::unique_ptr<Impl> impl_;
	};

	// The file opened for playback; null where the system cannot open it or has no media API. Without video, a decoder
	// that reads its sound alone, as the player's sound thread does.
	std::unique_ptr<Decoder> open(const std::filesystem::path& path, bool video = true);
}
