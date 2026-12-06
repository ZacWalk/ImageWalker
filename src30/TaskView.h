// ImageWalker by Zac Walker
// Declares the shared task surface: controls panel, review list, progress, cancellation, results.

#pragma once

#include "CanvasRenderer.h"
#include "Commands.h"
#include "ControlPanel.h"
#include "Files.h"
#include "Input.h"
#include "TaskModel.h"
#include "TaskRunner.h"
#include "AppLayout.h"

#include <libdesktop/ui/controls.h>
#include <libdesktop/ui/pane.h>
#include <libdesktop/ui/scroller.h>
#include <libdesktop/ui/text/table_layout.h>

#include <concepts>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace iw
{
	namespace ui
	{
		// A drawn edit placed over a view's own drawing, at the bounds the view gives it: libdesktop's edit, which the
		// view's pane gives the keyboard and pointer to. Return, Escape and Tab go to its options rather than the
		// pane, and text set by the owner is its own, so it is not reported to changed. The view owns it, and it the
		// edit.
		class TextField
		{
		public:
			struct Options
			{
				std::wstring text;
				std::wstring cueBanner;
				render::font_face font{render::font_face::dialog};
				bool folderCompletion{};
				std::function<void(const std::wstring&)> changed;
				std::function<void()> accepted;
				std::function<void()> escaped;
				std::function<void(bool backwards)> tabbed;
			};

			// The field for the panel control controlId.
			TextField(int controlId, Options options);
			TextField(const TextField&) = delete;
			TextField& operator=(const TextField&) = delete;

			int control_id() const { return controlId_; }
			void set_bounds(app::recti bounds);
			app::recti bounds() const { return bounds_; }
			void show(bool visible);
			bool visible() const { return visible_; }
			void set_focus();
			bool has_focus() const;
			std::wstring text() const;
			void set_text(std::wstring_view value);
			// Puts value in the edit as typing would, so the owner hears of it: for an agent and the window's tests.
			void type(std::wstring_view value);
			// The edit itself, which its pane gives the keyboard and a test drives directly.
			::ui::control* control() const { return edit_; }
			// The edit inside its one-pixel edge, which the pane lays out and draws.
			const ::ui::element_ptr& element() const { return field_; }

		private:
			bool key(::platform::key key, ::platform::key_state keys) const;

			int controlId_{};
			Options options_;
			// Part of field_, which the field owns.
			::ui::edit* edit_ = nullptr;
			::ui::element_ptr field_;
			app::recti bounds_;
			bool visible_{};
			// What the edit calls back through, as a control let go in the middle of its own event lasts until the
			// event returns: nothing once the field has gone. Declared last, so it goes first.
			::platform::ui_scope scope_;
		};
	}

	// The Items surface is replaced by one of these while a task is open: it draws in a pane of its own over the window's
	// body (TaskPane), an element of the window's tree, which owns it. Concrete views supply columns, controls, an analyse
	// function and a run function, and the commands the status bar ends with; they contain no windowing code.
	class TaskView : public ::ui::frame_host
	{
	public:
		struct Column
		{
			std::wstring title;
			// A path cell loses the middle of a long path rather than its end, keeping the file name.
			bool path{};
		};

		struct Host
		{
			std::function<void()> closed; // return to Items
			std::function<void(std::wstring)> status;
			std::function<void(size_t, size_t)> progress;
			// The task's commands changed what they say or whether they can run.
			std::function<void()> refreshChrome;
			std::function<void(const tasks::TaskPlan&)> completed;
			std::function<void(const std::filesystem::path&, bool saveAs)> saved;
		};

		// Draws in pane, and runs its analysis and its run where the executor says: by default on the task queue, or a
		// test's, to control ordering.
		explicit TaskView(::ui::pane& pane, ::platform::executor executor = work::executor(work::Queue::task));
		~TaskView() override;
		TaskView(const TaskView&) = delete;
		TaskView& operator=(const TaskView&) = delete;

		// The frame a task's pane is made with.
		static ::ui::frame_style pane_style();

		// Hears what the window holding it asks of it - host - and makes its controls: once, before it is shown.
		void attach(Host host);
		void set_dpi(unsigned int dpi);
		// After request_close succeeds, lets go of what the task shows and hears, before its window lets go of it.
		bool dispose();

		void set_targets(std::vector<std::filesystem::path> targets);
		const std::vector<std::filesystem::path>& targets() const { return targets_; }

		// What the status bar ends with while the task shows: its own commands, the one it runs last.
		virtual std::vector<CommandPtr> commands();
		// Brings each command's state up to date.
		void refresh_command_state();

		void initialize();
		bool analyzes_automatically() const { return uses_plan() && auto_analyze(); }
		void analyze();
		virtual void start_run();
		void cancel();
		void escape();

		// False vetoes the close, which is how a running task keeps itself alive.
		virtual bool request_close();
		virtual bool closing() const { return closePending_; }
		virtual bool can_undo_draft() const { return false; }
		virtual bool undo_draft() { return false; }

		bool busy() const { return analyzing_ || running_ || runner_.busy(); }
		const tasks::TaskPlan& plan() const { return plan_; }
		const std::wstring& status_text() const { return statusText_; }
		// What the window's status bar says for the task: why it cannot analyse or run yet, or else its status.
		std::wstring status_line() const;
		const ui::ControlPanel& panel() const { return panel_; }
		ui::ControlPanel& panel() { return panel_; }

		// The mode-bar button this view belongs to. The host owns the numbering.
		void set_mode_id(const int id) { modeId_ = id; }
		int mode_id() const { return modeId_; }

		virtual std::wstring title() const = 0;
		// The symbol its title and mode show.
		virtual icon_index icon() const { return icon_index::none; }
		// The name its panel's card opens with, as Diffractor's: none for no card.
		virtual std::wstring heading() const { return {}; }

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		bool on_event(const ::ui::frame_event& e) override;
		void on_window_destroy();
		void on_pointer_move(const ::platform::pointer_event& e);
		void on_pointer_down(const ::platform::pointer_event& e);
		void on_pointer_up(const ::platform::pointer_event& e);
		void on_double_click(const ::platform::pointer_event& e);
		void on_pointer_leave(const ::platform::pointer_event& e);
		bool on_wheel(const ::platform::wheel_event& e);
		bool key_down(::platform::key key, ::platform::key_state keys);
		void tick();
		void visit_elements(core::function_ref<void(::ui::element&, core::pointi)> visit) override;

		// The pointer as the pane would be given it: for the window's own tests.
		bool pointer(ui::MouseMessage message, const ui::MouseInput& input);
		bool key(const ui::KeyInput& input);
		// Sets the panel's control with that label as a user would - checks or clears a check box, picks a radio
		// button or a choice by its text, moves a slider to a number, types into a field, presses a button - and the
		// task hears of it; false where no enabled control has the label or the value does not suit it. For an agent.
		bool set_control(std::wstring_view label, std::wstring_view value);
		// Where the panel shows its controls, in the pane's client pixels: one outside it is scrolled away, until
		// reveal_control scrolls it into view.
		app::recti panel_viewport() const;
		void reveal_control(int id);

	protected:
		// Concrete views implement these four.
		virtual void build_controls() = 0;
		virtual std::vector<Column> review_columns() const = 0;
		// Built on the UI thread and run on a worker, so it must capture its settings by value.
		virtual tasks::TaskRunner::AnalyzeFunction make_analyzer() = 0;
		virtual tasks::RunOptions build_run_options() = 0;

		virtual std::wstring run_label() const { return L"Run"; }
		virtual std::wstring refresh_label() const { return L"Refresh"; }
		virtual std::wstring run_block_reason() const { return {}; }
		virtual std::wstring analysis_block_reason() const { return {}; }
		virtual std::wstring analysis_summary() const;
		// What a run will do to the selection, under its thumbnails and on the status bar: "2 items will be
		// converted and copied to a folder."
		virtual std::wstring selection_summary() const { return {}; }
		// False means the user asks for analysis explicitly, because scanning is substantial work.
		virtual bool auto_analyze() const { return true; }
		// What the card says under the task's name.
		virtual std::wstring description() const { return {}; }
		virtual std::wstring review_cell(const tasks::TaskRow& row, size_t column) const;
		// A cell's text colour, given the one its row's state chooses; and a symbol drawn in the cell instead of text.
		virtual iw::color review_cell_color(const tasks::TaskRow&, size_t, const iw::color normal) const
		{
			return normal;
		}
		virtual icon_index review_cell_icon(const tasks::TaskRow&, size_t) const { return icon_index::none; }
		// Positions the drawn edits or the video the view shows over its own drawing.
		virtual void layout_hosted_controls() {}
		virtual void release_hosted_controls() {}
		virtual int tool_panel_width() const { return 400; }
		virtual bool panel_shows_targets() const { return uses_plan(); }
		// libdesktop elements the view draws over its own drawing, beyond its text fields: a video.
		virtual void visit_hosted_elements(core::function_ref<void(::ui::element&)>) const {}

		// False means the view has no reviewed plan, so no analysis and no runner.
		virtual bool uses_plan() const { return true; }

		// The area beside the controls panel. The default draws the review list.
		virtual void draw_content(const ui::CanvasRenderer& renderer, app::recti bounds);
		virtual bool content_mouse(ui::MouseMessage message, const ui::MouseInput& input);
		virtual bool content_key(const ui::KeyInput& input);
		virtual bool content_key_first(const ui::KeyInput&) const { return false; }
		virtual bool content_dragging() const { return false; }
		virtual void cancel_content_drag() {}
		virtual void content_tick() {}
		// The panel raises anything needing a window; the base handles folder pickers and choices.
		virtual void control_activated(ui::Control& control);
		virtual void controls_changed();
		virtual void work_state_changed(bool) {}
		virtual bool confirm_cancel_close();
		bool control_key(const ui::KeyInput& input);
		// A drawn edit for the panel control controlId, which the view owns until remove_text_field: Escape leaves the
		// task, and Tab moves on from the control.
		ui::TextField& add_text_field(int controlId, ui::TextField::Options options);
		// The field for the panel control controlId; null where it has none.
		ui::TextField* text_field(int controlId) const;
		void remove_text_field(int controlId);
		// Diffractor's choice of what happens where a destination is taken: its question, then Block run, Skip and
		// Auto-rename as radio buttons, Auto-rename chosen. They take the ids first to first + 3.
		void add_collision_controls(int first, const std::function<void()>& changed);
		tasks::CollisionPolicy collision_policy(int first) const;

		void rebuild_controls();
		void invalidate();
		void refresh_commands();
		void set_status(std::wstring text);
		void ask_host_to_close() const
		{
			if (host_.closed) host_.closed();
		}
		std::filesystem::path choose_folder(std::wstring_view title) const;
		// A file to save to, of the kind the filter names, starting at proposed; none where the user cancelled.
		std::optional<std::filesystem::path> choose_save_path(std::wstring_view filterName, std::wstring_view pattern,
		                                                      const std::filesystem::path& proposed) const;
		void show_choice_popup(ui::Control& control);
		void show_error(std::wstring_view message) const;
		// A choice of the buttons given, over the window; the id of the one pressed, or 0.
		int ask(std::wstring_view heading, std::wstring_view message,
		        const std::vector<std::pair<int, std::wstring>>& buttons, int defaultId, bool warning) const;
		int metric(const int value) const { return ui::scale_metric(value, dpi_); }
		// Whether the task hears its window: from attach until dispose, or until the window goes.
		bool attached() const { return attached_; }
		// What the task's workers, its commands and its queued tasks come back through: nothing once it has gone.
		const ::platform::ui_scope& scope() const { return scope_; }

		// The pane the task draws in, which owns it.
		::ui::pane& pane_;
		ui::ControlPanel panel_;
		tasks::TaskPlan plan_;
		std::vector<std::filesystem::path> targets_;
		Host host_;
		unsigned int dpi_{96};
		bool finished_{};
		int modeId_{};
		app::recti contentBounds_;
		CommandPtr runCommand_;
		CommandPtr cancelCommand_;
		CommandPtr refreshCommand_;

	private:
		struct Thumbnail
		{
			int width{};
			int height{};
			std::vector<std::uint32_t> pixels;
		};

		void layout(const ui::CanvasRenderer& renderer);
		// The card, then the selection's thumbnails, what will happen to it and a divider, as Diffractor's panels open.
		void add_header();
		void draw_panel(const ui::CanvasRenderer& renderer) const;
		void draw_thumbnails(const ui::CanvasRenderer& renderer, app::recti bounds) const;
		void draw_review(const ui::CanvasRenderer& renderer) const;
		void draw_status(const ui::CanvasRenderer& renderer) const;
		// Sizes the review's columns to what they hold, as Diffractor's, the last taking what is left.
		void fit_columns(const ui::CanvasRenderer& renderer);
		app::recti column_bounds(app::recti row, size_t column) const;
		// The name of a button drawn as its symbol alone, in a bubble while the pointer is over it.
		void update_bubble();
		void ensure_row_visible(size_t row);
		void request_thumbnails();
		void update_command_state();
		void complete_pending_close();
		void cancel_drags();
		int row_height() const;
		static int scroller_max(const ::ui::scroller& scroller);
		static bool scroller_offset_by(::ui::scroller& scroller, int delta);
		ui::MouseInput pointer_at(core::pointi loc, ::platform::key_state keys, int wheel = 0) const;

		tasks::TaskRunner runner_;
		::ui::scroller reviewScroll_;
		::ui::scroller panelScroll_;
		std::vector<Thumbnail> thumbnails_;
		// The drawn edits over the panel's controls, each knowing the control it edits.
		std::vector<std::unique_ptr<ui::TextField>> fields_;
		std::uint64_t thumbnailGeneration_{};
		app::recti panelBounds_;
		app::recti panelGround_;
		app::recti panelSplitterColumn_;
		app::recti panelSplitterHandle_;
		app::recti reviewBounds_;
		app::recti reviewHeaderBounds_;
		app::recti statusBounds_;
		std::wstring statusText_;
		std::vector<Column> columns_;
		::ui::table_layout::columns tableColumns_;
		// What each column's heading and cells ask for, measured again when the review changes.
		std::vector<int> naturalWidths_;
		bool columnsStale_{true};
		::ui::bubble_window_ptr bubble_;
		int bubbleId_{};
		size_t runningRow_{};
		size_t completed_{};
		size_t total_{};
		int rowHeight_{};
		int panelWidth_{-1};
		bool analyzing_{};
		bool running_{};
		bool cancelling_{};
		bool closePending_{};
		bool closePrompt_{};
		bool optionsChangedDuringRun_{};
		bool panelCapture_{};
		bool hoveringPanelSplitter_{};
		bool draggingPanelSplitter_{};
		int panelSplitterStart_{-1};
		int panelSplitterGrab_{};
		bool leftButton_{};
		bool attached_{};
		// The scroll bar a drag holds: one of the two above.
		::ui::scroller* draggedScroll_{};
		int scrollGrab_{};
		int scrollStart_{};
		// Declared last, so it goes first.
		::platform::ui_scope scope_;
	};

	// A task in the pane it draws in, which owns it: what the window holds while the task shows.
	template <class Task> using TaskPane = ::ui::pane_of<Task>;

	// Task, made in a pane of its own with args, what its constructor takes after the pane.
	template <std::derived_from<TaskView> Task, class... Args> std::unique_ptr<TaskPane<Task>> make_task(Args&&... args)
	{
		return std::make_unique<TaskPane<Task>>(TaskView::pane_style(), std::forward<Args>(args)...);
	}
}
