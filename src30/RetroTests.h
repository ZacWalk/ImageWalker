// ImageWalker by Zac Walker
// What ImageWalker 3.0 shows as Diffractor does of a Commodore 64's media, SID tunes, tracker modules and other files:
// which files are which, tunes played through the player for as long as they last, a listing that runs what it names
// on a machine the keyboard drives, and a file's head read as text or as a hex dump.

#pragma once

#include "Files.h"
#include "ImageCanvas.h"
#include "MediaPlayer.h"
#include "MediaTests.h"
#include "Retro.h"
#include "RetroView.h"
#include "TestSystem.h"
#include "TestUi.h"

#include <libdesktop/ui/test_support.h>
#include <libdesktop/ui/views/hex_view.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

namespace iw::tests
{
	class RetroViewAccess
	{
	public:
		static ::ui::element* root(const RetroView& view) { return view.root_.get(); }
		static ::ui::control* document(const RetroView& view) { return view.document_; }
		static std::uint64_t pictures(const RetroView& view) { return view.pictureNumber_; }
		static size_t rows(const RetroView& view) { return view.content_ ? view.content_->listing.rows.size() : 0; }
	};

	namespace retro_fixtures
	{
		using Bytes = std::vector<std::uint8_t>;

		// A C64 BASIC program as a .prg: 10 PRINT "<text>", loaded at $0801.
		inline Bytes program(const std::string_view text)
		{
			const auto next = static_cast<std::uint16_t>(0x0801 + 9 + text.size());
			Bytes prg{0x01, 0x08, static_cast<std::uint8_t>(next), static_cast<std::uint8_t>(next >> 8), 10, 0, 0x99,
			          ' ',  '"'};
			prg.insert(prg.end(), text.begin(), text.end());
			for (const std::uint8_t tail : {std::uint8_t{'"'}, std::uint8_t{0}, std::uint8_t{0}, std::uint8_t{0}})
				prg.push_back(tail);
			return prg;
		}

		// A PSID tune of three, starting on the second: its init routine sets voice 1 sawing at 440Hz at full volume,
		// and its play routine lets the note go after half a second, so a scan finds it falls silent there.
		inline Bytes sid_tune()
		{
			Bytes tune(0x7C, 0);
			const auto text = [&tune](const size_t at, const std::string_view value)
			{
				std::ranges::copy(value, tune.begin() + static_cast<std::ptrdiff_t>(at));
			};
			text(0x00, "PSID");
			tune[0x05] = 2;
			tune[0x07] = 0x7C;
			tune[0x0A] = 0x10; // init at $1000
			tune[0x0C] = 0x10; // play at $1020
			tune[0x0D] = 0x20;
			tune[0x0F] = 3;
			tune[0x11] = 2;
			text(0x16, "ImageWalker Test Tune");
			text(0x36, "Test Author");
			text(0x56, "1987 Test Publisher");
			tune[0x77] = 0x14; // a 6581, PAL
			const Bytes code{
				0x00, 0x10,                   // loads at $1000
				0xA9, 0x0F, 0x8D, 0x18, 0xD4, // full volume
				0xA9, 0x45, 0x8D, 0x00, 0xD4, // voice 1 at A4
				0xA9, 0x1D, 0x8D, 0x01, 0xD4, //
				0xA9, 0x09, 0x8D, 0x05, 0xD4, // attack 0, decay 9
				0xA9, 0xF0, 0x8D, 0x06, 0xD4, // sustain 15, release 0
				0xA9, 0x21, 0x8D, 0x04, 0xD4, // sawtooth, gate on
				0x60, 0xEA,                   // RTS, and a NOP up to $1020
				0xE6, 0xFB, 0xA5, 0xFB,       // INC $FB, LDA $FB
				0xC9, 0x19, 0xD0, 0x05,       // CMP #25, BNE the end
				0xA9, 0x20, 0x8D, 0x04, 0xD4, // sawtooth, gate off
				0x60,                         // RTS
			};
			tune.insert(tune.end(), code.begin(), code.end());
			return tune;
		}

		// A ProTracker module of one pattern: a triangle sample played on its first row and halfway down.
		inline Bytes module()
		{
			Bytes bytes(1084 + 1024 + 64);
			const std::string_view title = "ImageWalker tracker";
			std::ranges::copy(title, bytes.begin());
			const std::string_view sample = "Triangle";
			std::ranges::copy(sample, bytes.begin() + 20);
			bytes[43] = 32;
			bytes[45] = 64;
			bytes[49] = 32;
			bytes[950] = 1;
			bytes[951] = 0x7F;
			std::ranges::copy(std::string_view("M.K."), bytes.begin() + 1080);
			for (const auto& [row, period] : {std::pair{0, 428}, std::pair{32, 339}})
			{
				const auto at = 1084u + static_cast<size_t>(row) * 16u;
				bytes[at] = static_cast<std::uint8_t>(period >> 8);
				bytes[at + 1] = static_cast<std::uint8_t>(period);
				bytes[at + 2] = 0x10;
			}
			bytes[1084 + 6] = 0x0F;
			bytes[1084 + 7] = 1;
			for (int i = 0; i < 64; ++i)
			{
				const auto level = i < 32 ? -96 + i * 6 : 96 - (i - 32) * 6;
				bytes[1084u + 1024u + static_cast<size_t>(i)] = static_cast<std::uint8_t>(
					static_cast<std::int8_t>(level));
			}
			return bytes;
		}

		// Every text drawn, to look for one within.
		struct Drawn final : ::ui::test::recording_draw_context
		{
			Drawn() : recording_draw_context(core::recti{0, 0, 10000, 10000}) {}

			bool shows(const std::string_view value) const
			{
				return std::ranges::any_of(texts, [value](const auto& entry) { return entry.text.contains(value); });
			}
		};
	}

	template <class Reporter> void test_retro_previews(Reporter& reporter)
	{
		using media_fixtures::wait_until;
		reporter.section(L"Commodore 64, SID, tracker and other files");

		reporter.check(files::classify(L"tune.sid") == files::ItemKind::audio &&
		                   files::classify(L"song.mod") == files::ItemKind::audio &&
		                   files::classify(L"song.XM") == files::ItemKind::audio &&
		                   files::classify(L"song.s3m") == files::ItemKind::audio &&
		                   files::classify(L"song.it") == files::ItemKind::audio,
		               L"SID tunes and tracker modules are listed with the sounds, as Diffractor groups them");
		reporter.check(files::classify(L"game.d64") == files::ItemKind::other &&
		                   files::classify(L"game.crt") == files::ItemKind::other &&
		                   retro::preview_of(L"game.d64", files::ItemKind::other) == retro::Preview::commodore &&
		                   retro::preview_of(L"game.prg", files::ItemKind::other) == retro::Preview::commodore &&
		                   retro::preview_of(L"notes.txt", files::ItemKind::document) == retro::Preview::document &&
		                   retro::preview_of(L"song.mp3", files::ItemKind::audio) == retro::Preview::none,
		               L"a Commodore 64's media is listed, and any other file shown as a document");

		const auto root = system_fixtures::fixture_folder(L"iw30-retro");
		std::error_code error;
		if (root.empty() || !std::filesystem::create_directory(root, error))
		{
			reporter.check(false, L"the retro fixtures have a writable folder");
			return;
		}
		const auto tune = root / L"tune.sid";
		const auto song = root / L"song.mod";
		const auto game = root / L"game.prg";
		const auto notes = root / L"notes.txt";
		const auto blob = root / L"blob.bin";
		retro_fixtures::Bytes bytes(256);
		for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i);
		const bool written = media_fixtures::save(tune, retro_fixtures::sid_tune()) &&
		                     media_fixtures::save(song, retro_fixtures::module()) &&
		                     media_fixtures::save(game, retro_fixtures::program("HELLO")) &&
		                     media_fixtures::save(notes,
		                                          {'H', 'e', 'l', 'l', 'o', ' ', 'n', 'o', 't', 'e', 's', '\n'}) &&
		                     media_fixtures::save(blob, bytes);
		const ::core::scope_exit cleanup([&]
		{
			retro::forget_tune();
			std::filesystem::remove_all(root, error);
		});
		reporter.check(written, L"the retro fixtures are written");
		if (!written) return;

		// A tune is read as the WAV its render makes: the span every tune is given until it is shown, and for as long
		// as a scan finds it lasts once it is.
		const auto unshown = media::probe(tune);
		reporter.check(unshown.hasAudio && !unshown.hasVideo &&
		                   unshown.duration ==
		                       static_cast<std::int64_t>(lib64::host::sid_tune_seconds) * media::ticksPerSecond,
		               L"a SID tune not shown plays as sound for the span every tune is given");
		const auto details = files::read_metadata(tune);
		reporter.check(details.title == L"ImageWalker Test Tune" && details.artist == L"Test Author" &&
		                   details.year == 1987 && details.codec == L"MOS 6581",
		               L"a SID tune's details are its header's: its title, author, year and chip");
		const auto moduleInfo = media::probe(song);
		const auto moduleDetails = files::read_metadata(song);
		reporter.check(moduleInfo.hasAudio && moduleInfo.hasDuration && moduleInfo.duration > 0 &&
		                   moduleDetails.title == L"ImageWalker tracker" && !moduleDetails.codec.empty(),
		               L"a tracker module plays as sound, with its title and its format");

		// In a headless window, whose canvas has the keyboard the machine takes its keys from.
		MainWindowAccess host(nullptr, MainWindowAccess::Frame::headless);
		if (!host.create())
		{
			reporter.check(false, L"the retro preview window is available");
			return;
		}
		auto& canvas = host.image_canvas();
		const auto* view = ImageCanvasAccess::retro(canvas);
		const auto player = [&canvas]
		{
			return ImageCanvasAccess::player(canvas);
		};
		const auto opened = [&player]
		{
			const auto* current = player();
			return current && current->status().state != media::PlaybackState::opening &&
			       current->status().state != media::PlaybackState::closed;
		};
		canvas.set_items({{tune, files::ItemKind::audio},
		                  {song, files::ItemKind::audio},
		                  {game, files::ItemKind::other},
		                  {notes, files::ItemKind::document},
		                  {blob, files::ItemKind::other}},
		                 5);

		if (::platform::list_audio_playback_devices().empty())
		{
			// As any sound: with no audio output, the tune fails visibly rather than playing to no one.
			canvas.select_index(0, false, false);
			reporter.check(view &&
			                   wait_until(
								   [&player]
			{
				const auto* current = player();
				return current && current->status().state == media::PlaybackState::error;
			}, std::chrono::seconds(60)) &&
			                   player()->status().error.find(L"audio output") != std::wstring::npos,
			               L"a SID tune with no audio output fails visibly");
			diagnostics::write(L"[ SKIP ] Playing a SID tune or a tracker module needs an audio endpoint.\n");
			if (!view) return;
		}
		else
		{
			// The SID tune: played for as long as it lasts, its panel drawn over the player's controls.
			canvas.select_index(0, false, false);
			reporter.check(view && wait_until(opened, std::chrono::seconds(60)) &&
			                   player()->status().state != media::PlaybackState::error,
			               L"selecting a SID tune opens it in the player");
			if (!view || !opened()) return;
			const auto heard = player()->status();
			reporter.check(heard.hasDuration && heard.duration <= 2 * media::ticksPerSecond,
			               L"the tune shown plays for as long as a scan finds it lasts, not three minutes");
			reporter.check(host.editable_item().empty(), L"a SID tune is played, never opened for editing");
			{
				retro_fixtures::Drawn drawn;
				canvas.on_window_paint(drawn);
				reporter.check(drawn.shows("ImageWalker Test Tune") && drawn.shows("MOS 6581") &&
				                   drawn.shows("Tune 2 of 3"),
				               L"its panel shows the tune's title, its chip and which of its tunes plays");
			}
			ImageCanvasAccess::retro(canvas)->choose_song(3);
			reporter.check(wait_until(
							   [&]
			{
				const auto render = retro::playing_sid(tune);
				return opened() && render && render->details().song == 3;
			}, std::chrono::seconds(60)),
			               L"choosing another of its tunes plays that one");

			// The tracker module: its patterns as they play.
			canvas.select_index(1, false, false);
			reporter.check(wait_until(opened, std::chrono::seconds(10)) &&
			                   player()->status().state != media::PlaybackState::error,
			               L"selecting a tracker module opens it in the player");
			{
				retro_fixtures::Drawn drawn;
				canvas.on_window_paint(drawn);
				reporter.check(drawn.shows("ImageWalker tracker"), L"its panel shows the module's title");
			}
		}

		// The program: listed as the C64 lists it, and run on the machine, which takes the keys and keeps the screen on.
		canvas.select_index(2, false, false);
		reporter.check(wait_until([&] { return RetroViewAccess::rows(*view) == 1; }, std::chrono::seconds(5)) &&
		                   !player(),
		               L"a program file is listed as the C64 lists it, in place of a player");
		{
			retro_fixtures::Drawn drawn;
			canvas.on_window_paint(drawn);
			reporter.check(drawn.shows("Start"), L"and the one thing it holds has Start under it");
			reporter.check(!drawn.shows("Fit"), L"with no zoom shown over a listing, which does not zoom");
		}
		ImageCanvasAccess::retro(canvas)->start_machine(0);
		reporter.check(wait_until([&] { return canvas.machine_running() && RetroViewAccess::pictures(*view) > 0; },
		                          std::chrono::seconds(30)),
		               L"Start runs it on a Commodore 64, whose pictures show as it makes them");
		reporter.check(ImageCanvasAccess::holding_screen(canvas), L"the screen stays on while the machine runs");
		reporter.check(host.window->key(::platform::key::space, {}) && !player(),
		               L"Space is the machine's fire button, not the player's");
		{
			// While it runs the machine has the keys the C64 has, the window's own shortcuts among them, as Diffractor
			// gives it them; a key it lacks, an Alt shortcut and Escape stay the window's.
			using k = ::platform::key;
			const auto focus = canvas.focused_index();
			const auto detailKinds = canvas.detail_kinds();
			const auto muted = canvas.muted();
			const auto autoPlay = canvas.playback().autoPlay;
			bool taken = true;
			for (const ::platform::key key : {k::e, k::k, k::d1, k::backspace, k::left, k::right, k::up, k::down,
			                                  k::home, k::end, k::page_up, k::page_down, k::f1, k::f7, k::f9, k::pause})
				taken = host.window->key(key, {}) && taken;
			taken = host.window->key(k::k, {.shift = true}) && host.window->key(k::f7, {.control = true}) && taken;
			reporter.check(taken && canvas.machine_running() && canvas.focused_index() == focus &&
			                   canvas.detail_kinds() == detailKinds && canvas.muted() == muted &&
			                   canvas.playback().autoPlay == autoPlay && !host.fullscreen_state() && !host.task(),
			               L"letters, digits, the arrows, the function keys, Page Up and Page Down are the machine's");
			reporter.check(canvas.machine_key(k::enter, {}) && !canvas.machine_key(k::f12, {}) &&
			                   !canvas.machine_key(k::k, {.alt = true}) && !canvas.machine_key(k::escape, {}),
			               L"Return too, but not a key it lacks, an Alt shortcut or Escape");
		}
		host.window->key(::platform::key::escape, {});
		reporter.check(!canvas.machine_running() && RetroViewAccess::rows(*view) == 1 &&
		                   !ImageCanvasAccess::holding_screen(canvas),
		               L"Escape switches the machine off and shows the listing again");

		// Any other file: its head as text, or as a hex dump.
		canvas.select_index(3, false, false);
		reporter.check(wait_until([&] { return RetroViewAccess::document(*view) != nullptr; }, std::chrono::seconds(5)),
		               L"a text file is shown as its text");
		{
			retro_fixtures::Drawn drawn;
			canvas.on_window_paint(drawn);
			// The view draws a run per word.
			reporter.check(drawn.shows("Hello") && drawn.shows("notes"), L"read-only, in the canvas");
		}
		canvas.select_index(4, false, false);
		reporter.check(wait_until([&]
		{ return dynamic_cast<::ui::hex_view*>(RetroViewAccess::document(*view)) != nullptr; },
		                          std::chrono::seconds(5)),
		               L"a file that is not text is shown as a hex dump");
		{
			retro_fixtures::Drawn drawn;
			canvas.on_window_paint(drawn);
			reporter.check(drawn.shows("00000000") && drawn.shows("00 01 02 03"),
			               L"its offsets and bytes in hexadecimal");
		}
	}
}
