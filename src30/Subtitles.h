// ImageWalker by Zac Walker
// Subtitle files beside a video, as Diffractor finds and shows them: which files in its folder are its subtitles and
// what language each names, the subtitles a video shows by itself, and the lines a subtitle file holds. ImageWalker's
// FFmpeg has no subtitle readers, so the text formats are read here: SubRip, WebVTT, SubStation, SAMI, MPL2 and
// MicroDVD.

#pragma once

#include "Media.h"

#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace iw::media
{
	// A subtitle file beside a video, and what its name says after the video's: the language - en, eng, English,
	// pt-BR - and whether it is forced, translating only what is said in another language.
	struct SubtitleFile
	{
		std::filesystem::path path;
		std::wstring language;
		bool forced{};
	};

	// Whether an extension, with or without its dot, is a subtitle file's: text - srt, vtt, ass, ssa, smi, mpl2, sub -
	// or pictures, idx and sup.
	bool is_subtitle_extension(std::wstring_view extension);

	// The subtitle files among the names of a video's folder that are the video's, as Diffractor pairs them: named as
	// it is, or with up to two words after its name, each a language or forced, SDH or CC - Movie.srt, Movie.en.srt,
	// Movie.en.forced.srt - but not where a shorter name is another photo's or video's, so with Johnny.English.mkv
	// beside Johnny.mkv, Johnny.English.srt is the first film's. Only the text formats ImageWalker shows are listed: a
	// .sub beside an .idx of its name is a VobSub's pictures. In name order.
	std::vector<SubtitleFile> subtitle_files(const std::filesystem::path& video,
	                                         const std::vector<std::filesystem::path>& names);
	// The same, from the video's folder as it is now.
	std::vector<SubtitleFile> subtitle_files(const std::filesystem::path& video, const std::stop_token& stop = {});

	// Whether two languages - ISO 639-1 or 639-2 codes, with or without a region, or English names - are one.
	bool same_language(std::wstring_view a, std::wstring_view b);
	// A language's English name, from its code or its name: the text itself where it names none known, and nothing
	// for none or "und".
	std::wstring language_name(std::wstring_view language);
	// How a menu names a subtitle file: its language, whether it is forced, and the file's name.
	std::wstring subtitle_file_name(const SubtitleFile& file);

	// One of the subtitles a video offers: one of its own streams, by the container's number, or a file beside it.
	struct SubtitleOffer
	{
		int stream{-1};
		std::filesystem::path file;
		std::wstring language;
		bool forced{};
	};

	// The subtitles a video shows by itself, as Diffractor chooses them by default for a viewer of its own language,
	// English: an English track where the speech is in another language - or the one track there is, where it names no
	// language - and otherwise an English forced track, which translates only what is foreign. speech is the playing
	// sound's language, empty where it names none.
	std::optional<SubtitleOffer> choose_subtitles(const std::vector<SubtitleOffer>& offers, std::wstring_view speech);

	// The lines a subtitle file holds, in the order they show: none where it is not one of the text formats, or cannot
	// be read. A MicroDVD file counts its lines' times in frames, at the rate its first line gives, else frameRate.
	std::vector<SubtitleEvent> read_subtitle_file(const std::filesystem::path& path, double frameRate = 0,
	                                              const std::stop_token& stop = {});
	// The same from a file's bytes, which are UTF-8, UTF-16 with its byte order mark, or else Windows-1252, read in the
	// format its extension names.
	std::vector<SubtitleEvent> parse_subtitles(std::string_view bytes, std::wstring_view extension,
	                                           double frameRate = 0);
}
