// ImageWalker by Zac Walker
// Implements non-UI file enumeration, metadata, and image decoding services, and publishes files through libdesktop's
// atomic writer.

#include "Files.h"
#include "DesktopServices.h"

#include "Media.h"
#include "Paths.h"
#include "Retro.h"
#include "DiagnosticLog.h"
#include "Work.h"
#include <iw/imaging/Codec.h>
#include <iw/imaging/detail/FileStream.h>
#include <libfiles/reader.h>
#include <libfiles/scan.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <format>
#include <fstream>
#include <limits>
#include <numeric>
#include <set>

namespace iw::files
{
	namespace
	{
		ItemKind classify_extension(const std::wstring& extension)
		{
			if (imaging::supports_extension(extension) && !imaging::is_preview_only(extension)) return ItemKind::image;
			constexpr std::array documents{L".doc", L".docx", L".pdf", L".ppt",  L".pptx",
			                               L".rtf", L".txt",  L".xls", L".xlsx", L".csv"};
			constexpr std::array videos{L".avi",  L".m4v", L".mkv",  L".mov", L".mp4", L".mpeg", L".mpg", L".wmv",
			                            L".webm", L".mts", L".m2ts", L".asf", L".3gp",  L".3g2",  L".ts", L".flv"};
			constexpr std::array audio{L".aac", L".flac", L".m4a",  L".mp3", L".ogg",
			                           L".wav", L".wma",  L".opus", L".aif", L".aiff"};
			if (std::ranges::find(documents, extension) != documents.end()) return ItemKind::document;
			if (std::ranges::find(videos, extension) != videos.end()) return ItemKind::video;
			if (std::ranges::find(audio, extension) != audio.end()) return ItemKind::audio;
			// SID tunes and tracker modules play as sounds do, rendered as they are read.
			if (extension == L".sid" || media::is_tracker_extension(extension)) return ItemKind::audio;
			return ItemKind::other;
		}

		std::atomic<bool> showHidden{false};

		// Reparse-point directories are neither ordinary folders nor safe to walk through.
		bool skip_entry(const files::Attributes& attributes, const bool includeHidden)
		{
			if (!attributes.known) return false;
			if (!includeHidden && attributes.hidden) return true;
			return attributes.directory && attributes.reparse;
		}

	}

	void set_show_hidden(const bool value)
	{
		showHidden.store(value, std::memory_order_relaxed);
	}

	bool show_hidden()
	{
		return showHidden.load(std::memory_order_relaxed);
	}

	bool is_supported_image(const std::filesystem::path& path)
	{
		const auto extension = paths::lowercase_extension(path);
		return imaging::supports_extension(extension) && !imaging::is_preview_only(extension);
	}

	bool is_editable_image(const std::filesystem::path& path)
	{
		if (!is_supported_image(path)) return false;
		std::error_code error;
		const auto status = std::filesystem::status(native_path(path), error);
		return !error && std::filesystem::is_regular_file(status) &&
		       (status.permissions() & std::filesystem::perms::owner_write) != std::filesystem::perms::none;
	}

	std::optional<FileSnapshot> snapshot_file(const std::filesystem::path& path)
	{
		if (path.empty()) return std::nullopt;
		std::error_code directoryError;
		const bool directory = std::filesystem::is_directory(native_path(path), directoryError);
		const auto attributes = directory ? ::platform::file_attributes(desktop::folder_path(path))
		                                  : ::platform::file_attributes(desktop::file_path(path));
		if (!attributes.exists())
		{
			if (attributes.confirmed_missing()) return FileSnapshot{};
			return std::nullopt;
		}
		if (!attributes.identity.valid) return std::nullopt;
		return FileSnapshot{true,
		                    directory,
		                    attributes.is_readonly,
		                    attributes.is_reparse,
		                    attributes.identity.volume,
		                    attributes.identity.index,
		                    attributes.size,
		                    attributes.modified,
		                    attributes.created};
	}

	bool matches_snapshot(const std::filesystem::path& path, const FileSnapshot& snapshot)
	{
		const auto current = snapshot_file(path);
		return current && *current == snapshot;
	}

	std::optional<std::array<unsigned char, 32>> file_digest(const std::filesystem::path& path,
	                                                         const std::stop_token& stop)
	{
		std::atomic_bool cancelled{false};
		const std::stop_callback cancel(stop, [&] { cancelled = true; });
		return ::platform::file_sha256(desktop::file_path(path), ::core::cancel_token(cancelled));
	}

	ItemKind classify(const std::filesystem::path& path, const bool directory)
	{
		if (directory) return ItemKind::folder;
		return classify_extension(paths::lowercase_extension(path));
	}

	std::vector<FolderItem> scan_folder_items(const std::filesystem::path& folder, const std::stop_token& stop,
	                                          const std::function<void(size_t, size_t)>& progress,
	                                          std::error_code* error)
	{
		if (error) error->clear();
		std::vector<FolderItem> result;
		try
		{
			std::error_code iterationError;
			std::filesystem::directory_iterator iterator(native_path(folder), iterationError);
			if (iterationError)
			{
				if (error) *error = iterationError;
				return result;
			}
			const std::filesystem::directory_iterator end;
			const bool includeHidden = show_hidden();
			size_t entries = 0;
			size_t images = 0;
			while (iterator != end)
			{
				if (stop.stop_requested()) return {};
				const auto& entry = *iterator;
				++entries;
				const auto attributes = files::read_attributes(entry.path());
				if (!skip_entry(attributes, includeHidden))
				{
					std::error_code entryError;
					const bool directory = attributes.known ? attributes.directory : entry.is_directory(entryError);
					entryError.clear();
					const bool regular = directory || entry.is_regular_file(entryError);
					entryError.clear();
					if (regular)
					{
						FolderItem item;
						item.path = folder / entry.path().filename();
						item.kind = classify(item.path, directory);
						if (item.kind == ItemKind::image) ++images;
						if (!directory)
						{
							const auto size = entry.file_size(entryError);
							item.hasSize = !entryError;
							item.size = entryError ? 0 : size;
							entryError.clear();
						}
						const auto modified = entry.last_write_time(entryError);
						item.hasModified = !entryError;
						if (!entryError) item.modified = modified;
						entryError.clear();
						if (media::is_media(item.kind))
						{
							if (progress) progress(entries, images);
							if (stop.stop_requested()) return {};
							try
							{
								const auto info = media::probe(item.path, stop);
								item.width = info.width;
								item.height = info.height;
								item.duration = info.duration;
								item.hasDuration = info.hasDuration;
							}
							catch (...)
							{
								diagnostics::write(L"Unable to read a media item's information.\n");
							}
						}
						result.push_back(std::move(item));
					}
				}
				if (progress && entries % 32 == 0) progress(entries, images);
				iterator.increment(iterationError);
				if (iterationError)
				{
					if (error) *error = iterationError;
					break;
				}
			}
			if (progress) progress(entries, images);
			sort_items(result, SortField::name);
		}
		catch (const std::exception&)
		{
			if (error) *error = std::make_error_code(std::errc::not_enough_memory);
			return {};
		}
		return result;
	}

	int group_rank(const ItemKind kind)
	{
		switch (kind)
		{
		case ItemKind::folder: return 0;
		case ItemKind::image: return 1;
		case ItemKind::video: return 2;
		case ItemKind::audio: return 3;
		case ItemKind::document: return 4;
		case ItemKind::other: return 5;
		}
		return 5;
	}

	std::string_view group_name(const ItemKind kind)
	{
		switch (kind)
		{
		case ItemKind::folder: return "folders";
		case ItemKind::image: return "photos";
		case ItemKind::video: return "videos";
		case ItemKind::audio: return "audio";
		case ItemKind::document: return "documents";
		case ItemKind::other: return "other";
		}
		return "other";
	}

	void sort_items(std::vector<FolderItem>& items, const SortField field, const bool ascending)
	{
		if (items.size() < 2) return;
		try
		{
			struct SortKey
			{
				int group{};
				std::wstring extension;
				std::wstring name;
			};
			std::vector<SortKey> keys(items.size());
			for (size_t index = 0; index < items.size(); ++index)
			{
				auto& key = keys[index];
				key.group = group_rank(items[index].kind);
				if (items[index].kind != ItemKind::folder) key.extension = paths::lowercase_extension(items[index].path);
				key.name = items[index].path.filename().wstring();
			}
			std::vector<size_t> order(items.size());
			std::iota(order.begin(), order.end(), size_t{0});
			std::stable_sort(order.begin(), order.end(), [&](const size_t leftIndex, const size_t rightIndex)
			{
				const auto& left = items[leftIndex];
				const auto& right = items[rightIndex];
				// Grouped by type in both directions, folders first, as Diffractor lists a folder.
				if (keys[leftIndex].group != keys[rightIndex].group) return keys[leftIndex].group < keys[rightIndex].group;
				int comparison = 0;
				switch (field)
				{
				case SortField::modified:
					if (left.hasModified != right.hasModified) comparison = left.hasModified ? -1 : 1;
					else if (left.hasModified && left.modified != right.modified)
						comparison = left.modified < right.modified ? -1 : 1;
					break;
				case SortField::type:
					comparison = paths::icompare(keys[leftIndex].extension, keys[rightIndex].extension);
					break;
				case SortField::size:
					if (left.hasSize != right.hasSize) comparison = left.hasSize ? -1 : 1;
					else if (left.hasSize && left.size != right.size) comparison = left.size < right.size ? -1 : 1;
					break;
				case SortField::dimensions:
					if (left.width != right.width) comparison = left.width < right.width ? -1 : 1;
					else if (left.height != right.height) comparison = left.height < right.height ? -1 : 1;
					break;
				case SortField::duration:
					// Unknown values stay last in either direction; equal durations use natural names.
					if (left.hasDuration != right.hasDuration) return left.hasDuration;
					if (left.hasDuration && left.duration != right.duration)
						comparison = left.duration < right.duration ? -1 : 1;
					break;
				case SortField::name: break;
				}
				if (comparison == 0) comparison = paths::natural_compare(keys[leftIndex].name, keys[rightIndex].name);
				if (comparison == 0) return false;
				return ascending ? comparison < 0 : comparison > 0;
			});
			std::vector<FolderItem> sorted;
			sorted.reserve(items.size());
			for (const size_t index : order) sorted.push_back(std::move(items[index]));
			items = std::move(sorted);
		}
		catch (const std::exception&)
		{
		}
	}

	std::vector<std::filesystem::path> scan_folder(const std::filesystem::path& folder, const std::stop_token& stop,
	                                               const std::function<void(size_t, size_t)>& progress)
	{
		std::vector<std::filesystem::path> result;
		try
		{
			std::error_code iterationError;
			std::filesystem::directory_iterator iterator(native_path(folder),
			                                             std::filesystem::directory_options::skip_permission_denied,
			                                             iterationError);
			if (iterationError) return result;
			const std::filesystem::directory_iterator end;
			const bool includeHidden = show_hidden();
			size_t entries = 0;
			while (iterator != end)
			{
				if (stop.stop_requested()) return {};
				const auto& entry = *iterator;
				++entries;
				std::error_code entryError;
				if (!skip_entry(files::read_attributes(entry.path()), includeHidden) &&
				    entry.is_regular_file(entryError) && is_supported_image(entry.path()))
					result.push_back(folder / entry.path().filename());
				if (progress && entries % 32 == 0) progress(entries, result.size());
				iterator.increment(iterationError);
				if (iterationError) break;
			}
			if (progress) progress(entries, result.size());
			std::ranges::stable_sort(result, [](const std::filesystem::path& left, const std::filesystem::path& right)
			{ return paths::natural_compare(left.filename().wstring(), right.filename().wstring()) < 0; });
		}
		catch (const std::exception&)
		{
			return {};
		}
		return result;
	}

	std::filesystem::path next_image_path(const std::filesystem::path& folder, const ImageSaveFormat format)
	{
		constexpr size_t maximumAttempts = 4096;
		std::error_code error;
		for (size_t number = 1; number <= maximumAttempts; ++number)
		{
			auto candidate = folder / std::format(L"New {}{}", number, image_save_extension(format));
			const bool exists = std::filesystem::exists(native_path(candidate), error);
			if (error) return {};
			if (!exists) return candidate;
		}
		return {};
	}

	namespace
	{
		// Whether no file but primary and its sidecars has primary's stem, so a sidecar named by the stem alone is
		// primary's. Names compare as the file system tells them apart.
		bool owns_stem(const std::filesystem::path& primary,
		               const std::function<bool(const std::filesystem::path&)>& isSidecar)
		{
			const auto stem = primary.stem().native();
			const auto name = primary.filename().native();
			std::error_code error;
			std::filesystem::directory_iterator entry(native_path(primary.parent_path()), error);
			if (error) return false;
			for (const std::filesystem::directory_iterator end; entry != end; entry.increment(error))
			{
				if (error) return false;
				std::error_code typeError;
				if (entry->is_directory(typeError)) continue;
				const auto sibling = entry->path().filename();
				if (!paths::equal_native(sibling.native(), name) &&
				    paths::equal_native(sibling.stem().native(), stem) && !isSidecar(sibling))
					return false;
			}
			return !error;
		}
	}

	std::vector<std::filesystem::path> sidecar_paths(const std::filesystem::path& primary)
	{
		static constexpr std::array companions{L".xmp", L".thm", L".aae"};
		std::vector<std::filesystem::path> result;
		if (primary.empty()) return result;
		const auto folder = primary.parent_path();
		const auto stem = primary.stem().wstring();
		const auto name = primary.filename().wstring();
		if (stem.empty()) return result;
		const auto isSidecar = [](const std::filesystem::path& path)
		{
			const auto extension = paths::lowercase_extension(path);
			return std::ranges::find(companions, extension) != companions.end();
		};
		if (isSidecar(primary)) return result;
		const auto ownsStem = [&]
		{
			return owns_stem(primary, isSidecar);
		};
		std::optional<bool> stemIsUnique;
		std::error_code error;
		for (const auto* extension : companions)
		{
			// Both conventions are in use: photo.xmp beside photo.jpg, and photo.jpg.xmp.
			const auto exact = folder / (name + extension);
			const auto generic = folder / (stem + extension);
			for (const auto& candidate : {generic, exact})
			{
				if (paths::equal(candidate, primary)) continue;
				error.clear();
				if (!std::filesystem::is_regular_file(native_path(candidate), error)) continue;
				if (candidate != exact)
				{
					if (!stemIsUnique) stemIsUnique = ownsStem();
					if (!*stemIsUnique) continue;
				}
				if (std::ranges::any_of(result, [&candidate](const std::filesystem::path& found)
				{ return paths::equal(found, candidate); }))
					continue;
				result.push_back(candidate);
			}
		}
		return result;
	}

	std::filesystem::path unique_destination(const std::filesystem::path& proposed,
	                                         const std::function<bool(const std::filesystem::path&)>& alsoTaken)
	{
		constexpr int maximumAttempts = 4096;
		if (proposed.empty()) return {};
		std::error_code error;
		const auto taken = [&alsoTaken, &error](const std::filesystem::path& candidate)
		{
			error.clear();
			if (std::filesystem::exists(native_path(candidate), error) || error) return true;
			return alsoTaken && alsoTaken(candidate);
		};
		if (!taken(proposed)) return proposed;
		if (error) return {};

		const auto folder = proposed.parent_path();
		const auto stem = proposed.stem().wstring();
		const auto extension = proposed.extension().wstring();
		for (int number = 2; number <= maximumAttempts; ++number)
		{
			auto candidate = folder / std::format(L"{} ({}){}", stem, number, extension);
			if (!taken(candidate)) return candidate;
			if (error) return {};
		}
		return {};
	}

	namespace
	{
		// The file a review saw at a destination, as libdesktop compares the file it finds there before publishing.
		::platform::file_attributes_t reviewed_attributes(const FileSnapshot& snapshot)
		{
			::platform::file_attributes_t attributes;
			attributes.presence = ::platform::file_presence::found;
			attributes.is_readonly = snapshot.readOnly;
			attributes.is_reparse = snapshot.reparse;
			attributes.modified = snapshot.modified;
			attributes.created = snapshot.created;
			attributes.size = snapshot.size;
			attributes.identity = {snapshot.volume, snapshot.identity, true};
			return attributes;
		}

		// A commit publishes where nothing is, or over the very file a review saw, which it keeps beside it under an
		// unused -original name. A folder, a read-only file or a link is never published over.
		std::error_code commit_options(const FileSnapshot& expected, const std::function<bool()>& validate,
		                               ::platform::atomic_file_writer_options& options)
		{
			options.validate = validate;
			if (!expected.exists)
			{
				options.commit = ::platform::atomic_commit::no_replace;
				return {};
			}
			if (expected.directory || expected.readOnly || expected.reparse)
				return std::make_error_code(std::errc::operation_canceled);
			options.commit = ::platform::atomic_commit::keep_original;
			options.expected_destination = reviewed_attributes(expected);
			return {};
		}

		// A destination that is not the file reviewed is file_exists, and a commit validation refused
		// operation_canceled.
		std::error_code publication_error(const ::platform::file_op_result& result)
		{
			switch (result.code)
			{
			case ::platform::file_op_result_code::ok: return {};
			case ::platform::file_op_result_code::already_exists: return std::make_error_code(std::errc::file_exists);
			case ::platform::file_op_result_code::cancelled: return std::make_error_code(std::errc::operation_canceled);
			case ::platform::file_op_result_code::failed: break;
			}
			return result.error ? result.error : std::make_error_code(std::errc::io_error);
		}

		// Stages what fill writes beside destination, and publishes it as options ask. originalLocation names the
		// file a commit kept, or, where it failed, could not put back.
		std::error_code publish(const std::filesystem::path& destination,
		                        const ::platform::atomic_file_writer_options& options,
		                        const std::function<bool(::platform::atomic_file_writer&)>& fill,
		                        std::filesystem::path* originalLocation = nullptr)
		{
			const auto staged = ::platform::create_atomic_file_writer_result(desktop::file_path(destination), options);
			if (!staged.success()) return publication_error(staged.result);
			if (fill && !fill(*staged.writer)) return std::make_error_code(std::errc::io_error);
			const auto committed = staged.writer->commit();
			if (!committed.original_path.is_empty())
			{
				const auto original = desktop::path_from_utf8(committed.original_path.str());
				if (originalLocation) *originalLocation = original;
				if (committed.failed())
					diagnostics::write(L"The original was retained at " + original.wstring() + L"\n");
			}
			return publication_error(committed);
		}

		// A copy or a move takes the file a name holds, and never one a link leads to.
		std::error_code unlinked_source(const std::filesystem::path& source)
		{
			const auto attributes = ::platform::file_attributes(desktop::file_path(source));
			if (!attributes.exists()) return desktop::attributes_error(attributes);
			return attributes.is_reparse ? std::make_error_code(std::errc::not_supported) : std::error_code{};
		}

		std::error_code prepare_destination(const std::filesystem::path& destination, const bool overwrite)
		{
			const auto destinationAttributes = ::platform::file_attributes(desktop::file_path(destination));
			if (destinationAttributes.exists() && !overwrite) return std::make_error_code(std::errc::file_exists);
			if (!destinationAttributes.exists() && !destinationAttributes.confirmed_missing())
				return desktop::attributes_error(destinationAttributes);
			const auto folder = destination.parent_path();
			if (!folder.empty())
			{
				const auto folderAttributes = ::platform::file_attributes(desktop::folder_path(folder));
				if (!folderAttributes.exists())
				{
					if (!folderAttributes.confirmed_missing()) return desktop::attributes_error(folderAttributes);
					if (const auto created = ::platform::create_folder(desktop::folder_path(folder)); created.failed())
						return desktop::operation_error(created);
				}
			}
			return {};
		}
	}

	std::error_code copy_file_to(const std::filesystem::path& source, const std::filesystem::path& destination,
	                             const bool overwrite, const std::function<bool()>& beforeCommit)
	{
		if (const auto prepared = prepare_destination(destination, overwrite)) return prepared;
		if (paths::equal(source, destination)) return std::make_error_code(std::errc::invalid_argument);
		const auto expected = overwrite ? snapshot_file(destination) : std::optional<FileSnapshot>{FileSnapshot{}};
		if (!expected) return std::make_error_code(std::errc::io_error);
		if (const auto refused = unlinked_source(source)) return refused;
		::platform::atomic_file_writer_options options;
		if (const auto refused = commit_options(*expected, beforeCommit, options)) return refused;
		options.copy_of = desktop::file_path(source);
		return publish(destination, options, {});
	}

	std::error_code move_file_to(const std::filesystem::path& source, const std::filesystem::path& destination,
	                             const bool overwrite, const std::function<bool()>& beforeCommit)
	{
		if (const auto prepared = prepare_destination(destination, overwrite)) return prepared;
		if (paths::equal(source, destination)) return std::make_error_code(std::errc::invalid_argument);
		const auto expected = overwrite ? snapshot_file(destination) : std::optional<FileSnapshot>{FileSnapshot{}};
		if (!expected) return std::make_error_code(std::errc::io_error);
		::platform::atomic_file_writer_options options;
		if (const auto refused = commit_options(*expected, beforeCommit, options)) return refused;
		// Pinned, the file moved is the one named here, whatever takes its name meanwhile; where another holds it open
		// without sharing delete access, the pin is refused, saying so.
		const auto pinned = ::platform::open_file_lock_result(desktop::file_path(source),
		                                                      ::platform::file_lock_mode::rename_delete);
		if (!pinned.success())
		{
			if (const auto refused = unlinked_source(source)) return refused;
			return publication_error(pinned.result);
		}
		if (const auto refused = unlinked_source(source)) return refused;
		return publication_error(::platform::move_file(pinned.file, desktop::file_path(destination), options));
	}

	namespace
	{
		struct NameDate
		{
			int year{};
			int month{};
			int day{};
			int hour{};
			int minute{};
			int second{};
			bool known{};
		};

		// EXIF DateTimeOriginal is "YYYY:MM:DD HH:MM:SS"; anything shorter is not trusted.
		NameDate parse_exif_date(const std::wstring& text)
		{
			NameDate result;
			if (text.size() < 19) return result;
			const auto number = [&text](const size_t offset, const size_t length)
			{
				int value = 0;
				for (size_t index = 0; index < length; ++index)
				{
					const wchar_t character = text[offset + index];
					if (character < L'0' || character > L'9') return -1;
					value = value * 10 + (character - L'0');
				}
				return value;
			};
			result.year = number(0, 4);
			result.month = number(5, 2);
			result.day = number(8, 2);
			result.hour = number(11, 2);
			result.minute = number(14, 2);
			result.second = number(17, 2);
			result.known = result.year > 0 && result.month > 0 && result.day > 0 && result.hour >= 0 &&
			               result.minute >= 0 && result.second >= 0;
			return result;
		}

		NameDate local_date(const std::filesystem::file_time_type time)
		{
			NameDate result;
			const auto utc = std::chrono::clock_cast<std::chrono::system_clock>(time);
			const auto local = std::chrono::current_zone()->to_local(utc);
			const auto days = std::chrono::floor<std::chrono::days>(local);
			const std::chrono::year_month_day date{days};
			const std::chrono::hh_mm_ss clock{std::chrono::floor<std::chrono::seconds>(local - days)};
			result.year = static_cast<int>(date.year());
			result.month = static_cast<int>(static_cast<unsigned>(date.month()));
			result.day = static_cast<int>(static_cast<unsigned>(date.day()));
			result.hour = static_cast<int>(clock.hours().count());
			result.minute = static_cast<int>(clock.minutes().count());
			result.second = static_cast<int>(clock.seconds().count());
			result.known = true;
			return result;
		}

		std::wstring wide(const std::string& utf8)
		{
			return desktop::wide(utf8);
		}

		// As EXIF writes a date, "YYYY:MM:DD HH:MM:SS", by the camera's clock whatever zone the file states, as
		// Diffractor shows it; as much of it as the file gives.
		std::wstring exif_text(const libfiles::date& d)
		{
			if (!d.valid()) return {};
			if (d.has_time)
				return std::format(L"{:04}:{:02}:{:02} {:02}:{:02}:{:02}", d.year, d.month, d.day, d.hour, d.minute,
				                   d.second);
			if (d.day != 0) return std::format(L"{:04}:{:02}:{:02}", d.year, d.month, d.day);
			if (d.month != 0) return std::format(L"{:04}:{:02}", d.year, d.month);
			return std::format(L"{:04}", d.year);
		}

		// The camera's clock time as seconds from 1970, read as if it were UTC: an order, not an instant.
		std::int64_t taken_seconds(const libfiles::date& d)
		{
			if (!d.valid()) return 0;
			const std::chrono::year_month_day day{std::chrono::year{d.year},
			                                      std::chrono::month{static_cast<unsigned>((std::max)(1, d.month))},
			                                      std::chrono::day{static_cast<unsigned>((std::max)(1, d.day))}};
			if (!day.ok()) return 0;
			const auto seconds = std::chrono::sys_days{day}.time_since_epoch() + std::chrono::hours{d.hour} +
			                     std::chrono::minutes{d.minute} + std::chrono::seconds{d.second};
			return std::chrono::duration_cast<std::chrono::seconds>(seconds).count();
		}

		// What libfiles reads of a photo's or a recording's own description of itself.
		void add_properties(Metadata& result, const libfiles::properties& properties)
		{
			const auto make = wide(properties.camera_make);
			const auto model = wide(properties.camera_model);
			result.camera = make.empty() ? model : model.empty() ? make : make + L" " + model;
			result.dateTaken = exif_text(properties.created);
			result.taken = taken_seconds(properties.created);

			// Under a second as 1/n, as a camera shows it, and otherwise in seconds.
			if (properties.exposure_time > 0.0 && properties.exposure_time < 1.0)
				result.exposure = std::format(L"1/{:.0f} s", 1.0 / properties.exposure_time);
			else if (properties.exposure_time >= 1.0)
				result.exposure = std::format(L"{:.1f} s", properties.exposure_time);
			if (properties.f_number > 0.0) result.aperture = std::format(L"f/{:.1f}", properties.f_number);
			if (properties.iso_speed > 0) result.iso = std::format(L"ISO {}", properties.iso_speed);
			if (properties.focal_length > 0.0) result.focalLength = std::format(L"{:.1f} mm", properties.focal_length);
			result.title = wide(properties.title);
			result.rating = properties.rating;
			result.lens = wide(properties.lens);
			if (properties.location)
			{
				result.latitude = properties.location->latitude;
				result.longitude = properties.location->longitude;
			}
			for (const auto* part : {&properties.city, &properties.state, &properties.country})
				if (!part->empty()) result.place += (result.place.empty() ? L"" : L", ") + wide(*part);
			for (const auto& keyword : properties.keywords) result.keywords.push_back(wide(keyword));
			result.description = wide(properties.description);
			result.artist = wide(properties.artist);
			result.album = wide(properties.album);
			result.genre = wide(properties.genre);
			result.year = properties.year;
		}

		std::wstring token_value(const std::wstring_view token, const Metadata& metadata,
		                         const std::filesystem::path& path, const NameDate& date)
		{
			const auto is = [token](const wchar_t* name)
			{
				return paths::iequals(token, name);
			};
			if (is(L"name")) return path.stem().wstring();
			if (is(L"ext")) return paths::lowercase_extension(path);
			if (is(L"folder")) return path.parent_path().filename().wstring();
			if (is(L"camera")) return metadata.camera;
			if (is(L"iso")) return metadata.iso;
			if (is(L"aperture")) return metadata.aperture;
			if (is(L"exposure")) return metadata.exposure;
			if (is(L"focal-length")) return metadata.focalLength;
			if (!date.known) return {};
			if (is(L"created")) return std::format(L"{:04}-{:02}-{:02}", date.year, date.month, date.day);
			if (is(L"year")) return std::format(L"{:04}", date.year);
			if (is(L"month")) return std::format(L"{:02}", date.month);
			if (is(L"day")) return std::format(L"{:02}", date.day);
			if (is(L"time")) return std::format(L"{:02}{:02}{:02}", date.hour, date.minute, date.second);
			return {};
		}
	}

	std::wstring expand_tokens(const std::wstring_view templateText, const Metadata& metadata,
	                           const std::filesystem::path& path, const int sequence)
	{
		auto date = parse_exif_date(metadata.dateTaken);
		if (!date.known && metadata.hasModified) date = local_date(metadata.modified);

		std::wstring result;
		result.reserve(templateText.size() + 8);
		for (size_t index = 0; index < templateText.size();)
		{
			const wchar_t character = templateText[index];
			if (character == L'#')
			{
				size_t width = 0;
				while (index + width < templateText.size() && templateText[index + width] == L'#') ++width;
				result += std::format(L"{:0{}}", sequence, width);
				index += width;
				continue;
			}
			if (character == L'{')
			{
				const auto close = templateText.find(L'}', index + 1);
				if (close != std::wstring_view::npos)
				{
					result += token_value(templateText.substr(index + 1, close - index - 1), metadata, path, date);
					index = close + 1;
					continue;
				}
			}
			result.push_back(character);
			++index;
		}
		return result;
	}
	Metadata read_metadata(const std::filesystem::path& path)
	{
		Metadata result;
		std::error_code error;
		result.size = std::filesystem::file_size(native_path(path), error);
		result.hasSize = !error;
		error.clear();
		result.modified = std::filesystem::last_write_time(native_path(path), error);
		result.hasModified = !error;
		const auto kind = classify(path);
		const auto add_scan_properties = [&result](const libfiles::properties_result& read)
		{
			add_properties(result, read.values);
			if (!read && read.code != libfiles::error::unsupported)
				::core::log("file metadata", read.diagnostic);
		};
		const auto read_file_properties = [&]
		{
			const auto input = imaging::open_file_stream(path);
			if (!input)
			{
				::core::log("file metadata", "The file could not be opened");
				return;
			}
			libfiles::reader reader(*input);
			if (kind == ItemKind::image)
			{
				const auto scanned = libfiles::scan(reader);
				if (scanned.error_code != libfiles::error::unsupported)
				{
					imaging::detail::native_dimensions(scanned, result.width, result.height);
					add_scan_properties(libfiles::read_properties(scanned));
					return;
				}
			}
			add_scan_properties(libfiles::read_properties(reader));
		};
		if (media::is_media(kind))
		{
			const auto info = media::probe(path);
			result.duration = info.duration;
			result.hasDuration = info.hasDuration;
			result.videoWidth = info.width;
			result.videoHeight = info.height;
			result.frameRate = info.frameRate;
			result.codec = info.codec;
			result.mediaError = info.error;
			result.hasVideo = info.hasVideo;
			result.hasAudio = info.hasAudio;
			if (info.error.empty()) read_file_properties();
			// A tune's probe is of the stream its render makes, which says nothing of the tune.
			if (retro::is_rendered(path)) retro::describe(path, result);
			return result;
		}
		read_file_properties();
		if (kind == ItemKind::image && result.width == 0)
			imaging::detail::platform_dimensions(path, result.width, result.height);
		return result;
	}
	std::wstring read_colour_profile(const std::filesystem::path& path)
	{
		if (classify(path) != ItemKind::image) return {};
		const auto profile = imaging::read_colour_profile(path);
		if (!profile) return {};

		// The name the profile gives itself, or failing that the gamut libfiles recognises in its colorants.
		if (!profile->name.empty()) return wide(profile->name);
		return profile->primaries == "custom" ? std::wstring{} : wide(profile->primaries);
	}
	bool read_dimensions(const std::filesystem::path& path, int& width, int& height)
	{
		if (classify(path) == ItemKind::video)
		{
			const auto info = media::probe(path);
			if (info.width <= 0 || info.height <= 0) return false;
			width = info.width;
			height = info.height;
			return true;
		}
		return imaging::read_dimensions(path, width, height);
	}

	namespace
	{
		DecodedImage decode_photo(const std::filesystem::path& path, const int width, const int height,
		                          const bool thumbnail, const bool shown)
		{
			imaging::DecodeOptions options;
			options.maximumWidth = width;
			options.maximumHeight = height;
			options.thumbnail = thumbnail;
			options.mapToSrgb = shown;
			options.stop = work::exit_token();
			auto result = imaging::decode(path, options);
			if (!result && result.error != imaging::ImageError::cancelled) diagnostics::write(result.message);
			return std::move(result.image);
		}
	}

	DecodedImage load_image(const std::filesystem::path& path)
	{
		return decode_photo(path, 0, 0, false, false);
	}
	DecodedImage load_image_for_area(const std::filesystem::path& path, int width, int height)
	{
		return decode_photo(path, width, height, false, false);
	}
	DecodedImage load_shown_image(const std::filesystem::path& path, const int width, const int height)
	{
		return decode_photo(path, width, height, false, true);
	}
	DecodedImage load_thumbnail(const std::filesystem::path& path, int width, int height)
	{
		if (classify(path) == ItemKind::video) return media::poster(path, width, height);
		return decode_photo(path, width, height, true, true);
	}

	std::wstring in_place_edit_block_reason(const std::filesystem::path& path, const ImageSaveFormat outputFormat)
	{
		constexpr auto unreadable = L"The original could not be checked for features the edited copy cannot preserve. "
									L"Use Save as to keep the original.";
		const auto input = imaging::open_file_stream(path);
		if (!input || input->size() < 16) return unreadable;

		try
		{
			libfiles::reader reader(*input);
			const auto format = libfiles::detect_image_format(reader.view(0, 16));
			using Format = libfiles::image_format;
			const auto expected = [outputFormat]
			{
				switch (outputFormat)
				{
				case ImageSaveFormat::jpeg: return Format::jpeg;
				case ImageSaveFormat::png: return Format::png;
				case ImageSaveFormat::tiff: return Format::tiff;
				case ImageSaveFormat::bmp: return Format::bmp;
				case ImageSaveFormat::webp: return Format::webp;
				}
				return Format::unknown;
			}();
			if (format != expected)
				return L"The original's format does not match its filename. Use Save as to keep the original.";

			if (format == Format::tiff)
			{
				const auto probe = ::platform::probe_image_file(desktop::file_path(path));
				if (!probe) return unreadable;
				if (probe->frame_count > 1)
					return L"Saving over this TIFF would discard additional pages. Use Save as to keep the original.";
			}
			const auto scan = libfiles::scan(reader);
			if (!scan.success) return unreadable;
			// WIC does not expose all animation frames, and Photo Edit encodes only eight-bit SDR pixels.
			if (scan.animated)
				return L"Saving over this image would discard its animation. Use Save as to keep the original.";
			if (scan.hdr || scan.gain_map || scan.picture.bit_depth > 8)
				return L"Saving over this photo would discard HDR or higher bit depth. Use Save as to keep the original.";
		}
		catch (const libfiles::read_error&)
		{
			return unreadable;
		}
		return {};
	}

	bool save_image(const DecodedImage& image, const std::filesystem::path& path, ImageSaveFormat format,
	                const SaveOptions& options, const bool overwrite, const std::function<bool()>& beforeCommit,
	                const std::optional<FileSnapshot>& expected, std::filesystem::path* originalLocation)
	{
		const auto reviewed = overwrite ? (expected ? expected : snapshot_file(path))
		                                : std::optional<FileSnapshot>{FileSnapshot{}};
		::platform::atomic_file_writer_options commit;
		if (path.empty() || !reviewed || commit_options(*reviewed, beforeCommit, commit)) return false;
		bool encoded = true;
		const auto error = publish(path, commit, [&](::platform::atomic_file_writer& output)
		{
			const auto result = imaging::encode(image, format, options,
			                                    [&output](const auto bytes) { return output.write(bytes).success(); });
			for (const auto& warning : result.warnings) diagnostics::write(warning);
			if (!result) diagnostics::write(result.message);
			encoded = static_cast<bool>(result);
			return encoded;
		}, originalLocation);
		if (error && encoded && error != std::errc::file_exists && error != std::errc::operation_canceled)
			diagnostics::write(std::format(L"Could not save an image (error {}).\n", error.value()));
		return !error;
	}

	std::error_code write_staged_file(const std::filesystem::path& path, const FileSnapshot& expected,
	                                 const std::function<bool(const StagedStream&)>& writer,
	                                 const std::function<bool()>& beforeCommit, std::filesystem::path* originalLocation)
	{
		if (!matches_snapshot(path, expected)) return std::make_error_code(std::errc::state_not_recoverable);
		::platform::atomic_file_writer_options commit;
		if (const auto refused = commit_options(expected, beforeCommit, commit)) return refused;
		return publish(path, commit, [&writer](::platform::atomic_file_writer& output)
		{
			const StagedStream stream{[&output]
			{
				const auto size = output.size();
				return size <= INT64_MAX ? static_cast<std::int64_t>(size) : std::int64_t{-1};
			}, [&output](const std::int64_t offset, const std::span<std::uint8_t> bytes)
			{ return offset >= 0 && output.read_at(static_cast<std::uint64_t>(offset), bytes).success(); },
			                          [&output](const std::int64_t offset, const std::span<const std::uint8_t> bytes)
			{ return offset >= 0 && output.write_at(static_cast<std::uint64_t>(offset), bytes).success(); }};
			return writer(stream);
		}, originalLocation);
	}

	Attributes read_attributes(const std::filesystem::path& path)
	{
		Attributes result;
		std::error_code error;
		const bool directory = std::filesystem::is_directory(native_path(path), error);
		const auto attributes = directory ? ::platform::file_attributes(desktop::folder_path(path))
		                                  : ::platform::file_attributes(desktop::file_path(path));
		if (!attributes.exists()) return result;
		result.known = true;
		result.hidden = attributes.is_hidden;
		result.directory = directory;
		result.reparse = attributes.is_reparse;
		return result;
	}

	std::wstring unique_suffix()
	{
		std::array<std::uint8_t, 16> bytes{};
		if (!::core::generate_random_bytes(bytes.data(), bytes.size())) return {};
		std::wstring result;
		for (const auto byte : bytes) result += std::format(L"{:02x}", byte);
		return result;
	}

	std::filesystem::path unique_temp_folder(const std::wstring_view name)
	{
		const auto folder = ::platform::to_stream_path(::platform::temp_folder());
		const auto suffix = unique_suffix();
		if (folder.empty() || suffix.empty()) return {};
		return folder / std::format(L"{}-{}", name, suffix);
	}

	DecodedImage embedded_bitmap(const std::string_view name, bool* hasAlpha)
	{
		if (hasAlpha) *hasAlpha = false;
		const auto bytes = ::platform::embedded_resource_data(name);
		// BI_RGB leaves the high byte unused in ordinary BMPs. These embedded assets use it for straight alpha.
		const auto invalid = [name]
		{
			diagnostics::write(L"Invalid embedded bitmap: " + desktop::wide(name) + L"\n");
			return DecodedImage{};
		};
		// The BMP file and info headers, read as the little-endian fields they are.
		constexpr size_t fileHeader = 14;
		constexpr size_t infoHeader = 40;
		if (bytes.size() < fileHeader + infoHeader) return invalid();
		const auto u16 = [&bytes](const size_t at)
		{
			return static_cast<std::uint16_t>(bytes[at] | bytes[at + 1] << 8);
		};
		const auto u32 = [&bytes](const size_t at)
		{
			return static_cast<std::uint32_t>(bytes[at]) | static_cast<std::uint32_t>(bytes[at + 1]) << 8 |
			       static_cast<std::uint32_t>(bytes[at + 2]) << 16 | static_cast<std::uint32_t>(bytes[at + 3]) << 24;
		};
		const auto offset = u32(10);
		const auto width = static_cast<std::int32_t>(u32(18));
		const auto signedHeight = static_cast<std::int32_t>(u32(22));
		if (u16(0) != 0x4d42 || u32(14) != infoHeader || width <= 0 || signedHeight == 0 ||
		    signedHeight == (std::numeric_limits<std::int32_t>::min)() || u16(26) != 1 || u16(28) != 32 ||
		    u32(30) != 0 || offset < fileHeader + infoHeader || offset > bytes.size())
			return invalid();
		const int height = std::abs(signedHeight);
		const auto pixels = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
		if (pixels > (bytes.size() - offset) / sizeof(std::uint32_t)) return invalid();
		DecodedImage result;
		result.width = result.originalWidth = width;
		result.height = result.originalHeight = height;
		result.pixels.resize(static_cast<size_t>(pixels));
		const auto stride = static_cast<size_t>(width) * sizeof(std::uint32_t);
		for (int y = 0; y < height; ++y)
		{
			const int row = signedHeight < 0 ? y : height - y - 1;
			std::memcpy(result.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width),
			            bytes.data() + offset + static_cast<size_t>(row) * stride, stride);
		}
		const bool alpha = std::ranges::any_of(result.pixels, [](const std::uint32_t p) { return (p >> 24) != 0xff; });
		if (hasAlpha) *hasAlpha = alpha;
		for (auto& pixel : result.pixels)
			if ((pixel >> 24) == 0) pixel = 0;
		return result;
	}
}