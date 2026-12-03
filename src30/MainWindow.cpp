// ImageWalker by Zac Walker
// Implements the main window: Diffractor's title and status bars, the window's commands, navigation, coordination of
// the canvas, the folder tree and the mode bar, and the state the window remembers.

#include "MainWindow.h"

#include "DesktopServices.h"
#include "DiagnosticLog.h"
#include "Files.h"
#include "Format.h"
#include "Help.h"
#include "Media.h"
#include "Paths.h"
#include "Undo.h"
#include "Work.h"

#include <libdesktop/ui/compose.h>
#include <libdesktop/ui/menu_bar.h>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <memory>
#include <system_error>

namespace iw
{
	namespace
	{
		constexpr std::string_view settingsSection = "ImageWalker30";
		constexpr uint32_t dialogPasteImageFormat = 1;
		constexpr uint32_t dialogAppearance = 2;
		constexpr std::wstring_view appTitle = L"ImageWalker 3.0";

		std::string utf8(const std::wstring_view text)
		{
			return desktop::utf8(text);
		}
	}

	void show_error(const std::wstring_view message, const std::wstring_view title, const ::ui::frame_ptr& owner)
	{
		if (owner)
			::ui::show_message_box(owner, utf8(message), utf8(title),
			                       {::platform::message_box_buttons::ok, ::platform::message_box_icon::error});
	}

	MainWindow::~MainWindow()
	{
		++folderScanGeneration_;
		canvas_.set_presentation_handler({});
		canvas_.set_subtitle_handler({});
		canvas_.set_shown_handler({});
		canvas_.set_other_shown_drag_handler({});
		otherScreen_.set_shown_handler({});
		otherScreen_.set_close_handler({});
	}

	int MainWindow::ask(const std::wstring_view title, const std::wstring_view heading, const std::wstring_view message,
	                    const std::vector<std::pair<int, std::wstring>>& buttons, const int defaultId,
	                    const bool warning) const
	{
		::platform::choice_definition definition;
		definition.title = utf8(title);
		definition.heading = utf8(heading);
		definition.message = utf8(message);
		for (const auto& [id, label] : buttons) definition.buttons.emplace_back(id, utf8(label));
		definition.default_id = defaultId;
		definition.warning = warning;
		return frame_ ? ::ui::show_choice(frame_, definition) : 0;
	}

	std::optional<std::map<uint32_t, ::platform::modal_value>> MainWindow::show_form(
		::platform::modal_definition definition) const
	{
		if (!frame_) return std::nullopt;
		return ::ui::show_modal_dialog(frame_, std::move(definition));
	}

	bool MainWindow::can_undo_last_action() const
	{
		return task_ ? task_->can_undo_draft() : undoHistory_ && undoHistory_->can_undo();
	}

	void MainWindow::undo_last_action()
	{
		if (task_)
		{
			if (!task_->undo_draft())
			{
				statusText_ = L"This task has no draft edit to undo. Close it to undo a completed file task.";
				update_status_surface();
			}
			return;
		}
		if (!undoHistory_ || !undoHistory_->can_undo())
		{
			statusText_ = L"No completed file task is available to undo.";
			update_status_surface();
			return;
		}
		auto& history = *undoHistory_;
		if (ask(L"Undo file task", L"Undo " + history.description() + L"?",
		        L"Restore the previous file state for this task's completed changes. Files changed outside "
		        L"ImageWalker are refused, not overwritten. Recovery copies remain on disk.",
		        {{1, L"Undo"}, {2, L"Cancel"}}, 2, true) != 1)
			return;

		canvas_.stop_media();
		statusText_ = L"Restoring the previous file state...";
		update_status_surface();
		undo::Report report;
		const bool processed = work::run_waiting([&]
		{
			report = history.undo();
			return true;
		});
		canvas_.invalidate_all_files();
		auto refresh = folder_;
		while (!refresh.empty())
		{
			std::error_code error;
			if (std::filesystem::is_directory(files::native_path(refresh), error) && !error) break;
			const auto parent = parent_folder(refresh);
			if (!parent)
			{
				refresh.clear();
				break;
			}
			refresh = *parent;
		}
		if (!refresh.empty()) open_folder(refresh, false);
		if (folderPane_) folderPane_->refresh();
		if (!processed)
		{
			show_error(L"Undo stopped with an error. Check the refreshed files and recovery data in:\n" +
			               history.root().wstring(),
			           L"Undo file task", frame_);
			return;
		}
		diagnostics::write(L"Undo: " + report.summary() + L"\n");
		statusText_ = std::format(L"Undo: {} paths restored, {} conflicts, {} failures.", report.restored,
		                          report.conflicts, report.failed);
		update_status_surface();
		std::wstring message = statusText_;
		const size_t shown = (std::min)(report.details.size(), size_t{5});
		for (size_t i = 0; i < shown; ++i) message += L"\n\n" + report.details[i];
		if (shown != report.details.size()) message += L"\n\nSee the diagnostic log for the remaining details.";
		message += L"\n\nRecovery copies: " + history.root().wstring();
		::ui::show_message_box(frame_, utf8(message), "Undo results",
		                       {::platform::message_box_buttons::ok, ::platform::message_box_icon::info});
	}

	bool MainWindow::attach(const ::ui::window_frame_ptr& frame, const std::filesystem::path& initialPath)
	{
		if (!frame || frame == ::ui::no_frame()) return false;
		frame_ = frame;
		dpi_ = ui::frame_dpi(frame_);
		load_settings();
		create_commands();
		create_bars();
		if (!create_panes()) return false;
		update_bars();
		open_startup_folder(initialPath);
		update_visibility();

		// Tool discovery walks the filesystem, so it never runs on the UI thread, nor in front of the folder tree.
		const auto weak = weak_from_this();
		work::queue(work::Queue::tools, [weak]
		{
			const auto exiting = work::exit_token();
			tools::ToolTable table;
			table.load(paths::module_folder() / L"imagewalker30-tools.json", exiting);
			if (exiting.stop_requested()) return;
			::platform::run_ui([weak, table = std::move(table)]() mutable
			{
				if (const auto self = weak.lock())
				{
					self->tools_ = std::move(table);
					if (!self->tools_.issues().empty())
					{
						self->statusText_ = L"Tool configuration needs attention. Open Help > Tool configuration.";
						self->update_status_surface();
					}
				}
			});
		});
		return true;
	}

	bool MainWindow::create_panes()
	{
		modeBar_ = std::make_shared<ModeBar>();
		if (!modeBar_->create(frame_)) return false;
		modeBar_->set_command_handler([this](const ModeBar::Button& button) { mode_bar_command(button); });
		modeBar_->set_remove_handler([this](const ModeBar::Button& button) { remove_shortcut(button); });

		const auto weak = weak_from_this();
		folderPane_ = std::make_shared<folders::FolderPane>(folders::FolderPane::Events{[weak](const std::filesystem::path& path)
		{
			if (const auto self = weak.lock()) self->open_folder(path, true, false);
		}, [weak](std::vector<std::filesystem::path> files, const std::filesystem::path& folder, const bool move)
		{
			if (const auto self = weak.lock()) self->transfer_dropped_files(std::move(files), folder, move);
		}});
		if (!folderPane_->create(frame_) || !canvas_.create(frame_)) return false;

		canvas_.set_dpi(dpi_);
		canvas_.set_activation_handler([this](const auto& path) { activate_item(path); });
		canvas_.set_clear_filter_handler([this]
		{
			collection_.set_photos_only(false);
			apply_collection_view();
		});
		canvas_.set_selection_handler([this] { update_selection_status(); });
		canvas_.set_zoom_mode_handler([this](const bool zoomed)
		{
			if (zoomMode_ == zoomed) return;
			zoomMode_ = zoomed;
			update_visibility();
		});
		canvas_.set_command_handlers({[this] { set_fullscreen(true); }, [this] { set_fullscreen(false); },
		                              [this]
		{
			canvas_.set_file_properties_visible(!canvas_.file_properties_visible());
			refresh_commands();
		}, [this]
		{
			canvas_.set_thumbnail_selector_visible(!canvas_.thumbnail_selector_visible());
			refresh_commands();
		}, [this](const int value) { set_thumbnail_size(value); }, [this] { open_with_chooser(); }});
		canvas_.set_sort_handler([this](const files::SortField field, const bool ascending)
		{
			collection_.set_sort(field, ascending);
			apply_collection_view();
			probe_dimensions();
		});
		// The canvas names its menu when the window is asked for the one under the pointer.
		canvas_.set_context_menu_handler([this](app::pointi) { contextMenu_ = file_menu(); });
		canvas_.set_drop_handler([this](const std::vector<std::filesystem::path>& paths)
		{ import_dropped_files(paths); });
		canvas_.set_progress_handler([this](const size_t complete, const size_t total)
		{
			if (!task_) update_progress(complete, total);
		});
		canvas_.set_load_error_handler([this](const std::filesystem::path&)
		{
			show_error(L"ImageWalker could not decode this image. The file may be damaged or unsupported.", appTitle,
			           frame_);
		});
		canvas_.set_information_progress_handler([this](const size_t complete, const size_t total)
		{ update_information_progress(complete, total); });
		// The player's buttons show their bubbles as the bars' do.
		canvas_.set_command_hover_handler([this](const ::ui::command_ptr& command, const core::recti bounds)
		{ tooltips_.hover(frame_, command, bounds); });
		canvas_.set_file_drag_handler([this](const auto& paths)
		{
			if (paths.empty()) return;
			std::vector<core::file_path> dragged;
			dragged.reserve(paths.size());
			for (const auto& path : paths) dragged.push_back(desktop::file_path(path));
			if (::platform::begin_file_drag(::ui::native_window(frame_), dragged)) open_folder(folder_, false);
		});
		canvas_.set_splitter_position(savedSplitterPosition_);
		set_thumbnail_size(thumbnailSize_);
		canvas_.set_detail_kinds_handler([this](const std::uint32_t kinds)
		{
			detailKinds_ = kinds;
			refresh_commands();
		});
		set_detail_kinds(detailKinds_);
		canvas_.set_fit(fitImage_);

		modeRegion_ = std::make_shared<::ui::frame_element>();
		modeRegion_->child = modeBar_->frame();
		treeRegion_ = std::make_shared<::ui::frame_element>();
		treeRegion_->child = folderPane_->frame();
		canvasRegion_ = std::make_shared<::ui::frame_element>();
		canvasRegion_->child = canvas_.frame();
		taskRegion_ = std::make_shared<::ui::frame_element>();
		taskRegion_->is_visible(false);
		regions_ = std::make_shared<::ui::elements>(
			std::vector<::ui::element_ptr>{modeRegion_, treeRegion_, canvasRegion_, taskRegion_});

		load_shortcuts();
		configure_mode_bar();
		if (canvas_.frame()) canvas_.frame()->focus();
		return true;
	}

	CommandPtr MainWindow::add_command(CommandSpec spec)
	{
		auto command = make_command(std::move(spec));
		commands_.push_back(command);
		keyCommands_.add(command->command());
		return command;
	}

	CommandPtr MainWindow::find_command(const std::string_view id) const
	{
		const auto found = std::ranges::find_if(commands_, [id](const CommandPtr& command) { return command->id() == id; });
		return found == commands_.end() ? nullptr : *found;
	}

	std::vector<::ui::command_ptr> MainWindow::rows(const std::initializer_list<std::string_view> ids) const
	{
		std::vector<CommandPtr> list;
		list.reserve(ids.size());
		for (const auto id : ids) list.push_back(id.empty() ? nullptr : find_command(id));
		return menu_rows(list);
	}

	void MainWindow::create_commands()
	{
		namespace keys = ::platform::keys;
		const auto browsing = [this] { return !task_; };
		const auto canvasSelection = [this]
		{
			const auto context = build_command_context();
			return context.focus == FocusTarget::canvas && context.selectionCount > 0;
		};
		const auto canvasOneSelection = [this]
		{
			const auto context = build_command_context();
			return context.focus == FocusTarget::canvas && context.selectionCount == 1;
		};
		const auto sortCommand = [this](std::string id, std::string text, const files::SortField field)
		{
			add_command({.id = std::move(id),
			             .text = std::move(text),
			             .invoke = [this, field] { set_sort_field(field); },
			             .enabled = [this] { return !task_; },
			             .checked = [this, field] { return collection_.sort_field() == field; },
			             .blocked = [] { return std::string("Close the task first"); }});
		};
		const auto thumbnailCommand = [this](std::string id, std::string text, const int size)
		{
			add_command({.id = std::move(id),
			             .text = std::move(text),
			             .invoke = [this, size] { set_thumbnail_size(size); },
			             .enabled = [this] { return !task_; },
			             .checked = [this, size] { return thumbnailSize_ == size; },
			             .blocked = [] { return std::string("Close the task first"); }});
		};
		const auto appearanceCommand = [this](std::string id, std::string text, const icon_index icon,
		                                      const theme::Appearance appearance)
		{
			add_command({.id = std::move(id),
			             .text = std::move(text),
			             .icon = icon,
			             .invoke = [this, appearance] { set_appearance(appearance); },
			             .checked = [appearance] { return theme::choice() == appearance; }});
		};

		// Why a command acting on the items cannot run now: a task holds the window, or nothing is selected.
		const auto needs = [this](std::string what)
		{
			return [this, what = std::move(what)]
			{
				return task_ ? std::string("Close the task to work with the items") : what;
			};
		};
		const auto closeTask = [] { return std::string("Close the task first"); };

		// File
		add_command({.id = "open_file",
		             .text = "Open &file...",
		             .icon = icon_index::photo,
		             .tooltip = "Open a photo, video or audio file",
		             .keys = {accelerator('O', true)},
		             .invoke = [this] { open_file_picker(); },
		             .enabled = browsing,
		             .blocked = closeTask});
		add_command({.id = "open_folder",
		             .text = "Open f&older...",
		             .icon = icon_index::folder_open,
		             .tooltip = "Open a folder",
		             .invoke = [this] { open_folder_picker(); },
		             .enabled = browsing,
		             .blocked = closeTask});
		add_command({.id = "open_with",
		             .text = "Open &with...",
		             .icon = icon_index::open_with,
		             .tooltip = "Open the selection with an app or a configured tool",
		             .keys = {accelerator(keys::RETURN, true)},
		             .invoke = [this] { open_with_chooser(); },
		             .enabled = [browsing, canvasSelection] { return browsing() && canvasSelection(); },
		             .blocked = needs("Select files to open")});
		add_command({.id = "open_with_menu",
		             .text = "Open with",
		             .icon = icon_index::open_with,
		             .tooltip = "Open the selection with an app or a configured tool",
		             .invoke = [this]
		{
			const auto command = find_command("open_with_menu");
			const auto bounds = statusLeadBar_ && command ? statusLeadBar_->button_bounds(command->command())
			                                              : core::recti{};
			show_open_with_menu(bounds.is_empty() ? app::pointi(frame_->client_to_screen({}))
			                                      : app::pointi(bounds.left, bounds.top));
		},
		             .enabled = [browsing, canvasSelection] { return browsing() && canvasSelection(); },
		             .blocked = needs("Select files to open")});
		add_command({.id = "show_in_folder",
		             .text = "Show in file &browser",
		             .icon = icon_index::open_folder,
		             .tooltip = "Show the item in the system's file browser",
		             .keys = {accelerator(keys::RETURN, false, true)},
		             .invoke = [this] { show_in_file_browser(); },
		             .enabled = [browsing, canvasSelection] { return browsing() && canvasSelection(); },
		             .blocked = needs("Select an item to show")});
		add_command({.id = "copy_to_folder",
		             .text = "Copy &to folder...",
		             .icon = icon_index::copy_to_folder,
		             .keys = {accelerator('C', true, true)},
		             .invoke = [this] { copy_or_move_to_folder(false); },
		             .enabled = [browsing, canvasSelection] { return browsing() && canvasSelection(); },
		             .blocked = needs("Select the items to copy")});
		add_command({.id = "move_to_folder",
		             .text = "&Move to folder...",
		             .icon = icon_index::move_to_folder,
		             .keys = {accelerator('X', true, true)},
		             .invoke = [this] { copy_or_move_to_folder(true); },
		             .enabled = [browsing, canvasSelection] { return browsing() && canvasSelection(); },
		             .blocked = needs("Select the items to move")});
		add_command({.id = "exit",
		             .text = "E&xit",
		             .icon = icon_index::exit,
		             .tooltip = "Close ImageWalker",
		             .invoke = [this] { request_exit(); }});

		// Edit
		add_command({.id = "undo",
		             .text = "&Undo",
		             .icon = icon_index::undo,
		             .tooltip = "Undo the current photo draft or the last completed file task",
		             .keys = {accelerator('Z', true)},
		             .invoke = [this] { undo_last_action(); },
		             .enabled = [this] { return can_undo_last_action(); },
		             .blocked = [] { return std::string("There is nothing to undo"); }});
		add_command({.id = "copy",
		             .text = "&Copy",
		             .icon = icon_index::copy,
		             .keys = {accelerator('C', true)},
		             .invoke = [this] { copy_selected(false); },
		             .enabled = [browsing, canvasSelection] { return browsing() && canvasSelection(); },
		             .blocked = needs("Select the items to copy")});
		add_command({.id = "cut",
		             .text = "Cu&t",
		             .icon = icon_index::cut,
		             .keys = {accelerator('X', true)},
		             .invoke = [this] { copy_selected(true); },
		             .enabled = [browsing, canvasSelection] { return browsing() && canvasSelection(); },
		             .blocked = needs("Select the items to cut")});
		add_command({.id = "paste",
		             .text = "&Paste",
		             .icon = icon_index::paste,
		             .keys = {accelerator('V', true)},
		             .invoke = [this] { paste_files(); },
		             .enabled = [this]
		{
			const auto context = build_command_context();
			return !task_ && context.hasFolder && (context.clipboardHasFiles || context.clipboardHasImage);
		},
		             .blocked = [this]
		{
			return task_            ? std::string("Close the task to paste into the folder")
			       : folder_.empty() ? std::string("Open a folder to paste into")
			                         : std::string("Copy files or a picture first");
		}});
		add_command({.id = "select_all",
		             .text = "Select &all",
		             .icon = icon_index::select_all,
		             .keys = {accelerator('A', true)},
		             .invoke = [this]
		{
			canvas_.select_all();
			update_selection_status();
		},
		             .enabled = [this]
		{
			const auto context = build_command_context();
			return !task_ && context.focus == FocusTarget::canvas && context.hasFolder && !context.fullscreen;
		},
		             .blocked = needs("There is nothing to select here")});
		add_command({.id = "rename",
		             .text = "&Rename...",
		             .icon = icon_index::rename,
		             .keys = {accelerator(keys::F2)},
		             .invoke = [this] { rename_selected(); },
		             .enabled = [browsing, canvasOneSelection] { return browsing() && canvasOneSelection(); },
		             .blocked = needs("Select one item to rename")});
		add_command({.id = "delete",
		             .text = "&Delete",
		             .icon = icon_index::del,
		             .keys = {accelerator(keys::DEL)},
		             .invoke = [this] { delete_selected(); },
		             .enabled = [browsing, canvasSelection] { return browsing() && canvasSelection(); },
		             .blocked = needs("Select the items to delete")});

		// View
		const auto zoomBlocked = [this]
		{
			return task_ ? std::string("Close the task to zoom") : std::string("Show a photo to zoom it");
		};
		add_command({.id = "back",
		             .text = "&Back",
		             .icon = icon_index::back,
		             .tooltip = "Back",
		             .keys = {accelerator(keys::LEFT, false, false, true)},
		             .invoke = [this] { navigate_history(-1); },
		             .enabled = [this] { return !task_ && history_.can_go_back(); },
		             .blocked = [this]
		{
			return task_ ? std::string("Close the task first") : std::string("There is no folder to go back to");
		}});
		add_command({.id = "forward",
		             .text = "&Forward",
		             .icon = icon_index::forward,
		             .tooltip = "Forward",
		             .keys = {accelerator(keys::RIGHT, false, false, true)},
		             .invoke = [this] { navigate_history(1); },
		             .enabled = [this] { return !task_ && history_.can_go_forward(); },
		             .blocked = [this]
		{
			return task_ ? std::string("Close the task first") : std::string("There is no folder to go forward to");
		}});
		add_command({.id = "parent",
		             .text = "&Parent folder",
		             .icon = icon_index::parent,
		             .tooltip = "Parent folder",
		             .keys = {accelerator(keys::UP, false, false, true)},
		             .invoke = [this]
		{
			const auto path = folder_.parent_path();
			if (!path.empty() && path != folder_ && !open_folder(path))
				show_error(L"The parent folder could not be opened.", appTitle, frame_);
		},
		             .enabled = [this] { return !task_ && !folder_.empty() && folder_.has_relative_path(); },
		             .blocked = [this]
		{
			return task_ ? std::string("Close the task first") : std::string("This folder has no parent");
		}});
		add_command({.id = "refresh",
		             .text = "&Refresh",
		             .icon = icon_index::refresh,
		             .tooltip = "Refresh",
		             .keys = {accelerator(keys::F5)},
		             .invoke = [this]
		{
			if (open_folder(folder_, false)) canvas_.invalidate_all_files();
			if (folderPane_) folderPane_->refresh();
		},
		             .enabled = [this] { return !task_ && !folder_.empty(); },
		             .blocked = [this]
		{
			return task_ ? std::string("Close the task first") : std::string("Open a folder first");
		}});
		add_command({.id = "fullscreen",
		             .text = "&Full screen",
		             .icon = icon_index::fullscreen,
		             .keys = {accelerator(keys::F11), accelerator(keys::SPACE, true, true)},
		             .invoke = [this] { set_fullscreen(!fullscreen_); },
		             .enabled = browsing,
		             .checked = [this] { return fullscreen_; },
		             .blocked = closeTask});
		add_command({.id = "play",
		             .text = "Pla&y",
		             .icon = icon_index::play,
		             .tooltip = "Play or pause the video or sound",
		             .keys = {accelerator(keys::SPACE)},
		             .invoke = [this] { canvas_.play_pause(); },
		             .enabled = [this] { return !task_ && (canvas_.can_play_media() || canvas_.slideshow()); },
		             .name = [this] { return std::string(canvas_.media_playing() ? "Pa&use" : "Pla&y"); },
		             .blocked = needs("Select a video or a sound to play")});
		add_command({.id = "slideshow",
		             .text = "&Slideshow",
		             .icon = icon_index::slideshow,
		             .tooltip = "Show the photos, videos and sounds one after another from the one selected",
		             .keys = {accelerator(keys::SPACE, false, true)},
		             .invoke = [this] { canvas_.set_slideshow(!canvas_.slideshow()); },
		             .enabled = [this] { return !task_ && (canvas_.slideshow() || canvas_.can_slideshow()); },
		             .checked = [this] { return canvas_.slideshow(); },
		             .blocked = needs("There are no photos, videos or sounds to show")});
		add_command({.id = "mute",
		             .text = "&Mute",
		             .icon = icon_index::mute,
		             .tooltip = "Mute or unmute the sound",
		             .keys = {accelerator(keys::F7)},
		             .invoke = [this] { canvas_.toggle_mute(); },
		             .enabled = [this] { return !task_ && canvas_.can_play_media(); },
		             .checked = [this] { return canvas_.muted(); },
		             .blocked = needs("Select a video or a sound to hear")});
		// Diffractor's Playback menu: how loud - past full volume, or muted - whether what is selected plays by itself,
		// whether the next item follows what ends, whether a file resumes, and what repeats.
		const auto volumeCommand = [this](std::string id, std::string text, const icon_index icon, const int volume)
		{
			add_command({.id = std::move(id),
			             .text = std::move(text),
			             .icon = icon,
			             .invoke = [this, volume]
			{
				change_playback([volume](media::PlaybackOptions& options)
				{
					options.volume = volume;
					options.muted = false;
				});
			},
			             .checked = [this, volume]
			{ return !canvas_.playback().muted && canvas_.playback().volume == volume; }});
		};
		volumeCommand("playback_volume200", "Volume 200%", icon_index::volume, 200);
		volumeCommand("playback_volume100", "Volume 100%", icon_index::volume, 100);
		volumeCommand("playback_volume75", "Volume 75%", icon_index::volume, 75);
		volumeCommand("playback_volume50", "Volume 50%", icon_index::volume_low, 50);
		volumeCommand("playback_volume25", "Volume 25%", icon_index::volume_lowest, 25);
		add_command({.id = "playback_volume0",
		             .text = "Mute",
		             .icon = icon_index::mute,
		             .invoke = [this]
		{ change_playback([](media::PlaybackOptions& options) { options.muted = true; }); },
		             .checked = [this] { return canvas_.playback().muted; }});
		const auto playbackChoice = [this](std::string id, std::string text, const icon_index icon,
		                                   bool media::PlaybackOptions::* choice, std::string tooltip,
		                                   std::vector<::platform::keyboard_accelerator_t> shortcut)
		{
			add_command({.id = std::move(id),
			             .text = std::move(text),
			             .icon = icon,
			             .tooltip = std::move(tooltip),
			             .keys = std::move(shortcut),
			             .invoke = [this, choice]
			{ change_playback([choice](media::PlaybackOptions& options) { options.*choice = !(options.*choice); }); },
			             .checked = [this, choice] { return canvas_.playback().*choice; }});
		};
		playbackChoice("playback_auto_play", "Autoplay selected media", icon_index::play,
		               &media::PlaybackOptions::autoPlay, {}, {accelerator(keys::F7, true)});
		playbackChoice("playback_auto_advance", "Continue with the next item", icon_index::next_item,
		               &media::PlaybackOptions::autoAdvance,
		               "When an item finishes, continue with the next photo, video or audio item", {});
		playbackChoice("playback_last_played_pos", "Resume playing media from last position", icon_index::none,
		               &media::PlaybackOptions::resume, {}, {});
		const auto repeatCommand = [this](std::string id, std::string text, const icon_index icon,
		                                  const media::Repeat repeat)
		{
			add_command({.id = std::move(id),
			             .text = std::move(text),
			             .icon = icon,
			             .invoke = [this, repeat]
			{ change_playback([repeat](media::PlaybackOptions& options) { options.repeat = repeat; }); },
			             .checked = [this, repeat] { return canvas_.playback().repeat == repeat; }});
		};
		repeatCommand("playback_repeat_all", "Repeat play all media items", icon_index::repeat_all, media::Repeat::all);
		repeatCommand("playback_repeat_one", "Repeat play one item", icon_index::repeat_one, media::Repeat::one);
		repeatCommand("playback_repeat_none", "Don't repeat", icon_index::repeat_none, media::Repeat::none);
		add_command({.id = "playback_menu",
		             .text = "Playback Options",
		             .icon = icon_index::media_options,
		             .menu = [this] { return playback_menu(); }});
		add_command({.id = "fit",
		             .text = "&Fit image",
		             .icon = icon_index::fit,
		             .tooltip = "Fit the image to the window",
		             .invoke = [this]
		{
			canvas_.set_fit(true);
			refresh_commands();
		},
		             .enabled = [this] { return !task_ && canvas_.can_zoom(); },
		             .checked = [this] { return canvas_.fit(); },
		             .blocked = zoomBlocked});
		add_command({.id = "zoom_in",
		             .text = "Zoom &in",
		             .icon = icon_index::zoom_in,
		             .keys = {accelerator(keys::ADD, true)},
		             .invoke = [this]
		{
			canvas_.zoom(1.25);
			refresh_commands();
		},
		             .enabled = [this] { return !task_ && canvas_.can_zoom(); },
		             .blocked = zoomBlocked});
		add_command({.id = "zoom_out",
		             .text = "Zoom &out",
		             .icon = icon_index::zoom_out,
		             .keys = {accelerator(keys::SUBTRACT, true)},
		             .invoke = [this]
		{
			canvas_.zoom(0.8);
			refresh_commands();
		},
		             .enabled = [this] { return !task_ && canvas_.can_zoom(); },
		             .blocked = zoomBlocked});
		// The zoom as it is now, between Zoom out and Zoom in: pressed, it fits the picture, or shows it at its size.
		add_command({.id = "zoom_level",
		             .text = "100%",
		             .tooltip = "Fit the picture, or show it at its actual size",
		             .keys = {accelerator('0', true)},
		             .invoke = [this]
		{
			if (canvas_.fit()) canvas_.zoom_to_actual_size();
			else canvas_.set_fit(true);
			refresh_commands();
		},
		             .enabled = [this] { return !task_ && canvas_.can_zoom(); },
		             .name = [this] { return std::format("{}%", canvas_.can_zoom() ? canvas_.zoom_percent() : 100); },
		             .blocked = zoomBlocked});
		add_command({.id = "folder_tree",
		             .text = "Folder &tree",
		             .icon = icon_index::folder_tree,
		             .tooltip = "Show the folder tree",
		             .keys = {accelerator(keys::F4, false, true)},
		             .invoke = [this]
		{
			showTree_ = !showTree_;
			update_visibility();
			configure_mode_bar();
		},
		             .enabled = browsing,
		             .checked = [this] { return showTree_; },
		             .blocked = closeTask});
		add_command({.id = "mode_bar",
		             .text = "&Side bar",
		             .icon = icon_index::mode_bar,
		             .tooltip = "Show the side bar of modes and places",
		             .invoke = [this]
		{
			showModeBar_ = !showModeBar_;
			update_visibility();
		},
		             .checked = [this] { return showModeBar_; }});
		// Diffractor's two ways of listing a group of items, chosen for each kind: thumbnails, or details under column
		// headings. These choose for every group at once - K turns them all, Shift+K the focused item's group - and
		// each group's own button turns it alone.
		add_command({.id = "view_details",
		             .text = "&Details",
		             .icon = icon_index::details,
		             .tooltip = "Details",
		             .keys = {accelerator('K'), accelerator('K', false, true)},
		             .invoke = [this] { toggle_details(::platform::current_key_state().shift); },
		             .enabled = browsing,
		             .checked = [this] { return detailKinds_ == allDetailKinds; },
		             .blocked = closeTask});
		add_command({.id = "view_thumbnails",
		             .text = "&Thumbnails",
		             .icon = icon_index::thumbnails,
		             .tooltip = "Thumbnails",
		             .invoke = [this] { set_detail_kinds(0); },
		             .enabled = browsing,
		             .checked = [this] { return detailKinds_ == 0; },
		             .blocked = closeTask});
		// Diffractor's second screen: the selection full screen on another monitor, while this window keeps its
		// panel and properties beside it. Offered only where there is another monitor.
		add_command({.id = "other_screen",
		             .text = "Show on &another screen",
		             .icon = icon_index::other_screen,
		             .tooltip = "Show the selection full screen on another screen",
		             .invoke = [this]
		{
			showOtherScreen_ = !showOtherScreen_;
			update_other_screen();
			refresh_commands();
		},
		             .checked = [this] { return showOtherScreen_; },
		             // Its arrow points at the screen the selection shows on, or would.
		             .iconOf = [this]
		{ return otherScreenLeft_ ? ::ui::mirrored(icon_index::other_screen) : icon_index::other_screen; },
		             .visible = [] { return ::platform::monitors().size() > 1; }});
		add_command({.id = "fullscreen_properties",
		             .text = "Full screen file &properties",
		             .icon = icon_index::info,
		             .invoke = [this]
		{
			canvas_.set_file_properties_visible(!canvas_.file_properties_visible());
			refresh_commands();
		},
		             .checked = [this] { return canvas_.file_properties_visible(); }});
		add_command({.id = "fullscreen_thumbnails",
		             .text = "Full screen &filmstrip",
		             .icon = icon_index::filmstrip,
		             .invoke = [this]
		{
			canvas_.set_thumbnail_selector_visible(!canvas_.thumbnail_selector_visible());
			refresh_commands();
		},
		             .checked = [this] { return canvas_.thumbnail_selector_visible(); }});
		add_command({.id = "photos_only",
		             .text = "Show &photos only",
		             .icon = icon_index::filter,
		             .tooltip = "Show photos only",
		             .invoke = [this]
		{
			collection_.set_photos_only(!collection_.photos_only());
			apply_collection_view();
		},
		             .enabled = browsing,
		             .checked = [this] { return collection_.photos_only(); },
		             .label = [this] { return std::format("{} photos", collection_.photo_count()); },
		             .blocked = closeTask});
		sortCommand("sort_name", "&Name", files::SortField::name);
		sortCommand("sort_modified", "Date &modified", files::SortField::modified);
		sortCommand("sort_type", "&Type", files::SortField::type);
		sortCommand("sort_size", "&Size", files::SortField::size);
		sortCommand("sort_dimensions", "&Dimensions", files::SortField::dimensions);
		sortCommand("sort_duration", "Duration", files::SortField::duration);
		add_command({.id = "sort",
		             .text = "&Sort by",
		             .icon = icon_index::sort,
		             .tooltip = "Sort the items",
		             .enabled = browsing,
		             .label = [this]
		{
			switch (collection_.sort_field())
			{
			case files::SortField::name: return std::string("By name");
			case files::SortField::modified: return std::string("By date");
			case files::SortField::type: return std::string("By type");
			case files::SortField::size: return std::string("By size");
			case files::SortField::duration: return std::string("By duration");
			default: return std::string("By dimensions");
			}
		},
		             .menu = [this]
		{
			return rows({"sort_name", "sort_modified", "sort_type", "sort_size", "sort_dimensions", "sort_duration"});
		}});
		thumbnailCommand("thumbnail_small", "&Small (64 px)", 64);
		thumbnailCommand("thumbnail_medium", "&Medium (128 px)", 128);
		thumbnailCommand("thumbnail_large", "&Large (256 px)", 256);
		appearanceCommand("appearance_system", "&System", icon_index::theme_system, theme::Appearance::system);
		appearanceCommand("appearance_light", "&Light", icon_index::theme_light, theme::Appearance::light);
		appearanceCommand("appearance_dark", "&Dark", icon_index::theme_dark, theme::Appearance::dark);
		add_command({.id = "options",
		             .text = "&Options...",
		             .icon = icon_index::settings,
		             .tooltip = "Options",
		             .keys = {accelerator(keys::F6)},
		             .invoke = [this] { show_options(); }});

		// Tools
		add_command({.id = "edit",
		             .text = "&Edit image",
		             .icon = icon_index::edit,
		             .tooltip = "Edit the photo, video or audio file",
		             .keys = {accelerator('E')},
		             .invoke = [this] { open_edit_task(); },
		             .enabled = [this] { return !task_active() && !editable_item().empty(); },
		             .blocked = needs("Select a photo, video or audio file to edit")});
		add_command({.id = "convert",
		             .text = "&Convert or resize...",
		             .icon = icon_index::convert,
		             .keys = {accelerator(keys::F8, true)},
		             .invoke = [this] { open_convert_task(); },
		             .enabled = [this] { return !task_active() && has_photo_selection(); },
		             .blocked = needs("Select photos to convert")});
		add_command({.id = "batch_rename",
		             .text = "&Batch rename...",
		             .icon = icon_index::rename,
		             .keys = {accelerator('R', true, true)},
		             .invoke = [this] { open_rename_task(); },
		             .enabled = [this] { return !task_active() && canvas_.selection_count() > 0; },
		             .blocked = needs("Select the items to rename")});

		// Help
		add_command({.id = "help",
		             .text = "&User guide",
		             .icon = icon_index::guide,
		             .keys = {accelerator(keys::F1)},
		             .invoke = [this] { help::show(frame_); }});
		add_command({.id = "tool_configuration",
		             .text = "&Tool configuration...",
		             .icon = icon_index::tools,
		             .invoke = [this] { show_tool_configuration(); }});
		add_command({.id = "about",
		             .text = "&About ImageWalker",
		             .icon = icon_index::info,
		             .invoke = [this] { show_about(); }});

		// Alt+F opens the main menu from the same button as a click.
		add_command({.id = "menu",
		             .text = "Settings and more",
		             .icon = icon_index::more,
		             .tooltip = "Settings and more",
		             .keys = {accelerator('F', false, false, true)},
		             .invoke = [this] { show_main_menu(); },
		             .menu = [this] { return main_menu(); }});
		add_command({.id = "task_close",
		             .text = "Close task",
		             .icon = icon_index::close,
		             .tooltip = "Close the task and return to browsing",
		             .barText = "Close task",
		             .invoke = [this] { close_task(); },
		             .visible = [this] { return task_ != nullptr; }});
	}

	// Chrome's menu and Diffractor's: what opens things first, then rows of buttons for editing and zooming with what
	// plays beside them, the tools, and the settings, help and exit last, each group apart. Organize holds what is
	// done to the files themselves, as Explorer's menu of that name does. Each row is brought up to date as it is
	// listed.
	std::vector<::ui::command_ptr> MainWindow::main_menu()
	{
		const auto commands = [this](const std::initializer_list<std::string_view> ids)
		{
			std::vector<::ui::command_ptr> result;
			for (const auto id : ids)
				if (const auto command = find_command(id))
				{
					command->refresh();
					if (command->command()->visible) result.push_back(command->command());
				}
			return result;
		};
		std::vector<::ui::command_ptr> result = rows({"open_folder", "open_file", ""});
		result.push_back(button_row("Edit", commands({"cut", "copy", "paste"})));
		result.push_back(nullptr);
		result.push_back(button_row("Zoom", commands({"zoom_out", "zoom_level", "zoom_in", "fullscreen"})));
		const auto tools = rows({"play", "slideshow", "mute", "", "edit", "convert", "batch_rename"});
		result.insert(result.end(), tools.begin(), tools.end());
		result.push_back(submenu("O&rganize", [this]
		{
			return rows({"open_with", "show_in_folder", "", "copy_to_folder", "move_to_folder", "rename", "delete", "",
			             "select_all", "undo"});
		}, icon_index::move_to_folder));
		result.push_back(nullptr);
		result.push_back(submenu("&Settings", [this]
		{
			std::vector<::ui::command_ptr> settings{menu_heading("Theme")};
			const auto themes = rows({"appearance_system", "appearance_light", "appearance_dark", ""});
			settings.insert(settings.end(), themes.begin(), themes.end());
			settings.push_back(menu_heading("Layout"));
			const auto layout = rows(
				{"folder_tree", "mode_bar", "fullscreen_properties", "fullscreen_thumbnails", "", "options"});
			settings.insert(settings.end(), layout.begin(), layout.end());
			return settings;
		}, icon_index::settings));
		result.push_back(
			submenu("&Help", [this] { return rows({"help", "tool_configuration", "", "about"}); }, icon_index::help));
		const auto exit = rows({"", "exit"});
		result.insert(result.end(), exit.begin(), exit.end());
		return result;
	}

	void MainWindow::show_main_menu()
	{
		if (!frame_) return;
		// From "...", as a press on it drops it down; with the bars hidden - full screen, a zoomed picture - at the
		// window's top right.
		if (const auto command = find_command("menu");
		    command && mainMenuBar_ && mainMenuBar_->is_visible() && mainMenuBar_->open_menu(command->command()))
			return;
		frame_->track_menu(core::recti(frame_->client_to_screen({extent_.cx, 0}), core::sizei{}), main_menu());
	}

	void MainWindow::create_bars()
	{
		const auto commands = [this](const std::initializer_list<std::string_view> ids)
		{
			std::vector<::ui::command_ptr> result;
			for (const auto id : ids)
			{
				if (id.empty())
				{
					result.push_back(nullptr);
					continue;
				}
				if (const auto command = find_command(id)) result.push_back(command->command());
			}
			return result;
		};
		// The history is before the address, Open folder and the main menu after it.
		::ui::toolbar_styles navigation;
		navigation.button_extent = {30, 40};
		navigateBar_ = ::ui::make_toolbar(navigation, commands({"back", "forward", "parent", "refresh"}));
		backBar_ = ::ui::make_toolbar(navigation, commands({"back"}));
		menuBar_ = ::ui::make_toolbar(navigation, commands({"open_folder"}));
		::ui::toolbar_styles caption;
		caption.button_extent = {40, 40};
		captionCommands_ = ::ui::make_caption_commands(frame_, [weak = weak_from_this()]
		{
			if (const auto self = weak.lock()) self->request_exit();
		});
		mainMenuBar_ = ::ui::make_toolbar(caption, commands({"menu"}));
		captionBar_ = ::ui::make_toolbar(caption, captionCommands_);
		const ::ui::toolbar_styles bar;
		taskCloseBar_ = ::ui::make_toolbar(bar, commands({"task_close"}));
		statusLeadBar_ =
			::ui::make_toolbar(bar, commands({"other_screen", "options", "playback_menu", "open_with_menu"}));
		viewBar_ = ::ui::make_toolbar(bar, commands({"zoom_out", "fit", "zoom_in", "", "photos_only", "sort", "",
		                                             "view_details", "view_thumbnails"}));
		sizeSlider_ = ::ui::slider(thumbnailSize_, 64, 256, [this](const int position, const bool tracking)
		{
			if (!tracking || std::abs(position - thumbnailSize_) >= 8) set_thumbnail_size(position);
		});

		::ui::edit_styles address;
		address.rounded_corners = true;
		address.select_all_on_focus = true;
		address.file_system_auto_complete = true;
		address.capture_key_down = [this](const char32_t key, const ::platform::key_state keys)
		{
			if (keys.alt || (key != ::platform::keys::RETURN && key != ::platform::keys::ESCAPE)) return false;
			// After the key is handled: the edit leaves the bar.
			::platform::run_ui([weak = weak_from_this(), navigate = key == ::platform::keys::RETURN]
			{
				if (const auto self = weak.lock()) self->finish_address_edit(navigate);
			});
			return true;
		};
		addressEdit_ = ::ui::text_input({}, {}, address);
		const auto weak = weak_from_this();
		breadcrumbs_ = std::make_shared<Breadcrumbs>(Breadcrumbs::Events{[weak](const std::filesystem::path& path)
		{
			if (const auto self = weak.lock()) self->open_folder(path);
		}, [weak]
		{
			if (const auto self = weak.lock()) self->edit_address();
		}, [](const std::filesystem::path& folder) { return folders::list_subfolders(folder, work::exit_token()); }});

		::ui::title_bar_parts parts;
		parts.leading = navigateBar_;
		parts.leading_compact = backBar_;
		parts.trailing = menuBar_;
		parts.menu = mainMenuBar_;
		parts.caption = captionBar_;
		titleBar_ = std::make_shared<::ui::title_bar>(parts);
		titleBar_->logo(::platform::load_app_icon());
		titleBar_->address(breadcrumbs_);
		statusBar_ = std::make_shared<::ui::status_bar>();
	}

	void MainWindow::update_bars()
	{
		if (!titleBar_ || !statusBar_) return;
		if (task_)
		{
			titleBar_->name(task_->icon(), utf8(task_->title()));
			titleBar_->navigation(false, taskCloseBar_);
			statusBar_->leading({});
			statusBar_->trailing({{taskBar_}});
		}
		else
		{
			titleBar_->name(icon_index::photos, "ImageWalker");
			titleBar_->navigation(true);
			titleBar_->address(editingAddress_ ? ::ui::control_ptr(addressEdit_) : ::ui::control_ptr(breadcrumbs_));
			statusBar_->leading({{statusLeadBar_}});
			// The slider is the first to go, as the menus size thumbnails too.
			statusBar_->trailing({{viewBar_}, {sizeSlider_, 100, true}});
		}
	}

	std::vector<::ui::control_ptr> MainWindow::bar_controls() const
	{
		std::vector<::ui::control_ptr> result;
		if (titleBar_) result = titleBar_->shown();
		if (statusBar_) result.insert(result.end(), statusBar_->shown().begin(), statusBar_->shown().end());
		return result;
	}

	bool MainWindow::refresh_states()
	{
		// What a bar shows changing its width - a label, a button coming or going - lays the bars out again.
		bool resized = false;
		const auto refresh = [&resized](const CommandPtr& command)
		{
			const auto& shown = *command->command();
			const auto label = shown.toolbar_text;
			const bool visible = shown.visible;
			command->refresh();
			resized |= label != shown.toolbar_text || visible != shown.visible;
		};
		for (const auto& command : commands_) refresh(command);
		for (const auto& command : taskCommands_) refresh(command);
		return resized;
	}

	void MainWindow::refresh_commands()
	{
		const bool resized = refresh_states();
		for (const auto& bar : {navigateBar_, backBar_, menuBar_, mainMenuBar_, captionBar_, taskCloseBar_,
		                        statusLeadBar_, viewBar_, taskBar_})
			if (bar) bar->update_button_state(resized, resized);
		show_status();
		if (resized) relayout();
		else if (frame_) frame_->invalidate();
	}

	void MainWindow::show_status()
	{
		if (!statusBar_) return;
		statusBar_->text(utf8(task_ ? task_->status_line() : statusText_));
		statusBar_->progress(scanning_                 ? std::optional(-1.0)
		                     : progressPercent_ < 100 ? std::optional(progressPercent_ / 100.0)
		                                              : std::nullopt);
		if (frame_) frame_->invalidate(statusBar_->bounds);
	}

	void MainWindow::relayout()
	{
		if (!frame_) return;
		frame_->layout();
		frame_->invalidate();
	}

	int MainWindow::scale_metric(const int value) const
	{
		return ui::scale_metric(value, dpi_);
	}

	void MainWindow::open_startup_folder(const std::filesystem::path& initialPath)
	{
		if (!initialPath.empty())
		{
			std::error_code error;
			const auto absolute = std::filesystem::absolute(initialPath, error);
			if (!error && open_folder(absolute)) return;
			if (!error && std::filesystem::is_regular_file(files::native_path(absolute), error) &&
			    open_folder(absolute.parent_path(), true, true, absolute))
				return;
			diagnostics::write(L"Could not open the requested startup path.\n");
		}
		if (!lastFolder_.empty() && open_folder(lastFolder_))
		{
			rememberedScan_ = folderScanGeneration_.load();
			return;
		}
		if (!open_pictures_folder())
			diagnostics::write(L"Could not open the Pictures, Desktop or current folder at startup.\n");
	}

	bool MainWindow::open_pictures_folder()
	{
		for (const auto folder : {::platform::known_folder::pictures, ::platform::known_folder::desktop})
			if (const auto path = paths::known_folder(folder); !path.empty() && open_folder(path)) return true;
		std::error_code error;
		const auto current = std::filesystem::current_path(error);
		return !error && open_folder(current);
	}

	bool MainWindow::escape_active_view()
	{
		if (editingAddress_)
		{
			finish_address_edit(false);
			return true;
		}
		const auto task = task_;
		if (!task) return false;
		task->escape();
		return true;
	}

	bool MainWindow::control_takes_key(const char32_t key, const ::platform::key_state keys) const
	{
		namespace k = ::platform::keys;
		if (keys.control || keys.alt) return false;
		for (const auto& pane : {::ui::frame_ptr(frame_), canvas_.frame()})
		{
			if (!pane || !pane->has_focus()) continue;
			const auto control = pane->focused_control();
			if (!control || control->traits.typing) continue;
			if (key == k::RETURN)
				return control->traits.push_button || std::dynamic_pointer_cast<::ui::toolbar>(control);
			return key == k::SPACE || key == k::LEFT || key == k::RIGHT || key == k::UP || key == k::DOWN ||
			       key == k::HOME || key == k::END || key == k::PRIOR || key == k::NEXT;
		}
		return false;
	}

	bool MainWindow::key(const char32_t key, const ::platform::key_state keys)
	{
		namespace k = ::platform::keys;
		const bool plain = !keys.control && !keys.alt && !keys.shift;
		// Escape unwinds what was turned on last: the address being typed, a task, a press under way, the slideshow,
		// a zoom, full screen, and last what plays.
		if (key == k::ESCAPE && plain) return escape_active_view() || (!task_ && canvas_.back_out());
		if (keys.alt && !keys.control && key == k::F4) return false;
		if (keys.control && !keys.shift && !keys.alt && key == k::F4)
		{
			if (!escape_active_view() && !canvas_.back_out()) request_exit();
			return true;
		}
		// A Commodore 64 running in the canvas takes the keys it has ahead of the window's own, Space and Backspace
		// among them, as Diffractor gives it them.
		if (!task_ && canvas_.machine_key(key, keys)) return true;
		if (!task_ && plain && key == k::BACK)
		{
			navigate_history(-1);
			return true;
		}
		// The keys the task view uses for itself are its own before the window's accelerators.
		if (task_ && !keys.control && !keys.alt) return false;
		// A focused control keeps its own keys, and the canvas the Space that ends a held zoom.
		if (control_takes_key(key, keys) || canvas_.claims_key(key, keys)) return false;
		if (!task_ && plain && key == k::RETURN && build_command_context().focus == FocusTarget::canvas) return enter();
		refresh_states();
		return keyCommands_.key(key, keys);
	}

	bool MainWindow::enter()
	{
		if (task_) return false;
		auto action = display::enter_action(canvas_.selected_kinds(), fullscreen_);
		if (action == display::Enter::selectNext)
		{
			canvas_.select_next();
			action = display::enter_action(canvas_.selected_kinds(), fullscreen_);
			// The folder Enter reached is selected, not opened.
			if (action == display::Enter::openFolder || action == display::Enter::selectNext) return true;
		}
		const auto selected = canvas_.selected_paths();
		switch (action)
		{
		case display::Enter::openFolder:
			if (!selected.empty()) open_folder(selected.front());
			return true;
		case display::Enter::fullscreen: set_fullscreen(true); return true;
		case display::Enter::nextItem: canvas_.select_next(); return true;
		case display::Enter::openWithSystem:
			for (const auto& path : selected)
				if (!::platform::open(desktop::file_path(path)))
				{
					show_error(L"No application could open " + path.filename().wstring() + L".", appTitle, frame_);
					break;
				}
			return true;
		default: return false;
		}
	}

	void MainWindow::show_in_file_browser()
	{
		const auto selected = canvas_.selected_paths();
		const auto path = !selected.empty() ? selected.front() : canvas_.path();
		if (path.empty()) return;
		std::error_code error;
		if (std::filesystem::is_directory(files::native_path(path), error))
			::platform::show_in_file_browser(desktop::folder_path(path));
		else ::platform::show_in_file_browser(desktop::file_path(path));
	}

	bool MainWindow::open_folder(const std::filesystem::path& path, const bool addHistory, const bool synchronizeTree,
	                             const std::filesystem::path& initialItem)
	{
		if (path.empty()) return false;
		// NOLINTNEXTLINE(performance-unnecessary-copy-initialization): path may alias state that close_task() changes.
		const auto requested = path;
		if (task_ && (addHistory || !paths::equal(requested, folder_)) && !close_task()) return false;
		std::error_code error;
		if (!std::filesystem::is_directory(files::native_path(requested), error)) return false;
		auto resolvedPath = std::filesystem::absolute(requested, error).lexically_normal();
		if (error) resolvedPath = requested.lexically_normal();
		const bool preserveView = !addHistory && paths::equal(folder_, resolvedPath);
		folder_ = std::move(resolvedPath);
		if (editingAddress_) finish_address_edit(false);
		if (breadcrumbs_) breadcrumbs_->folder(folder_);
		update_mode_bar();
		if (folderPane_ && synchronizeTree) folderPane_->reveal(folder_);
		if (!preserveView)
		{
			files_.clear();
			collection_.clear();
			canvas_.clear_preview();
			canvas_.set_files({});
		}
		collection_.begin_load();
		if (addHistory) history_.visit(folder_);
		if (!task_)
		{
			statusText_ = L"Scanning folder...";
			scanning_ = true;
		}
		update_title();
		update_status_surface();

		const auto weak = weak_from_this();
		const auto generation = ++folderScanGeneration_;
		rememberedScan_ = 0;
		work::queue(work::Queue::folder, [this, weak, generation, folder = folder_, initialItem]
		{
			// The progress callback doubles as the cancellation check for a superseded scan.
			std::stop_source cancellation;
			std::error_code scanError;
			auto items = files::scan_folder_items(folder, cancellation.get_token(),
			                                      [this, weak, generation, &cancellation](const size_t entries,
			                                                                              const size_t images)
			{
				if (generation != folderScanGeneration_)
				{
					cancellation.request_stop();
					return;
				}
				::platform::run_ui([weak, generation, entries, images]
				{
					if (const auto self = weak.lock()) self->report_scan_progress(generation, entries, images);
				});
			},
			                                      &scanError);
			if (cancellation.stop_requested()) return;
			::platform::run_ui([weak, generation, folder, scanError, initialItem, items = std::move(items)]() mutable
			{
				if (const auto self = weak.lock())
					self->finish_folder_scan(generation, folder, std::move(items), scanError, initialItem);
			});
		});
		return true;
	}

	void MainWindow::report_scan_progress(const std::uint64_t generation, const size_t entries, const size_t images)
	{
		if (generation != folderScanGeneration_ || task_) return;
		statusText_ = std::format(L"Scanning folder: {} entries, {} images", entries, images);
		update_status_surface();
	}

	void MainWindow::finish_folder_scan(const std::uint64_t generation, const std::filesystem::path& folder,
	                                    std::vector<files::FolderItem> items, const std::error_code error,
	                                    const std::filesystem::path& initialItem)
	{
		if (generation != folderScanGeneration_ || !paths::equal(folder, folder_)) return;
		scanning_ = false;
		if (error)
		{
			if (rememberedScan_ == generation)
			{
				rememberedScan_ = 0;
				history_ = {};
				diagnostics::write(L"Could not read the last folder; trying Pictures.\n");
				if (open_pictures_folder()) return;
			}
			collection_.fail_load(error);
			progressPercent_ = 100;
			update_selection_status();
			return;
		}
		rememberedScan_ = 0;
		lastFolder_ = folder;
		collection_.set_items(std::move(items));
		apply_collection_view();
		if (!initialItem.empty())
		{
			const auto found = std::ranges::find_if(files_, [&initialItem](const auto& file)
			{ return paths::equal(file, initialItem); });
			if (found != files_.end())
			{
				canvas_.select_index(static_cast<int>(found - files_.begin()), false, false);
				open_image(initialItem);
			}
			else if (std::ranges::any_of(collection_.items(), [&initialItem](const files::FolderItem& item)
			         { return media::is_media(item.kind) && paths::equal(item.path, initialItem); }))
				open_image(initialItem);
			else
			{
				statusText_ = L"The requested file is not in this view. Check the current filters.";
				update_status_surface();
			}
		}
		probe_dimensions();
	}

	void MainWindow::open_image(const std::filesystem::path& path)
	{
		if (media::is_media(files::classify(path)))
		{
			canvas_.play_media(path);
			return;
		}
		canvas_.load(path);
		refresh_commands();
	}

	void MainWindow::activate_item(const std::filesystem::path& path)
	{
		const auto& items = collection_.items();
		const auto item = std::ranges::find(items, path, &files::FolderItem::path);
		if (item != items.end() && item->kind == files::ItemKind::folder) open_folder(path);
		else open_image(path);
	}

	void MainWindow::apply_collection_view()
	{
		const auto& visibleItems = collection_.visible_items();
		files_.clear();
		files_.reserve(visibleItems.size());
		for (const auto& item : visibleItems) files_.push_back(item.path);
		canvas_.set_sort(collection_.sort_field(), collection_.sort_ascending());
		canvas_.set_items(visibleItems, collection_.items().size());
		update_selection_status();
	}

	void MainWindow::set_sort_field(const files::SortField field)
	{
		collection_.set_sort_field(field);
		apply_collection_view();
		probe_dimensions();
	}

	void MainWindow::probe_dimensions()
	{
		if (collection_.load_state() != LoadState::ready) return;
		const std::uint64_t generation = folderScanGeneration_;
		if (dimensionProbeGeneration_ == generation) return;
		dimensionProbeGeneration_ = generation;
		std::vector<std::filesystem::path> paths;
		for (const auto& item : collection_.items())
			if (item.kind == files::ItemKind::image && (item.width <= 0 || item.height <= 0)) paths.push_back(item.path);
		if (!paths.empty()) pump_dimensions(generation, std::move(paths), 0);
	}

	void MainWindow::pump_dimensions(const std::uint64_t generation, std::vector<std::filesystem::path> paths,
	                                 const size_t offset)
	{
		struct Found
		{
			size_t index{};
			int width{};
			int height{};
		};
		const auto weak = weak_from_this();
		// Small chunks on the metadata queue let a selection's properties interleave with the probe.
		work::queue(work::Queue::metadata, [weak, generation, paths = std::move(paths), offset]() mutable
		{
			constexpr size_t chunk = 16;
			const size_t end = (std::min)(offset + chunk, paths.size());
			std::vector<Found> found;
			for (size_t index = offset; index < end; ++index)
			{
				int width = 0, height = 0;
				try
				{
					if (files::read_dimensions(paths[index], width, height)) found.push_back({index, width, height});
				}
				catch (...)
				{
				}
			}
			::platform::run_ui([weak, generation, paths = std::move(paths), end, found = std::move(found)]() mutable
			{
				const auto self = weak.lock();
				if (!self || generation != self->folderScanGeneration_) return;
				for (const auto& value : found)
				{
					self->collection_.set_dimensions(paths[value.index], value.width, value.height);
					self->canvas_.set_item_dimensions(paths[value.index], value.width, value.height);
				}
				if (end < paths.size()) self->pump_dimensions(generation, std::move(paths), end);
				else if (self->collection_.sort_field() == files::SortField::dimensions)
				{
					self->collection_.resort();
					self->apply_collection_view();
				}
			});
		});
	}

	MainWindow::CommandContext MainWindow::build_command_context() const
	{
		CommandContext context;
		context.selectionCount = canvas_.selected_paths().size();
		const auto clipboard = ::platform::clipboard();
		context.clipboardHasFiles = clipboard && clipboard->has_drop_files();
		context.clipboardHasImage = clipboard && clipboard->has_bitmap();
		context.hasFolder = !folder_.empty();
		context.fullscreen = fullscreen_;
		context.taskActive = task_ != nullptr;
		// The pane that last had the keyboard: a menu or a bar's button takes it while it is open.
		context.focus = folderPane_ && folderPane_->has_focus() ? FocusTarget::tree
		                : canvas_.frame() && canvas_.frame()->has_focus() ? FocusTarget::canvas
		                                                                  : lastFocus_;
		// A task owns the surface, so nothing that acts on the Items selection may fire under it.
		if (context.taskActive) context.selectionCount = 0;
		return context;
	}

	void MainWindow::pane_focus_changed(const bool has_focus, const ::ui::frame_ptr& pane)
	{
		if (!has_focus || !pane) return;
		if (pane == canvas_.frame()) lastFocus_ = FocusTarget::canvas;
		else if (folderPane_ && pane == folderPane_->frame()) lastFocus_ = FocusTarget::tree;
	}

	void MainWindow::update_status_surface()
	{
		if (!frame_) return;
		refresh_commands();
	}

	void MainWindow::update_title()
	{
		if (!frame_) return;
		const auto name = task_ ? task_->title() : folder_.filename().wstring();
		frame_->title(utf8(name.empty() ? std::wstring(appTitle) : std::format(L"{} - {}", name, appTitle)));
	}

	void MainWindow::update_progress(const size_t complete, const size_t total)
	{
		if (informationProgressActive_) return;
		scanning_ = false;
		progressPercent_ = total ? static_cast<int>((std::min)(complete, total) * 100 / total) : 100;
		show_status();
	}

	void MainWindow::update_information_progress(const size_t complete, const size_t total)
	{
		if (task_) return;
		informationProgressActive_ = total > 0 && complete < total;
		if (!total)
		{
			update_selection_status();
			return;
		}
		progressPercent_ = static_cast<int>((std::min)(complete, total) * 100 / total);
		if (informationProgressActive_)
		{
			statusText_ = std::format(L"Reading file information: {} of {}", complete, total);
			show_status();
		}
		else update_selection_status();
	}

	void MainWindow::open_file_picker()
	{
		std::vector<core::file_path> selected;
		const std::vector<::platform::file_dialog_filter> filters{
			{"Images, video and audio",
		     "*.bmp;*.dib;*.gif;*.ico;*.jpg;*.jpeg;*.png;*.tif;*.tiff;*.wdp;*.webp;"
		     "*.avi;*.m4v;*.mkv;*.mov;*.mp4;*.mpeg;*.mpg;*.wmv;*.webm;*.mts;*.m2ts;*.asf;*.3gp;*.3g2;*.ts;"
		     "*.aac;*.flac;*.m4a;*.mp3;*.ogg;*.wav;*.wma;*.opus;*.aif;*.aiff"},
			{"All files", "*.*"}};
		if (!::platform::prompt_for_open_paths(::ui::native_window(frame_), selected, filters, false, "Open") ||
		    selected.empty())
			return;
		const auto path = ::platform::to_stream_path(selected.front());
		open_folder(path.parent_path(), true, true, path);
	}

	void MainWindow::show_about()
	{
		show_form(about_dialog());
	}

	::platform::modal_definition MainWindow::about_dialog()
	{
		// The dialog refuses duplicate field ids, so each link needs its own.
		::platform::modal_field website;
		website.id = 1;
		website.kind = ::platform::modal_field_kind::action;
		website.label = "&Visit https://imagewalker.com/";
		website.action = []
		{
			::platform::open(std::string_view("https://imagewalker.com/"));
		};
		::platform::modal_field song;
		song.id = 2;
		song.kind = ::platform::modal_field_kind::action;
		song.label = "&Theme song: \"Ordinary\" by Alex Warren";
		song.action = []
		{
			::platform::open(std::string_view("https://www.youtube.com/watch?v=u2ah9tWTkmk"));
		};
		::platform::modal_definition definition;
		definition.title = "About ImageWalker";
		definition.message = "ImageWalker 3.0 (2026)\nVersion " IW30_VERSION
		                     "\nA lightweight photo browser and editor for Windows and Linux.\n"
		                     "Copyright (C) Zac Walker";
		definition.fields.push_back(std::move(website));
		definition.fields.push_back(std::move(song));
		definition.accept = "Close";
		definition.cancel.clear();
		return definition;
	}

	void MainWindow::show_tool_configuration()
	{
		::platform::modal_definition dialog;
		dialog.title = "Tool configuration";
		dialog.message = utf8(tools_.issue_summary());
		dialog.accept = "Close";
		dialog.cancel.clear();
		show_form(std::move(dialog));
	}

	void MainWindow::navigate_history(const int direction)
	{
		const auto target = history_.go(direction);
		if (!target) return;
		// A remembered folder can disappear; drop it rather than leaving Back and Forward lying.
		if (!open_folder(*target, false))
		{
			history_.rollback();
			history_.forget(*target);
			refresh_commands();
		}
	}

	void MainWindow::set_fullscreen(const bool fullscreen)
	{
		if (fullscreen == fullscreen_) return;
		fullscreen_ = fullscreen;
		canvas_.set_fullscreen(fullscreen);
		frame_->full_screen(fullscreen);
		configure_mode_bar();
		update_visibility();
		update_other_screen();
	}

	void MainWindow::update_other_screen()
	{
		update_other_screen_side();
		// Full screen shows the picture already, on the screen the window is on.
		const bool wanted = showOtherScreen_ && frame_ && !fullscreen_ && !frame_->is_minimized();
		const auto monitor = wanted ? ::platform::other_monitor(frame_->window_bounds()) : std::nullopt;
		if (!monitor)
		{
			if (otherScreen_.shown())
			{
				canvas_.set_presentation_handler({});
				canvas_.set_subtitle_handler({});
				canvas_.set_shown_handler({});
				canvas_.set_other_shown_drag_handler({});
				canvas_.set_other_shown(std::nullopt);
				otherScreen_.set_shown_handler({});
				otherScreen_.set_close_handler({});
				otherScreen_.present(nullptr);
				otherScreen_.hide();
			}
			return;
		}
		const bool opening = !otherScreen_.shown();
		if (!otherScreen_.show(frame_, monitor->bounds)) return;
		if (opening)
		{
			canvas_.set_presentation_handler([this](::core::const_surface_ptr picture, const bool still)
			{ otherScreen_.present(std::move(picture), still); });
			canvas_.set_subtitle_handler([this](const std::wstring_view text) { otherScreen_.subtitle(text); });
			// Each frames on the photo what the other shows of it, and a drag of the window's frame moves the screen's.
			canvas_.set_shown_handler([this](const std::optional<::core::rectd> part)
			{ otherScreen_.window_shown(part); });
			otherScreen_.set_shown_handler([this](const std::optional<::core::rectd> part)
			{ canvas_.set_other_shown(part); });
			canvas_.set_other_shown_drag_handler([this](const ::core::pointd delta, const bool begin)
			{ otherScreen_.move_shown(delta, begin); });
			// Close on the screen turns it off, as the toggle does, once the press has finished with the screen.
			otherScreen_.set_close_handler([this]
			{
				::platform::run_ui([weak = weak_from_this()]
				{
					const auto self = weak.lock();
					if (!self || !self->showOtherScreen_) return;
					self->showOtherScreen_ = false;
					self->update_other_screen();
					self->refresh_commands();
				});
			});
		}
	}

	void MainWindow::update_other_screen_side()
	{
		if (!frame_) return;
		const auto bounds = frame_->window_bounds();
		const auto other = ::platform::other_monitor(bounds);
		const bool left = other && other->bounds.center().x < ::platform::monitor_work_area(bounds).center().x;
		if (left == otherScreenLeft_) return;
		otherScreenLeft_ = left;
		refresh_commands();
	}

	void MainWindow::update_visibility()
	{
		if (!frame_) return;
		refresh_commands();
		relayout();
	}

	void MainWindow::set_appearance(const theme::Appearance appearance)
	{
		::platform::settings()->write(settingsSection, "Appearance", static_cast<int>(appearance));
		theme::apply(appearance);
		appearance_changed();
	}

	void MainWindow::appearance_changed()
	{
		if (!frame_) return;
		frame_->options_changed();
		for (const auto& pane : {canvas_.frame(), folderPane_ ? folderPane_->frame() : nullptr,
		                         modeBar_ ? modeBar_->frame() : nullptr, task_ ? task_->frame() : nullptr})
			if (pane)
			{
				pane->options_changed();
				pane->invalidate();
			}
		canvas_.invalidate_all_files();
		refresh_commands();
	}

	void MainWindow::release_graphics()
	{
		if (titleBar_) titleBar_->dispatch_event({::ui::element_event_type::free_graphics_resources, {}});
		for (const auto& pane : {::ui::frame_ptr(frame_), canvas_.frame(), folderPane_ ? folderPane_->frame() : nullptr,
		                         modeBar_ ? modeBar_->frame() : nullptr, task_ ? task_->frame() : nullptr})
			if (pane) pane->reset_graphics();
	}

	void MainWindow::show_options()
	{
		::platform::modal_field appearance;
		appearance.id = dialogAppearance;
		appearance.kind = ::platform::modal_field_kind::choice;
		appearance.label = "Appearance:";
		appearance.value = static_cast<std::int64_t>(theme::choice());
		appearance.choices = {{"Follow the system", static_cast<std::int64_t>(theme::Appearance::system)},
		                      {"Light", static_cast<std::int64_t>(theme::Appearance::light)},
		                      {"Dark", static_cast<std::int64_t>(theme::Appearance::dark)}};
		::platform::modal_field format;
		format.id = dialogPasteImageFormat;
		format.kind = ::platform::modal_field_kind::choice;
		format.label = "Save pasted images as:";
		format.value = static_cast<std::int64_t>(pasteImageFormat_);
		for (const auto value : files::writable_image_formats())
			format.choices.emplace_back(utf8(files::image_save_format_name(value)), static_cast<std::int64_t>(value));

		::platform::modal_definition definition;
		definition.title = "Options";
		definition.message = "Choose how ImageWalker looks, and the file format a clipboard image is saved in when it "
		                     "is pasted into the current folder.";
		definition.fields.push_back(std::move(appearance));
		definition.fields.push_back(std::move(format));
		definition.validate = [](const std::map<uint32_t, ::platform::modal_value>& values) -> std::optional<std::string>
		{
			const auto found = values.find(dialogPasteImageFormat);
			return found != values.end() && std::get_if<std::int64_t>(&found->second)
			           ? std::nullopt
			           : std::optional<std::string>("Select an image format.");
		};
		const auto values = show_form(std::move(definition));
		if (!values) return;
		if (const auto found = values->find(dialogPasteImageFormat); found != values->end())
			if (const auto selected = std::get_if<std::int64_t>(&found->second))
				pasteImageFormat_ = static_cast<files::ImageSaveFormat>(*selected);
		if (const auto found = values->find(dialogAppearance); found != values->end())
			if (const auto selected = std::get_if<std::int64_t>(&found->second);
			    selected && *selected != static_cast<std::int64_t>(theme::choice()))
				set_appearance(static_cast<theme::Appearance>(std::clamp<std::int64_t>(*selected, 0, 2)));
		save_settings();
	}

	void MainWindow::set_detail_kinds(const std::uint32_t kinds)
	{
		detailKinds_ = kinds & allDetailKinds;
		canvas_.set_detail_kinds(detailKinds_);
		refresh_commands();
	}

	void MainWindow::toggle_details(const bool focusedGroup)
	{
		if (!focusedGroup)
		{
			set_detail_kinds(detailKinds_ == allDetailKinds ? 0 : allDetailKinds);
			return;
		}
		const auto& visible = collection_.visible_items();
		const int focus = canvas_.focused_index();
		if (focus < 0 || focus >= static_cast<int>(visible.size())) return;
		set_detail_kinds(detailKinds_ ^ (1u << static_cast<unsigned>(visible[focus].kind)));
	}

	void MainWindow::set_thumbnail_size(const int size)
	{
		const int value = std::clamp(size, 64, 256);
		if (thumbnailSize_ == value && canvas_.thumbnail_size() == value) return;
		thumbnailSize_ = value;
		canvas_.set_thumbnail_size(thumbnailSize_);
		if (sizeSlider_ && sizeSlider_->value() != value) sizeSlider_->value(value);
		refresh_commands();
	}

	void MainWindow::change_playback(const std::function<void(media::PlaybackOptions&)>& change)
	{
		auto options = canvas_.playback();
		change(options);
		canvas_.set_playback(options);
		refresh_commands();
	}

	std::vector<::ui::command_ptr> MainWindow::playback_menu()
	{
		auto result = rows({"playback_volume200", "playback_volume100", "playback_volume75", "playback_volume50",
		                    "playback_volume25", "playback_volume0", "", "playback_auto_play", "playback_auto_advance",
		                    "playback_last_played_pos", "", "playback_repeat_all", "playback_repeat_one",
		                    "playback_repeat_none"});
		const auto devices = ::platform::list_audio_playback_devices();
		if (devices.empty()) return result;
		result.push_back(nullptr);
		result.push_back(menu_heading("Audio output"));
		// The output chosen, or where none is, the one the sound last played through: the system's default.
		const auto& chosen = canvas_.playback().audioOutput;
		const auto& playing = chosen.empty() ? canvas_.audio_output_played() : chosen;
		for (const auto& device : devices)
		{
			auto row = std::make_shared<::ui::command>();
			row->text = ::ui::escape_mnemonic(device.name);
			row->checkable = true;
			row->checked = !playing.empty() && device.id == playing;
			row->invoke = [weak = weak_from_this(), id = device.id]
			{
				if (const auto self = weak.lock())
					self->change_playback([&id](media::PlaybackOptions& options) { options.audioOutput = id; });
			};
			result.push_back(std::move(row));
		}
		return result;
	}

	void MainWindow::update_selection_status()
	{
		if (task_) return;
		if (collection_.load_state() == LoadState::failed)
		{
			const auto message = collection_.load_error().message();
			statusText_ = std::format(L"Could not read {}: {}", folder_.wstring(), desktop::wide(message));
			update_status_surface();
			return;
		}
		update_mode_bar();
		const auto selected = canvas_.selected_paths().size();
		size_t images = 0;
		size_t folders = 0;
		for (const auto& item : collection_.visible_items())
		{
			if (item.kind == files::ItemKind::image) ++images;
			else if (item.kind == files::ItemKind::folder) ++folders;
		}
		const size_t otherFiles = collection_.visible_items().size() - images - folders;
		statusText_ = selected ? format::selection_count(selected, images, folders, otherFiles)
		                       : format::item_count(images, folders, otherFiles);
		update_status_surface();
	}

	void MainWindow::load_settings()
	{
		const auto store = ::platform::settings();
		const auto read = [&store](const std::string_view key, const auto fallback)
		{
			return store->get(settingsSection, key, fallback);
		};
		showTree_ = read("ShowFolderTree", true);
		folderTreeWidth_ = std::clamp(read("FolderTreeWidth", 230), 140, 1000);
		fitImage_ = read("FitImage", true);
		savedSplitterPosition_ = read("SplitterPosition", -1);
		// Each kind's choice of details, or the one view every group shared before there was a choice for each.
		const int savedDetailKinds = read("DetailKinds", -1);
		detailKinds_ = savedDetailKinds >= 0 ? static_cast<std::uint32_t>(savedDetailKinds) & allDetailKinds
		               : read("ViewMode", 1) == 0 ? allDetailKinds
		                                          : 0u;
		showOtherScreen_ = read("ShowOtherScreen", false);
		thumbnailSize_ = std::clamp(read("ThumbnailSize", 128), 64, 256);
		pasteImageFormat_ = static_cast<files::ImageSaveFormat>(
			std::clamp(read("PasteImageFormat", 0), 0, static_cast<int>(files::ImageSaveFormat::webp)));
		collection_.set_photos_only(read("PhotosOnly", false));
		collection_.set_sort_field(static_cast<files::SortField>(std::clamp(read("SortField", 0), 0, 5)));
		showModeBar_ = read("ShowModeBar", true);
		openDestinationAfterTransfer_ = read("OpenDestinationAfterTransfer", false);
		lastTransferFolder_ = desktop::wide(read("LastTransferFolder", std::string{}));
		lastFolder_ = desktop::wide(read("LastFolder", std::string{}));
		media::PlaybackOptions playback;
		playback.volume = std::clamp(read("MediaVolume", 100), 0, 200);
		playback.muted = read("MediaMuted", false);
		playback.autoPlay = read("AutoPlay", false);
		playback.autoAdvance = read("AutoAdvance", false);
		playback.resume = read("ResumePlayback", true);
		playback.repeat = static_cast<media::Repeat>(std::clamp(read("Repeat", 0), 0, 2));
		playback.audioOutput = read("SoundDevice", std::string{});
		canvas_.set_playback(playback);
	}

	void MainWindow::save_settings() const
	{
		auto store = ::platform::settings();
		const auto write = [&store](const std::string_view key, const auto& value)
		{
			store->write(settingsSection, key, value);
		};
		write("ShowFolderTree", showTree_);
		write("FolderTreeWidth", folderTreeWidth_);
		write("FitImage", canvas_.fit());
		write("DetailKinds", static_cast<int>(detailKinds_));
		write("ShowOtherScreen", showOtherScreen_);
		write("ThumbnailSize", thumbnailSize_);
		write("PasteImageFormat", static_cast<int>(pasteImageFormat_));
		write("PhotosOnly", collection_.photos_only());
		write("SortField", static_cast<int>(collection_.sort_field()));
		write("SplitterPosition", canvas_.splitter_position());
		write("ShowModeBar", showModeBar_);
		write("OpenDestinationAfterTransfer", openDestinationAfterTransfer_);
		write("Appearance", static_cast<int>(theme::choice()));
		write("LastTransferFolder", desktop::utf8(lastTransferFolder_));
		write("LastFolder", desktop::utf8(lastFolder_.wstring()));
		const auto& playback = canvas_.playback();
		write("MediaVolume", playback.volume);
		write("MediaMuted", playback.muted);
		write("AutoPlay", playback.autoPlay);
		write("AutoAdvance", playback.autoAdvance);
		write("ResumePlayback", playback.resume);
		write("Repeat", static_cast<int>(playback.repeat));
		write("SoundDevice", playback.audioOutput);
		if (frame_) frame_->save_placement(store);
	}

	// The window: the title bar, the body and the status bar, a line of the bars' colour round the edge as its
	// border; full screen and a zoomed picture give the body the whole window.
	void MainWindow::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool is_minimized)
	{
		extent_ = extent;
		update_other_screen();
		if (is_minimized || !frame_ || !titleBar_) return;
		dpi_ = ui::frame_dpi(frame_);
		if (::ui::update_caption_commands(captionCommands_, frame_)) captionBar_->update_button_state(true, false);

		showBars_ = task_ || (!fullscreen_ && !zoomMode_);
		const int edge = fullscreen_ ? 0 : (std::max)(1, static_cast<int>(std::lround(mc.scale_factor)));
		const core::recti client(edge, edge, extent.cx - edge, extent.cy - edge);
		auto bodyTop = client.top;
		auto bodyBottom = client.bottom;
		if (showBars_)
		{
			const auto titleHeight = titleBar_->measure(mc, client.width()).cy;
			titleBar_->layout(mc, core::recti(client.left, client.top, client.right, client.top + titleHeight));
			const auto statusHeight = statusBar_->measure(mc, client.width()).cy;
			bodyTop = client.top + titleHeight;
			bodyBottom = (std::max)(bodyTop, client.bottom - statusHeight);
			statusBar_->layout(mc, core::recti(client.left, bodyBottom, client.right, client.bottom));
		}
		else
		{
			titleBar_->layout(mc, {});
			statusBar_->layout(mc, {});
		}
		bodyBounds_ = core::recti(client.left, bodyTop, client.right, bodyBottom);
		if (modeBar_) modeBar_->measure(mc);
		layout_body();

		// The keyboard left in an address the bar no longer shows goes back to the canvas.
		if (editingAddress_ && !addressEdit_->is_visible())
			::platform::run_ui([weak = weak_from_this()]
			{
				if (const auto self = weak.lock()) self->finish_address_edit(false);
			});
	}

	void MainWindow::layout_body()
	{
		// Making a pane lays the window out before the body's regions exist: those are made last.
		if (!regions_) return;
		const auto body = bodyBounds_;
		const bool showModes = !fullscreen_ && !zoomMode_ && !task_ && showModeBar_ && modeBar_;
		const int modeWidth = showModes ? modeBar_->width() : 0;
		modeRegion_->bounds = app::recti{body.x, body.y, modeWidth, body.height};
		modeRegion_->is_visible(showModes);

		const bool showTreePane = !fullscreen_ && showTree_ && !zoomMode_ && !task_;
		const int splitterWidth = showTreePane ? scale_metric(6) : 0;
		const int available = (std::max)(0, body.width - modeWidth);
		const int maximumTreeWidth = (std::max)(0, available - scale_metric(260) - splitterWidth);
		const int minimumTreeWidth = (std::min)(scale_metric(140), maximumTreeWidth);
		const int treeWidth =
			showTreePane ? std::clamp(scale_metric(folderTreeWidth_), minimumTreeWidth, maximumTreeWidth) : 0;
		treeRegion_->bounds = app::recti{body.x + modeWidth, body.y, treeWidth, body.height};
		treeRegion_->is_visible(showTreePane && treeWidth > 0);
		treeSplitterBounds_ = {body.x + modeWidth + treeWidth, body.y, treeWidth > 0 ? splitterWidth : 0, body.height};
		const int centreLeft = modeWidth + treeWidth + treeSplitterBounds_.width;
		centerBounds_ = {body.x + centreLeft, body.y, (std::max)(0, body.width - centreLeft), body.height};
		canvasRegion_->bounds = centerBounds_;
		canvasRegion_->is_visible(!task_);
		taskRegion_->child = task_ ? task_->frame() : nullptr;
		taskRegion_->bounds = centerBounds_;
		taskRegion_->is_visible(task_ != nullptr);
		if (regions_) regions_->bounds = core::recti(extent_);
	}

	void MainWindow::visit_elements(const std::function<void(const ::ui::element_ptr&, core::pointi)>& visit)
	{
		if (showBars_ && titleBar_) visit(titleBar_, {});
		if (regions_) visit(regions_, {});
		if (showBars_ && statusBar_) visit(statusBar_, {});
	}

	void MainWindow::on_window_paint(render::draw_context& dc)
	{
		const ui::CanvasRenderer renderer(dc);
		dc.clear(theme::to_color(iw::color::from_packed(::ui::style::colors.toolbar_background)));
		renderer.fill(bodyBounds_, theme::color_of(theme::Role::window));
		if (treeSplitterBounds_.width > 0)
			renderer.fill(treeSplitterBounds_,
			              hoveringTreeSplitter_ || draggingTreeSplitter_
			                  ? theme::handle_color(hoveringTreeSplitter_, draggingTreeSplitter_, false)
			                  : theme::color_of(theme::Role::face));
		if (showBars_)
		{
			titleBar_->render(dc, {});
			statusBar_->render(dc, {});
		}
	}

	void MainWindow::edit_address()
	{
		if (task_ || !addressEdit_ || folder_.empty() || editingAddress_) return;
		editingAddress_ = true;
		addressEdit_->text(utf8(folder_.wstring()));
		titleBar_->address(addressEdit_);
		relayout();
		addressEdit_->focus();
		addressEdit_->select_all();
	}

	void MainWindow::finish_address_edit(const bool navigate)
	{
		if (!editingAddress_) return;
		const auto typed = desktop::path_from_utf8(addressEdit_->text());
		editingAddress_ = false;
		titleBar_->address(breadcrumbs_);
		relayout();
		if (canvas_.frame()) canvas_.frame()->focus();
		if (!navigate || typed.empty()) return;
		std::error_code error;
		if (std::filesystem::is_directory(files::native_path(typed), error)) open_folder(typed);
		else if (std::filesystem::is_regular_file(files::native_path(typed), error))
			open_folder(typed.parent_path(), true, true, typed);
		else show_error(L"No folder or file is at " + typed.wstring(), L"Go to folder", frame_);
	}

	void MainWindow::focus_changed(const bool has_focus, const ::ui::control_ptr& child)
	{
		// Typing a path ends when the keyboard goes elsewhere, keeping the folder shown.
		if (!has_focus && editingAddress_ && child == addressEdit_)
			::platform::run_ui([weak = weak_from_this()]
			{
				if (const auto self = weak.lock(); self && self->addressEdit_ && !self->addressEdit_->has_focus())
					self->finish_address_edit(false);
			});
	}

	void MainWindow::on_pointer_move(const ::platform::pointer_event& e)
	{
		const app::pointi point{e.loc.x, e.loc.y};
		if (draggingTreeSplitter_)
		{
			const int modes = modeRegion_->is_visible() ? modeBar_->width() : 0;
			const int width = (std::max)(0, point.x - bodyBounds_.x - modes - treeSplitterDragOffset_);
			folderTreeWidth_ = std::clamp(ui::unscale_metric(width, dpi_), 140, 1000);
			frame_->set_cursor(::platform::cursor::left_right);
			relayout();
			return;
		}
		const bool overSplitter = treeSplitterBounds_.contains(point);
		if (overSplitter) frame_->set_cursor(::platform::cursor::left_right);
		if (overSplitter == hoveringTreeSplitter_) return;
		hoveringTreeSplitter_ = overSplitter;
		frame_->invalidate(treeSplitterBounds_);
	}

	void MainWindow::on_pointer_leave(const ::platform::pointer_event& /*e*/)
	{
		if (!hoveringTreeSplitter_) return;
		hoveringTreeSplitter_ = false;
		frame_->invalidate(treeSplitterBounds_);
	}

	void MainWindow::on_pointer_down(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left) return;
		const app::pointi point{e.loc.x, e.loc.y};
		if (!treeSplitterBounds_.contains(point)) return;
		draggingTreeSplitter_ = true;
		treeSplitterDragOffset_ = point.x - treeSplitterBounds_.x;
		frame_->capture_pointer(true);
		frame_->invalidate(treeSplitterBounds_);
	}

	void MainWindow::on_pointer_up(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left) return;
		if (!draggingTreeSplitter_) return;
		draggingTreeSplitter_ = false;
		frame_->capture_pointer(false);
		frame_->invalidate(treeSplitterBounds_);
	}

	bool MainWindow::is_caption_area(const core::pointi loc) const
	{
		return showBars_ && titleBar_ && titleBar_->is_caption_area(loc);
	}

	bool MainWindow::takes_keyboard_at(core::pointi) const
	{
		return false;
	}

	void MainWindow::activate(const bool is_active)
	{
		if (!is_active) tooltips_.hide();
	}

	void MainWindow::dpi_changed()
	{
		dpi_ = ui::frame_dpi(frame_);
		canvas_.set_dpi(dpi_);
		if (modeBar_) modeBar_->set_dpi(dpi_);
		if (task_) task_->set_dpi(dpi_);
		relayout();
	}

	void MainWindow::command_hover(const ::ui::command_ptr& c, const core::recti window_bounds)
	{
		tooltips_.hover(frame_, c, window_bounds);
	}

	void MainWindow::tick()
	{
		tooltips_.tick();
		// The pill slides while a scan's size is unknown.
		if (statusBar_ && statusBar_->animating() && frame_) frame_->invalidate(statusBar_->text_bounds());
		// The window moved to another screen, or a screen came or went: about once a second, the other screen follows,
		// and the toggle's arrow turns to it.
		if (++otherScreenTicks_ >= 16)
		{
			otherScreenTicks_ = 0;
			if (showOtherScreen_) update_other_screen();
			else update_other_screen_side();
		}
	}

	std::vector<::ui::command_ptr> MainWindow::menu(const core::pointi loc)
	{
		// The menu the keyboard opens is the canvas's, beside what it has selected.
		const bool keyboard = loc == core::pointi{-1, -1};
		const auto inside = [&loc](const ::ui::frame_ptr& pane)
		{
			if (!pane || !pane->is_visible()) return false;
			const auto local = pane->screen_to_client(loc);
			const auto extent = pane->client_extent();
			return local.x >= 0 && local.y >= 0 && local.x < extent.cx && local.y < extent.cy;
		};
		refresh_states();
		if (!task_ && (keyboard ? lastFocus_ == FocusTarget::canvas : inside(canvas_.frame())))
		{
			contextMenu_.clear();
			canvas_.context_menu(keyboard ? app::pointi(canvas_.frame()->client_to_screen({})) : app::pointi(loc));
			return std::exchange(contextMenu_, {});
		}
		if (!keyboard && modeBar_ && inside(modeBar_->frame()))
			return modeBar_->context_menu(modeBar_->frame()->screen_to_client(loc));
		return {};
	}

	void MainWindow::on_window_destroy()
	{
		++folderScanGeneration_;
		tooltips_.hide();
		save_settings();
		canvas_.set_presentation_handler({});
		canvas_.set_subtitle_handler({});
		canvas_.set_shown_handler({});
		canvas_.set_other_shown_drag_handler({});
		otherScreen_.set_shown_handler({});
		otherScreen_.set_close_handler({});
		otherScreen_.hide();
	}
}
