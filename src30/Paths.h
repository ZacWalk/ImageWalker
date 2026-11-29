// ImageWalker by Zac Walker
// Declares the single source of truth for path comparison, ordering, and file-name validation, and the folders
// ImageWalker starts in and keeps its files beside.

#pragma once

#include <libdesktop/platform.h>

#include <array>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace iw::paths
{
	// Ordinal case-insensitive comparison. Returns <0, 0 or >0, so it is safe inside a sort comparator.
	int icompare(std::wstring_view left, std::wstring_view right);
	bool iequals(std::wstring_view left, std::wstring_view right);

	// Explorer-style ordering: digit runs compare numerically so img9 sorts before img10, and the rest without
	// regard to case.
	int natural_compare(std::wstring_view left, std::wstring_view right);

	// Orders native path spellings as the file system tells files apart: Windows folds case, Linux compares the
	// bytes (libdesktop's core::case_insensitive_path_identity).
	int compare_native(std::basic_string_view<std::filesystem::path::value_type> left,
	                   std::basic_string_view<std::filesystem::path::value_type> right);
	bool equal_native(std::basic_string_view<std::filesystem::path::value_type> left,
	                  std::basic_string_view<std::filesystem::path::value_type> right);

	bool equal(const std::filesystem::path& left, const std::filesystem::path& right);
	bool contains(const std::filesystem::path& folder, const std::filesystem::path& candidate);

	// The paths whose parent is not this folder: dropping a file on the folder it came from
	// would copy it onto itself, so drops keep only these.
	std::vector<std::filesystem::path> outside_folder(const std::vector<std::filesystem::path>& paths,
	                                                  const std::filesystem::path& folder);

	std::wstring lowercase_extension(const std::filesystem::path& path);

	enum class NameProblem
	{
		none,
		empty,
		illegalCharacter,
		reservedName,
		trailingDotOrSpace,
		separator
	};

	// Validates a bare file name typed by the user. Rejects separators, wildcards, alternate
	// data-stream syntax, reserved device names, and trailing dots or spaces.
	NameProblem validate_file_name(std::wstring_view name);
	const wchar_t* describe(NameProblem problem);

	// The path in the spelling lexical operations understand. MSVC decomposes \\?\C:\... at the device prefix,
	// not the drive root, so a long-path spelling is answered as its drive or UNC path (files::native_path restores
	// it for I/O), and a device namespace path as empty; on a system with no such spellings, the path itself.
	std::filesystem::path lexical(const std::filesystem::path& path);

	// The folder holding the executable, where settings, logs and configuration live, never the registry.
	std::filesystem::path module_folder();
	// One of the user's own folders, or empty where it is not on this machine.
	std::filesystem::path known_folder(::platform::known_folder folder);
	// The user's folders the side bar lists before those pinned to it, in the order it lists them: Pictures, Videos,
	// Music, Documents, Desktop and Downloads.
	inline constexpr std::array placeFolders{::platform::known_folder::pictures, ::platform::known_folder::video,
	                                         ::platform::known_folder::music,    ::platform::known_folder::documents,
	                                         ::platform::known_folder::desktop,  ::platform::known_folder::downloads};
	struct Place
	{
		::platform::known_folder folder{};
		std::filesystem::path path;
	};
	// Those of placeFolders this machine has, each once; known names where a test stands in for the system.
	std::vector<Place> places(
		const std::function<std::filesystem::path(::platform::known_folder)>& known = known_folder);
}
