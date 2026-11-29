// ImageWalker by Zac Walker
// The WAV stream rendered music is read through, as Diffractor's av_pcm writes it: a header made once its renderer has
// loaded, then the samples rendered as each stretch is read, from any offset, a read cut short at the end.

#include "RenderedAudio.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <type_traits>
#include <vector>

namespace iw::media
{
	namespace
	{
		constexpr std::uint64_t wavHeaderBytes = 44;
		constexpr std::uint64_t maximumReadBytes = 8192;

		void put_le16(std::uint8_t* p, const std::uint32_t v)
		{
			p[0] = static_cast<std::uint8_t>(v);
			p[1] = static_cast<std::uint8_t>(v >> 8);
		}

		void put_le32(std::uint8_t* p, const std::uint32_t v)
		{
			put_le16(p, v);
			put_le16(p + 2, v >> 16);
		}

		template <typename Sample> class RenderedFile final : public ::platform::file
		{
		public:
			explicit RenderedFile(std::shared_ptr<RenderedAudio<Sample>> render) : render_(std::move(render)) {}

			std::uint64_t size() const override
			{
				ensure_loaded();
				return ok_ ? wavHeaderBytes + samples_ * static_cast<std::uint64_t>(channels_) * sampleBytes : 0;
			}

			std::uint64_t read(std::uint8_t* buffer, const std::uint64_t bufferSize) const override
			{
				const auto done = read_at(position_, buffer, bufferSize);
				position_ += done;
				return done;
			}

			// Reads all that is asked for, up to the end, as a file does: the decoder's reader takes nothing less. The
			// samples are rendered a short stretch at a time.
			std::uint64_t read_at(const std::uint64_t offset, std::uint8_t* buffer,
			                      const std::uint64_t bufferSize) const override
			{
				std::uint64_t done = 0;
				while (done < bufferSize)
				{
					const auto got = read_some(offset + done, buffer + done, bufferSize - done);
					if (got == 0) break;
					done += got;
				}
				return done;
			}

			std::uint64_t write(const std::uint8_t*, std::uint64_t) override { return 0; }
			std::uint64_t write_at(std::uint64_t, const std::uint8_t*, std::uint64_t) override { return 0; }
			bool flush() const override { return true; }
			bool trunc(std::uint64_t) const override { return false; }
			std::uint64_t pos() const override { return position_; }
			::core::file_path path() const override { return render_->path(); }

			std::uint64_t seek(const std::uint64_t to, const whence from) const override
			{
				const auto total = static_cast<std::int64_t>(size());
				const auto offset = static_cast<std::int64_t>(to);
				std::int64_t target = offset;
				if (from != whence::begin)
				{
					const auto base = from == whence::current ? static_cast<std::int64_t>(position_) : total;
					target = offset > 0 && offset > total - base ? total : base + offset;
				}
				position_ = static_cast<std::uint64_t>(std::clamp<std::int64_t>(target, 0, total));
				return position_;
			}

		private:
			static constexpr int sampleBytes = sizeof(Sample);

			std::uint64_t read_some(const std::uint64_t offset, std::uint8_t* buffer,
			                        const std::uint64_t bufferSize) const
			{
				const auto total = size();
				if (!ok_ || offset >= total || bufferSize == 0) return 0;
				const auto wanted = (std::min)({bufferSize, total - offset, maximumReadBytes});
				std::uint64_t done = 0;
				if (offset < wavHeaderBytes)
				{
					done = (std::min)(wanted, wavHeaderBytes - offset);
					std::memcpy(buffer, header_.data() + offset, static_cast<size_t>(done));
				}
				if (done < wanted)
				{
					const auto frameBytes = static_cast<std::uint64_t>(channels_) * sampleBytes;
					const auto byte = offset + done - wavHeaderBytes;
					const auto first = byte / frameBytes;
					const auto skip = byte % frameBytes;
					const auto count = static_cast<size_t>((skip + wanted - done + frameBytes - 1) / frameBytes);
					scratch_.resize(count * static_cast<size_t>(channels_));
					const auto got = render_->read(first, scratch_.data(), count);
					const auto bytes = (std::min)(wanted - done,
					                              got * frameBytes > skip ? got * frameBytes - skip : std::uint64_t{0});
					using Bits = std::conditional_t<sizeof(Sample) == 2, std::uint16_t, std::uint32_t>;
					for (std::uint64_t i = 0; i < bytes; ++i)
					{
						const auto at = skip + i;
						const auto sample = std::bit_cast<Bits>(scratch_[static_cast<size_t>(at / sampleBytes)]);
						buffer[done + i] = static_cast<std::uint8_t>(sample >> ((at % sampleBytes) * 8));
					}
					done += bytes;
				}
				return done;
			}

			// The header can only be written once the renderer has said how long it is, which loading it finds.
			void ensure_loaded() const
			{
				if (loaded_) return;
				loaded_ = true;
				if (!render_->load()) return;
				rate_ = render_->sample_rate();
				channels_ = render_->channels();
				samples_ = render_->sample_count();
				if (rate_ <= 0 || channels_ < 1 || channels_ > 2 || samples_ == 0 ||
				    samples_ > (UINT32_MAX - 36) / (static_cast<std::uint64_t>(sampleBytes) * channels_) ||
				    static_cast<std::uint64_t>(rate_) * channels_ * sampleBytes > UINT32_MAX)
				{
					::core::log(__FUNCTION__, "the music cannot be read as a PCM WAV stream");
					return;
				}
				const auto frameBytes = static_cast<std::uint32_t>(channels_ * sampleBytes);
				const auto dataBytes = static_cast<std::uint32_t>(samples_ * frameBytes);
				std::memcpy(header_.data(), "RIFF", 4);
				put_le32(header_.data() + 4, 36 + dataBytes);
				std::memcpy(header_.data() + 8, "WAVEfmt ", 8);
				put_le32(header_.data() + 16, 16);
				put_le16(header_.data() + 20, std::is_same_v<Sample, float> ? 3 : 1);
				put_le16(header_.data() + 22, static_cast<std::uint32_t>(channels_));
				put_le32(header_.data() + 24, static_cast<std::uint32_t>(rate_));
				put_le32(header_.data() + 28, static_cast<std::uint32_t>(rate_) * frameBytes);
				put_le16(header_.data() + 32, frameBytes);
				put_le16(header_.data() + 34, sampleBytes * 8);
				std::memcpy(header_.data() + 36, "data", 4);
				put_le32(header_.data() + 40, dataBytes);
				ok_ = true;
			}

			std::shared_ptr<RenderedAudio<Sample>> render_;
			mutable std::uint64_t position_{};
			mutable bool loaded_{};
			mutable bool ok_{};
			mutable std::uint64_t samples_{};
			mutable int rate_{};
			mutable int channels_{1};
			mutable std::array<std::uint8_t, wavHeaderBytes> header_{};
			mutable std::vector<Sample> scratch_;
		};
	}

	::platform::file_ptr open_rendered_stream(std::shared_ptr<RenderedAudio<std::int16_t>> render)
	{
		return std::make_shared<RenderedFile<std::int16_t>>(std::move(render));
	}

	::platform::file_ptr open_rendered_stream(std::shared_ptr<RenderedAudio<float>> render)
	{
		return std::make_shared<RenderedFile<float>>(std::move(render));
	}
}
