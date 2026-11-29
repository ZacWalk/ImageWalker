// ImageWalker by Zac Walker
// Linux has no system codec API to fall back to, so media plays through the bundled FFmpeg decoders alone.

#include "MediaSystem.h"

namespace iw::media::system
{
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
