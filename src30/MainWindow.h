// ImageWalker by Zac Walker
// Declares the main window: Diffractor's chrome round the folder tree, the mode bar and the canvas or a task, the
// window's commands, and the application state they work on.

#pragma once

#include "Breadcrumbs.h"
#include "CollectionState.h"
#include "Commands.h"
#include "FolderTree.h"
#include "ImageCanvas.h"
#include "ModeBar.h"
#include "NavigationHistory.h"
#include "OtherScreen.h"
#include "Paths.h"
#include "TaskView.h"
#include "Theme.h"
#include "Tools.h"

#include <libdesktop/ui/app_bars.h>
#include <libdesktop/ui/dialogs.h>
#include <libdesktop/ui/menu_bar.h>

#include <atomic>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace iw
{
	namespace tests
	{
		class MainWindowAccess;
	}
	namespace undo
	{
		class History;
	}
	class Agent;

	// A message box over owner, in the window's own drawing: an error, with OK.
	void show_error(std::wstring_view message, std::wstring_view title, const ::ui::frame_ptr& owner);

	// The application's window. It hosts the window's own frame: the title bar - the application's name, the history
	// buttons, the breadcrumbs of the folder shown, the main menu and the caption buttons - and the status bar under
	// the body, which holds the mode bar, the folder tree and the canvas, or a task in its place.
	class MainWindow final : public ::ui::frame_host, public std::enable_shared_from_this<MainWindow>
	{
	public:
		// An injected history must outlive the window; an absent service disables file Undo.
		explicit MainWindow(undo::History* history = nullptr) : undoHistory_(history) {}
		~MainWindow() override;
		MainWindow(const MainWindow&) = delete;
		MainWindow& operator=(const MainWindow&) = delete;

		// Makes the window's panes and controls in frame, the application's window that hosts this, and opens the
		// first folder: initialPath, or the one last shown, or Pictures.
		bool attach(const ::ui::window_frame_ptr& frame, const std::filesystem::path& initialPath);
		const ::ui::window_frame_ptr& frame() const { return frame_; }

		// The application's keys, offered before the pane that has the keyboard: the window's accelerators, and Enter,
		// Space and Escape as Diffractor has them.
		bool key(char32_t key, ::platform::key_state keys);
		bool escape_active_view();
		// Enter: a folder selected alone opens; with nothing selected the next item is selected; photos, videos and
		// sounds go full screen, or full screen moves on to the next; anything else opens in its own application.
		bool enter();
		bool can_exit();
		// Saves what the window remembers: its settings, and where it is.
		void save_settings() const;
		// The system's colours or its light or dark setting changed, or the user's choice did.
		void appearance_changed();
		void release_graphics();

		// The window's commands, each named by its id: what an agent lists and runs.
		const std::vector<CommandPtr>& commands() const { return commands_; }
		CommandPtr find_command(std::string_view id) const;
		// Brings every command's state up to date, and the bars that show them.
		void refresh_commands();
		// Brings the commands' states up to date alone; true where what a bar shows changed its width.
		bool refresh_states();

		// What the window shows, for an agent and the window's tests.
		const std::filesystem::path& folder() const { return folder_; }
		const ImageCanvas& canvas() const { return canvas_; }
		ImageCanvas& canvas() { return canvas_; }
		const TaskViewPtr& task() const { return task_; }
		const CollectionState& collection() const { return collection_; }
		const std::wstring& status_text() const { return statusText_; }
		bool scanning() const { return scanning_; }
		bool fullscreen() const { return fullscreen_; }
		bool folder_tree_shown() const { return showTree_; }
		const std::shared_ptr<folders::FolderPane>& folder_pane() const { return folderPane_; }
		const ModeBarPtr& mode_bar() const { return modeBar_; }
		bool open_folder(const std::filesystem::path& path, bool addHistory = true, bool synchronizeTree = true,
		                 const std::filesystem::path& initialItem = {});
		void activate_item(const std::filesystem::path& path);
		// The controls shown on the title and status bars, each with where it is in the window.
		std::vector<::ui::control_ptr> bar_controls() const;
		const ::ui::title_bar_ptr& title_bar() const { return titleBar_; }
		const ::ui::status_bar_ptr& status_bar() const { return statusBar_; }
		const BreadcrumbsPtr& breadcrumbs() const { return breadcrumbs_; }
		// Starts typing a path into the address box, as a click beside the breadcrumbs does.
		void edit_address();

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		void on_window_destroy() override;
		void on_pointer_move(const ::platform::pointer_event& e) override;
		void on_pointer_leave(const ::platform::pointer_event& e) override;
		void on_pointer_down(const ::platform::pointer_event& e) override;
		void on_pointer_up(const ::platform::pointer_event& e) override;
		void tick() override;
		void activate(bool is_active) override;
		void command_hover(const ::ui::command_ptr& c, core::recti window_bounds) override;
		std::vector<::ui::command_ptr> menu(core::pointi loc) override;
		bool is_caption_area(core::pointi loc) const override;
		bool takes_keyboard_at(core::pointi loc) const override;
		void dpi_changed() override;
		void visit_elements(const std::function<void(const ::ui::element_ptr&, core::pointi)>& visit) override;
		void focus_changed(bool has_focus, const ::ui::control_ptr& child) override;
		void pane_focus_changed(bool has_focus, const ::ui::frame_ptr& pane) override;

	private:
		friend class tests::MainWindowAccess;
		friend class Agent;

		enum class FocusTarget
		{
			none,
			canvas,
			tree
		};

		// A bit for each files::ItemKind whose group lists its items as details rather than as thumbnails.
		static constexpr std::uint32_t allDetailKinds = (1u << 6) - 1;

		// Mode-bar button ids. Browse is the way back out of every task.
		enum ModeId
		{
			modeBrowse = 1,
			modeFolders,
			modeConvert,
			modeRename,
			modeEdit,
			modeFullscreen,
			shortcutFirst = 100
		};

		struct CommandContext
		{
			size_t selectionCount{};
			bool clipboardHasFiles{};
			bool clipboardHasImage{};
			bool hasFolder{};
			bool fullscreen{};
			bool taskActive{};
			FocusTarget focus{FocusTarget::canvas};
		};

		// MainWindow.cpp
		bool create_panes();
		void create_commands();
		void create_bars();
		CommandPtr add_command(CommandSpec spec);
		std::vector<::ui::command_ptr> main_menu();
		// Opens the main menu under its button, or at the window's top right where the bars are hidden.
		void show_main_menu();
		// A drawn control with the keyboard keeps the keys it works with: Space and the arrows, and Enter on a button.
		bool control_takes_key(char32_t key, ::platform::key_state keys) const;
		void show_in_file_browser();
		std::vector<::ui::command_ptr> rows(std::initializer_list<std::string_view> ids) const;
		// What the bars show for the browser, or for the task open.
		void update_bars();
		// The status bar's text and progress, painted again.
		void show_status();
		void layout_body();
		void finish_address_edit(bool navigate);
		void relayout();
		int scale_metric(int value) const;
		CommandContext build_command_context() const;
		void update_progress(size_t complete, size_t total);
		void update_information_progress(size_t complete, size_t total);
		void update_status_surface();
		void update_title();
		void open_file_picker();
		void open_folder_picker();
		void open_startup_folder(const std::filesystem::path& initialPath);
		bool open_pictures_folder();
		void report_scan_progress(std::uint64_t generation, size_t entries, size_t images);
		void finish_folder_scan(std::uint64_t generation, const std::filesystem::path& folder,
		                        std::vector<files::FolderItem> items, std::error_code error,
		                        const std::filesystem::path& initialItem = {});
		void open_image(const std::filesystem::path& path);
		void apply_collection_view();
		void set_sort_field(files::SortField field);
		// Image dimensions are deferred by the scan and read in the background once a folder is listed: a row of
		// thumbnails takes each photo's shape, and details show it.
		void probe_dimensions();
		void pump_dimensions(std::uint64_t generation, std::vector<std::filesystem::path> paths, size_t offset);
		void navigate_history(int direction);
		void set_fullscreen(bool fullscreen);
		void update_visibility();
		// Which groups list their items as details; toggle_details turns every group, or the focused item's alone.
		void set_detail_kinds(std::uint32_t kinds);
		void toggle_details(bool focusedGroup);
		// Shows the selection on another screen while the setting asks for it, the window is neither full screen nor
		// minimized, and there is another screen; hides it otherwise.
		void update_other_screen();
		// Turns the toggle's arrow to the side of the window's screen the other screen is on.
		void update_other_screen_side();
		void set_thumbnail_size(int size);
		void set_appearance(theme::Appearance appearance);
		// Diffractor's Playback menu: the volumes, what plays by itself, what repeats, and the audio outputs, the one
		// playing checked.
		std::vector<::ui::command_ptr> playback_menu();
		// Changes the playback options the canvas's player follows, which the window saves.
		void change_playback(const std::function<void(media::PlaybackOptions&)>& change);
		std::vector<std::filesystem::path> selected_paths() const;
		void update_selection_status();
		std::vector<::ui::command_ptr> file_menu();
		void rename_selected();
		void delete_selected();
		bool can_undo_last_action() const;
		void undo_last_action();
		void copy_selected(bool cut);
		void paste_files();
		void import_dropped_files(const std::vector<std::filesystem::path>& paths);
		void transfer_dropped_files(std::vector<std::filesystem::path> paths, const std::filesystem::path& folder,
		                            bool move);
		void show_options();
		void show_about();
		void show_tool_configuration();
		static ::platform::modal_definition about_dialog();
		void load_settings();
		int ask(std::wstring_view title, std::wstring_view heading, std::wstring_view message,
		        const std::vector<std::pair<int, std::wstring>>& buttons, int defaultId, bool warning) const;
		std::optional<std::map<uint32_t, ::platform::modal_value>> show_form(::platform::modal_definition definition) const;

		// MainWindowTasks.cpp
		void configure_mode_bar();
		void update_mode_bar();
		void mode_bar_command(const ModeBar::Button& button);
		void remove_shortcut(const ModeBar::Button& button);
		void load_shortcuts();
		void save_shortcuts() const;
		bool set_task(TaskViewPtr task);
		bool close_task();
		void request_exit();
		bool task_active() const { return task_ != nullptr; }
		void open_convert_task();
		void open_rename_task();
		void open_edit_task();
		bool has_photo_selection() const;
		std::vector<std::filesystem::path> photo_selection() const;
		std::filesystem::path editable_item() const;

		// MainWindowFiles.cpp
		void copy_or_move_to_folder(bool move);
		void show_open_with_menu(app::pointi screenPoint);
		void open_with_chooser();
		bool has_transfer_report() const;
		void show_transfer_report() const;

		::ui::window_frame_ptr frame_;
		std::shared_ptr<folders::FolderPane> folderPane_;
		ModeBarPtr modeBar_;
		TaskViewPtr task_;
		bool closeApplicationAfterTask_{};
		tools::ToolTable tools_;
		std::vector<std::filesystem::path> shortcuts_;
		// The system's own folders the side bar lists before the user's shortcuts.
		std::vector<paths::Place> places_;
		ImageCanvas canvas_;
		CollectionState collection_;
		std::vector<std::filesystem::path> files_;
		NavigationHistory history_;
		undo::History* undoHistory_{};

		// The window's regions, which its frame places once each layout has set where they go.
		::ui::frame_element_ptr modeRegion_;
		::ui::frame_element_ptr treeRegion_;
		::ui::frame_element_ptr canvasRegion_;
		::ui::frame_element_ptr taskRegion_;
		std::shared_ptr<::ui::elements> regions_;

		// The commands, in the order they are made, and the set the window's keys run them through; the bars and their
		// controls.
		std::vector<CommandPtr> commands_;
		::ui::command_set keyCommands_;
		std::vector<::ui::command_ptr> captionCommands_;
		::ui::title_bar_ptr titleBar_;
		::ui::status_bar_ptr statusBar_;
		::ui::toolbar_ptr navigateBar_;
		::ui::toolbar_ptr backBar_;
		::ui::toolbar_ptr menuBar_;
		// "...", the main menu's button, beside the address tools.
		::ui::toolbar_ptr mainMenuBar_;
		::ui::toolbar_ptr captionBar_;
		::ui::toolbar_ptr taskCloseBar_;
		::ui::toolbar_ptr statusLeadBar_;
		::ui::toolbar_ptr viewBar_;
		::ui::toolbar_ptr taskBar_;
		std::vector<CommandPtr> taskCommands_;
		// The menu the canvas names as it is asked for the one under the pointer.
		std::vector<::ui::command_ptr> contextMenu_;
		::ui::slider_control_ptr sizeSlider_;
		::ui::edit_ptr addressEdit_;
		BreadcrumbsPtr breadcrumbs_;
		::ui::command_tooltips tooltips_;

		// Where the window's parts are, in its client pixels.
		core::sizei extent_;
		app::recti bodyBounds_;
		app::recti treeSplitterBounds_;
		app::recti centerBounds_;
		bool editingAddress_{};
		bool showBars_{true};

		// Read from the scan queue to cancel a superseded scan, so it stays atomic.
		std::atomic_uint64_t folderScanGeneration_{};
		std::uint64_t dimensionProbeGeneration_{};
		std::uint64_t rememberedScan_{};
		std::filesystem::path folder_;
		std::filesystem::path lastFolder_;

		std::wstring statusText_;
		unsigned int dpi_{96};
		int progressPercent_{100};
		bool scanning_{};
		bool informationProgressActive_{};
		bool draggingTreeSplitter_{};
		bool hoveringTreeSplitter_{};
		int folderTreeWidth_{230};
		int treeSplitterDragOffset_{};
		int savedSplitterPosition_{-1};
		bool showTree_{true};
		// Seeds the canvas at startup only; the canvas owns fit state from then on.
		bool fitImage_{true};
		bool zoomMode_{};
		bool fullscreen_{};
		int thumbnailSize_{128};
		bool showModeBar_{true};
		std::wstring lastTransferFolder_;
		bool openDestinationAfterTransfer_{};
		files::ImageSaveFormat pasteImageFormat_{files::ImageSaveFormat::png};
		std::uint32_t detailKinds_{};
		// Diffractor's second screen: the selection full screen on another monitor, as the setting asks.
		OtherScreen otherScreen_;
		bool showOtherScreen_{};
		// The other screen lies left of the window's, where the toggle's arrow points.
		bool otherScreenLeft_{};
		int otherScreenTicks_{};
		FocusTarget lastFocus_{FocusTarget::canvas};
	};
}
