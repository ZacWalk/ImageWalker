// ImageWalker by Zac Walker
// Reads compressed media into timed BGRA pictures, interleaved PCM and subtitle text, one stream to a reader.

#include "MediaDecode.h"
#include "FfmpegInput.h"
#include "Subtitles.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/display.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <format>

namespace iw::media
{
	namespace
	{
		using ffmpeg::Input;
		using ffmpeg::tickTime;
		constexpr std::int64_t maximumTime = 100LL * 366 * 24 * 3600 * ticksPerSecond;
		// A subtitle whose length its file does not give shows this long, or until the next.
		constexpr std::int64_t subtitleFallback = 5 * ticksPerSecond;

		bool usable_size(const int width, const int height)
		{
			return width > 0 && height > 0 && width <= 8192 && height <= 8192 &&
			       static_cast<std::int64_t>(width) * height <= ffmpeg::maxVideoPixels;
		}

		std::int64_t time_in_ticks(const std::int64_t value, const AVRational timeBase)
		{
			if (value == AV_NOPTS_VALUE || timeBase.num <= 0 || timeBase.den <= 0) return AV_NOPTS_VALUE;
			const auto time = av_rescale_q(value, timeBase, tickTime);
			return time < -maximumTime || time > maximumTime ? AV_NOPTS_VALUE : time;
		}

		std::wstring wide(const std::string_view text)
		{
			return desktop::wide(text);
		}

		bool decodable(const AVStream& stream)
		{
			const auto& codec = *stream.codecpar;
			if (!avcodec_find_decoder(codec.codec_id)) return false;
			return codec.codec_type != AVMEDIA_TYPE_VIDEO || codec.width <= 0 || codec.height <= 0 ||
			       usable_size(codec.width, codec.height);
		}

		bool text_subtitle(const AVCodecID codec)
		{
			return codec == AV_CODEC_ID_SUBRIP || codec == AV_CODEC_ID_SRT || codec == AV_CODEC_ID_ASS ||
			       codec == AV_CODEC_ID_SSA || codec == AV_CODEC_ID_MOV_TEXT || codec == AV_CODEC_ID_WEBVTT ||
			       codec == AV_CODEC_ID_TEXT;
		}

		bool is_kind(const AVStream& stream, const AVMediaType type)
		{
			return stream.codecpar->codec_type == type && (type != AVMEDIA_TYPE_VIDEO || ffmpeg::picture(stream));
		}

		const AVStream* primary(const AVFormatContext& input, const AVMediaType type, const bool decodableOnly)
		{
			const AVStream* first = nullptr;
			for (unsigned i = 0; i < input.nb_streams; ++i)
			{
				const auto& stream = *input.streams[i];
				if (!is_kind(stream, type) || (decodableOnly && !decodable(stream))) continue;
				if (stream.disposition & AV_DISPOSITION_DEFAULT) return &stream;
				if (!first) first = &stream;
			}
			return first;
		}

		// The stream asked for where it is of the kind and plays here, else the file's own choice.
		const AVStream* chosen(const AVFormatContext& input, const AVMediaType type, const int index)
		{
			if (index >= 0 && static_cast<unsigned>(index) < input.nb_streams)
			{
				const auto& stream = *input.streams[index];
				if (is_kind(stream, type) && decodable(stream)) return &stream;
			}
			return primary(input, type, true);
		}

		std::wstring tag(const AVStream& stream, const char* key)
		{
			const auto* entry = av_dict_get(stream.metadata, key, nullptr, 0);
			return entry && entry->value ? wide(entry->value) : std::wstring{};
		}

		std::wstring channels_text(const int channels)
		{
			switch (channels)
			{
			case 1: return L"mono";
			case 2: return L"stereo";
			case 6: return L"5.1";
			case 8: return L"7.1";
			default: return channels > 0 ? std::format(L"{} channels", channels) : std::wstring{};
			}
		}

		// How a menu names a stream: its title or language, then what it is.
		std::wstring stream_name(const AVStream& stream, const int number)
		{
			const auto& codec = *stream.codecpar;
			const std::string_view codecName = avcodec_get_name(codec.codec_id);
			std::wstring what = wide(codecName.starts_with("pcm_") ? std::string_view("PCM") : codecName);
			std::ranges::transform(what, what.begin(),
			                       [](const wchar_t c) { return static_cast<wchar_t>(towupper(c)); });
			if (codec.codec_type == AVMEDIA_TYPE_AUDIO)
			{
				if (const auto channels = channels_text(codec.ch_layout.nb_channels); !channels.empty())
					what += L" " + channels;
			}
			else if (codec.codec_type == AVMEDIA_TYPE_VIDEO && codec.width > 0 && codec.height > 0)
				what += std::format(L" {} x {}", codec.width, codec.height);
			const auto title = tag(stream, "title");
			auto language = language_name(tag(stream, "language"));
			// A title that names the language already says it once: "English", not "English (English)".
			const auto says_language = !language.empty() && title.find(language) != std::wstring::npos;
			const auto titled = language.empty() || says_language ? title : title + L" (" + language + L")";
			std::wstring name = !title.empty()      ? titled
			                    : !language.empty() ? language
			                                        : std::format(L"Track {}", number);
			if (stream.disposition & AV_DISPOSITION_FORCED) name += L", forced";
			return name + L" \u00b7 " + what;
		}

		std::vector<StreamInfo> stream_list(const AVFormatContext& input)
		{
			std::vector<StreamInfo> result;
			int videos = 0, sounds = 0, texts = 0;
			for (unsigned i = 0; i < input.nb_streams; ++i)
			{
				const auto& stream = *input.streams[i];
				StreamInfo info;
				info.index = static_cast<int>(i);
				info.isDefault = (stream.disposition & AV_DISPOSITION_DEFAULT) != 0;
				info.language = tag(stream, "language");
				info.forced = (stream.disposition & AV_DISPOSITION_FORCED) != 0;
				if (is_kind(stream, AVMEDIA_TYPE_VIDEO))
				{
					info.kind = StreamKind::video;
					info.playable = decodable(stream);
					info.name = stream_name(stream, ++videos);
				}
				else if (stream.codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
				{
					info.kind = StreamKind::audio;
					info.playable = decodable(stream);
					info.name = stream_name(stream, ++sounds);
				}
				else if (stream.codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE)
				{
					info.kind = StreamKind::subtitle;
					info.playable = text_subtitle(stream.codecpar->codec_id);
					info.name = stream_name(stream, ++texts);
				}
				else continue;
				result.push_back(std::move(info));
			}
			return result;
		}

		Info media_info(const AVFormatContext& input)
		{
			Info info;
			const auto time = time_in_ticks(input.duration, ffmpeg::microTime);
			if (time != AV_NOPTS_VALUE && time > 0)
			{
				info.hasDuration = true;
				info.duration = time;
			}
			if (const auto* video = primary(input, AVMEDIA_TYPE_VIDEO, false))
			{
				info.hasVideo = true;
				info.width = video->codecpar->width;
				info.height = video->codecpar->height;
				const auto rate = video->avg_frame_rate;
				if (rate.num > 0 && rate.den > 0) info.frameRate = frame_rate(rate.num, rate.den);
				const std::string_view name = avcodec_get_name(video->codecpar->codec_id);
				info.codec = L"Video: " + std::wstring(name.begin(), name.end());
			}
			if (const auto* audio = primary(input, AVMEDIA_TYPE_AUDIO, false))
			{
				info.hasAudio = true;
				const std::string_view name = avcodec_get_name(audio->codecpar->codec_id);
				if (!info.codec.empty()) info.codec += L"; ";
				info.codec += L"Audio: " + (name.starts_with("pcm_")
				                                ? L"PCM (" + std::wstring(name.begin() + 4, name.end()) + L")"
				                                : std::wstring(name.begin(), name.end()));
			}
			info.streams = stream_list(input);
			return info;
		}

		::core::simple_transform rotation(const std::uint8_t* bytes, const size_t size)
		{
			std::int32_t matrix[9];
			if (!bytes || size != sizeof(matrix)) return ::core::simple_transform::none;
			std::memcpy(matrix, bytes, sizeof(matrix));
			const auto degrees = av_display_rotation_get(matrix);
			if (!std::isfinite(degrees)) return ::core::simple_transform::none;
			const auto quarters = (std::lround(degrees / 90.0) + 4) % 4;
			constexpr ::core::simple_transform turns[]{::core::simple_transform::none, ::core::simple_transform::rot_90,
			                                           ::core::simple_transform::rot_180,
			                                           ::core::simple_transform::rot_270};
			return turns[quarters];
		}

		struct Track
		{
			std::unique_ptr<Input> input;
			const AVStream* stream{};
			AVCodecContext* codec{};
			AVPacket* packet{};
			AVFrame* frame{};
			bool flushing{};
			std::int64_t nextTime{};
			std::int64_t origin{};
			// A text subtitle stream read beside the track's own, and what it has said.
			const AVStream* subtitles{};
			std::string subtitleCodec;
			std::vector<SubtitleEvent> said;

			~Track()
			{
				av_frame_free(&frame);
				av_packet_free(&packet);
				avcodec_free_context(&codec);
			}

			int open(std::unique_ptr<Input> source, const AVStream& selected, const AVStream* text = nullptr)
			{
				input = std::move(source);
				stream = &selected;
				const auto start = time_in_ticks(input->format->start_time, ffmpeg::microTime);
				if (start != AV_NOPTS_VALUE) origin = start;
				const auto* implementation = avcodec_find_decoder(stream->codecpar->codec_id);
				if (!implementation) return AVERROR_DECODER_NOT_FOUND;
				codec = avcodec_alloc_context3(implementation);
				frame = av_frame_alloc();
				packet = av_packet_alloc();
				if (!codec || !frame || !packet) return AVERROR(ENOMEM);
				if (const int result = avcodec_parameters_to_context(codec, stream->codecpar); result < 0)
					return result;
				codec->pkt_timebase = stream->time_base;
				codec->max_pixels = ffmpeg::maxVideoPixels;
				codec->max_samples = 2 * 1024 * 1024;
				const auto pixels = static_cast<std::int64_t>(codec->width) * codec->height;
				codec->thread_count = codec->codec_type == AVMEDIA_TYPE_VIDEO && pixels <= 3840LL * 2160
				                          ? (sizeof(void*) == 8 ? 4 : 2)
				                          : 1;
				const int result = avcodec_open2(codec, implementation, nullptr);
				if (result < 0) return result;
				if (text && text_subtitle(text->codecpar->codec_id))
				{
					subtitles = text;
					subtitleCodec = avcodec_get_name(text->codecpar->codec_id);
				}
				for (unsigned i = 0; i < input->format->nb_streams; ++i)
					if (input->format->streams[i] != stream && input->format->streams[i] != subtitles)
						input->format->streams[i]->discard = AVDISCARD_ALL;
				return 0;
			}

			void subtitle(const AVPacket& source)
			{
				auto text = subtitle_text(subtitleCodec,
				                          {source.data, static_cast<size_t>((std::max)(0, source.size))});
				const auto start = time_in_ticks(source.pts != AV_NOPTS_VALUE ? source.pts : source.dts,
				                                 subtitles->time_base);
				if (start == AV_NOPTS_VALUE) return;
				const auto length = time_in_ticks(source.duration, subtitles->time_base);
				SubtitleEvent event;
				event.start = start - origin;
				event.end = event.start + (length != AV_NOPTS_VALUE && length > 0 ? length : subtitleFallback);
				event.text = std::move(text);
				// An empty packet ends the line before it, as MPEG-4 timed text clears its line.
				if (event.text.empty())
				{
					if (!said.empty() && said.back().end > event.start) said.back().end = event.start;
					return;
				}
				said.push_back(std::move(event));
			}

			int read()
			{
				av_frame_unref(frame);
				for (int damaged = 0; !input->io.stop.stop_requested();)
				{
					const int result = avcodec_receive_frame(codec, frame);
					if (result >= 0 || result == AVERROR_EOF) return result;
					if (result != AVERROR(EAGAIN) && (result != AVERROR_INVALIDDATA || ++damaged > 32)) return result;
					if (flushing) return result == AVERROR(EAGAIN) ? AVERROR_EOF : result;
					int consumed;
					for (;;)
					{
						av_packet_unref(packet);
						consumed = av_read_frame(input->format, packet);
						if (consumed < 0 || input->io.stop.stop_requested()) break;
						if (packet->stream_index == stream->index) break;
						if (subtitles && packet->stream_index == subtitles->index) subtitle(*packet);
					}
					if (consumed == AVERROR_EOF && input->buffer->error < 0) return input->buffer->error;
					if (consumed == AVERROR_EOF) flushing = true;
					else if (consumed < 0) return consumed;
					const int sent = avcodec_send_packet(codec, flushing ? nullptr : packet);
					av_packet_unref(packet);
					if (sent < 0 && (sent != AVERROR_INVALIDDATA || ++damaged > 32)) return sent;
				}
				return AVERROR_EXIT;
			}

			bool seek(const std::int64_t time)
			{
				const auto target = av_rescale_q_rnd(time + origin, tickTime, stream->time_base, AV_ROUND_DOWN);
				if (av_seek_frame(input->format, stream->index, target, AVSEEK_FLAG_BACKWARD) < 0) return false;
				avcodec_flush_buffers(codec);
				av_packet_unref(packet);
				av_frame_unref(frame);
				flushing = false;
				nextTime = time;
				// The lines are read again from where the seek lands.
				said.clear();
				return true;
			}

			std::int64_t time() const
			{
				const auto timestamp = time_in_ticks(frame->best_effort_timestamp, stream->time_base);
				return timestamp != AV_NOPTS_VALUE ? timestamp - origin : nextTime;
			}
		};

		AVSampleFormat audio_format(const SampleFormat format)
		{
			switch (format)
			{
			case SampleFormat::int16: return AV_SAMPLE_FMT_S16;
			case SampleFormat::int32: return AV_SAMPLE_FMT_S32;
			default: return AV_SAMPLE_FMT_FLT;
			}
		}

		// An unspecified matrix is guessed as Diffractor and players guess it: BT.2020 only for a picture whose primaries
		// or transfer are BT.2020's, else BT.709 for anything HD - untagged 4K is ordinary SDR video far more often than
		// BT.2020 - and BT.601 for SD.
		int color_matrix(const AVFrame& frame)
		{
			switch (frame.colorspace)
			{
			case AVCOL_SPC_BT709: return SWS_CS_ITU709;
			case AVCOL_SPC_BT2020_NCL:
			case AVCOL_SPC_BT2020_CL: return SWS_CS_BT2020;
			case AVCOL_SPC_SMPTE170M:
			case AVCOL_SPC_BT470BG: return SWS_CS_ITU601;
			case AVCOL_SPC_SMPTE240M: return SWS_CS_SMPTE240M;
			default: break;
			}
			const auto trc = frame.color_trc;
			if (frame.color_primaries == AVCOL_PRI_BT2020 || trc == AVCOL_TRC_SMPTE2084 || trc == AVCOL_TRC_ARIB_STD_B67 ||
			    trc == AVCOL_TRC_BT2020_10 || trc == AVCOL_TRC_BT2020_12)
				return SWS_CS_BT2020;
			return frame.width >= 1280 || frame.height > 576 ? SWS_CS_ITU709 : SWS_CS_ITU601;
		}

		std::wstring failure_text(const std::wstring_view description, const int code)
		{
			return std::wstring(description) + L": " + ffmpeg::error_text(code);
		}

		std::string strip_markup(const std::string_view text, const bool ass)
		{
			std::string result;
			result.reserve(text.size());
			for (size_t i = 0; i < text.size(); ++i)
			{
				const char c = text[i];
				// ASS's overrides and line breaks; SubRip's and WebVTT's tags.
				if (ass && c == '{')
				{
					const auto close = text.find('}', i);
					if (close != std::string_view::npos)
					{
						i = close;
						continue;
					}
				}
				if (ass && c == '\\' && i + 1 < text.size() && (text[i + 1] == 'N' || text[i + 1] == 'n'))
				{
					result += '\n';
					++i;
					continue;
				}
				if (!ass && c == '<')
				{
					const auto close = text.find('>', i);
					if (close != std::string_view::npos)
					{
						i = close;
						continue;
					}
				}
				if (c == '\r') continue;
				result += c;
			}
			while (!result.empty() && (result.back() == '\n' || result.back() == ' ')) result.pop_back();
			while (!result.empty() && (result.front() == '\n' || result.front() == ' ')) result.erase(result.begin());
			return result;
		}
	}

	std::wstring subtitle_text(const std::string_view codec, const std::span<const std::uint8_t> packet)
	{
		std::string_view text(reinterpret_cast<const char*>(packet.data()), packet.size());
		while (!text.empty() && text.back() == '\0') text.remove_suffix(1);
		if (codec == "mov_text")
		{
			if (packet.size() < 2) return {};
			const size_t length = (static_cast<size_t>(packet[0]) << 8) | packet[1];
			text = std::string_view(reinterpret_cast<const char*>(packet.data()) + 2,
			                        (std::min)(length, packet.size() - 2));
			return wide(strip_markup(text, false));
		}
		if (codec == "ass" || codec == "ssa")
		{
			// A Matroska ASS line is ReadOrder, Layer, Style, Name, MarginL, MarginR, MarginV, Effect, Text; a line
			// of a script's events starts with "Dialogue:" and has one field fewer before its text.
			size_t fields = text.starts_with("Dialogue:") ? 9 : 8;
			size_t position = 0;
			for (; fields > 0 && position < text.size(); --fields)
			{
				const auto comma = text.find(',', position);
				if (comma == std::string_view::npos) return {};
				position = comma + 1;
			}
			return wide(strip_markup(text.substr(position), true));
		}
		if (codec == "subrip" || codec == "srt" || codec == "webvtt" || codec == "text")
			return wide(strip_markup(text, false));
		return {};
	}

	struct VideoReader::Impl
	{
		Info info;
		std::wstring error;
		std::unique_ptr<Track> track;
		SwsContext* scale{};
		::core::surface staging;

		~Impl() { sws_freeContext(scale); }

		ReadResult failure(const std::wstring_view description, const int code)
		{
			error = failure_text(description, code);
			return ReadResult::failed;
		}
	};

	VideoReader::VideoReader() : impl_(std::make_unique<Impl>())
	{
	}
	VideoReader::~VideoReader() = default;

	bool VideoReader::open(const std::filesystem::path& path, const std::stop_token& stop, const int stream,
	                       const int subtitle)
	{
		impl_ = std::make_unique<Impl>();
		auto& d = *impl_;
		auto input = std::make_unique<Input>(path, stop);
		if (const int code = input->open(); code < 0)
		{
			d.failure(L"Could not read the media", code);
			return false;
		}
		d.info = media_info(*input->format);
		const auto* selected = chosen(*input->format, AVMEDIA_TYPE_VIDEO, stream);
		if (!selected)
		{
			d.failure(L"No supported video could be decoded", AVERROR_DECODER_NOT_FOUND);
			return false;
		}
		const AVStream* text = subtitle >= 0 && static_cast<unsigned>(subtitle) < input->format->nb_streams
		                           ? input->format->streams[subtitle]
		                           : nullptr;
		auto track = std::make_unique<Track>();
		if (const int code = track->open(std::move(input), *selected, text); code < 0)
		{
			d.failure(L"No supported video could be decoded", code);
			return false;
		}
		d.track = std::move(track);
		return true;
	}

	const Info& VideoReader::info() const
	{
		return impl_->info;
	}

	const std::wstring& VideoReader::error() const
	{
		return impl_->error;
	}

	int VideoReader::stream_index() const
	{
		return impl_->track ? impl_->track->stream->index : -1;
	}

	int VideoReader::subtitle_index() const
	{
		return impl_->track && impl_->track->subtitles ? impl_->track->subtitles->index : -1;
	}

	std::vector<SubtitleEvent> VideoReader::take_subtitles()
	{
		return impl_->track ? std::exchange(impl_->track->said, {}) : std::vector<SubtitleEvent>{};
	}

	ReadResult VideoReader::read(VideoFrame& result, const ::core::sizei limit)
	{
		auto& d = *impl_;
		if (!d.track) return ReadResult::end;
		auto& track = *d.track;
		const int read = track.read();
		if (read == AVERROR_EOF) return ReadResult::end;
		if (read < 0) return d.failure(L"Video decoding stopped", read);
		const AVFrame& frame = *track.frame;
		if (!usable_size(frame.width, frame.height) || limit.cx <= 0 || limit.cy <= 0)
			return d.failure(L"The video picture exceeds the playback size limit", AVERROR(EINVAL));
		auto transform = ::core::simple_transform::none;
		if (const auto* matrix = av_frame_get_side_data(track.frame, AV_FRAME_DATA_DISPLAYMATRIX))
			transform = rotation(matrix->data, matrix->size);
		else if (const auto* trackMatrix = av_packet_side_data_get(track.stream->codecpar->coded_side_data,
		                                                           track.stream->codecpar->nb_coded_side_data,
		                                                           AV_PKT_DATA_DISPLAYMATRIX))
			transform = rotation(trackMatrix->data, trackMatrix->size);

		const bool quarter = transform == ::core::simple_transform::rot_90 ||
		                     transform == ::core::simple_transform::rot_270;
		const auto aspect = frame.sample_aspect_ratio.num > 0 && frame.sample_aspect_ratio.den > 0
		                        ? av_q2d(frame.sample_aspect_ratio)
		                        : 1.0;
		const auto squareWidth = frame.width * std::clamp(aspect, 0.125, 8.0);
		const auto ratio = (std::min)({1.0, (quarter ? limit.cy : limit.cx) / squareWidth,
		                               static_cast<double>(quarter ? limit.cx : limit.cy) / frame.height});
		const auto width = (std::max)(1, static_cast<int>(std::lround(squareWidth * ratio)));
		const auto height = (std::max)(1, static_cast<int>(std::lround(frame.height * ratio)));
		// BI_RGB's fourth byte is padding, not a transparency channel.
		const auto sampler = static_cast<AVPixelFormat>(frame.format);
		d.scale = sws_getCachedContext(d.scale, frame.width, frame.height, sampler, width, height, AV_PIX_FMT_BGRA,
		                               SWS_BILINEAR, nullptr, nullptr, nullptr);
		if (!d.scale) return d.failure(L"Cannot convert the video picture", AVERROR(ENOMEM));
		if (const auto* desc = av_pix_fmt_desc_get(sampler); desc && !(desc->flags & AV_PIX_FMT_FLAG_RGB))
		{
			const auto* matrix = sws_getCoefficients(color_matrix(frame));
			sws_setColorspaceDetails(d.scale, matrix, frame.color_range == AVCOL_RANGE_JPEG, matrix, 1, 0, 1 << 16,
			                         1 << 16);
		}
		if (!result.picture) result.picture = std::make_shared<::core::surface>();
		auto& dest = transform == ::core::simple_transform::none ? *result.picture : d.staging;
		if (!dest.alloc({width, height}, ::core::pixel_format::bgrx8))
			return d.failure(L"Cannot allocate the video picture", AVERROR(ENOMEM));
		std::uint8_t* rows[]{dest.pixels_line(0), nullptr, nullptr, nullptr};
		const int strides[]{static_cast<int>(dest.stride()), 0, 0, 0};
		if (sws_scale(d.scale, frame.data, frame.linesize, 0, frame.height, rows, strides) != height)
			return d.failure(L"Cannot convert the video pixels", AVERROR_INVALIDDATA);
		if (transform != ::core::simple_transform::none)
		{
			result.picture = dest.transform(transform);
			if (!result.picture) return d.failure(L"Cannot orient the video picture", AVERROR(ENOMEM));
		}
		result.duration = time_in_ticks(frame.duration, track.stream->time_base);
		if (result.duration <= 0)
		{
			const auto rate = track.stream->avg_frame_rate;
			result.duration = rate.num > 0 && rate.den > 0 ? av_rescale_q(1, av_inv_q(rate), tickTime)
			                                               : ticksPerSecond / 30;
		}
		result.time = track.time();
		track.nextTime = result.time + (std::max)(result.duration, std::int64_t{1});
		return ReadResult::sample;
	}

	bool VideoReader::seek(const std::int64_t time)
	{
		auto& d = *impl_;
		const auto target = std::clamp(time, std::int64_t{0}, d.info.hasDuration ? d.info.duration : maximumTime);
		return !d.track || d.track->seek(target);
	}

	struct AudioReader::Impl
	{
		Info info;
		std::wstring error;
		std::unique_ptr<Track> track;
		SwrContext* resample{};
		AVChannelLayout sourceLayout{};
		AVChannelLayout targetLayout{};
		int sourceRate{};
		int sourceFormat{-1};
		AudioFormat target;
		bool haveAudioTime{};

		~Impl()
		{
			swr_free(&resample);
			av_channel_layout_uninit(&sourceLayout);
			av_channel_layout_uninit(&targetLayout);
		}

		ReadResult failure(const std::wstring_view description, const int code)
		{
			error = failure_text(description, code);
			return ReadResult::failed;
		}

		int configure_resample(const AVFrame& frame)
		{
			const auto channels = frame.ch_layout.nb_channels;
			if (channels < 1 || channels > 32 || frame.sample_rate < 1000 || frame.sample_rate > 384000 ||
			    frame.nb_samples <= 0 || frame.nb_samples > 2 * frame.sample_rate || !frame.extended_data)
				return AVERROR_INVALIDDATA;
			AVChannelLayout layout{};
			if (frame.ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&layout, channels);
			else if (const int result = av_channel_layout_copy(&layout, &frame.ch_layout); result < 0) return result;
			if (resample && frame.sample_rate == sourceRate && frame.format == sourceFormat &&
			    av_channel_layout_compare(&sourceLayout, &layout) == 0)
			{
				av_channel_layout_uninit(&layout);
				return 0;
			}
			swr_free(&resample);
			av_channel_layout_uninit(&sourceLayout);
			sourceLayout = layout;
			sourceRate = frame.sample_rate;
			sourceFormat = frame.format;
			haveAudioTime = false;
			const auto result = swr_alloc_set_opts2(&resample, &targetLayout, audio_format(target.format),
			                                        static_cast<int>(target.sampleRate), &sourceLayout,
			                                        static_cast<AVSampleFormat>(sourceFormat), sourceRate, 0, nullptr);
			return result < 0 ? result : swr_init(resample);
		}
	};

	AudioReader::AudioReader() : impl_(std::make_unique<Impl>())
	{
	}
	AudioReader::~AudioReader() = default;

	bool AudioReader::open(const std::filesystem::path& path, const std::stop_token& stop, const int stream)
	{
		impl_ = std::make_unique<Impl>();
		auto& d = *impl_;
		auto input = std::make_unique<Input>(path, stop);
		if (const int code = input->open(); code < 0)
		{
			d.failure(L"Could not read the media", code);
			return false;
		}
		d.info = media_info(*input->format);
		const auto* selected = chosen(*input->format, AVMEDIA_TYPE_AUDIO, stream);
		if (!selected)
		{
			d.failure(L"No supported sound could be decoded", AVERROR_DECODER_NOT_FOUND);
			return false;
		}
		auto track = std::make_unique<Track>();
		if (const int code = track->open(std::move(input), *selected); code < 0)
		{
			d.failure(L"No supported sound could be decoded", code);
			return false;
		}
		d.track = std::move(track);
		return true;
	}

	const Info& AudioReader::info() const
	{
		return impl_->info;
	}

	const std::wstring& AudioReader::error() const
	{
		return impl_->error;
	}

	int AudioReader::stream_index() const
	{
		return impl_->track ? impl_->track->stream->index : -1;
	}

	bool AudioReader::decode_audio(const AudioFormat& format)
	{
		auto& d = *impl_;
		if (!d.track || format.sampleRate < 1000 || format.sampleRate > 384000 || !format.channels ||
		    format.channels > 32)
			return false;
		av_channel_layout_uninit(&d.targetLayout);
		if (!format.channelMask || av_channel_layout_from_mask(&d.targetLayout, format.channelMask) < 0 ||
		    d.targetLayout.nb_channels != static_cast<int>(format.channels))
		{
			av_channel_layout_uninit(&d.targetLayout);
			av_channel_layout_default(&d.targetLayout, static_cast<int>(format.channels));
		}
		swr_free(&d.resample);
		d.target = format;
		d.haveAudioTime = false;
		return true;
	}

	ReadResult AudioReader::read(AudioBlock& block)
	{
		auto& d = *impl_;
		if (!d.track || !d.target.sampleRate) return ReadResult::end;
		auto& track = *d.track;
		block.samples.clear();
		for (;;)
		{
			const int read = track.read();
			if (read < 0 && read != AVERROR_EOF) return d.failure(L"Audio decoding stopped", read);
			const bool end = read == AVERROR_EOF;
			const AVFrame& frame = *track.frame;
			if (end && !d.resample) return ReadResult::end;
			if (!end)
				if (const int configured = d.configure_resample(frame); configured < 0)
					return d.failure(L"Cannot convert the audio format", configured);
			const auto delay = swr_get_delay(d.resample, ticksPerSecond);
			const auto time = end ? track.nextTime : track.time() - delay;
			if (!d.haveAudioTime || std::abs(time - track.nextTime) > ticksPerSecond / 20) track.nextTime = time;
			d.haveAudioTime = true;
			const int capacity = swr_get_out_samples(d.resample, end ? 0 : frame.nb_samples);
			if (capacity < 0 || capacity > static_cast<int>(2 * d.target.sampleRate + 4096))
				return d.failure(L"The audio block exceeds the playback size limit", AVERROR(EINVAL));
			block.samples.resize(static_cast<size_t>(capacity) * d.target.frame_bytes());
			std::uint8_t* output = block.samples.data();
			std::array<const std::uint8_t*, 32> planes{};
			if (!end)
				std::copy_n(frame.extended_data,
				            av_sample_fmt_is_planar(static_cast<AVSampleFormat>(frame.format))
				                ? frame.ch_layout.nb_channels
				                : 1,
				            planes.begin());
			const int samples = swr_convert(d.resample, &output, capacity, end ? nullptr : planes.data(),
			                                end ? 0 : frame.nb_samples);
			if (samples < 0) return d.failure(L"Cannot resample audio", samples);
			block.samples.resize(static_cast<size_t>(samples) * d.target.frame_bytes());
			if (samples == 0)
			{
				if (end) return ReadResult::end;
				continue;
			}
			block.time = track.nextTime;
			track.nextTime += av_rescale_q(samples, {1, static_cast<int>(d.target.sampleRate)}, tickTime);
			return ReadResult::sample;
		}
	}

	bool AudioReader::seek(const std::int64_t time)
	{
		auto& d = *impl_;
		const auto target = std::clamp(time, std::int64_t{0}, d.info.hasDuration ? d.info.duration : maximumTime);
		const bool sought = !d.track || d.track->seek(target);
		swr_free(&d.resample);
		d.haveAudioTime = false;
		return sought;
	}

	struct SoftwareDecoder::Impl
	{
		Info info;
		std::wstring error;
		std::unique_ptr<VideoReader> video;
		std::unique_ptr<AudioReader> audio;
	};

	SoftwareDecoder::SoftwareDecoder() : impl_(std::make_unique<Impl>())
	{
	}
	SoftwareDecoder::~SoftwareDecoder() = default;
	SoftwareDecoder::SoftwareDecoder(SoftwareDecoder&&) noexcept = default;
	SoftwareDecoder& SoftwareDecoder::operator=(SoftwareDecoder&&) noexcept = default;

	Info probe_software(const std::filesystem::path& path, const std::stop_token& stop)
	{
		Input input(path, stop);
		const int code = input.open();
		if (code < 0)
		{
			Info failed;
			failed.error = L"Could not read the media: " + ffmpeg::error_text(code);
			return failed;
		}
		auto info = media_info(*input.format);
		if (!info.hasVideo && !info.hasAudio) info.error = L"No audio or video track was found.";
		return info;
	}

	void install_ffmpeg_log()
	{
		av_log_set_level(AV_LOG_WARNING);
		av_log_set_callback([]([[maybe_unused]] void* context, [[maybe_unused]] const int level,
		                       [[maybe_unused]] const char* format, [[maybe_unused]] va_list arguments)
		{
#ifdef _DEBUG
			if (level > av_log_get_level()) return;
			char line[1024];
			int prefix = 1;
			if (av_log_format_line2(context, level, format, arguments, line, sizeof(line), &prefix) >= 0)
				::core::debug_output(std::string_view(line));
#endif
		});
	}

	bool SoftwareDecoder::open(const std::filesystem::path& path, const std::stop_token& stop, const bool videoOnly)
	{
		impl_ = std::make_unique<Impl>();
		auto& d = *impl_;
		auto video = std::make_unique<VideoReader>();
		const bool videoOpened = video->open(path, stop);
		d.info = video->info();
		if (stop.stop_requested()) return false;
		if (videoOpened) d.video = std::move(video);
		else d.error = video->error();
		// A file whose demuxer could not be opened has nothing for a sound reader to try.
		if (!videoOnly && (d.video || d.info.hasAudio || d.error.find(L"No supported video") != std::wstring::npos))
		{
			auto audio = std::make_unique<AudioReader>();
			if (audio->open(path, stop))
			{
				if (!videoOpened) d.info = audio->info();
				d.audio = std::move(audio);
			}
			else if (!d.video) d.error = audio->error();
		}
		if (d.video || d.audio)
		{
			d.error.clear();
			return true;
		}
		if (d.error.empty()) d.error = L"No supported track could be decoded";
		return false;
	}

	const Info& SoftwareDecoder::info() const
	{
		return impl_->info;
	}
	bool SoftwareDecoder::has_video() const
	{
		return impl_->video != nullptr;
	}
	bool SoftwareDecoder::has_audio() const
	{
		return impl_->audio != nullptr;
	}
	const std::wstring& SoftwareDecoder::error() const
	{
		if (impl_->error.empty())
		{
			if (impl_->video && !impl_->video->error().empty()) return impl_->video->error();
			if (impl_->audio) return impl_->audio->error();
		}
		return impl_->error;
	}

	bool SoftwareDecoder::decode_audio(const AudioFormat& format)
	{
		return impl_->audio && impl_->audio->decode_audio(format);
	}

	ReadResult SoftwareDecoder::read_video(VideoFrame& frame, const ::core::sizei limit)
	{
		return impl_->video ? impl_->video->read(frame, limit) : ReadResult::end;
	}

	ReadResult SoftwareDecoder::read_audio(AudioBlock& block)
	{
		return impl_->audio ? impl_->audio->read(block) : ReadResult::end;
	}

	bool SoftwareDecoder::seek(const std::int64_t time)
	{
		const bool video = !impl_->video || impl_->video->seek(time);
		const bool audio = !impl_->audio || impl_->audio->seek(time);
		return video && audio;
	}

	::core::surface_ptr picture_at(VideoReader& reader, const std::int64_t time, const ::core::sizei limit,
	                               const std::stop_token& stop)
	{
		if (!reader.seek(time)) return nullptr;
		VideoFrame frame;
		auto result = ReadResult::end;
		bool read = false;
		while (!stop.stop_requested() && (result = reader.read(frame, limit)) == ReadResult::sample)
		{
			read = true;
			if (frame.time + frame.duration > time) return frame.picture;
		}
		return read && result == ReadResult::end ? frame.picture : nullptr;
	}
}
