// ImageWalker by Zac Walker
// Music ImageWalker renders itself - a SID tune, a tracker module - read by the player as a WAV stream that is never
// written, so its clock, pausing, seeking and end are a sound file's own, as Diffractor's native tunes reach its player.

#pragma once

#include <libdesktop/platform.h>

#include <cstddef>
#include <cstdint>
#include <memory>

namespace iw::media
{
	// Renders the samples the stream reads, a stretch at a time, on the player's threads.
	template <typename Sample> class RenderedAudio
	{
	public:
		RenderedAudio() = default;
		virtual ~RenderedAudio() = default;
		RenderedAudio(const RenderedAudio&) = delete;
		RenderedAudio& operator=(const RenderedAudio&) = delete;

		// Reads and checks what it renders: false when that cannot be played. Called on the thread that reads, before
		// anything else.
		virtual bool load() = 0;
		virtual int sample_rate() const = 0;
		virtual int channels() const = 0;
		virtual std::uint64_t sample_count() const = 0;
		// Counts are sample frames; stereo is interleaved. Fewer than count only at the end.
		virtual size_t read(std::uint64_t first, Sample* out, size_t count) = 0;
		virtual ::core::file_path path() const = 0;
	};

	// The WAV stream a renderer is read through: 16-bit PCM, or 32-bit float.
	::platform::file_ptr open_rendered_stream(std::shared_ptr<RenderedAudio<std::int16_t>> render);
	::platform::file_ptr open_rendered_stream(std::shared_ptr<RenderedAudio<float>> render);
}
