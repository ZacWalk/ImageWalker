// ImageWalker by Zac Walker
// What the self-tests write, read or check differently on each system: TestSystemWin32.h on Windows and
// TestSystemLinux.h on Linux, under the same names. The capabilities libdesktop reports are probed here.

#pragma once

#ifdef _WIN32
#include "TestSystemWin32.h"
#else
#include "TestSystemLinux.h"
#endif

#include "DesktopServices.h"
#include "DiagnosticLog.h"
#include "Files.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <string_view>
#include <system_error>

namespace iw::tests::system_fixtures
{
	// Whether libdesktop reports the file identities a snapshot pins a reviewed file by. Where it reports none, every
	// workflow that revalidates a file before changing it refuses, and its checks are skipped.
	inline bool file_identities_known()
	{
		static const bool known = []
		{
			const auto probe = files::unique_destination(std::filesystem::current_path() / L"iw30-identity-probe");
			std::ofstream(probe) << "probe";
			const auto snapshot = files::snapshot_file(probe);
			std::error_code error;
			std::filesystem::remove(probe, error);
			return snapshot && snapshot->exists;
		}();
		return known;
	}

	inline void skip_without_identities(const std::wstring_view what)
	{
		diagnostics::write(
			std::format(L"[ SKIP ] {}: libdesktop reports no file identities on this system\n", what));
	}

	// Whether libdesktop renames a file by the handle that pins it, as Undo restores files; where it cannot, Undo's
	// checks are skipped.
	inline bool pinned_moves_known()
	{
		static const bool known = []
		{
			const auto from = files::unique_destination(std::filesystem::current_path() / L"iw30-pinned-probe");
			const auto to = files::unique_destination(std::filesystem::current_path() / L"iw30-pinned-probe-moved");
			std::ofstream(from) << "probe";
			bool moved = false;
			{
				const auto handle = ::platform::open_file_lock(desktop::file_path(from));
				moved = handle && !::platform::move_file(handle, desktop::file_path(to), true).failed();
			}
			std::error_code error;
			std::filesystem::remove(from, error);
			std::filesystem::remove(to, error);
			return moved;
		}();
		return known;
	}
}
