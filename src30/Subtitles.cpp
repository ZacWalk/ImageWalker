// ImageWalker by Zac Walker
// Finds the subtitle files beside a video as Diffractor's index pairs them, and reads their lines as FFmpeg's readers
// do: each format's cues timed, and their markup taken out to leave the text a player shows.

#include "Subtitles.h"

#include "DesktopServices.h"
#include "Files.h"
#include "Paths.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <utility>

namespace iw::media
{
	namespace
	{
		constexpr std::int64_t millisecond = ticksPerSecond / 1000;
		// A line whose file gives no end, or one before its start, shows this long.
		constexpr std::int64_t lineFallback = 5 * ticksPerSecond;
		// A film's subtitles run to a few hundred kilobytes and some thousands of lines: a file of far more is not one.
		constexpr std::uint64_t largestFile = 32ull * 1024 * 1024;
		constexpr size_t mostLines = 100000;
		// MicroDVD's rate where neither its file nor its video gives one: film's, as FFmpeg's reader takes it.
		constexpr double filmRate = 24000.0 / 1001.0;
		constexpr auto npos = std::wstring_view::npos;

		struct LanguageNames
		{
			std::wstring_view iso1;
			std::wstring_view iso2b;
			std::wstring_view iso2t;
			std::wstring_view name;
		};

		// Diffractor's languages: ISO 639-1's code, ISO 639-2's two, and the English name.
		constexpr LanguageNames languages[] = {
			{L"en", L"eng", L"eng", L"English"},    {L"de", L"ger", L"deu", L"German"},
			{L"fr", L"fre", L"fra", L"French"},     {L"es", L"spa", L"spa", L"Spanish"},
			{L"it", L"ita", L"ita", L"Italian"},    {L"pt", L"por", L"por", L"Portuguese"},
			{L"nl", L"dut", L"nld", L"Dutch"},      {L"sv", L"swe", L"swe", L"Swedish"},
			{L"da", L"dan", L"dan", L"Danish"},     {L"no", L"nor", L"nor", L"Norwegian"},
			{L"nb", L"nob", L"nob", L"Bokmal"},     {L"fi", L"fin", L"fin", L"Finnish"},
			{L"pl", L"pol", L"pol", L"Polish"},     {L"cs", L"cze", L"ces", L"Czech"},
			{L"sk", L"slo", L"slk", L"Slovak"},     {L"ru", L"rus", L"rus", L"Russian"},
			{L"uk", L"ukr", L"ukr", L"Ukrainian"},  {L"hu", L"hun", L"hun", L"Hungarian"},
			{L"tr", L"tur", L"tur", L"Turkish"},    {L"el", L"gre", L"ell", L"Greek"},
			{L"he", L"heb", L"heb", L"Hebrew"},     {L"ar", L"ara", L"ara", L"Arabic"},
			{L"hi", L"hin", L"hin", L"Hindi"},      {L"ja", L"jpn", L"jpn", L"Japanese"},
			{L"ko", L"kor", L"kor", L"Korean"},     {L"zh", L"chi", L"zho", L"Chinese"},
			{L"th", L"tha", L"tha", L"Thai"},       {L"vi", L"vie", L"vie", L"Vietnamese"},
			{L"id", L"ind", L"ind", L"Indonesian"}, {L"ms", L"may", L"msa", L"Malay"},
			{L"ro", L"rum", L"ron", L"Romanian"},   {L"bg", L"bul", L"bul", L"Bulgarian"},
			{L"hr", L"hrv", L"hrv", L"Croatian"},   {L"sr", L"srp", L"srp", L"Serbian"},
			{L"sl", L"slv", L"slv", L"Slovenian"},  {L"et", L"est", L"est", L"Estonian"},
			{L"lv", L"lav", L"lav", L"Latvian"},    {L"lt", L"lit", L"lit", L"Lithuanian"},
			{L"is", L"ice", L"isl", L"Icelandic"},  {L"ca", L"cat", L"cat", L"Catalan"},
			{L"eu", L"baq", L"eus", L"Basque"},     {L"gl", L"glg", L"glg", L"Galician"},
			{L"fa", L"per", L"fas", L"Persian"},    {L"bn", L"ben", L"ben", L"Bengali"},
			{L"ta", L"tam", L"tam", L"Tamil"},
		};

		// The language a viewer reads, by default Diffractor's own.
		constexpr std::wstring_view viewerLanguage = L"en";

		bool is_digit(const wchar_t c)
		{
			return c >= L'0' && c <= L'9';
		}

		std::wstring_view trim(std::wstring_view text)
		{
			while (!text.empty() && std::iswspace(static_cast<std::wint_t>(text.front()))) text.remove_prefix(1);
			while (!text.empty() && std::iswspace(static_cast<std::wint_t>(text.back()))) text.remove_suffix(1);
			return text;
		}

		bool starts_with(const std::wstring_view text, const std::wstring_view prefix)
		{
			return text.size() >= prefix.size() && paths::iequals(text.substr(0, prefix.size()), prefix);
		}

		std::wstring lowered(const std::wstring_view text)
		{
			std::wstring result(text);
			for (auto& c : result) c = static_cast<wchar_t>(std::towlower(static_cast<std::wint_t>(c)));
			return result;
		}

		// The primary subtag: pt-BR is Portuguese, zh_Hans is Chinese.
		std::wstring_view primary_subtag(std::wstring_view text)
		{
			text = trim(text);
			const auto dash = text.find_first_of(L"-_");
			return dash == npos ? text : text.substr(0, dash);
		}

		const LanguageNames* find_language(const std::wstring_view text)
		{
			const auto code = primary_subtag(text);
			if (code.empty()) return nullptr;
			for (const auto& language : languages)
				if (paths::iequals(code, language.iso1) || paths::iequals(code, language.iso2b) ||
				    paths::iequals(code, language.iso2t) || paths::iequals(code, language.name))
					return &language;
			return nullptr;
		}

		// A word after a video's name that a subtitle file of it may carry: a language, or what kind of subtitles it
		// holds.
		bool is_subtitle_word(const std::wstring_view word)
		{
			return paths::iequals(word, L"forced") || paths::iequals(word, L"sdh") || paths::iequals(word, L"cc") ||
			       find_language(word);
		}

		// The text formats read here; idx and sup are pictures.
		bool is_text_subtitle(std::wstring_view extension)
		{
			if (!extension.empty() && extension.front() == L'.') extension.remove_prefix(1);
			for (const auto text : {L"srt", L"vtt", L"ass", L"ssa", L"smi", L"mpl2", L"sub"})
				if (paths::iequals(extension, text)) return true;
			return false;
		}

		// What a subtitle file's name says after its video's: Movie.2019.en.forced beside Movie.2019 names English,
		// forced. Only the words after the video's name count, so It.2017 beside It.2017 names no language.
		SubtitleFile read_name(const std::wstring_view stem, const std::wstring_view videoStem)
		{
			SubtitleFile result;
			if (stem.size() < videoStem.size() || !paths::iequals(stem.substr(0, videoStem.size()), videoStem))
				return result;
			auto rest = stem.substr(videoStem.size());
			while (!rest.empty())
			{
				const auto end = rest.find_first_of(L". _");
				const auto word = rest.substr(0, end);
				rest = end == npos ? std::wstring_view{} : rest.substr(end + 1);
				if (paths::iequals(word, L"forced")) result.forced = true;
				else if (result.language.empty() && find_language(word)) result.language = word;
			}
			return result;
		}

		void append_code_point(std::wstring& text, char32_t code)
		{
			if (code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) code = 0xfffd;
			if constexpr (sizeof(wchar_t) == sizeof(char16_t))
			{
				if (code > 0xffff)
				{
					const auto value = code - 0x10000;
					text += static_cast<wchar_t>(0xd800 + (value >> 10));
					text += static_cast<wchar_t>(0xdc00 + (value & 0x3ff));
					return;
				}
			}
			text += static_cast<wchar_t>(code);
		}

		bool valid_utf8(const std::string_view bytes)
		{
			for (size_t i = 0; i < bytes.size();)
			{
				const auto c = static_cast<std::uint8_t>(bytes[i]);
				const size_t length = c < 0x80             ? 1
				                      : (c & 0xe0) == 0xc0 ? 2
				                      : (c & 0xf0) == 0xe0 ? 3
				                      : (c & 0xf8) == 0xf0 ? 4
				                                           : 0;
				if (length == 0 || (length > 1 && c < 0xc2) || i + length > bytes.size()) return false;
				for (size_t k = 1; k < length; ++k)
					if ((static_cast<std::uint8_t>(bytes[i + k]) & 0xc0) != 0x80) return false;
				i += length;
			}
			return true;
		}

		// A subtitle file's text: UTF-8, or UTF-16 by its byte order mark, or else Windows-1252, which older subtitle
		// files are most often in.
		std::wstring decode_text(const std::string_view bytes)
		{
			if (bytes.starts_with("\xEF\xBB\xBF")) return desktop::wide(bytes.substr(3));
			const bool little = bytes.starts_with("\xFF\xFE");
			if (little || bytes.starts_with("\xFE\xFF"))
			{
				const auto unit = [&bytes, little](const size_t at)
				{
					const auto first = static_cast<char32_t>(static_cast<std::uint8_t>(bytes[at]));
					const auto second = static_cast<char32_t>(static_cast<std::uint8_t>(bytes[at + 1]));
					return little ? first | second << 8 : second | first << 8;
				};
				std::wstring text;
				text.reserve(bytes.size() / 2);
				for (size_t i = 2; i + 1 < bytes.size(); i += 2)
				{
					auto code = unit(i);
					if (code >= 0xd800 && code < 0xdc00 && i + 3 < bytes.size())
						if (const auto low = unit(i + 2); low >= 0xdc00 && low < 0xe000)
						{
							code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
							i += 2;
						}
					append_code_point(text, code);
				}
				return text;
			}
			if (valid_utf8(bytes)) return desktop::wide(bytes);
			// Windows-1252's 0x80 to 0x9F; the rest of its upper half is Latin-1's.
			static constexpr char16_t high[32]{0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
			                                   0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,   0x017D, 0x8F,
			                                   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
			                                   0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
			std::wstring text;
			text.reserve(bytes.size());
			for (const auto byte : bytes)
			{
				const auto c = static_cast<std::uint8_t>(byte);
				text += static_cast<wchar_t>(c < 0x80 ? c : c < 0xa0 ? high[c - 0x80] : c);
			}
			return text;
		}

		// The lines of text, without their ends: \r\n, \n or \r.
		std::vector<std::wstring_view> lines_of(const std::wstring_view text)
		{
			std::vector<std::wstring_view> lines;
			size_t start = 0;
			for (size_t i = 0; i < text.size(); ++i)
			{
				if (text[i] != L'\n' && text[i] != L'\r') continue;
				lines.push_back(text.substr(start, i - start));
				if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
				start = i + 1;
			}
			if (start < text.size()) lines.push_back(text.substr(start));
			return lines;
		}

		std::optional<std::int64_t> number(const std::wstring_view text)
		{
			if (text.empty() || text.size() > 12) return std::nullopt;
			std::int64_t value = 0;
			for (const auto c : text)
			{
				if (!is_digit(c)) return std::nullopt;
				value = value * 10 + (c - L'0');
			}
			return value;
		}

		// A time as subtitle files write it: 01:02:03,456 or 01:02:03.456, with the hours left out or of one digit -
		// SubStation's 1:02:03.45 is in hundredths - and its fraction of any number of digits.
		std::optional<std::int64_t> parse_time(std::wstring_view text)
		{
			text = trim(text);
			std::int64_t parts[3]{};
			int count = 0;
			size_t i = 0;
			for (;;)
			{
				const auto begin = i;
				std::int64_t value = 0;
				while (i < text.size() && is_digit(text[i]) && i - begin < 9) value = value * 10 + (text[i++] - L'0');
				if (i == begin || count == 3) return std::nullopt;
				parts[count++] = value;
				if (i >= text.size() || text[i] != L':') break;
				++i;
			}
			if (count < 2) return std::nullopt;
			std::int64_t fraction = 0;
			if (i < text.size() && (text[i] == L'.' || text[i] == L','))
			{
				const auto begin = ++i;
				for (std::int64_t scale = ticksPerSecond; i < text.size() && is_digit(text[i]); ++i)
				{
					scale /= 10;
					fraction += (text[i] - L'0') * scale;
				}
				if (i == begin) return std::nullopt;
			}
			if (i != text.size()) return std::nullopt;
			const auto hours = count == 3 ? parts[0] : 0;
			return ((hours * 60 + parts[count - 2]) * 60 + parts[count - 1]) * ticksPerSecond + fraction;
		}

		// A character reference at the start of text - &amp;, &nbsp;, &#233;, &#xE9; - and the characters it takes;
		// none where text does not start with one. A direction mark stands for no character to show.
		std::pair<std::wstring, size_t> reference(const std::wstring_view text)
		{
			const auto end = text.find(L';');
			if (end == npos || end < 2 || end > 10) return {{}, 0};
			const auto name = text.substr(1, end - 1);
			static constexpr std::pair<std::wstring_view, std::wstring_view> named[]{{L"amp", L"&"},  {L"lt", L"<"},
			                                                                         {L"gt", L">"},   {L"quot", L"\""},
			                                                                         {L"apos", L"'"}, {L"nbsp", L" "},
			                                                                         {L"lrm", L""},   {L"rlm", L""}};
			for (const auto& [key, value] : named)
				if (paths::iequals(name, key)) return {std::wstring(value), end + 1};
			if (name.front() != L'#') return {{}, 0};
			const bool hex = name.size() > 1 && (name[1] == L'x' || name[1] == L'X');
			const auto digits = name.substr(hex ? 2 : 1);
			char32_t code = 0;
			for (const auto c : digits)
			{
				const int value = is_digit(c)                     ? c - L'0'
				                  : hex && c >= L'a' && c <= L'f' ? c - L'a' + 10
				                  : hex && c >= L'A' && c <= L'F' ? c - L'A' + 10
				                                                  : -1;
				if (value < 0 || code > 0x10ffff) return {{}, 0};
				code = code * (hex ? 16 : 10) + static_cast<char32_t>(value);
			}
			if (digits.empty()) return {{}, 0};
			std::wstring decoded;
			append_code_point(decoded, code);
			return {decoded, end + 1};
		}

		// Whether text drawn after a SubStation override block is a drawing rather than words: \p1 starts one, \p0
		// ends it.
		bool drawing_after(const std::wstring_view overrides, bool drawing)
		{
			for (auto at = overrides.find(L"\\p"); at != npos; at = overrides.find(L"\\p", at + 2))
			{
				auto i = at + 2;
				int scale = 0;
				bool digits = false;
				for (; i < overrides.size() && is_digit(overrides[i]) && scale < 100; ++i, digits = true)
					scale = scale * 10 + (overrides[i] - L'0');
				if (digits) drawing = scale > 0;
			}
			return drawing;
		}

		enum class Markup
		{
			// SubRip's and WebVTT's tags and character references, a line a line of the file.
			html,
			// SAMI's: HTML, whose line ends are spaces and whose <br> ends a line.
			sami,
			// SubStation's override blocks and drawings, its \N and \h.
			substation,
			// MicroDVD's {y:i} codes; | ends a line, and a / before a line is italics.
			microdvd,
			// MPL2's | between lines and / for italics.
			mpl2
		};

		// The text a line shows: its markup taken out, each line trimmed, and empty lines dropped.
		std::wstring plain(const std::wstring_view text, const Markup markup)
		{
			const bool html = markup == Markup::html || markup == Markup::sami;
			const bool bars = markup == Markup::microdvd || markup == Markup::mpl2;
			std::wstring result;
			result.reserve(text.size());
			bool drawing = false;
			for (size_t i = 0; i < text.size(); ++i)
			{
				const auto c = text[i];
				if (c == L'{' && markup != Markup::mpl2)
				{
					// SubRip and SAMI take a SubStation override, {\an8}, as FFmpeg's readers do.
					const auto close = text.find(L'}', i);
					if (close != npos && (!html || (close > i + 1 && text[i + 1] == L'\\')))
					{
						if (markup == Markup::substation)
							drawing = drawing_after(text.substr(i + 1, close - i - 1), drawing);
						i = close;
						continue;
					}
				}
				if (drawing) continue;
				if (markup == Markup::substation && c == L'\\' && i + 1 < text.size())
				{
					const auto next = text[i + 1];
					if (next == L'N' || next == L'n' || next == L'h')
					{
						result += next == L'h' ? L' ' : L'\n';
						++i;
						continue;
					}
				}
				if (html && c == L'<')
				{
					if (const auto close = text.find(L'>', i); close != npos)
					{
						const auto tag = lowered(trim(text.substr(i + 1, close - i - 1)));
						if (tag == L"br" || tag == L"br/" || tag == L"br /") result += L'\n';
						i = close;
						continue;
					}
				}
				if (html && c == L'&')
				{
					if (auto [decoded, length] = reference(text.substr(i)); length)
					{
						result += decoded;
						i += length - 1;
						continue;
					}
				}
				if (bars && c == L'|')
				{
					result += L'\n';
					continue;
				}
				if (markup == Markup::sami && (c == L'\r' || c == L'\n' || c == L'\t'))
				{
					result += L' ';
					continue;
				}
				result += c;
			}
			std::wstring shown;
			for (auto line : lines_of(result))
			{
				line = trim(line);
				if (bars && line.starts_with(L'/')) line = trim(line.substr(1));
				if (line.empty()) continue;
				if (!shown.empty()) shown += L'\n';
				for (const auto c : line)
				{
					// HTML's runs of spaces are one.
					if (markup == Markup::sami && c == L' ' && shown.ends_with(L' ')) continue;
					shown += c;
				}
			}
			return shown;
		}

		void add(std::vector<SubtitleEvent>& events, const std::int64_t start, const std::int64_t end,
		         std::wstring text)
		{
			if (text.empty() || start < 0 || events.size() >= mostLines) return;
			events.push_back({start, end > start ? end : start + lineFallback, std::move(text)});
		}

		// SubRip: a number, the times - 00:00:01,000 --> 00:00:02,500, perhaps with where the line goes - and the
		// lines, to a blank line, or to the next cue's number and times where the blank line is missing.
		std::vector<SubtitleEvent> read_subrip(const std::wstring_view text)
		{
			std::vector<SubtitleEvent> events;
			const auto lines = lines_of(text);
			for (size_t i = 0; i < lines.size(); ++i)
			{
				const auto arrow = lines[i].find(L"-->");
				if (arrow == npos) continue;
				const auto start = parse_time(lines[i].substr(0, arrow));
				const auto after = trim(lines[i].substr(arrow + 3));
				const auto end = parse_time(after.substr(0, after.find_first_of(L" \t")));
				std::wstring cue;
				auto next = i + 1;
				for (; next < lines.size() && !trim(lines[next]).empty(); ++next)
				{
					if (next + 1 < lines.size() && number(trim(lines[next])) && lines[next + 1].find(L"-->") != npos)
						break;
					if (!cue.empty()) cue += L'\n';
					cue += lines[next];
				}
				i = next - 1;
				if (start && end) add(events, *start, *end, plain(cue, Markup::html));
			}
			return events;
		}

		// WebVTT: after its header, cues of an optional name, the times - 00:01.000 --> 00:02.000, perhaps with
		// settings - and the lines, to a blank line; notes, styles and regions are blocks that are no cues.
		std::vector<SubtitleEvent> read_webvtt(const std::wstring_view text)
		{
			std::vector<SubtitleEvent> events;
			const auto lines = lines_of(text);
			for (size_t i = 0; i < lines.size(); ++i)
			{
				const auto line = trim(lines[i]);
				const auto block = [&line](const std::wstring_view kind)
				{
					return line == kind || (line.starts_with(kind) && std::iswspace(line[kind.size()]));
				};
				if (block(L"NOTE") || block(L"STYLE") || block(L"REGION"))
				{
					while (i + 1 < lines.size() && !trim(lines[i + 1]).empty()) ++i;
					continue;
				}
				const auto arrow = line.find(L"-->");
				if (arrow == npos) continue;
				const auto start = parse_time(line.substr(0, arrow));
				const auto after = trim(line.substr(arrow + 3));
				const auto end = parse_time(after.substr(0, after.find_first_of(L" \t")));
				std::wstring cue;
				for (; i + 1 < lines.size() && !trim(lines[i + 1]).empty(); ++i)
				{
					if (!cue.empty()) cue += L'\n';
					cue += lines[i + 1];
				}
				if (start && end) add(events, *start, *end, plain(cue, Markup::html));
			}
			return events;
		}

		// SubStation, SSA and ASS: the [Events] section's Dialogue lines, whose fields its Format line names - Start,
		// End and Text among them, the Text last and taking the commas in it.
		std::vector<SubtitleEvent> read_substation(const std::wstring_view text)
		{
			std::vector<SubtitleEvent> events;
			std::vector<std::wstring> fields{L"layer",   L"start",   L"end",     L"style",  L"name",
			                                 L"marginl", L"marginr", L"marginv", L"effect", L"text"};
			bool inEvents = false;
			for (const auto source : lines_of(text))
			{
				const auto line = trim(source);
				if (line.starts_with(L'['))
				{
					inEvents = paths::iequals(line, L"[Events]");
					continue;
				}
				if (!inEvents) continue;
				if (starts_with(line, L"Format:"))
				{
					fields.clear();
					for (auto rest = line.substr(7); !rest.empty();)
					{
						const auto comma = rest.find(L',');
						fields.push_back(lowered(trim(rest.substr(0, comma))));
						rest = comma == npos ? std::wstring_view{} : rest.substr(comma + 1);
					}
					continue;
				}
				if (!starts_with(line, L"Dialogue:") || fields.empty()) continue;
				std::vector<std::wstring_view> values;
				auto rest = line.substr(9);
				for (size_t field = 0; field + 1 < fields.size(); ++field)
				{
					const auto comma = rest.find(L',');
					if (comma == npos) break;
					values.push_back(rest.substr(0, comma));
					rest = rest.substr(comma + 1);
				}
				if (values.size() + 1 != fields.size()) continue;
				values.push_back(rest);
				const auto value = [&fields, &values](const std::wstring_view name)
				{
					const auto found = std::ranges::find(fields, name);
					return found == fields.end() ? std::wstring_view{} : values[found - fields.begin()];
				};
				const auto start = parse_time(value(L"start"));
				const auto end = parse_time(value(L"end"));
				if (start && end) add(events, *start, *end, plain(value(L"text"), Markup::substation));
			}
			return events;
		}

		// A number given to an attribute in a tag, lower-cased: start=1000, start="1000".
		std::optional<std::int64_t> attribute_number(const std::wstring_view tag, const std::wstring_view name)
		{
			for (auto at = tag.find(name); at != npos; at = tag.find(name, at + 1))
			{
				auto rest = trim(tag.substr(at + name.size()));
				if (!rest.starts_with(L'=')) continue;
				rest = trim(rest.substr(1));
				if (rest.starts_with(L'"') || rest.starts_with(L'\'')) rest.remove_prefix(1);
				size_t digits = 0;
				while (digits < rest.size() && is_digit(rest[digits])) ++digits;
				return number(rest.substr(0, digits));
			}
			return std::nullopt;
		}

		// SAMI: each SYNC's text shows from its Start, in milliseconds, until the next SYNC's; one of a space alone
		// clears what shows.
		std::vector<SubtitleEvent> read_sami(const std::wstring_view text)
		{
			struct Sync
			{
				std::int64_t start{};
				std::wstring text;
			};
			std::vector<Sync> syncs;
			const auto lower = lowered(text);
			for (auto open = lower.find(L"<sync"); open != npos && syncs.size() < mostLines;)
			{
				const auto close = lower.find(L'>', open);
				if (close == npos) break;
				const auto next = lower.find(L"<sync", close);
				auto body = next != npos ? next : lower.find(L"</body", close);
				if (body == npos) body = lower.size();
				if (const auto start = attribute_number(std::wstring_view(lower).substr(open, close - open), L"start"))
					syncs.push_back(
						{*start * millisecond, plain(text.substr(close + 1, body - close - 1), Markup::sami)});
				open = next;
			}
			std::ranges::stable_sort(syncs, {}, &Sync::start);
			std::vector<SubtitleEvent> events;
			for (size_t k = 0; k < syncs.size(); ++k)
				add(events, syncs[k].start, k + 1 < syncs.size() ? syncs[k + 1].start : 0, std::move(syncs[k].text));
			return events;
		}

		// The two times before MicroDVD's and MPL2's lines - {100}{200} and [10][25] - either of which may be empty,
		// and where the line's text starts; npos where the line does not start with them.
		size_t read_bracketed(const std::wstring_view line, const wchar_t open, const wchar_t close,
		                      std::optional<std::int64_t> (&times)[2])
		{
			size_t i = 0;
			for (auto& time : times)
			{
				if (i >= line.size() || line[i] != open) return npos;
				const auto end = line.find(close, i);
				if (end == npos) return npos;
				const auto text = trim(line.substr(i + 1, end - i - 1));
				if (!text.empty() && !(time = number(text))) return npos;
				i = end + 1;
			}
			return i;
		}

		// MPL2: [10][25]Line|Second line, its times in tenths of a second.
		std::vector<SubtitleEvent> read_mpl2(const std::wstring_view text)
		{
			std::vector<SubtitleEvent> events;
			for (const auto source : lines_of(text))
			{
				std::optional<std::int64_t> times[2];
				const auto line = trim(source);
				const auto body = read_bracketed(line, L'[', L']', times);
				if (body == npos || !times[0]) continue;
				add(events, *times[0] * ticksPerSecond / 10, times[1] ? *times[1] * ticksPerSecond / 10 : 0,
				    plain(line.substr(body), Markup::mpl2));
			}
			return events;
		}

		// MicroDVD: {100}{200}Line|Second line, its times in frames, at the rate a first line of {1}{1}23.976 gives.
		std::vector<SubtitleEvent> read_microdvd(const std::wstring_view text, double rate)
		{
			std::vector<SubtitleEvent> events;
			bool first = true;
			for (const auto source : lines_of(text))
			{
				std::optional<std::int64_t> frames[2];
				const auto line = trim(source);
				const auto body = read_bracketed(line, L'{', L'}', frames);
				if (body == npos || !frames[0]) continue;
				if (std::exchange(first, false) && *frames[0] <= 1 && frames[1].value_or(0) <= 1)
				{
					const std::wstring given(trim(line.substr(body)));
					wchar_t* end{};
					const auto value = std::wcstod(given.c_str(), &end);
					if (!given.empty() && end == given.c_str() + given.size() && value > 0 && value < 1000)
					{
						rate = value;
						continue;
					}
				}
				const auto fps = rate > 0 ? rate : filmRate;
				const auto at = [fps](const std::int64_t frame)
				{
					return static_cast<std::int64_t>(std::llround(static_cast<double>(frame) * ticksPerSecond / fps));
				};
				add(events, at(*frames[0]), frames[1] ? at(*frames[1]) : 0, plain(line.substr(body), Markup::microdvd));
			}
			return events;
		}
	}

	bool is_subtitle_extension(std::wstring_view extension)
	{
		if (!extension.empty() && extension.front() == L'.') extension.remove_prefix(1);
		for (const auto subtitle : {L"srt", L"vtt", L"ass", L"ssa", L"smi", L"sub", L"idx", L"sup", L"mpl2"})
			if (paths::iequals(extension, subtitle)) return true;
		return false;
	}

	std::vector<SubtitleFile> subtitle_files(const std::filesystem::path& video,
	                                         const std::vector<std::filesystem::path>& names)
	{
		const auto videoStem = video.stem().wstring();
		// The names of the photos and videos beside it, which keep subtitles and other sidecars of their own.
		std::vector<std::wstring> owners;
		for (const auto& name : names)
			if (const auto kind = files::classify(name);
			    kind == files::ItemKind::image || kind == files::ItemKind::video)
				owners.push_back(name.stem().wstring());
		const auto owned = [&owners](const std::wstring_view stem)
		{
			return std::ranges::any_of(owners,
			                           [stem](const std::wstring& owner) { return paths::iequals(owner, stem); });
		};
		std::vector<SubtitleFile> result;
		for (const auto& name : names)
		{
			const auto extension = name.extension().wstring();
			if (!is_text_subtitle(extension)) continue;
			auto stem = name.stem().wstring();
			// A VobSub's pictures are read through its .idx, so the .sub beside one is no text.
			const auto index = stem + L".idx";
			const auto indexed = [&index](const std::filesystem::path& other)
			{
				return paths::iequals(other.filename().wstring(), index);
			};
			if (paths::iequals(extension, L".sub") && std::ranges::any_of(names, indexed)) continue;
			const auto fullStem = stem;
			bool belongs = paths::iequals(stem, videoStem);
			for (int words = 0; words < 2 && !belongs && !owned(stem); ++words)
			{
				const auto dot = stem.rfind(L'.');
				if (dot == std::wstring::npos || !is_subtitle_word(std::wstring_view(stem).substr(dot + 1))) break;
				stem.resize(dot);
				belongs = paths::iequals(stem, videoStem);
			}
			if (!belongs) continue;
			auto file = read_name(fullStem, videoStem);
			file.path = video.parent_path() / name.filename();
			result.push_back(std::move(file));
		}
		std::ranges::sort(result, [](const SubtitleFile& a, const SubtitleFile& b)
		{ return paths::natural_compare(a.path.filename().wstring(), b.path.filename().wstring()) < 0; });
		return result;
	}

	std::vector<SubtitleFile> subtitle_files(const std::filesystem::path& video, const std::stop_token& stop)
	{
		std::vector<std::filesystem::path> names;
		const auto folder = video.has_parent_path() ? video.parent_path() : std::filesystem::path(L".");
		std::error_code error;
		std::filesystem::directory_iterator entry(files::native_path(folder), error);
		for (const std::filesystem::directory_iterator end; !error && entry != end; entry.increment(error))
		{
			if (stop.stop_requested()) return {};
			std::error_code kindError;
			if (!entry->is_directory(kindError)) names.push_back(entry->path().filename());
		}
		return subtitle_files(video, names);
	}

	bool same_language(const std::wstring_view a, const std::wstring_view b)
	{
		const auto* first = find_language(a);
		const auto* second = find_language(b);
		if (first && second) return first == second;
		const auto code = primary_subtag(a);
		return !code.empty() && paths::iequals(code, primary_subtag(b));
	}

	std::wstring language_name(const std::wstring_view language)
	{
		const auto text = trim(language);
		if (text.empty() || paths::iequals(text, L"und")) return {};
		if (const auto* found = find_language(text)) return std::wstring(found->name);
		return std::wstring(text);
	}

	std::wstring subtitle_file_name(const SubtitleFile& file)
	{
		auto name = language_name(file.language);
		if (file.forced) name += name.empty() ? L"Forced" : L", forced";
		const auto fileName = file.path.filename().wstring();
		return name.empty() ? fileName : name + L" \u00b7 " + fileName;
	}

	std::optional<SubtitleOffer> choose_subtitles(const std::vector<SubtitleOffer>& offers,
	                                              const std::wstring_view speech)
	{
		const auto pick = [&offers](const bool forced) -> const SubtitleOffer*
		{
			for (const auto& offer : offers)
				if (offer.forced == forced && same_language(offer.language, viewerLanguage)) return &offer;
			return nullptr;
		};
		const auto spoken = trim(speech);
		const bool foreign = !spoken.empty() && !paths::iequals(spoken, L"und") &&
		                     !same_language(spoken, viewerLanguage);
		if (foreign)
		{
			if (const auto* full = pick(false)) return *full;
			// A track that names no language is offered where it is the only one.
			if (offers.size() == 1 && offers.front().language.empty() && !offers.front().forced) return offers.front();
		}
		if (const auto* forced = pick(true)) return *forced;
		return std::nullopt;
	}

	std::vector<SubtitleEvent> read_subtitle_file(const std::filesystem::path& path, const double frameRate,
	                                              const std::stop_token& stop)
	{
		if (!is_text_subtitle(path.extension().wstring()) || stop.stop_requested()) return {};
		const auto file = ::platform::open_file_lock(desktop::file_path(path), ::platform::file_lock_mode::read);
		if (!file) return {};
		const auto size = file->size();
		if (size == 0 || size > largestFile) return {};
		std::string bytes(static_cast<size_t>(size), '\0');
		if (file->read_at(0, reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size()) != bytes.size()) return {};
		if (stop.stop_requested()) return {};
		return parse_subtitles(bytes, path.extension().wstring(), frameRate);
	}

	std::vector<SubtitleEvent> parse_subtitles(const std::string_view bytes, std::wstring_view extension,
	                                           const double frameRate)
	{
		if (!extension.empty() && extension.front() == L'.') extension.remove_prefix(1);
		const auto text = decode_text(bytes);
		std::vector<SubtitleEvent> events;
		if (paths::iequals(extension, L"srt")) events = read_subrip(text);
		else if (paths::iequals(extension, L"vtt")) events = read_webvtt(text);
		else if (paths::iequals(extension, L"ass") || paths::iequals(extension, L"ssa")) events = read_substation(text);
		else if (paths::iequals(extension, L"smi")) events = read_sami(text);
		else if (paths::iequals(extension, L"mpl2")) events = read_mpl2(text);
		else if (paths::iequals(extension, L"sub")) events = read_microdvd(text, frameRate);
		std::ranges::stable_sort(events, {}, &SubtitleEvent::start);
		return events;
	}
}
