// ImageWalker by Zac Walker
// Routes local media to the bundled decoder or the system's own: Media Foundation on Windows.

#include "Media.h"
#include "MediaDecode.h"
#include "MediaSystem.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace iw::media
{
	bool is_media(const files::ItemKind kind)
	{
		return kind == files::ItemKind::video || kind == files::ItemKind::audio;
	}

	std::wstring duration_text(const std::int64_t ticks)
	{
		const auto seconds = (std::max)(std::int64_t{0}, ticks) / ticksPerSecond;
		return seconds >= 3600 ? std::format(L"{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60)
		                       : std::format(L"{}:{:02}", seconds / 60, seconds % 60);
	}

	double frame_rate(const std::uint32_t numerator, const std::uint32_t denominator)
	{
		if (!numerator || !denominator) return 0;
		const double result = static_cast<double>(numerator) / denominator;
		return result >= 0.001 && result <= 1000 ? result : 0;
	}

	Info probe(const std::filesystem::path& path, const std::stop_token& stop)
	{
		if (stop.stop_requested()) return {};
		auto bundled = probe_software(path, stop);
		if (stop.stop_requested()) return {};
		if (bundled.hasAudio || bundled.hasVideo) return bundled;
		auto native = system::probe(path, stop);
		if (stop.stop_requested()) return {};
		if (native.hasAudio || native.hasVideo) return native;
		return bundled;
	}

	files::DecodedImage poster(const std::filesystem::path& path, const int maximumWidth, const int maximumHeight,
	                           const std::stop_token& stop)
	{
		if (stop.stop_requested() || maximumWidth <= 0 || maximumHeight <= 0) return {};
		SoftwareDecoder decoder;
		if (decoder.open(path, stop, true))
		{
			VideoFrame frame;
			if (decoder.read_video(frame, {maximumWidth, maximumHeight}) == ReadResult::sample && frame.picture &&
			    !stop.stop_requested())
			{
				const auto size = frame.picture->dimensions();
				const auto& info = decoder.info();
				files::DecodedImage image;
				image.width = size.cx;
				image.height = size.cy;
				image.originalWidth = info.width > 0 ? info.width : size.cx;
				image.originalHeight = info.height > 0 ? info.height : size.cy;
				image.pixels.resize(static_cast<size_t>(size.cx) * size.cy);
				for (int y = 0; y < size.cy; ++y)
				{
					auto* out = image.pixels.data() + static_cast<size_t>(y) * size.cx;
					std::memcpy(out, frame.picture->pixels_line(y), static_cast<size_t>(size.cx) * 4);
					for (int x = 0; x < size.cx; ++x) out[x] |= 0xff000000;
				}
				return image;
			}
		}
		return stop.stop_requested() ? files::DecodedImage{} : system::poster(path, maximumWidth, maximumHeight, stop);
	}

	struct Decoder::Impl
	{
		SoftwareDecoder bundled;
		std::unique_ptr<system::Decoder> fallback;
		std::wstring notice;
		bool usingBundled{};
	};

	Decoder::Decoder() : impl_(std::make_unique<Impl>())
	{
	}
	Decoder::~Decoder() = default;

	bool Decoder::open(const std::filesystem::path& path, const std::stop_token& stop)
	{
		auto& d = *impl_;
		d.fallback.reset();
		d.notice.clear();
		d.usingBundled = d.bundled.open(path, stop);
		const auto& info = d.bundled.info();
		const bool missingVideo = info.hasVideo && !d.bundled.has_video();
		if (!stop.stop_requested() && (!d.usingBundled || missingVideo))
		{
			auto fallback = system::open(path);
			if (fallback && (!missingVideo || fallback->has_video()))
			{
				d.fallback = std::move(fallback);
				d.usingBundled = false;
				d.bundled = SoftwareDecoder{};
				return true;
			}
		}
		if (d.usingBundled && missingVideo) d.notice = L"The video codec is unavailable; playing sound only.";
		else if (d.usingBundled && info.hasAudio && !d.bundled.has_audio())
			d.notice = L"The audio codec is unavailable; playing video without sound.";
		return !stop.stop_requested() && d.usingBundled;
	}

	bool Decoder::decode_audio(const AudioFormat& format)
	{
		return impl_->usingBundled ? impl_->bundled.decode_audio(format)
		                           : impl_->fallback && impl_->fallback->decode_audio(format);
	}
	const std::wstring& Decoder::error() const
	{
		return impl_->fallback ? impl_->fallback->error() : impl_->bundled.error();
	}
	const std::wstring& Decoder::notice() const
	{
		return impl_->notice;
	}
	bool Decoder::has_video() const
	{
		return impl_->usingBundled ? impl_->bundled.has_video() : impl_->fallback && impl_->fallback->has_video();
	}
	bool Decoder::has_audio() const
	{
		return impl_->usingBundled ? impl_->bundled.has_audio() : impl_->fallback && impl_->fallback->has_audio();
	}
	bool Decoder::can_seek() const
	{
		return impl_->usingBundled ? impl_->bundled.info().hasDuration : impl_->fallback && impl_->fallback->can_seek();
	}
	std::optional<std::int64_t> Decoder::duration() const
	{
		if (impl_->usingBundled && impl_->bundled.info().hasDuration) return impl_->bundled.info().duration;
		return impl_->fallback ? impl_->fallback->duration() : std::nullopt;
	}
	ReadResult Decoder::read_video(VideoFrame& frame)
	{
		return impl_->usingBundled ? impl_->bundled.read_video(frame)
		       : impl_->fallback   ? impl_->fallback->read_video(frame)
		                           : ReadResult::end;
	}
	ReadResult Decoder::read_audio(AudioBlock& block)
	{
		return impl_->usingBundled ? impl_->bundled.read_audio(block)
		       : impl_->fallback   ? impl_->fallback->read_audio(block)
		                           : ReadResult::end;
	}
	bool Decoder::seek(const std::int64_t time)
	{
		return impl_->usingBundled ? impl_->bundled.seek(time) : impl_->fallback && impl_->fallback->seek(time);
	}
}
