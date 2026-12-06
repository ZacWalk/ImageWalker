// ImageWalker by Zac Walker
// Feeds PCM playback samples into libdesktop's shared ui::audio_spectrum visualizer (identical to
// Diffractor's 64-bar FFT spectrum and vertex-buffer bar renderer).

#include "AudioScope.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace iw::media
{
	namespace
	{
		constexpr std::int64_t gapAllowed = ticksPerSecond / 50;
		constexpr std::int64_t silenceAfter = ticksPerSecond / 5;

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
		std::vector<float> stereo(window * 2);
		for (size_t i = 0; i < window; ++i)
		{
			stereo[i * 2] = samples[i];
			stereo[i * 2 + 1] = samples[i];
		}
		::ui::audio_spectrum spectrum;
		spectrum.update_float(stereo.data(), window, 48000, 0.0);
		spectrum.step(1.0, 1.0);
		const auto current = spectrum.test_current_frame();
		for (int i = 0; i < bars; ++i)
			result[static_cast<size_t>(i)] = std::clamp(static_cast<float>(current.data[0][i]) / 444.0f, 0.0f, 1.0f);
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
		const auto pendingFrames = pending_.size() / 2;
		const auto expected =
			rate_ ? pendingTime_ + static_cast<std::int64_t>(pendingFrames) * ticksPerSecond / rate_ : time;
		if (rate_ != format.sampleRate || pending_.empty() || std::llabs(time - expected) > gapAllowed)
		{
			pending_.clear();
			rate_ = format.sampleRate;
			pendingTime_ = time;
		}

		pending_.reserve(pending_.size() + count * 2);
		for (size_t i = 0; i < count; ++i)
		{
			const auto* frame = samples.data() + i * frameBytes;
			const float left = sample_at(frame, format.format, 0);
			const float right = format.channels > 1 ? sample_at(frame, format.format, 1) : left;
			pending_.push_back(left);
			pending_.push_back(right);
		}

		const auto availableFrames = pending_.size() / 2;
		if (availableFrames >= window)
		{
			const double startSeconds = static_cast<double>(pendingTime_) / static_cast<double>(ticksPerSecond);
			const auto used = spectrum_.update_float(pending_.data(), availableFrames, static_cast<int>(rate_),
			                                         startSeconds);
			if (used > 0)
			{
				pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(used * 2));
				pendingTime_ += static_cast<std::int64_t>(used) * ticksPerSecond / rate_;
				lastFedEnd_ = pendingTime_;
				hasFed_ = true;
			}
		}
	}

	void AudioScope::reset()
	{
		const std::scoped_lock lock(mutex_);
		pending_.clear();
		hasFed_ = false;
		spectrum_.clear();
	}

	bool AudioScope::step(const std::int64_t time, const double elapsed)
	{
		const std::scoped_lock lock(mutex_);
		const double seconds = static_cast<double>(time) / static_cast<double>(ticksPerSecond);
		if (hasFed_ && time > lastFedEnd_ + silenceAfter)
		{
			spectrum_.test_push_frame(::ui::audio_spectrum::frame(seconds));
			hasFed_ = false;
		}
		return spectrum_.step(seconds, elapsed);
	}

	AudioScope::Levels AudioScope::levels() const
	{
		const auto current = spectrum_.test_current_frame();
		Levels result{};
		for (int ch = 0; ch < 2; ++ch)
			for (int i = 0; i < bars; ++i)
				result[static_cast<size_t>(ch)][static_cast<size_t>(i)] =
					std::clamp(static_cast<float>(current.data[ch][i]) / 444.0f, 0.0f, 1.0f);
		return result;
	}

	bool AudioScope::at_rest() const
	{
		return spectrum_.at_rest();
	}

	void AudioScope::render(const render::vertices_ptr& verts, const core::recti rect, const core::pointi offset,
	                        const float alpha) const
	{
		spectrum_.render(verts, rect, offset, alpha);
	}
}
