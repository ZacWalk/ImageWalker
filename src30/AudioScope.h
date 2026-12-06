// ImageWalker by Zac Walker
// The bars of a sound's spectrum as it is heard - Diffractor's visualizer: the player hands it the samples it gives the
// audio output, stamped with when each is heard, and it measures each stretch of them into a frame of bars for the
// left channel and the right; as the picture is drawn the bars are stepped to what is heard, rising quickly and falling
// slowly.

#pragma once

#include "Media.h"

#include <libdesktop/ui/audio_spectrum.h>

#include <array>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace iw::media
{
	class AudioScope
	{
	public:
		static constexpr int bars = ::ui::audio_spectrum::bar_count;
		static constexpr size_t window = ::ui::audio_spectrum::fft_size;
		// Each channel's bars, the left's then the right's, from silence at 0 to loud at 1.
		using Levels = std::array<std::array<float, bars>, 2>;

		// Interleaved samples in format, the first of them heard at time; what is too short to measure waits for the
		// samples that follow it. From the player's sound thread.
		void feed(std::span<const std::uint8_t> samples, const AudioFormat& format, std::int64_t time);
		// Forgets what it was fed, for a seek: what is heard next starts it again. The bars fall from where they are.
		void reset();
		// Steps the bars to what is heard at time, elapsed seconds after the last step; true where they moved.
		bool step(std::int64_t time, double elapsed);
		Levels levels() const;
		// Whether every bar has fallen to nothing.
		bool at_rest() const;
		// Populates a libdesktop vertex buffer with Diffractor's exact 64-bar spectrum geometry.
		void render(const render::vertices_ptr& verts, core::recti rect, core::pointi offset, float alpha) const;

		// The bars one window of a channel's samples measures, as Diffractor measures them: test seam.
		static std::array<float, bars> measure(std::span<const float> window);

	private:
		mutable std::mutex mutex_;
		std::vector<float> pending_;
		std::int64_t pendingTime_{};
		std::uint32_t rate_{};
		std::int64_t lastFedEnd_{};
		bool hasFed_{};
		::ui::audio_spectrum spectrum_;
	};
}
