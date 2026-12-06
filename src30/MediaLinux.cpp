// ImageWalker by Zac Walker
// Non-Windows platforms (Linux and macOS) play media through the bundled FFmpeg decoders directly, so the optional
// platform system-codec fallback stays a no-op here.

#include "MediaSystem.h"

namespace iw::media::system
{
	struct Decoder::Impl
	{
	};

	Decoder::Decoder(std::unique_ptr<Impl> state) noexcept : impl_(std::move(state))
	{
	}
	Decoder::~Decoder() = default;
	const std::wstring& Decoder::error() const
	{
		static const std::wstring empty;
		return empty;
	}
	bool Decoder::has_video() const
	{
		return false;
	}
	bool Decoder::has_audio() const
	{
		return false;
	}
	bool Decoder::can_seek() const
	{
		return false;
	}
	std::optional<std::int64_t> Decoder::duration() const
	{
		return std::nullopt;
	}
	bool Decoder::decode_audio(const AudioFormat&)
	{
		return false;
	}
	ReadResult Decoder::read_video(VideoFrame&)
	{
		return ReadResult::failed;
	}
	ReadResult Decoder::read_audio(AudioBlock&)
	{
		return ReadResult::failed;
	}
	bool Decoder::seek(std::int64_t)
	{
		return false;
	}

	Info probe(const std::filesystem::path&, const std::stop_token&)
	{
		return {};
	}

	files::DecodedImage poster(const std::filesystem::path&, int, int, const std::stop_token&)
	{
		return {};
	}

	std::unique_ptr<Decoder> open(const std::filesystem::path&, bool)
	{
		return {};
	}
}
