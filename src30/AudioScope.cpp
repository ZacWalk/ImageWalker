// ImageWalker by Zac Walker
// The spectrum's bars: each window of 512 samples weighed by a Hann window, transformed, and its strength gathered into
// 64 bars that each span the same ratio of pitch, scaled as Diffractor scales them.

#include "AudioScope.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <cstring>
#include <numbers>

namespace iw::media
{
	namespace
	{
		// The bars rise over this long and fall over this, as Diffractor's do, and show what is heard a little early,
		// for the time the picture takes to reach the screen.
		constexpr double attackSeconds = 0.025;
		constexpr double releaseSeconds = 0.150;
		constexpr std::int64_t lead = ticksPerSecond * 3 / 100;
		// Past the last frame by this long, nothing more is heard: the sound ended, or its samples stopped coming.
		constexpr std::int64_t silenceAfter = ticksPerSecond / 5;
		// The frames measured ahead of what is heard, at most: the player decodes a second or two ahead.
		constexpr size_t mostFrames = 1024;
		// A block more than this from where the samples before it end starts the windows again.
		constexpr std::int64_t gapAllowed = ticksPerSecond / 50;

		// The bin each bar starts at, the last the end of the last bar.
		const std::array<int, AudioScope::bars + 1>& bar_bins()
		{
			static const auto bins = []
			{
				std::array<int, AudioScope::bars + 1> result{};
				for (int i = 0; i <= AudioScope::bars; ++i)
				{
					const auto ratio = static_cast<double>(i) / AudioScope::bars;
					result[i] = static_cast<int>(std::lround(0.5 + std::pow(AudioScope::window / 2.0, ratio)));
					if (i > 0 && result[i] <= result[i - 1]) result[i] = result[i - 1] + 1;
					result[i] = (std::min)(result[i], static_cast<int>(AudioScope::window / 2 - 1));
				}
				return result;
			}();
			return bins;
		}

		// An in-place radix-2 transform of data, whose length is a power of two.
		void transform(std::vector<std::complex<float>>& data)
		{
			const auto n = data.size();
			for (size_t i = 1, j = 0; i < n; ++i)
			{
				auto bit = n >> 1;
				for (; j & bit; bit >>= 1) j ^= bit;
				j ^= bit;
				if (i < j) std::swap(data[i], data[j]);
			}
			for (size_t length = 2; length <= n; length <<= 1)
			{
				const auto angle = -2.0 * std::numbers::pi / static_cast<double>(length);
				const std::complex<float> unit(static_cast<float>(std::cos(angle)),
				                               static_cast<float>(std::sin(angle)));
				for (size_t start = 0; start < n; start += length)
				{
					std::complex<float> turn(1.0f, 0.0f);
					for (size_t k = 0; k < length / 2; ++k)
					{
						const auto even = data[start + k];
						const auto odd = data[start + k + length / 2] * turn;
						data[start + k] = even + odd;
						data[start + k + length / 2] = even - odd;
						turn *= unit;
					}
				}
			}
		}

		float sample_at(const std::uint8_t* frame, const SampleFormat format, const std::uint32_t channel)
		{
			switch (format)
			{
			case SampleFormat::int16:
			{
				std::int16_t value{};
				std::memcpy(&value, frame + channel * 2u, sizeof(value));
				return static_cast<float>(value) / 32768.0f;
			}
			case SampleFormat::int32:
			{
				std::int32_t value{};
				std::memcpy(&value, frame + channel * 4u, sizeof(value));
				return static_cast<float>(static_cast<double>(value) / 2147483648.0);
			}
			case SampleFormat::float32:
			default:
			{
				float value{};
				std::memcpy(&value, frame + channel * 4u, sizeof(value));
				return value;
			}
			}
		}
	}

	std::array<float, AudioScope::bars> AudioScope::measure(const std::span<const float> samples)
	{
		std::array<float, bars> result{};
		if (samples.size() < window) return result;
		std::vector<std::complex<float>> data(window);
		for (size_t i = 0; i < window; ++i)
		{
			const auto hann = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / (window - 1));
			// On the scale of 16-bit samples, which Diffractor's bars are measured on.
			data[i] = {static_cast<float>(static_cast<double>(samples[i]) * 32767.0 * hann), 0.0f};
		}
		transform(data);
		const auto& bins = bar_bins();
		for (int i = 0; i < bars; ++i)
		{
			double loudest = 0.0;
			for (auto bin = bins[i]; bin < bins[i + 1]; ++bin)
				loudest = (std::max)(loudest, static_cast<double>(std::abs(data[static_cast<size_t>(bin) + 1])));
			// Diffractor's scale: the strength in steps of 4096, on a log scale lifted towards the higher bars, whose
			// sounds are quieter, with 444 the bars' full height.
			const auto steps = loudest / 4096.0;
			if (steps > 1.0)
			{
				const auto lift = 1.8 + static_cast<double>(i) / bars;
				result[i] = static_cast<float>(std::clamp(std::log(steps) * 28.0 * lift / 444.0, 0.0, 1.0));
			}
		}
		return result;
	}

	void AudioScope::feed(const std::span<const std::uint8_t> samples, const AudioFormat& format,
	                      const std::int64_t time)
	{
		if (format.channels == 0 || format.sampleRate == 0) return;
		const auto frameBytes = format.frame_bytes();
		const auto count = samples.size() / frameBytes;
		if (count == 0) return;

		const std::scoped_lock lock(mutex_);
		const auto expected = rate_ ? pendingTime_ + static_cast<std::int64_t>(left_.size()) * ticksPerSecond / rate_
		                            : time;
		if (rate_ != format.sampleRate || left_.empty() || std::llabs(time - expected) > gapAllowed)
		{
			left_.clear();
			right_.clear();
			rate_ = format.sampleRate;
			pendingTime_ = time;
		}

		for (size_t i = 0; i < count; ++i)
		{
			const auto* frame = samples.data() + i * frameBytes;
			const auto left = sample_at(frame, format.format, 0);
			left_.push_back(left);
			right_.push_back(format.channels > 1 ? sample_at(frame, format.format, 1) : left);
		}

		while (left_.size() >= window)
		{
			Frame frame;
			frame.time = pendingTime_ + static_cast<std::int64_t>(window / 2) * ticksPerSecond / rate_;
			frame.levels[0] = measure({left_.data(), window});
			frame.levels[1] = measure({right_.data(), window});
			left_.erase(left_.begin(), left_.begin() + static_cast<std::ptrdiff_t>(window));
			right_.erase(right_.begin(), right_.begin() + static_cast<std::ptrdiff_t>(window));
			pendingTime_ += static_cast<std::int64_t>(window) * ticksPerSecond / rate_;
			if (frames_.size() >= mostFrames) frames_.pop_front();
			frames_.push_back(frame);
		}
	}

	void AudioScope::reset()
	{
		const std::scoped_lock lock(mutex_);
		left_.clear();
		right_.clear();
		frames_.clear();
		heard_ = {};
		heardAt_ = 0;
	}

	bool AudioScope::step(const std::int64_t time, const double elapsed)
	{
		const std::scoped_lock lock(mutex_);
		auto peak = heard_;
		bool popped = false;
		while (!frames_.empty() && frames_.front().time <= time + lead)
		{
			heard_ = frames_.front().levels;
			heardAt_ = frames_.front().time;
			frames_.pop_front();
			popped = true;
			for (size_t channel = 0; channel < 2; ++channel)
				for (size_t bar = 0; bar < bars; ++bar)
					peak[channel][bar] = (std::max)(peak[channel][bar], heard_[channel][bar]);
		}
		if (!popped && frames_.empty() && time > heardAt_ + silenceAfter) heard_ = {};

		const auto attack = 1.0 - std::exp(-(std::max)(0.0, elapsed) / attackSeconds);
		const auto release = 1.0 - std::exp(-(std::max)(0.0, elapsed) / releaseSeconds);
		bool moved = false;
		for (size_t channel = 0; channel < 2; ++channel)
		{
			for (size_t bar = 0; bar < bars; ++bar)
			{
				auto& shown = shown_[channel][bar];
				// A peak passed over between two steps is still seen to rise.
				const auto target = popped && peak[channel][bar] > shown ? peak[channel][bar] : heard_[channel][bar];
				if (shown == target) continue;
				moved = true;
				if (std::abs(target - shown) < 0.002f) shown = target;
				else shown += static_cast<float>((target - shown) * (target > shown ? attack : release));
			}
		}
		return moved;
	}

	AudioScope::Levels AudioScope::levels() const
	{
		const std::scoped_lock lock(mutex_);
		return shown_;
	}

	bool AudioScope::at_rest() const
	{
		const std::scoped_lock lock(mutex_);
		for (const auto& channel : shown_)
			for (const auto bar : channel)
				if (bar > 0.0f) return false;
		return true;
	}
}
