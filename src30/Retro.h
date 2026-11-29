// ImageWalker by Zac Walker
// The files ImageWalker 3.0 shows as Diffractor does beyond photos, videos and sounds: a Commodore 64's disks, tapes,
// cartridges and programs, which lib64 lists and runs; SID tunes, which lib64's host library renders, and tracker
// modules, which libopenmpt renders, both played as the player plays any sound; and any other file's head, as text or
// as a hex dump. Which file is which, and the tune the canvas shows as the player hears it.

#pragma once

#include "Files.h"
#include "Tracker.h"

#include <lib64/host/sid_render.h>
#include <libdesktop/platform.h>

#include <filesystem>
#include <memory>
#include <stop_token>

namespace iw::retro
{
	// What of a file the canvas shows itself, beside a photo and a video's picture.
	enum class Preview
	{
		none,
		// Its listing, as the C64 lists a disk, whose rows run what they name on an emulated C64.
		commodore,
		// The tune as it plays: its details, its other tunes and its chip.
		sid,
		// The module as it plays: its details and its patterns.
		tracker,
		// Its head, as text or as a hex dump.
		document
	};

	bool is_sid(const std::filesystem::path& path);
	bool is_tracker(const std::filesystem::path& path);
	bool is_commodore(const std::filesystem::path& path);
	// A tune ImageWalker renders itself rather than having the file decoded: a SID tune or a tracker module. One is
	// played and never edited.
	bool is_rendered(const std::filesystem::path& path);
	Preview preview_of(const std::filesystem::path& path, files::ItemKind kind);

	// The tune the canvas shows, which the player plays: for a SID tune its song, 1-based, or 0 for the one the file
	// starts on. Only the tune shown is scanned for how long it lasts, so the stream the player reads ends where it
	// does; any other read of a tune - a folder's listing, its details - is given the span every tune is given.
	void show_tune(const std::filesystem::path& path, int song = 0);
	void forget_tune();
	int shown_song(const std::filesystem::path& path);
	// What the player reads for the tune shown, once it has opened it; null before.
	std::shared_ptr<lib64::host::sid_tune_render> playing_sid(const std::filesystem::path& path);
	std::shared_ptr<media::TrackerRender> playing_tracker(const std::filesystem::path& path);

	// The stream a decoder reads a tune through, rendered as it is read; null for any other file, which is read as it
	// is. stop abandons a scan of how long the tune shown lasts.
	::platform::file_ptr rendered_stream(const std::filesystem::path& path, const std::stop_token& stop);

	// What a tune's header says of it - its title, its author or artist, and its chip or its format - over what a
	// probe of its stream found, which is the WAV's.
	void describe(const std::filesystem::path& path, files::Metadata& metadata);
}
