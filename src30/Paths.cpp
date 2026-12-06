// ImageWalker by Zac Walker
// Implements path comparison, Explorer-style natural ordering, file-name validation and the folders ImageWalker uses.

#include "Paths.h"

#include <algorithm>
#include <array>
#include <cwchar>
#include <cwctype>

namespace iw::paths
{
	namespace
	{
		bool is_digit(const wchar_t character)
		{
			return character >= L'0' && character <= L'9';
		}

		int fold(const wchar_t character)
		{
			return ::core::to_upper(static_cast<int>(character));
		}

		bool is_reserved_stem(std::wstring_view stem)
		{
			constexpr std::array reserved{L"CON",  L"PRN",  L"AUX",  L"NUL",  L"COM1", L"COM2", L"COM3", L"COM4",
			                              L"COM5", L"COM6", L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2", L"LPT3",
			                              L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9"};
			return std::ranges::any_of(reserved, [stem](const wchar_t* name) { return iequals(stem, name); });
		}

		using NativeView = std::basic_string_view<std::filesystem::path::value_type>;

		// Windows' wide paths fold case, as its file systems do; Linux's bytes name a file exactly.
		template <class Char>
		int compare_spelling(const std::basic_string_view<Char> left, const std::basic_string_view<Char> right)
		{
			if constexpr (::core::case_insensitive_path_identity) return icompare(left, right);
			else return left.compare(right);
		}

		template <class Char>
		bool same_spelling(const std::basic_string_view<Char> left, const std::basic_string_view<Char> right)
		{
			if constexpr (::core::case_insensitive_path_identity) return iequals(left, right);
			else return left == right;
		}

		bool is_separator(const std::filesystem::path::value_type character)
		{
			return character == '/' || character == std::filesystem::path::preferred_separator;
		}
	}

	int icompare(const std::wstring_view left, const std::wstring_view right)
	{
		const auto count = (std::min)(left.size(), right.size());
		for (size_t index = 0; index < count; ++index)
		{
			const auto a = fold(left[index]);
			const auto b = fold(right[index]);
			if (a != b) return a < b ? -1 : 1;
		}
		return left.size() == right.size() ? 0 : left.size() < right.size() ? -1 : 1;
	}

	bool iequals(const std::wstring_view left, const std::wstring_view right)
	{
		return left.size() == right.size() && icompare(left, right) == 0;
	}

	int natural_compare(const std::wstring_view left, const std::wstring_view right)
	{
		size_t i = 0;
		size_t j = 0;
		while (i < left.size() && j < right.size())
		{
			if (is_digit(left[i]) && is_digit(right[j]))
			{
				auto leftStart = i;
				auto rightStart = j;
				while (leftStart < left.size() && left[leftStart] == L'0') ++leftStart;
				while (rightStart < right.size() && right[rightStart] == L'0') ++rightStart;
				auto leftEnd = leftStart;
				auto rightEnd = rightStart;
				while (leftEnd < left.size() && is_digit(left[leftEnd])) ++leftEnd;
				while (rightEnd < right.size() && is_digit(right[rightEnd])) ++rightEnd;
				if (leftEnd - leftStart != rightEnd - rightStart)
					return leftEnd - leftStart < rightEnd - rightStart ? -1 : 1;
				for (; leftStart < leftEnd; ++leftStart, ++rightStart)
					if (left[leftStart] != right[rightStart]) return left[leftStart] < right[rightStart] ? -1 : 1;
				i = leftEnd;
				j = rightEnd;
				continue;
			}
			const auto a = fold(left[i]);
			const auto b = fold(right[j]);
			if (a != b) return a < b ? -1 : 1;
			++i;
			++j;
		}
		if (i < left.size()) return 1;
		if (j < right.size()) return -1;
		return icompare(left, right);
	}

	int compare_native(const NativeView left, const NativeView right)
	{
		return compare_spelling(left, right);
	}

	bool equal_native(const NativeView left, const NativeView right)
	{
		return same_spelling(left, right);
	}

	bool equal(const std::filesystem::path& left, const std::filesystem::path& right)
	{
		return same_spelling(NativeView(left.native()), NativeView(right.native()));
	}

	bool contains(const std::filesystem::path& folder, const std::filesystem::path& candidate)
	{
		const NativeView parent = folder.native();
		const NativeView child = candidate.native();
		if (parent.empty() || child.size() <= parent.size()) return false;
		if (!same_spelling(child.substr(0, parent.size()), parent)) return false;
		return is_separator(child[parent.size()]) || is_separator(parent.back());
	}

	std::vector<std::filesystem::path> outside_folder(const std::vector<std::filesystem::path>& paths,
	                                                  const std::filesystem::path& folder)
	{
		std::vector<std::filesystem::path> result;
		const auto normalized = folder.lexically_normal();
		for (const auto& path : paths)
			if (!equal(path.lexically_normal().parent_path(), normalized)) result.push_back(path);
		return result;
	}

	std::wstring lowercase_extension(const std::filesystem::path& path)
	{
		auto extension = path.extension().wstring();
		std::ranges::transform(extension, extension.begin(), towlower);
		return extension;
	}

	NameProblem validate_file_name(const std::wstring_view name)
	{
		if (name.empty()) return NameProblem::empty;
		if (name == L"." || name == L"..") return NameProblem::reservedName;
		for (const wchar_t character : name)
		{
			if (character == L'\\' || character == L'/') return NameProblem::separator;
			if (character < 0x20) return NameProblem::illegalCharacter;
			if (wcschr(L"<>:\"|?*", character)) return NameProblem::illegalCharacter;
		}
		if (name.back() == L'.' || name.back() == L' ') return NameProblem::trailingDotOrSpace;
		const auto dot = name.find(L'.');
		if (is_reserved_stem(dot == std::wstring_view::npos ? name : name.substr(0, dot)))
			return NameProblem::reservedName;
		return NameProblem::none;
	}

	const wchar_t* describe(const NameProblem problem)
	{
		switch (problem)
		{
		case NameProblem::empty: return L"Enter a name for the file.";
		case NameProblem::illegalCharacter:
			return L"A file name cannot contain any of these characters:\n< > : \" | ? *";
		case NameProblem::reservedName: return L"That name is reserved by Windows. Choose a different name.";
		case NameProblem::trailingDotOrSpace: return L"A file name cannot end with a space or a period.";
		case NameProblem::separator: return L"Enter a file name without a folder path.";
		default: return L"";
		}
	}

	std::filesystem::path lexical(const std::filesystem::path& path)
	{
		if constexpr (std::filesystem::path::preferred_separator == '/') return path;
		auto text = path.wstring();
		if (text.size() >= 8 && iequals(std::wstring_view(text).substr(0, 8), LR"(\\?\UNC\)"))
			text = LR"(\\)" + text.substr(8);
		else if (text.starts_with(LR"(\\?\)") && text.size() >= 7 && text[5] == L':' && text[6] == L'\\' &&
		         ((text[4] >= L'A' && text[4] <= L'Z') || (text[4] >= L'a' && text[4] <= L'z')))
			text.erase(0, 4);
		else if (text.starts_with(LR"(\\?\)") || text.starts_with(LR"(\\.\)")) return {};
		else return path;
		return text;
	}

	std::filesystem::path module_folder()
	{
		const auto path = ::platform::running_app_path().folder();
		if (!path.is_empty()) return ::platform::to_stream_path(path);
		std::error_code error;
		const auto current = std::filesystem::current_path(error);
		return error ? std::filesystem::path{} : current;
	}

	std::filesystem::path known_folder(const ::platform::known_folder folder)
	{
		const auto path = ::platform::known_path(folder);
		if (path.is_empty()) return {};
		auto result = ::platform::to_stream_path(path);
		std::error_code error;
		return std::filesystem::is_directory(result, error) && !error ? result : std::filesystem::path{};
	}

	std::vector<Place> places(const std::function<std::filesystem::path(::platform::known_folder)>& known)
	{
		std::vector<Place> result;
		for (const auto folder : placeFolders)
		{
			auto path = known(folder);
			// One system gives two of them the same folder, as a profile without its own Videos may.
			if (path.empty() ||
			    std::ranges::any_of(result, [&path](const Place& added) { return equal(added.path, path); }))
				continue;
			result.push_back({folder, std::move(path)});
		}
		return result;
	}
}
