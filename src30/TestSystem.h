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

#include <libdesktop/platform/test_support.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <string_view>
#include <system_error>

namespace iw::tests::system_fixtures
{
	// Scopes ::platform::test::temp_files::use_base so the previous base is always restored on scope exit, even on
	// early return or failure.
	class TempBaseScope
	{
	public:
		explicit TempBaseScope(const ::core::folder_path base) : previous_(current_base())
		{
			current_base() = base;
			::platform::test::temp_files::use_base(base);
		}
		~TempBaseScope()
		{
			current_base() = previous_;
			::platform::test::temp_files::use_base(previous_);
		}
		TempBaseScope(const TempBaseScope&) = delete;
		TempBaseScope& operator=(const TempBaseScope&) = delete;

		static ::core::folder_path active_base() { return current_base(); }

	private:
		static ::core::folder_path& current_base()
		{
			static ::core::folder_path active;
			return active;
		}

		::core::folder_path previous_;
	};

	// The files and folders the suite makes go in a folder of the run's own, which run_all removes once the last test
	// has run - whether or not a test removed its own - so a run leaves nothing behind it.
	inline ::platform::test::temp_files run_files;

	// A unique path in the run's folder, not yet made, so that the test reserving it makes it; empty where none can be
	// had.
	inline std::filesystem::path fixture_folder(const std::wstring_view name)
	{
		const auto suffix = files::unique_suffix();
		if (suffix.empty()) return {};
		try
		{
			return ::platform::to_stream_path(run_files.folder()) / std::format(L"{}-{}", name, suffix);
		}
		catch (const std::exception&)
		{
			return {};
		}
	}

	// Whether libdesktop reports the file identities a snapshot pins a reviewed file by. Where it reports none, every
	// workflow that revalidates a file before changing it refuses, and its checks are skipped.
	inline bool file_identities_known()
	{
		static const bool known = []
		{
			const auto probe = fixture_folder(L"iw30-identity-probe");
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
		diagnostics::write(std::format(L"[ SKIP ] {}: libdesktop reports no file identities on this system\n", what));
	}

	// Whether libdesktop renames a file by the handle that pins it, as Undo restores files; where it cannot, Undo's
	// checks are skipped.
	inline bool pinned_moves_known()
	{
		static const bool known = []
		{
			const auto from = fixture_folder(L"iw30-pinned-probe");
			const auto to = fixture_folder(L"iw30-pinned-probe-moved");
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
