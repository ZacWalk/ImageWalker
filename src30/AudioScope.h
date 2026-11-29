// ImageWalker by Zac Walker
// The bars of a sound's spectrum as it is heard - Diffractor's visualizer: the player hands it the samples it gives the
// audio output, stamped with when each is heard, and it measures each stretch of them into a frame of bars for the
// left channel and the right; as the picture is drawn the bars are stepped to what is heard, rising quickly and falling
// slowly.

#pragma once

#include "Media.h"

#include <array>
#include <cstdint>
#include <deque>
#include <mutex>
#include <span>
#include <vector>

namespace iw::media
{
	class AudioScope
	{
	public:
		static constexpr int bars = 64;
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

		// The bars one window of a channel's samples measures, as Diffractor measures them: test seam.
		static std::array<float, bars> measure(std::span<const float> window);
		static constexpr size_t window = 512;

	private:
		struct Frame
		{
			std::int64_t time{};
			Levels levels{};
		};

		mutable std::mutex mutex_;
		std::vector<float> left_;
		std::vector<float> right_;
		// When the first of the samples waiting for a window is heard, and how many a second are heard.
		std::int64_t pendingTime_{};
		std::uint32_t rate_{};
		std::deque<Frame> frames_;
		// The frame heard last and when, which the bars rise and fall towards, and the bars as they show.
		Levels heard_{};
		std::int64_t heardAt_{};
		Levels shown_{};
	};
}
