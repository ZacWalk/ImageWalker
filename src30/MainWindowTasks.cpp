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
		if (!modeBar_) return;
		modeBar_->set_modes({
			{modeBrowse, ModeBar::Glyph::browse, L"Browse", {}, !task_},
			{modeFolders, ModeBar::Glyph::folders, L"Folders", {}, showTree_},
			{modeConvert, ModeBar::Glyph::convert, L"Convert"},
			{modeRename, ModeBar::Glyph::rename, L"Rename"},
			{modeEdit, ModeBar::Glyph::edit, L"Edit"},
			{modeFullscreen, ModeBar::Glyph::fullscreen, L"Full", {}, fullscreen_},
		});
		update_mode_bar();
	}

	void MainWindow::update_mode_bar()
	{
		if (!modeBar_) return;
		std::vector<ModeBar::Button> buttons;
		buttons.reserve(shortcuts_.size() + 1);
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
			button.removable = place == places_.end();
			buttons.push_back(std::move(button));
		}
		ModeBar::Button pin;
		pin.id = id;
		pin.glyph = ModeBar::Glyph::pin;
		pin.caption = L"Pin";
		pin.enabled = !folder_.empty() && shortcuts_.size() < maximumShortcuts * 2 &&
		              std::ranges::none_of(shortcuts_,
		                                   [this](const auto& existing) { return paths::equal(existing, folder_); });
		buttons.push_back(std::move(pin));
		modeBar_->set_shortcuts(std::move(buttons));

		modeBar_->set_checked(task_ ? task_->mode_id() : modeBrowse);
		modeBar_->set_enabled(modeConvert, has_photo_selection());
		modeBar_->set_enabled(modeRename, canvas_.selection_count() > 0);
		modeBar_->set_enabled(modeEdit, !editable_item().empty());
	}

	void MainWindow::mode_bar_command(const ModeBar::Button& button)
	{
		switch (button.id)
		{
		case modeBrowse: close_task(); return;

		case modeFolders:
			showTree_ = !showTree_;
			configure_mode_bar();
			update_visibility();
			return;

		case modeConvert:
			if (task_ && task_->mode_id() == modeConvert) close_task();
			else open_convert_task();
			return;

		case modeRename:
			if (task_ && task_->mode_id() == modeRename) close_task();
			else open_rename_task();
			return;

		case modeEdit:
			if (task_ && task_->mode_id() == modeEdit) close_task();
			else open_edit_task();
			return;

		case modeFullscreen:
			if (!close_task()) return;
			set_fullscreen(!fullscreen_);
			configure_mode_bar();
			return;

		default: break;
		}
		if (!button.path.empty() && close_task()) open_folder(button.path);
		else if (button.glyph == ModeBar::Glyph::pin && !folder_.empty())
		{
			shortcuts_.push_back(folder_);
			save_shortcuts();
			update_mode_bar();
		}
	}

	void MainWindow::remove_shortcut(const ModeBar::Button& button)
	{
		if (button.path.empty()) return;
		const auto removed = std::erase_if(shortcuts_, [&button](const auto& existing)
		{ return paths::equal(existing, button.path); });
		if (!removed) return;
		save_shortcuts();
		update_mode_bar();
	}

	bool MainWindow::has_photo_selection() const
	{
		const auto selected = canvas_.selected_paths();
		return !selected.empty() &&
		       std::ranges::all_of(selected, [](const auto& path) { return files::is_supported_image(path); });
	}

	std::vector<std::filesystem::path> MainWindow::photo_selection() const
	{
		auto selected = canvas_.selected_paths();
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
		const int focused = canvas_.focused_index();
		if (focused >= 0 && static_cast<size_t>(focused) < files_.size() && editable(files_[static_cast<size_t>(focused)]))
			return files_[static_cast<size_t>(focused)];
		const auto selected = canvas_.selected_paths();
		if (selected.size() == 1 && editable(selected.front())) return selected.front();
		return {};
	}

	bool MainWindow::set_task(TaskViewPtr task)
	{
		if (!close_task()) return false;
		if (!task) return false;
		const auto weak = weak_from_this();
		const auto taskWeak = std::weak_ptr<TaskView>(task);
		TaskView::Host host;
		host.closed = [weak]
		{
			if (const auto self = weak.lock())
				if (self->close_task() && self->closeApplicationAfterTask_ && self->frame_) self->frame_->close();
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
		host.refreshChrome = [weak]
		{
			if (const auto self = weak.lock()) self->refresh_commands();
		};
		host.completed = [weak](const tasks::TaskPlan& plan)
		{
			if (const auto self = weak.lock())
			{
				for (const auto& row : plan.rows)
				{
					if (row.state != tasks::RowState::success && row.state != tasks::RowState::failed) continue;
					self->canvas_.invalidate_file(row.source);
					self->canvas_.invalidate_file(row.destination);
				}
				self->open_folder(self->folder_, false);
			}
		};
		host.saved = [weak, taskWeak](const std::filesystem::path& path, const bool saveAs)
		{
			const auto self = weak.lock();
			const auto savedTask = taskWeak.lock();
			if (!self || !self->frame_ || (self->task_ && self->task_ != savedTask)) return;
			self->canvas_.invalidate_file(path);
			if (saveAs)
			{
				if (self->close_task() && self->open_folder(path.parent_path())) self->open_image(path);
			}
			else self->open_folder(self->folder_, false);
		};
		canvas_.stop_media();
		if (editingAddress_) finish_address_edit(false);
		if (!task->create(frame_, std::move(host))) return false;
		task_ = std::move(task);
		informationProgressActive_ = false;
		scanning_ = false;
		progressPercent_ = 100;
		task_->set_dpi(dpi_);
		task_->show(true);
		// The status bar ends with the task's own commands, the one it runs last.
		taskCommands_ = task_->commands();
		std::vector<::ui::command_ptr> buttons;
		for (const auto& command : taskCommands_)
			if (command) buttons.push_back(command->command());
		taskBar_ = ::ui::make_toolbar({}, buttons);
		update_bars();
		update_title();
		configure_mode_bar();
		update_visibility();
		if (task_ && task_->frame()) task_->frame()->focus();
		if (task_) task_->initialize();
		refresh_commands();
		return true;
	}

	bool MainWindow::close_task()
	{
		if (!task_) return true;
		if (!task_->request_close()) return false;
		auto closing = std::move(task_);
		task_.reset();
		if (taskBar_) taskBar_->is_visible(false);
		taskBar_.reset();
		taskCommands_.clear();
		taskRegion_->child = nullptr;
		update_bars();
		closing->dispose();
		if (canvas_.frame())
		{
			canvas_.restore_surface();
			canvas_.frame()->focus();
		}
		progressPercent_ = 100;
		update_title();
		update_selection_status();
		configure_mode_bar();
		update_visibility();
		return true;
	}

	bool MainWindow::can_exit()
	{
		if (task_ && !close_task()) return false;
		save_settings();
		return true;
	}

	void MainWindow::request_exit()
	{
		if (close_task())
		{
			if (frame_) frame_->close();
		}
		else closeApplicationAfterTask_ = task_ && task_->closing();
	}

	void MainWindow::open_convert_task()
	{
		if (canvas_.selection_count() == 0)
		{
			show_error(L"Select one or more photos before converting.", L"Convert or Resize", frame_);
			return;
		}
		auto selected = photo_selection();
		if (selected.empty())
		{
			show_error(L"The selection contains a folder, non-photo, missing file, or unreadable file. "
			           L"Select only local photo files before converting.",
			           L"Convert or Resize", frame_);
			return;
		}
		auto task = std::make_shared<TaskConvert>();
		task->set_mode_id(modeConvert);
		task->set_targets(std::move(selected));
		task->set_initial_destination(folder_);
		set_task(std::move(task));
	}

	void MainWindow::open_rename_task()
	{
		auto selected = canvas_.selected_paths();
		if (selected.empty())
		{
			show_error(L"Select one or more items before renaming.", L"Batch Rename", frame_);
			return;
		}
		auto task = std::make_shared<TaskRename>();
		task->set_mode_id(modeRename);
		task->set_targets(std::move(selected));
		set_task(std::move(task));
	}

	void MainWindow::open_edit_task()
	{
		const auto photo = editable_item();
		if (photo.empty())
		{
			show_error(L"Select a photo, video or audio file to edit.", L"Edit", frame_);
			return;
		}
		if (const auto kind = files::classify(photo); kind == files::ItemKind::video || kind == files::ItemKind::audio)
		{
			auto task = std::make_shared<TaskMedia>();
			task->set_mode_id(modeEdit);
			task->set_media(photo, true);
			set_task(std::move(task));
			return;
		}
		// The selector strip offers the editable photos of this folder, and nothing else.
		std::vector<std::filesystem::path> editable;
		for (const auto& path : files_)
			if (files::is_editable_image(path)) editable.push_back(path);
		if (editable.empty()) editable.push_back(photo);
		auto task = std::make_shared<TaskEdit>();
		task->set_mode_id(modeEdit);
		task->set_targets(std::move(editable));
		task->set_photo(photo);
		set_task(std::move(task));
	}
}
