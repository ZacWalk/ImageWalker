// ImageWalker by Zac Walker
// Implements mode-bar presentation, folder shortcuts, and hosting of the task views.

#include "MainWindow.h"

#include "DesktopServices.h"
#include "Paths.h"
#include "Retro.h"
#include "Settings.h"
#include "TaskConvert.h"
#include "TaskEdit.h"
#include "TaskMedia.h"
#include "TaskRename.h"

#include <algorithm>
#include <array>
#include <format>

namespace iw
{
	namespace
	{
		constexpr std::string_view shortcutSection = "Shortcuts";
		constexpr size_t maximumShortcuts = 12;

		std::wstring shortcut_caption(const std::filesystem::path& path)
		{
			auto name = path.filename().wstring();
			if (name.empty()) name = path.root_name().wstring();
			return name.empty() ? path.wstring() : name;
		}

		ModeBar::Glyph place_glyph(const ::platform::known_folder folder)
		{
			switch (folder)
			{
			case ::platform::known_folder::pictures: return ModeBar::Glyph::pictures;
			case ::platform::known_folder::video: return ModeBar::Glyph::videos;
			case ::platform::known_folder::music: return ModeBar::Glyph::music;
			case ::platform::known_folder::documents: return ModeBar::Glyph::documents;
			case ::platform::known_folder::desktop: return ModeBar::Glyph::desktop;
			case ::platform::known_folder::downloads: return ModeBar::Glyph::downloads;
			default: return ModeBar::Glyph::folder;
			}
		}
	}

	void MainWindow::load_shortcuts()
	{
		places_ = paths::places();
		shortcuts_.clear();
		for (const auto& place : places_) shortcuts_.push_back(place.path);
		std::error_code error;
		const auto store = ::platform::settings();
		for (size_t index = 0; index < maximumShortcuts; ++index)
		{
			const auto text = desktop::wide(store->get(shortcutSection, std::format("Path{}", index), std::string{}));
			if (text.empty()) continue;
			std::filesystem::path path(text);
			error.clear();
			if (!std::filesystem::is_directory(files::native_path(path), error)) continue;
			if (std::ranges::any_of(shortcuts_, [&path](const auto& existing) { return paths::equal(existing, path); }))
				continue;
			shortcuts_.push_back(std::move(path));
		}
	}

	void MainWindow::save_shortcuts() const
	{
		// Only the pinned folders are stored; the places are rediscovered each run.
		std::vector<std::filesystem::path> pinned;
		for (const auto& path : shortcuts_)
			if (std::ranges::none_of(places_, [&path](const auto& place) { return paths::equal(place.path, path); }))
				pinned.push_back(path);
		settings::clear_section(shortcutSection);
		const auto store = ::platform::settings();
		for (size_t index = 0; index < pinned.size() && index < maximumShortcuts; ++index)
			store->write(shortcutSection, std::format("Path{}", index), desktop::utf8(pinned[index].wstring()));
	}

	void MainWindow::configure_mode_bar()
	{
		update_mode_bar();
	}

	void MainWindow::update_mode_bar()
	{
		using key = ::platform::key;
		const bool busy = fileOperationActive_ || task_active();
		const bool hasSelection = !busy && canvas().selection_count() > 0;
		const bool hasPhotos = !busy && has_photo_selection();
		const bool hasEditable = !busy && !editable_item().empty();

		mode_bar().set_modes({
			{.id = modeFolders,
		     .glyph = ModeBar::Glyph::folders,
		     .caption = L"Folders",
		     .checked = showTree_,
		     .enabled = !busy,
		     .tooltip = L"Folder tree",
		     .keys = {accelerator(key::f4, false, true)},
		     .separatorAfter = true},
			{.id = modeEdit,
		     .glyph = ModeBar::Glyph::edit,
		     .caption = L"Edit",
		     .checked = task_ && task()->mode_id() == modeEdit,
		     .enabled = hasEditable,
		     .tooltip = L"Edit image",
		     .detail = hasEditable ? std::wstring{} : L"Select a photo, video or audio file to edit",
		     .keys = {accelerator(key::e)}},
			{.id = modeConvert,
		     .glyph = ModeBar::Glyph::convert,
		     .caption = L"Convert",
		     .checked = task_ && task()->mode_id() == modeConvert,
		     .enabled = hasPhotos,
		     .tooltip = L"Convert or resize",
		     .detail = hasPhotos ? std::wstring{} : L"Select photos to convert",
		     .keys = {accelerator(key::f8, true)}},
			{.id = modeRename,
		     .glyph = ModeBar::Glyph::rename,
		     .caption = L"Rename",
		     .checked = task_ && task()->mode_id() == modeRename,
		     .enabled = hasSelection,
		     .tooltip = L"Batch rename",
		     .detail = hasSelection ? std::wstring{} : L"Select the items to rename",
		     .keys = {accelerator(key::r, true, true)}},
			{.id = modeFullscreen,
		     .glyph = ModeBar::Glyph::fullscreen,
		     .caption = L"Full screen",
		     .checked = fullscreen_,
		     .enabled = !busy,
		     .tooltip = L"Full screen",
		     .keys = {accelerator(key::f11)}},
		});

		std::vector<ModeBar::Button> buttons;
		buttons.reserve(shortcuts_.size());
		int id = shortcutFirst;
		for (const auto& path : shortcuts_)
		{
			ModeBar::Button button;
			button.id = id++;
			button.glyph = ModeBar::Glyph::folder;
			// The system's places are always listed; the folders pinned beside them can be taken off again.
			const auto place = std::ranges::find_if(places_, [&path](const auto& known)
			{ return paths::equal(known.path, path); });
			if (place != places_.end()) button.glyph = place_glyph(place->folder);
			button.caption = shortcut_caption(path);
			button.path = path;
			button.checked = paths::equal(path, folder_);
			button.enabled = !busy;
			button.removable = place == places_.end();
			button.tooltip = button.caption;
			button.detail = path.wstring();
			buttons.push_back(std::move(button));
		}
		mode_bar().set_shortcuts(std::move(buttons));
	}

	bool MainWindow::is_place_folder(const std::filesystem::path& path) const
	{
		return !path.empty() &&
		       std::ranges::any_of(places_, [&path](const auto& known) { return paths::equal(known.path, path); });
	}

	bool MainWindow::is_favorite_folder(const std::filesystem::path& path) const
	{
		return !path.empty() &&
		       std::ranges::any_of(shortcuts_, [&path](const auto& existing) { return paths::equal(existing, path); });
	}

	bool MainWindow::is_pinned_folder(const std::filesystem::path& path) const
	{
		return is_favorite_folder(path) && !is_place_folder(path);
	}

	bool MainWindow::can_add_favorite_folder() const
	{
		size_t pinnedCount = 0;
		for (const auto& path : shortcuts_)
			if (!is_place_folder(path)) ++pinnedCount;
		return pinnedCount < maximumShortcuts;
	}

	void MainWindow::toggle_favorite_folder()
	{
		if (fileOperationActive_ || task_active() || folder_.empty() || is_place_folder(folder_)) return;
		if (is_pinned_folder(folder_))
		{
			std::erase_if(shortcuts_, [this](const auto& existing) { return paths::equal(existing, folder_); });
		}
		else if (can_add_favorite_folder())
		{
			shortcuts_.push_back(folder_);
		}
		else
		{
			return;
		}
		save_shortcuts();
		update_mode_bar();
		tooltips_.hide();
		refresh_commands();
	}

	void MainWindow::mode_bar_command(const ModeBar::Button& button)
	{
		if (fileOperationActive_) return;
		switch (button.id)
		{
		case modeBrowse: close_task(); return;

		case modeFolders:
			showTree_ = !showTree_;
			update_mode_bar();
			update_visibility();
			return;

		case modeConvert:
			if (task_ && task()->mode_id() == modeConvert) close_task();
			else open_convert_task();
			return;

		case modeRename:
			if (task_ && task()->mode_id() == modeRename) close_task();
			else open_rename_task();
			return;

		case modeEdit:
			if (task_ && task()->mode_id() == modeEdit) close_task();
			else open_edit_task();
			return;

		case modeFullscreen:
			if (!close_task()) return;
			set_fullscreen(!fullscreen_);
			update_mode_bar();
			return;

		default: break;
		}
		if (!button.path.empty() && close_task()) open_folder(button.path);
	}

	void MainWindow::remove_shortcut(const ModeBar::Button& button)
	{
		if (button.path.empty()) return;
		const auto removed = std::erase_if(shortcuts_, [&button](const auto& existing)
		{ return paths::equal(existing, button.path); });
		if (!removed) return;
		save_shortcuts();
		update_mode_bar();
		refresh_commands();
	}

	bool MainWindow::has_photo_selection() const
	{
		const auto selected = canvas().selected_paths();
		return !selected.empty() &&
		       std::ranges::all_of(selected, [](const auto& path) { return files::is_supported_image(path); });
	}

	std::vector<std::filesystem::path> MainWindow::photo_selection() const
	{
		auto selected = canvas().selected_paths();
		if (selected.empty()) return {};
		for (const auto& path : selected)
		{
			std::error_code error;
			if (!files::is_supported_image(path) ||
			    !std::filesystem::is_regular_file(files::native_path(path), error) || error)
				return {};
		}
		return selected;
	}

	std::filesystem::path MainWindow::editable_item() const
	{
		const auto editable = [](const std::filesystem::path& path)
		{
			const auto kind = files::classify(path);
			if (kind != files::ItemKind::audio && kind != files::ItemKind::video) return files::is_editable_image(path);
			// A tune ImageWalker renders is played, never trimmed: its file holds a program, not sound.
			if (retro::is_rendered(path)) return false;
			std::error_code error;
			return std::filesystem::is_regular_file(files::native_path(path), error);
		};
		const int focused = canvas().focused_index();
		if (focused >= 0 && static_cast<size_t>(focused) < files_.size() &&
		    editable(files_[static_cast<size_t>(focused)]))
			return files_[static_cast<size_t>(focused)];
		const auto selected = canvas().selected_paths();
		if (selected.size() == 1 && editable(selected.front())) return selected.front();
		return {};
	}

	bool MainWindow::open_task(std::unique_ptr<::ui::pane> pane)
	{
		if (fileOperationActive_) return false;
		if (!close_task()) return false;
		if (!pane) return false;
		tooltips_.hide();
		// The pane's host is the task, as set_task makes sure.
		auto& task = static_cast<TaskView&>(pane->host());
		// The task is the window's, and calls these while both are there.
		TaskView::Host host;
		host.closed = [this]
		{
			if (close_task() && closeApplicationAfterTask_ && frame_) frame_->close();
		};
		host.status = [this](std::wstring text)
		{
			statusText_ = std::move(text);
			update_status_surface();
		};
		host.progress = [this](const size_t complete, const size_t total)
		{
			update_progress(complete, total);
		};
		host.refreshChrome = [this]
		{
			refresh_commands();
		};
		host.completed = [this](const tasks::TaskPlan& plan)
		{
			for (const auto& row : plan.rows)
			{
				if (row.state != tasks::RowState::success && row.state != tasks::RowState::failed) continue;
				canvas().invalidate_file(row.source);
				canvas().invalidate_file(row.destination);
			}
			open_folder(folder_, false);
		};
		// A save the task finished after another took its place still refreshes the files, but no longer reaches it.
		host.saved = [this, saving = pane->id()](const std::filesystem::path& path, const bool saveAs)
		{
			if (!frame_ || (task_ && task_->id() != saving)) return;
			canvas().invalidate_file(path);
			if (saveAs)
			{
				if (close_task() && open_folder(path.parent_path())) open_image(path);
			}
			else open_folder(folder_, false);
		};
		canvas().stop_media();
		if (editingAddress_) finish_address_edit(false);
		task.attach(std::move(host));
		task_ = std::move(pane);
		informationProgressActive_ = false;
		scanning_ = false;
		progressPercent_ = 100;
		task.set_dpi(dpi_);
		// The status bar ends with the task's own commands, the one it runs last.
		taskCommands_ = task.commands();
		std::vector<::ui::command_ptr> buttons;
		for (const auto& command : taskCommands_)
			if (command) buttons.push_back(command->command());
		taskBar_ = ::ui::make_toolbar({}, buttons);
		update_bars();
		update_title();
		configure_mode_bar();
		// Laid out, the task's pane takes the canvas's place, and the keyboard.
		update_visibility();
		if (task_) task_->frame().focus();
		if (auto* const opened = this->task()) opened->initialize();
		refresh_commands();
		return true;
	}

	bool MainWindow::close_task()
	{
		auto* const task = this->task();
		if (!task) return true;
		if (!task->request_close()) return false;
		auto closing = std::move(task_);
		if (taskBar_) taskBar_->is_visible(false);
		taskBar_.reset();
		taskCommands_.clear();
		update_bars();
		task->dispose();
		// Let go of from one of its own events - its Close - it lasts until that event returns.
		closing.reset();
		canvas().restore_surface();
		canvas_->frame().focus();
		progressPercent_ = 100;
		update_title();
		update_selection_status();
		configure_mode_bar();
		update_visibility();
		return true;
	}

	bool MainWindow::can_exit()
	{
		if (fileOperationActive_ || checkingForUpdates_) return false;
		if (task_ && !close_task()) return false;
		save_settings();
		return true;
	}

	void MainWindow::request_exit()
	{
		if (fileOperationActive_ || checkingForUpdates_) return;
		if (close_task())
		{
			if (frame_) frame_->close();
		}
		else closeApplicationAfterTask_ = task_ && task()->closing();
	}

	void MainWindow::open_convert_task()
	{
		if (canvas().selection_count() == 0)
		{
			show_error(L"Select one or more photos before converting.", L"Convert or Resize", frame());
			return;
		}
		auto selected = photo_selection();
		if (selected.empty())
		{
			show_error(L"The selection contains a folder, non-photo, missing file, or unreadable file. "
			           L"Select only local photo files before converting.",
			           L"Convert or Resize", frame());
			return;
		}
		auto pane = make_task<TaskConvert>();
		auto& task = pane->host();
		task.set_mode_id(modeConvert);
		task.set_targets(std::move(selected));
		task.set_initial_destination(folder_);
		set_task(std::move(pane));
	}

	void MainWindow::open_rename_task()
	{
		auto selected = canvas().selected_paths();
		if (selected.empty())
		{
			show_error(L"Select one or more items before renaming.", L"Batch Rename", frame());
			return;
		}
		auto pane = make_task<TaskRename>();
		auto& task = pane->host();
		task.set_mode_id(modeRename);
		task.set_targets(std::move(selected));
		set_task(std::move(pane));
	}

	void MainWindow::open_edit_task()
	{
		const auto photo = editable_item();
		if (photo.empty())
		{
			show_error(L"Select a photo, video or audio file to edit.", L"Edit", frame());
			return;
		}
		if (const auto kind = files::classify(photo); kind == files::ItemKind::video || kind == files::ItemKind::audio)
		{
			auto pane = make_task<TaskMedia>();
			auto& task = pane->host();
			task.set_mode_id(modeEdit);
			task.set_media(photo, true);
			set_task(std::move(pane));
			return;
		}
		// The selector strip offers the editable photos of this folder, and nothing else.
		std::vector<std::filesystem::path> editable;
		for (const auto& path : files_)
			if (files::is_editable_image(path)) editable.push_back(path);
		if (editable.empty()) editable.push_back(photo);
		auto pane = make_task<TaskEdit>();
		auto& task = pane->host();
		task.set_mode_id(modeEdit);
		task.set_targets(std::move(editable));
		task.set_photo(photo);
		set_task(std::move(pane));
	}
}
