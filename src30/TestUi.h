// ImageWalker by Zac Walker
// What the window's tests stand in for: frames that record what is asked of them in place of the windows libdesktop
// makes, and the window's and canvas's own state.

#pragma once

#include "MainWindow.h"

#include <libdesktop/ui/controls.h>
#include <libdesktop/ui/elements.h>
#include <libdesktop/ui/test_support.h>

#include <string>

namespace iw::tests
{
	// A frame that records what its host asks of it - where it is, whether it shows, the keyboard, repaints, closes -
	// in place of a window. The frames made in it are frames like it, which its layout places as a window does.
	class RecordingFrame final : public ::ui::null_frame, public std::enable_shared_from_this<RecordingFrame>
	{
	public:
		::ui::frame_host_weak_ptr host;
		::ui::frame_style style;
		std::weak_ptr<RecordingFrame> parent;
		std::vector<std::shared_ptr<RecordingFrame>> children;
		core::recti bounds{0, 0, 1000, 700};
		std::string shownTitle;
		double scale{1.0};
		bool visible{true};
		bool focused{};
		bool fullscreen{};
		bool maximized{};
		bool destroyed{};
		bool refuseChild{};
		int invalidations{};
		int closes{};
		int fullscreenChanges{};
		int layouts{};

		std::string title() const override { return shownTitle; }
		void title(const std::string_view value) override { shownTitle = value; }
		void destroy() override
		{
			if (destroyed) return;
			destroyed = true;
			visible = false;
			if (const auto h = host.lock()) h->on_window_destroy();
		}
		void focus() override
		{
			auto root = shared_from_this();
			while (const auto above = root->parent.lock()) root = above;
			root->clear_focus();
			focused = true;
		}
		bool is_visible() const override { return visible && !destroyed; }
		bool has_focus() const override { return focused; }
		core::recti window_bounds() const override { return bounds; }
		void window_bounds(const core::recti value, const bool show) override
		{
			bounds = value;
			visible = show;
			layout();
		}
		core::pointi client_to_screen(const core::pointi loc) const override
		{
			const core::pointi inParent{loc.x + bounds.left, loc.y + bounds.top};
			const auto above = parent.lock();
			return above ? above->client_to_screen(inParent) : inParent;
		}
		core::pointi screen_to_client(const core::pointi loc) const override
		{
			const auto origin = client_to_screen({});
			return {loc.x - origin.x, loc.y - origin.y};
		}
		core::sizei client_extent() const override { return {bounds.width(), bounds.height()}; }
		void show(const bool value) override { visible = value; }
		void invalidate(core::recti = {}, bool = false) override { ++invalidations; }
		// Lays the host out at the frame's size and places the frames its elements name, as a window does.
		void layout() override
		{
			++layouts;
			const auto h = host.lock();
			if (!h || destroyed) return;
			::ui::test::fake_measure_context measure;
			h->on_window_layout(measure, client_extent(), false);
			h->visit_elements([](const ::ui::element_ptr& root, const core::pointi offset)
			{
				::ui::walk_tree(root, offset, true,
				                [](::ui::element& element, const core::pointi origin, const bool shown, bool)
				{
					if (element.kind != ::ui::element_kind::frame) return;
					if (const auto child = static_cast<::ui::frame_element&>(element).child)
						child->window_bounds(element.bounds.offset(origin), shown && !element.bounds.is_empty());
				});
			});
		}
		void close(bool = false) override { ++closes; }
		bool is_enabled() const override { return true; }
		bool is_maximized() const override { return maximized; }
		bool is_occluded() const override { return !is_visible(); }
		double scale_factor() const override { return scale; }
		void sys_command(const ::platform::sys_command_type command) override
		{
			if (command == ::platform::sys_command_type::maximize) maximized = true;
			else if (command == ::platform::sys_command_type::restore) maximized = false;
		}
		void full_screen(const bool value) override
		{
			fullscreen = value;
			++fullscreenChanges;
		}
		::ui::frame_ptr create_frame(const ::ui::frame_host_weak_ptr value, const ::ui::frame_style& frameStyle) override
		{
			if (refuseChild) return ::ui::no_frame();
			auto child = std::make_shared<RecordingFrame>();
			child->host = value;
			child->style = frameStyle;
			child->parent = weak_from_this();
			child->scale = scale;
			child->bounds = {};
			children.push_back(child);
			// libdesktop places a composed child by its parent's next layout, which it asks for once the call that
			// makes the child has returned: a test lays the parent out where it needs the child placed.
			return child;
		}

		// The host's elements' frames are its children's; the ones its panes made are theirs.
		std::shared_ptr<RecordingFrame> child_of(const std::shared_ptr<::ui::frame_host>& childHost) const
		{
			for (const auto& child : children)
				if (child->host.lock() == childHost) return child;
			return {};
		}
		void clear_focus()
		{
			focused = false;
			for (const auto& child : children) child->clear_focus();
		}
		// Lets go of the hosts and frames in the tree, which hold one another.
		void release_tree()
		{
			for (const auto& child : children) child->release_tree();
			children.clear();
			host.reset();
		}
	};

	inline std::shared_ptr<RecordingFrame> recorded(const ::ui::frame_ptr& frame)
	{
		return std::dynamic_pointer_cast<RecordingFrame>(frame);
	}

	class ImageCanvasAccess
	{
	public:
		static media::Player* player(const ImageCanvas& canvas) { return canvas.player_.get(); }
		// What the canvas shows itself of a file that is neither a photo nor a video, and whether the screen saver waits.
		static RetroView* retro(const ImageCanvas& canvas) { return canvas.retro_.get(); }
		static bool holding_screen(const ImageCanvas& canvas) { return canvas.holdingScreen_; }
		static app::recti item_rect(const ImageCanvas& canvas, const int index) { return canvas.item_rect(index); }
		// The items' scroll bar: where its map, its bands and the list's ends lie on it.
		static const ::ui::scroller& items_scroller(const ImageCanvas& canvas) { return canvas.itemsScroller_; }
		// A thumbnail for the item at index, as the thumbnail worker hands one back: width by height of one colour,
		// of a picture ten times its size.
		static void deliver_thumbnail(ImageCanvas& canvas, const size_t index, const int width, const int height,
		                              const std::uint32_t pixel)
		{
			if (index >= canvas.files_.size()) return;
			ImageCanvas::ThumbnailResult result;
			result.path = canvas.files_[index];
			result.generation = canvas.generation_;
			result.index = index;
			result.width = width;
			result.height = height;
			result.pixels.assign(static_cast<size_t>(width) * height, pixel);
			result.originalWidth = width * 10;
			result.originalHeight = height * 10;
			result.requestedEdge = height;
			canvas.apply_thumbnail(std::move(result));
		}
	};

	// The window in a recording frame, made as attach makes it but without its settings, its first folder or its
	// tools: its switching, layout, commands and the task host below are MainWindow's own.
	class MainWindowAccess
	{
	public:
		explicit MainWindowAccess(undo::History* history = nullptr) : window(std::make_shared<MainWindow>(history)) {}
		MainWindowAccess(const MainWindowAccess&) = delete;
		MainWindowAccess& operator=(const MainWindowAccess&) = delete;
		~MainWindowAccess()
		{
			window->close_task();
			root->release_tree();
		}

		std::shared_ptr<MainWindow> window;
		std::shared_ptr<RecordingFrame> root = std::make_shared<RecordingFrame>();

		bool create()
		{
			root->host = window;
			window->frame_ = root;
			window->create_commands();
			window->create_bars();
			if (!window->create_panes()) return false;
			window->update_bars();
			window->update_visibility();
			return true;
		}

		std::shared_ptr<RecordingFrame> canvas() const { return recorded(window->canvas_.frame()); }
		std::shared_ptr<RecordingFrame> modes() const { return recorded(window->modeBar_->frame()); }
		std::shared_ptr<RecordingFrame> tree() const { return recorded(window->folderPane_->frame()); }
		std::shared_ptr<RecordingFrame> task_frame() const
		{
			return window->task_ ? recorded(window->task_->frame()) : nullptr;
		}
		app::recti center_bounds() const { return window->centerBounds_; }
		bool splitter_visible() const { return window->treeSplitterBounds_.width > 0; }
		bool set_task(TaskViewPtr task) { return window->set_task(std::move(task)); }
		TaskViewPtr task() const { return window->task_; }
		ImageCanvas& image_canvas() { return window->canvas_; }
		// What Edit would open: the focused or the one selected item it can edit, or nothing.
		std::filesystem::path editable_item() const { return window->editable_item(); }
		static ::platform::modal_definition about_dialog() { return MainWindow::about_dialog(); }
		void browse() { window->mode_bar_command({MainWindow::modeBrowse}); }
		void folders() { window->mode_bar_command({MainWindow::modeFolders}); }
		void fullscreen() { window->mode_bar_command({MainWindow::modeFullscreen}); }
		void set_fullscreen(const bool value) { window->set_fullscreen(value); }
		void exit() { window->request_exit(); }
		void resize(const core::recti value)
		{
			root->bounds = value;
			root->layout();
		}
		void information_progress() { window->update_information_progress(1, 2); }
		bool fullscreen_state() const { return window->fullscreen_; }
		bool can_undo() const { return window->can_undo_last_action(); }
		void undo() { window->undo_last_action(); }
		// What the status bar says, and how far along its bar is: none where it shows no progress.
		std::string status_text() const { return window->statusBar_ ? window->statusBar_->text() : std::string{}; }
		std::optional<double> status_progress() const
		{
			return window->statusBar_ ? window->statusBar_->progress() : std::nullopt;
		}
		bool scanning() const { return window->scanning_; }
		// The commands the status bar ends with while a task shows.
		std::vector<CommandPtr> task_commands() const { return window->taskCommands_; }
		const ::ui::title_bar_ptr& title_bar() const { return window->titleBar_; }
		const ::ui::toolbar_ptr& caption_bar() const { return window->captionBar_; }
		const ::ui::toolbar_ptr& main_menu_bar() const { return window->mainMenuBar_; }
		std::vector<::ui::command_ptr> main_menu() { return window->main_menu(); }
		// Reads the window's settings, as attach does before it makes the window.
		void load_settings() { window->load_settings(); }
		const std::vector<paths::Place>& places() const { return window->places_; }
		const std::vector<std::filesystem::path>& shortcuts() const { return window->shortcuts_; }
		void load_shortcuts() { window->load_shortcuts(); }
		const ::ui::status_bar_ptr& status_bar() const { return window->statusBar_; }
		bool bars_shown() const { return window->showBars_; }
		void begin_folder_scan(std::filesystem::path folder, const std::uint64_t generation)
		{
			window->folder_ = std::move(folder);
			window->folderScanGeneration_ = generation;
			window->collection_.begin_load();
			window->scanning_ = true;
		}
		void finish_folder_scan(const std::uint64_t generation, const std::filesystem::path& folder,
		                        std::vector<files::FolderItem> items, const std::error_code error = {},
		                        const std::filesystem::path& initialItem = {})
		{
			window->finish_folder_scan(generation, folder, std::move(items), error, initialItem);
		}
		void set_photos_only(const bool filtered) { window->collection_.set_photos_only(filtered); }
		LoadState collection_load_state() const { return window->collection_.load_state(); }
		const std::filesystem::path& remembered_folder() const { return window->lastFolder_; }
		size_t collection_size() const { return window->collection_.items().size(); }
	};

	// Stands in for a frame's side of its drawn controls: it offers its elements to an input manager, which then
	// gives them the keyboard and the pointer as a frame's does.
	class TestControlHost final : public ::ui::control_host
	{
	public:
		class Elements final : public ::ui::frame_host
		{
		public:
			std::vector<::ui::element_ptr> elements;
			void on_window_layout(render::measure_context&, core::sizei, bool) override {}
			void on_window_paint(render::draw_context&) override {}
			void visit_elements(const std::function<void(const ::ui::element_ptr&, core::pointi)>& visit) override
			{
				for (const auto& element : elements) visit(element, {});
			}
		};

		std::shared_ptr<Elements> tree = std::make_shared<Elements>();
		::ui::test::fake_measure_context measureContext;
		bool keyboard{};

		render::measure_context* measure() override { return &measureContext; }
		void invalidate(core::recti) override {}
		bool has_keyboard_focus() const override { return keyboard; }
		void take_keyboard_focus() override { keyboard = true; }
		void capture_pointer(bool) override {}
		void set_cursor(::platform::cursor) override {}
		core::pointi client_to_screen(const core::pointi loc) const override { return loc; }
		void track_menu(core::recti, const std::vector<::ui::command_ptr>&) override {}
		::ui::frame_ptr create_popup(const ::ui::frame_host_weak_ptr&, const render::color_style&) override
		{
			return nullptr;
		}
		std::shared_ptr<::ui::frame_host> listener() const override { return tree; }
		void text_input(bool, core::recti) override {}
		void caret_timer(bool, std::chrono::milliseconds) override {}
		bool is_dialog() const override { return false; }
		void close(bool) override {}
	};
}
