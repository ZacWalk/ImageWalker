// ImageWalker by Zac Walker
// Implements the shared task surface that replaces Items while a task is open.

#include "TaskView.h"
#include "DesktopServices.h"
#include "Theme.h"
#include "Work.h"

#include <libdesktop/ui/compose.h>
#include <libdesktop/ui/dialogs.h>
#include <libdesktop/ui/input_manager.h>
#include <libdesktop/ui/table_headings.h>

#include <algorithm>
#include <cwctype>
#include <format>
#include <utility>

namespace iw
{
	namespace
	{
		// The selection's thumbnails as Diffractor's panels show them: up to seven, then how many more.
		constexpr int thumbnailDecode = 128;
		constexpr int thumbnailHeight = 72;
		constexpr size_t maximumThumbnails = 7;

		// The controls every task's panel opens with, numbered clear of each view's own.
		enum HeaderId
		{
			idHeaderCard = 9000,
			idHeaderThumbnails,
			idHeaderSummary,
			idHeaderDivider
		};

		const wchar_t* state_text(const tasks::RowState state)
		{
			switch (state)
			{
			case tasks::RowState::success: return L"Success";
			case tasks::RowState::failed: return L"Failed";
			case tasks::RowState::skipped: return L"Skipped";
			case tasks::RowState::notRun: return L"Not run";
			case tasks::RowState::blocked: return L"Blocked";
			case tasks::RowState::running: return L"Working...";
			default: return L"";
			}
		}

		// An edit inside the one-pixel edge a field draws round it.
		class EditField final : public ::ui::element
		{
		public:
			explicit EditField(::ui::edit_ptr edit) : edit_(std::move(edit)) {}

			void layout(render::measure_context& mc, const core::recti bounds_in) override
			{
				bounds = bounds_in;
				edit_->layout(mc, bounds_in.inflate(-1));
			}

			void render(render::draw_context& dc, const core::pointi element_offset) const override
			{
				dc.draw_rect(bounds.offset(element_offset), theme::to_color(theme::color_of(theme::Role::shadow)));
				render_children(dc, element_offset);
			}

			void visit_children(core::function_ref<void(::ui::element&)> visit) const override
			{
				if (edit_) visit(*edit_);
			}

		private:
			::ui::edit_ptr edit_;
		};
	}

	namespace ui
	{
		TextField::TextField(const int controlId, Options options) : controlId_(controlId), options_(std::move(options))
		{
			::ui::edit_styles styles;
			styles.cue = desktop::utf8(options_.cueBanner);
			styles.file_system_auto_complete = options_.folderCompletion;
			styles.font = options_.font;
			styles.capture_key_down = scope_.guard(
				[this](const ::platform::key pressed, const ::platform::key_state held) { return key(pressed, held); });
			auto typed = scope_.guard([this](const std::string& text)
			{
				if (const auto changed = options_.changed) changed(desktop::wide(text));
			});
			auto edit = ::ui::text_input(desktop::utf8(options_.text), std::move(typed), styles);
			edit_ = edit.get();
			field_ = std::make_unique<EditField>(std::move(edit));
			field_->is_visible(false);
		}

		void TextField::set_bounds(const app::recti bounds)
		{
			bounds_ = bounds;
		}

		void TextField::show(const bool visible)
		{
			// A hidden edit keeps no keyboard, or typing would land where nothing shows it.
			if (!visible)
				if (const auto input = edit_->input(); input && input->focused() == edit_) input->clear_focus();
			visible_ = visible;
			field_->is_visible(visible);
		}

		void TextField::set_focus()
		{
			edit_->focus();
		}

		bool TextField::has_focus() const
		{
			return edit_->has_focus();
		}

		std::wstring TextField::text() const
		{
			return desktop::wide(edit_->text());
		}

		void TextField::set_text(const std::wstring_view value)
		{
			edit_->text(desktop::utf8(value));
		}

		void TextField::type(const std::wstring_view value)
		{
			set_text(value);
			if (const auto changed = options_.changed) changed(std::wstring(value));
		}

		bool TextField::key(const ::platform::key key, const ::platform::key_state keys) const
		{
			if (keys.alt) return false;
			if (key == ::platform::key::enter)
			{
				if (const auto accepted = options_.accepted) accepted();
				return true;
			}
			if (key == ::platform::key::escape)
			{
				if (const auto escaped = options_.escaped) escaped();
				return true;
			}
			if (key == ::platform::key::tab)
			{
				if (const auto tabbed = options_.tabbed) tabbed(keys.shift);
				return true;
			}
			return false;
		}
	}

	TaskView::TaskView(::ui::pane& pane, ::platform::executor executor) : pane_(pane), runner_(std::move(executor))
	{
		reviewScroll_.moves_pixels = false;
		panelScroll_.moves_pixels = false;
		plan_.blockReason = L"Analyze to review the changes.";
	}

	::ui::frame_style TaskView::pane_style()
	{
		return theme::pane_style();
	}

	TaskView::~TaskView()
	{
		runner_.invalidate();
	}

	void TaskView::attach(Host host)
	{
		host_ = std::move(host);
		attached_ = true;
		dpi_ = ui::frame_dpi(pane_.frame());
		panel_.set_dpi(dpi_);
		panel_.set_invalidate_handler([this] { invalidate(); });
		panel_.set_activate_handler([this](ui::Control& control) { control_activated(control); });
		columns_ = review_columns();

		// What the host does with each may close the task, which then lasts until the call returns.
		runner_.progress = [this](const tasks::TaskRunner::Phase phase, const size_t complete, const size_t total)
		{
			const ::platform::dispatch_scope dispatching;
			const auto generation = runner_.generation();
			completed_ = complete;
			total_ = total;
			if (host_.progress) host_.progress(complete, total);
			if (generation != runner_.generation()) return;
			set_status(cancelling_ ? L"Cancelling..."
			           : phase == tasks::TaskRunner::Phase::analyzing
			               ? L"Analyzing..."
			               : std::format(L"Processing... {} of {}", complete, total));
		};
		runner_.rowProgress = [this](const size_t index, const tasks::TaskRow& row)
		{
			if (index >= plan_.rows.size()) return;
			plan_.rows[index] = row;
			if (row.state == tasks::RowState::running)
			{
				runningRow_ = index;
				ensure_row_visible(index);
			}
			else if (runningRow_ == index) runningRow_ = plan_.rows.size();
			invalidate();
		};
		runner_.analyzed = [this](tasks::TaskPlan plan)
		{
			const ::platform::dispatch_scope dispatching;
			const auto generation = runner_.generation();
			plan_ = std::move(plan);
			analyzing_ = false;
			cancelling_ = false;
			finished_ = false;
			columns_ = review_columns();
			columnsStale_ = true;
			set_status(analysis_summary());
			if (generation != runner_.generation()) return;
			update_command_state();
			if (generation != runner_.generation()) return;
			if (host_.progress) host_.progress(0, 0);
			invalidate();
			complete_pending_close();
		};
		runner_.finished = [this](tasks::TaskPlan plan)
		{
			const ::platform::dispatch_scope dispatching;
			const auto generation = runner_.generation();
			// The host may start a new review while refreshing changed folders.
			// Its result reference must not point into that mutable view state.
			const auto completedPlan = std::move(plan);
			plan_ = completedPlan;
			running_ = false;
			cancelling_ = false;
			finished_ = true;
			// The third column becomes Status once there are results to show.
			columns_ = review_columns();
			columnsStale_ = true;
			const auto result = tasks::summarize_results(plan_);
			plan_.blockReason = optionsChangedDuringRun_ ? L"Options changed. Analyze again before running."
			                                             : L"Analyze again before running.";
			const auto status = result + (optionsChangedDuringRun_ ? L" - Options changed. Analyze again." : L"");
			optionsChangedDuringRun_ = false;
			panel_.set_interactive(true);
			work_state_changed(false);
			if (const auto callback = host_.completed) callback(completedPlan);
			if (generation != runner_.generation()) return;
			set_status(status);
			if (generation != runner_.generation()) return;
			if (host_.progress) host_.progress(0, 0);
			if (generation != runner_.generation()) return;
			update_command_state();
			invalidate();
			complete_pending_close();
		};
		rebuild_controls();
	}

	void TaskView::set_dpi(const unsigned int dpi)
	{
		dpi_ = dpi ? dpi : 96;
		panel_.set_dpi(dpi_);
		columnsStale_ = true;
		invalidate();
	}

	bool TaskView::dispose()
	{
		if (busy()) return false;
		const ::platform::dispatch_scope dispatching;
		runner_.invalidate();
		++thumbnailGeneration_;
		if (bubble_) bubble_->hide();
		if (panelCapture_ || draggingPanelSplitter_ || draggedScroll_)
		{
			cancel_drags();
			pane_.frame().capture_pointer(false);
		}
		release_hosted_controls();
		fields_.clear();
		attached_ = false;
		return true;
	}

	void TaskView::set_targets(std::vector<std::filesystem::path> targets)
	{
		if (targets_ == targets) return;
		targets_ = std::move(targets);
		if (panel_shows_targets()) request_thumbnails();
		// The panel already shows the selection: what will happen to it now says the new count.
		if (auto* summary = panel_.find(idHeaderSummary)) summary->label = selection_summary();
		if (attached_ && uses_plan()) controls_changed();
		else
		{
			runner_.invalidate();
			plan_ = {};
			plan_.blockReason = L"Analyze to review the changes.";
		}
	}

	void TaskView::invalidate()
	{
		pane_.frame().invalidate();
	}

	void TaskView::set_status(std::wstring text)
	{
		const ::platform::dispatch_scope dispatching;
		statusText_ = std::move(text);
		if (host_.status) host_.status(statusText_);
		invalidate();
	}

	void TaskView::rebuild_controls()
	{
		const int focused = panel_.focused_id();
		if (panelCapture_) pane_.frame().capture_pointer(false);
		panel_.clear();
		add_header();
		build_controls();
		panel_.focus(focused);
		invalidate();
	}

	void TaskView::add_header()
	{
		if (const auto name = heading(); !name.empty())
		{
			ui::Control card;
			card.id = idHeaderCard;
			card.kind = ui::ControlKind::card;
			card.icon = icon();
			card.label = name;
			card.text = description();
			panel_.add(std::move(card));
		}
		if (!panel_shows_targets() || targets_.empty()) return;
		ui::Control thumbnails;
		thumbnails.id = idHeaderThumbnails;
		thumbnails.kind = ui::ControlKind::custom;
		thumbnails.height = thumbnailHeight;
		thumbnails.draw = [this](const ui::CanvasRenderer& renderer, const app::recti bounds)
		{
			draw_thumbnails(renderer, bounds);
		};
		panel_.add(std::move(thumbnails));
		ui::Control summary;
		summary.id = idHeaderSummary;
		summary.kind = ui::ControlKind::label;
		summary.label = selection_summary();
		panel_.add(std::move(summary));
		ui::Control divider;
		divider.id = idHeaderDivider;
		divider.kind = ui::ControlKind::separator;
		panel_.add(std::move(divider));
	}

	void TaskView::add_collision_controls(const int first, const std::function<void()>& changed)
	{
		ui::Control question;
		question.id = first;
		question.kind = ui::ControlKind::label;
		question.label = L"If the destination already exists:";
		panel_.add(std::move(question));
		int id = first;
		for (const auto* label : {L"Block run", L"Skip", L"Auto-rename"})
		{
			ui::Control choice;
			choice.id = ++id;
			choice.kind = ui::ControlKind::radio;
			choice.label = label;
			choice.group = first;
			choice.indent = 1;
			// Auto-rename keeps what is there and still writes every row.
			choice.checked = id == first + 3;
			choice.changed = changed;
			panel_.add(std::move(choice));
		}
	}

	tasks::CollisionPolicy TaskView::collision_policy(const int first) const
	{
		const auto chosen = [this](const int id)
		{
			const auto* control = panel_.find(id);
			return control && control->checked;
		};
		if (chosen(first + 2)) return tasks::CollisionPolicy::skip;
		if (chosen(first + 3)) return tasks::CollisionPolicy::autoRename;
		return tasks::CollisionPolicy::block;
	}

	std::vector<CommandPtr> TaskView::commands()
	{
		// The window's bars hold these, and may run or ask them after the task has gone: through the task's scope, they
		// do nothing then.
		const auto blocked = scope_.guard([this]
		{
			auto reason = analysis_block_reason();
			if (reason.empty()) reason = run_block_reason();
			if (reason.empty() && finished_) reason = L"Analyze again before running.";
			if (reason.empty()) reason = plan_.blockReason;
			return desktop::utf8(reason);
		});
		if (!runCommand_)
		{
			const auto runs = scope_.guard([this] {
				return !busy() && !finished_ && plan_.can_run() && analysis_block_reason().empty() &&
				       run_block_reason().empty();
			});
			runCommand_ = make_command({.id = "task_run",
			                            .text = desktop::utf8(run_label()),
			                            .icon = icon_index::play,
			                            .barText = desktop::utf8(run_label()),
			                            .invoke = scope_.guard([this] { start_run(); }),
			                            .enabled = runs,
			                            .blocked = blocked});
		}
		if (!cancelCommand_)
			cancelCommand_ = make_command({.id = "task_cancel",
			                               .text = "Cancel",
			                               .icon = icon_index::cancel,
			                               .barText = "Cancel",
			                               .invoke = scope_.guard([this] { cancel(); }),
			                               .enabled = scope_.guard([this] { return busy() && !cancelling_; }),
			                               .visible = scope_.guard([this] { return busy(); })});
		if (!refreshCommand_)
		{
			const auto analyses = scope_.guard([this] { return !busy() && analysis_block_reason().empty(); });
			const auto unanalysable = scope_.guard([this] { return desktop::utf8(analysis_block_reason()); });
			refreshCommand_ = make_command({.id = "task_analyze",
			                                .text = desktop::utf8(refresh_label()),
			                                .icon = icon_index::refresh,
			                                .barText = desktop::utf8(refresh_label()),
			                                .invoke = scope_.guard([this] { analyze(); }),
			                                .enabled = analyses,
			                                .blocked = unanalysable});
		}
		return {refreshCommand_, cancelCommand_, runCommand_};
	}

	void TaskView::refresh_command_state()
	{
		for (const auto& command : commands())
			if (command) command->refresh();
	}

	void TaskView::update_command_state()
	{
		if (host_.refreshChrome) host_.refreshChrome();
	}

	void TaskView::refresh_commands()
	{
		update_command_state();
	}

	void TaskView::initialize()
	{
		pane_.frame().focus();
		if (!uses_plan()) return;
		if (auto_analyze()) analyze();
		else
		{
			set_status(L"Analyze to review the changes.");
			update_command_state();
		}
	}

	void TaskView::analyze()
	{
		if (!uses_plan() || busy() || closePending_) return;
		const ::platform::dispatch_scope dispatching;
		const auto generation = runner_.invalidate();
		if (const auto reason = analysis_block_reason(); !reason.empty())
		{
			plan_ = {};
			plan_.blockReason = reason;
			finished_ = false;
			set_status(reason);
			update_command_state();
			return;
		}
		analyzing_ = true;
		cancelling_ = false;
		finished_ = false;
		plan_ = {};
		plan_.blockReason = L"Analysis is still running.";
		reviewScroll_.reset();
		set_status(L"Analyzing...");
		if (runner_.generation() != generation) return;
		update_command_state();
		if (runner_.generation() != generation) return;
		bool queued = false;
		try
		{
			auto analyzer = make_analyzer();
			if (runner_.generation() != generation) return;
			if (cancelling_)
			{
				plan_.blockReason = L"Analysis cancelled. Analyze again before running.";
				const auto callback = runner_.analyzed;
				if (callback) callback(plan_);
				return;
			}
			queued = runner_.analyze(std::move(analyzer));
		}
		catch (...)
		{
		}
		if (!queued)
		{
			analyzing_ = false;
			cancelling_ = false;
			plan_.blockReason = L"Analysis could not start. Try Analyze again.";
			set_status(plan_.blockReason);
		}
		else if (cancelling_) runner_.cancel();
		update_command_state();
		invalidate();
		if (!queued) complete_pending_close();
	}

	std::wstring TaskView::analysis_summary() const
	{
		const auto summary = selection_summary();
		if (summary.empty())
		{
			if (!plan_.can_run()) return plan_.blockReason;
			const auto collisions = tasks::describe_collisions(plan_);
			return std::format(L"{} item{}{}{}", plan_.rows.size(), plan_.rows.size() == 1 ? L"" : L"s",
			                   collisions.empty() ? L"" : L" - ", collisions);
		}
		// What the run will do, then what stands in its way or what becomes of the collisions, as Diffractor's says.
		const auto detail = plan_.can_run() ? tasks::describe_collisions(plan_) : plan_.blockReason;
		return detail.empty() ? summary : summary + L"   " + detail;
	}

	void TaskView::start_run()
	{
		if (busy() || closePending_ || finished_ || !plan_.can_run() || !analysis_block_reason().empty() ||
		    !run_block_reason().empty())
			return;
		const ::platform::dispatch_scope dispatching;
		const auto generation = runner_.generation();
		running_ = true;
		cancelling_ = false;
		optionsChangedDuringRun_ = false;
		completed_ = 0;
		runningRow_ = plan_.rows.size();
		if (panelCapture_) pane_.frame().capture_pointer(false);
		panel_.set_interactive(false);
		work_state_changed(true);
		set_status(L"Processing...");
		update_command_state();
		bool queued = false;
		try
		{
			auto options = build_run_options();
			if (runner_.generation() != generation) return;
			if (cancelling_)
			{
				auto result = plan_;
				for (auto& row : result.rows)
					if (row.state == tasks::RowState::ready) row.state = tasks::RowState::notRun;
				const auto callback = runner_.finished;
				if (callback) callback(std::move(result));
				return;
			}
			queued = runner_.run(plan_, std::move(options));
		}
		catch (...)
		{
		}
		if (!queued)
		{
			running_ = false;
			cancelling_ = false;
			panel_.set_interactive(true);
			work_state_changed(false);
			plan_.blockReason = L"The operation could not start. Analyze again before running.";
			set_status(plan_.blockReason);
		}
		else if (cancelling_) runner_.cancel();
		update_command_state();
		invalidate();
		if (!queued) complete_pending_close();
	}

	void TaskView::cancel()
	{
		if (!busy()) return;
		cancelling_ = true;
		runner_.cancel();
		set_status(L"Cancelling...");
		update_command_state();
	}

	bool TaskView::request_close()
	{
		if (closePrompt_) return false;
		if (!busy()) return true;
		if (closePending_) return false;
		const ::platform::dispatch_scope dispatching;
		closePrompt_ = true;
		const bool confirmed = confirm_cancel_close();
		closePrompt_ = false;
		if (!confirmed) return false;
		if (!busy()) return true;
		closePending_ = true;
		cancel();
		return false;
	}

	bool TaskView::confirm_cancel_close()
	{
		return ask(L"This operation is still running.",
		           L"Closing now stops work that has not been done yet. Work already completed stays.",
		           {{1, L"Cancel operation"}, {2, L"Keep running"}}, 2, true) == 1;
	}

	int TaskView::ask(const std::wstring_view heading, const std::wstring_view message,
	                  const std::vector<std::pair<int, std::wstring>>& buttons, const int defaultId,
	                  const bool warning) const
	{
		::platform::choice_definition definition;
		definition.title = desktop::utf8(title());
		definition.heading = desktop::utf8(heading);
		definition.message = desktop::utf8(message);
		for (const auto& [id, label] : buttons) definition.buttons.emplace_back(id, desktop::utf8(label));
		definition.default_id = defaultId;
		definition.warning = warning;
		return ::ui::show_choice(pane_.frame(), definition);
	}

	void TaskView::show_error(const std::wstring_view message) const
	{
		::ui::show_message_box(pane_.frame(), desktop::utf8(message), desktop::utf8(title()),
		                       {::platform::message_box_buttons::ok, ::platform::message_box_icon::error});
	}

	void TaskView::complete_pending_close()
	{
		if (!closePending_ || busy()) return;
		closePending_ = false;
		ask_host_to_close();
	}

	void TaskView::controls_changed()
	{
		const ::platform::dispatch_scope dispatching;
		if (running_)
		{
			optionsChangedDuringRun_ = true;
			cancel();
			return;
		}
		// Any control change discards the plan: a stale review must never reach Run.
		runner_.invalidate();
		analyzing_ = false;
		cancelling_ = false;
		plan_ = {};
		plan_.blockReason = L"Analyze to review the changes.";
		finished_ = false;
		if (closePending_) complete_pending_close();
		else if (auto_analyze()) analyze();
		else
		{
			set_status(L"Analyze to review the changes.");
			update_command_state();
			invalidate();
		}
	}

	std::filesystem::path TaskView::choose_folder(const std::wstring_view title) const
	{
		core::folder_path chosen;
		if (!::platform::browse_for_folder(::ui::native_window(pane_.frame()), chosen, desktop::utf8(title))) return {};
		return ::platform::to_stream_path(chosen);
	}

	std::optional<std::filesystem::path> TaskView::choose_save_path(const std::wstring_view filterName,
	                                                                const std::wstring_view pattern,
	                                                                const std::filesystem::path& proposed) const
	{
		core::file_path selected(desktop::utf8_path(proposed));
		const std::vector<::platform::file_dialog_filter> filters{{desktop::utf8(filterName), desktop::utf8(pattern)}};
		if (!::platform::prompt_for_save_path(selected, filters)) return std::nullopt;
		return ::platform::to_stream_path(selected);
	}
	void TaskView::show_choice_popup(ui::Control& control)
	{
		if (control.choices.empty()) return;
		std::vector<::ui::command_ptr> rows;
		rows.reserve(control.choices.size());
		for (size_t index = 0; index < control.choices.size(); ++index)
		{
			auto row = std::make_shared<::ui::command>();
			row->text = desktop::utf8(control.choices[index]);
			row->checked = control.value == static_cast<int>(index);
			row->checkable = true;
			const int chosen = static_cast<int>(index);
			// The menu holds its rows, which choose only while the task is there.
			row->invoke = scope_.guard([this, id = control.id, chosen]
			{
				auto* target = panel_.find(id);
				if (!target || !target->enabled || !panel_.interactive() || target->value == chosen) return;
				target->value = chosen;
				const auto changed = target->changed;
				invalidate();
				if (changed) changed();
			});
			rows.push_back(std::move(row));
		}
		const auto origin = pane_.frame().client_to_screen({control.hit.x, control.hit.y});
		pane_.frame().track_menu({origin.x, origin.y, origin.x + control.hit.width, origin.y + control.hit.height},
		                         rows);
	}

	void TaskView::control_activated(ui::Control& control)
	{
		switch (control.kind)
		{
		case ui::ControlKind::choice: show_choice_popup(control); break;
		case ui::ControlKind::folder:
		{
			const int id = control.id;
			const auto label = control.label;
			if (const auto chosen = choose_folder(label); !chosen.empty())
			{
				auto* target = panel_.find(id);
				if (!target || !target->enabled || target->text == chosen.wstring()) break;
				target->text = chosen.wstring();
				const auto changed = target->changed;
				invalidate();
				if (changed) changed();
			}
			break;
		}
		default:
			const auto changed = control.changed;
			if (changed) changed();
			break;
		}
	}

	std::wstring TaskView::review_cell(const tasks::TaskRow& row, const size_t column) const
	{
		switch (column)
		{
		case 0: return row.source.filename().wstring();
		case 1: return row.destination.filename().wstring();
		default:
			if (finished_ || running_)
			{
				const std::wstring status = state_text(row.state);
				const auto& outcome = row.detail.empty() ? row.change : row.detail;
				return outcome.empty() ? status : status + L" - " + outcome;
			}
			return row.change;
		}
	}

	int TaskView::row_height() const
	{
		return rowHeight_ ? rowHeight_ : metric(30);
	}

	int TaskView::scroller_max(const ::ui::scroller& scroller)
	{
		return (std::max)(0, scroller.scroll_extent().cy - scroller.client_bounds().height());
	}

	bool TaskView::scroller_offset_by(::ui::scroller& scroller, const int delta)
	{
		const int before = scroller.scroll_offset().y;
		const int next = std::clamp(before + delta, 0, scroller_max(scroller));
		if (next == before) return false;
		scroller.scroll_offset({0, next});
		return true;
	}

	void TaskView::layout(const ui::CanvasRenderer& renderer)
	{
		const app::recti client = ui::client_rect(pane_.frame());
		const int scrollWidth = metric(render::measure_context::base_scroll_width);
		const int minPanel = metric(200);
		const int maxPanel = (std::max)(minPanel, client.width - metric(200) - scrollWidth);
		const int desired = panelWidth_ > 0 ? metric(panelWidth_) : metric(tool_panel_width());
		const int panel = std::clamp(desired, minPanel, maxPanel);
		const int panelLeft = (std::max)(0, client.width - panel);
		const int gap = metric(8);
		const int line = (std::max)(metric(16), renderer.measure_text(L"Wg").height);
		rowHeight_ = line + metric(14);
		// A task in the window has its status on the window's status bar.
		const int statusHeight = host_.status ? 0 : line + metric(8);
		// Single Diffractor divider column between content/review and tool panel: upper half resizes the panel, lower
		// half scrolls the review list when it overflows.
		const int colLeft = (std::max)(0, panelLeft - scrollWidth);
		panelSplitterColumn_ = {colLeft, 0, (std::min)(scrollWidth, panelLeft), client.height};
		// The panel stands on the dialogs' shade from the pane's top to its foot, its scroll bar at its edge, as
		// Diffractor's.
		panelGround_ = {panelLeft, 0, client.width - panelLeft, client.height};
		const app::recti panelArea{panelLeft, gap, panel, (std::max)(0, client.height - gap * 2)};
		const int inset = metric(14);
		// The panel is laid out at its scrolled position, so hit testing and drawing agree.
		panelBounds_ = {panelArea.x + inset, panelArea.y - panelScroll_.scroll_offset().y,
		                (std::max)(0, panelArea.width - inset * 2 - scrollWidth), panelArea.height};
		panel_.layout(panelBounds_, renderer);
		const int previousOffset = panelScroll_.scroll_offset().y;
		const int panelContentH = panel_.content_height() + gap;
		const bool panelCanScroll = panelContentH > panelArea.height && panelArea.height > 0;
		const core::recti panelScrollRect = panelCanScroll ? core::recti{panelArea.right() - scrollWidth, panelArea.y,
		                                                                 panelArea.right(), panelArea.bottom()}
		                                                   : core::recti{};
		panelScroll_.layout({panelBounds_.width, panelContentH}, static_cast<core::recti>(panelArea), panelScrollRect);
		if (previousOffset != panelScroll_.scroll_offset().y)
		{
			panelBounds_.y = panelArea.y - panelScroll_.scroll_offset().y;
			panel_.layout(panelBounds_, renderer);
		}

		const app::recti content{gap, gap, (std::max)(0, panelSplitterColumn_.x - gap * 2), panelArea.height};
		reviewHeaderBounds_ = {content.x, content.y, content.width, line + metric(18)};
		statusBounds_ = {content.x, content.bottom() - statusHeight, content.width, statusHeight};
		reviewBounds_ = {content.x, reviewHeaderBounds_.bottom() + metric(4), content.width,
		                 (std::max)(0, statusBounds_.y - reviewHeaderBounds_.bottom() - metric(8))};
		contentBounds_ = {content.x, content.y, content.width, (std::max)(0, statusBounds_.y - content.y - metric(4))};
		const int reviewContentH = static_cast<int>(plan_.rows.size()) * row_height();
		const bool reviewCanScroll = uses_plan() && reviewContentH > reviewBounds_.height && reviewBounds_.height > 0;
		const auto splitParts = ::ui::split_scroll_column(static_cast<core::recti>(panelSplitterColumn_),
		                                                  reviewCanScroll);
		panelSplitterHandle_ = splitParts.handle;
		reviewScroll_.layout({reviewBounds_.width, reviewContentH}, static_cast<core::recti>(reviewBounds_),
		                     splitParts.scroll);
		fit_columns(renderer);
		layout_hosted_controls();
	}

	void TaskView::fit_columns(const ui::CanvasRenderer& renderer)
	{
		const int padding = metric(8);
		if (columnsStale_ || naturalWidths_.size() != columns_.size())
		{
			naturalWidths_.assign(columns_.size(), 0);
			for (size_t column = 0; column < columns_.size(); ++column)
				naturalWidths_[column] = renderer.measure_text(columns_[column].title).width;
			// Enough rows to size the columns as they read, without measuring a huge review on every change.
			const size_t sampled = (std::min)(plan_.rows.size(), size_t{200});
			for (size_t index = 0; index < sampled; ++index)
				for (size_t column = 0; column < columns_.size(); ++column)
				{
					const auto& row = plan_.rows[index];
					const int width = review_cell_icon(row, column) != icon_index::none
					                      ? metric(20)
					                      : renderer.measure_text(review_cell(row, column)).width;
					naturalWidths_[column] = (std::max)(naturalWidths_[column], width);
				}
			for (auto& width : naturalWidths_) width += padding * 2;
			columnsStale_ = false;
		}
		tableColumns_.layout(naturalWidths_, (std::max)(0, reviewBounds_.width), metric(24));
	}

	app::recti TaskView::column_bounds(const app::recti row, const size_t column) const
	{
		const auto& widths = tableColumns_.widths();
		if (column >= widths.size()) return {};
		int x = row.x;
		for (size_t scan = 0; scan < column; ++scan) x += widths[scan];
		const int padding = metric(8);
		return {x + padding, row.y, (std::max)(0, widths[column] - padding * 2), row.height};
	}

	void TaskView::ensure_row_visible(const size_t row)
	{
		const int height = row_height();
		const int top = static_cast<int>(row) * height;
		const int viewport = reviewScroll_.client_bounds().height();
		if (viewport <= 0) return;
		const int current = reviewScroll_.scroll_offset().y;
		if (top < current) reviewScroll_.scroll_offset({0, top});
		else if (top + height > current + viewport)
			reviewScroll_.scroll_offset({0, (std::min)(scroller_max(reviewScroll_), top + height - viewport)});
		invalidate();
	}

	void TaskView::draw_panel(const ui::CanvasRenderer& renderer) const
	{
		const int viewportH = panelScroll_.client_bounds().height();
		const app::recti clip{panelGround_.x, metric(8), panelGround_.width,
		                      viewportH > 0 ? viewportH : panelBounds_.height};
		renderer.clip(clip);
		panel_.draw(renderer);
		renderer.reset_clip();
		if (auto* const dc = renderer.context()) panelScroll_.draw_scroll(*dc);
	}

	void TaskView::draw_thumbnails(const ui::CanvasRenderer& renderer, const app::recti bounds) const
	{
		// Diffractor's strip: each picture its own shape at the strip's height, the strip centred, and after the last
		// how many more the selection holds.
		const size_t overflow = targets_.size() > thumbnails_.size() ? targets_.size() - thumbnails_.size() : 0;
		std::vector<app::sizei> shapes;
		shapes.reserve(thumbnails_.size() + (overflow ? 1 : 0));
		for (const auto& thumbnail : thumbnails_)
			shapes.push_back(thumbnail.width > 0 && thumbnail.height > 0 ? app::sizei{thumbnail.width, thumbnail.height}
			                                                             : app::sizei{4, 3});
		if (overflow) shapes.push_back(shapes.empty() ? app::sizei{16, 9} : shapes.back());
		if (shapes.empty() || bounds.height <= 0) return;
		const int spacing = metric(4);
		const int slot = (std::max)(1, bounds.width * 2 / static_cast<int>(shapes.size()));
		std::vector<app::sizei> sizes;
		int total = 0;
		for (const auto shape : shapes)
		{
			const double scale = (std::min)(static_cast<double>(slot) / shape.width,
			                                static_cast<double>(bounds.height) / shape.height);
			sizes.push_back({(std::max)(1, static_cast<int>(shape.width * scale)),
			                 (std::max)(1, static_cast<int>(shape.height * scale))});
			total += sizes.back().width + spacing;
		}
		total -= spacing;
		if (total > bounds.width)
		{
			// Too many to fit: each gives up its share of the width.
			const double scale = static_cast<double>(bounds.width - spacing * static_cast<int>(sizes.size() - 1)) /
			                     (total - spacing * static_cast<int>(sizes.size() - 1));
			total = 0;
			for (auto& size : sizes)
			{
				size = {(std::max)(1, static_cast<int>(size.width * scale)),
				        (std::max)(1, static_cast<int>(size.height * scale))};
				total += size.width + spacing;
			}
			total -= spacing;
		}
		int x = bounds.x + (std::max)(0, (bounds.width - total) / 2);
		for (size_t index = 0; index < sizes.size(); ++index)
		{
			const app::recti cell{x, bounds.y + (bounds.height - sizes[index].height) / 2, sizes[index].width,
			                      sizes[index].height};
			x += sizes[index].width + spacing;
			if (index >= thumbnails_.size())
			{
				renderer.fill(cell, theme::color_of(theme::Role::face));
				renderer.text(std::format(L"+{}", overflow), cell, theme::color_of(theme::Role::windowText),
				              ui::TextFormat::center | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
				continue;
			}
			const auto& thumbnail = thumbnails_[index];
			if (thumbnail.width > 0 && thumbnail.height > 0)
				renderer.image({thumbnail.width, thumbnail.height, thumbnail.pixels, false, 0}, cell);
			else renderer.fill(cell, theme::color_of(theme::Role::face));
		}
	}

	void TaskView::draw_review(const ui::CanvasRenderer& renderer) const
	{
		const color text = theme::color_of(theme::Role::windowText);
		const color gray = theme::color_of(theme::Role::grayText);
		auto* const draw = renderer.context();

		if (draw && !columns_.empty())
		{
			// The band of headings every headed table shares, rounded and shaded, as Diffractor's review lists.
			std::vector<::ui::table_heading> headings;
			std::vector<::ui::table_heading_cell> cells;
			std::vector<core::recti> dividers;
			int x = reviewHeaderBounds_.x;
			const auto& widths = tableColumns_.widths();
			for (size_t column = 0; column < columns_.size() && column < widths.size(); ++column)
			{
				headings.push_back({.title = desktop::utf8(columns_[column].title), .sortable = false});
				const app::recti cell{x, reviewHeaderBounds_.y, widths[column], reviewHeaderBounds_.height};
				cells.push_back({static_cast<core::recti>(cell),
				                 static_cast<core::recti>(column_bounds(reviewHeaderBounds_, column))});
				x += widths[column];
				if (column + 1 < columns_.size())
					dividers.push_back(static_cast<core::recti>(
						app::recti{x - metric(2), reviewHeaderBounds_.y, metric(4), reviewHeaderBounds_.height}));
			}
			::ui::draw_table_headings(*draw, static_cast<core::recti>(reviewHeaderBounds_), headings, cells, dividers,
			                          {}, -1, -1);
		}
		const app::recti viewport = reviewBounds_;

		if (plan_.rows.empty())
		{
			renderer.text(analyzing_ ? L"Analyzing..." : L"Nothing to review yet.", viewport, gray,
			              ui::TextFormat::center | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine);
			if (draw) reviewScroll_.draw_scroll(*draw);
			return;
		}

		const int height = row_height();
		const int reviewOffset = reviewScroll_.scroll_offset().y;
		const size_t first = static_cast<size_t>((std::max)(0, reviewOffset) / height);
		const size_t last = (std::min)(plan_.rows.size(), first + static_cast<size_t>(viewport.height / height) + 2);
		renderer.clip(viewport);
		for (size_t index = first; index < last; ++index)
		{
			const auto& row = plan_.rows[index];
			const app::recti bounds{viewport.x, viewport.y + static_cast<int>(index) * height - reviewOffset,
			                        viewport.width, height};
			// The row being worked on is picked out; every other row is shaded, as Diffractor's rows.
			const bool active = running_ && index == runningRow_;
			if (active) renderer.rounded(bounds, theme::color_of(theme::Role::highlight), metric(4));
			else if (index % 2 && draw) ::ui::table_layout::draw_row_stripe(*draw, static_cast<core::recti>(bounds));
			const color normal = active ? theme::color_of(theme::Role::highlightText)
			                     : row.state == tasks::RowState::blocked || row.state == tasks::RowState::failed
			                         ? theme::color_of(theme::Role::warningText)
			                     : row.state == tasks::RowState::skipped || row.state == tasks::RowState::notRun ? gray
			                                                                                                     : text;
			for (size_t column = 0; column < columns_.size(); ++column)
			{
				const auto cell = column_bounds(bounds, column);
				const auto ink = active ? normal : review_cell_color(row, column, normal);
				if (const auto symbol = review_cell_icon(row, column); symbol != icon_index::none)
				{
					renderer.icon(symbol, cell, ink);
					continue;
				}
				renderer.text(review_cell(row, column), cell, ink,
				              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
				                  (columns_[column].path ? ui::TextFormat::pathEllipsis : ui::TextFormat::endEllipsis));
			}
		}
		renderer.reset_clip();
		if (draw) reviewScroll_.draw_scroll(*draw);
	}

	std::wstring TaskView::status_line() const
	{
		auto reason = !busy() && !finished_ ? analysis_block_reason() : std::wstring{};
		if (reason.empty() && !busy() && !finished_) reason = run_block_reason();
		return reason.empty() ? statusText_ : reason;
	}

	void TaskView::draw_status(const ui::CanvasRenderer& renderer) const
	{
		if (statusBounds_.height <= 0) return;
		const auto text = status_line();
		const bool blocked = text != statusText_ || (uses_plan() && !plan_.can_run() && !finished_ && !text.empty());
		renderer.text(text, statusBounds_,
		              blocked ? theme::color_of(theme::Role::warningText) : theme::color_of(theme::Role::windowText),
		              ui::TextFormat::left | ui::TextFormat::verticalCenter | ui::TextFormat::singleLine |
		                  ui::TextFormat::endEllipsis);
	}
	void TaskView::draw_content(const ui::CanvasRenderer& renderer, app::recti)
	{
		draw_review(renderer);
	}

	bool TaskView::content_mouse(const ui::MouseMessage message, const ui::MouseInput& input)
	{
		if (message != ui::MouseMessage::wheel) return false;
		if (scroller_offset_by(reviewScroll_, -input.wheelDelta / 2)) invalidate();
		return true;
	}

	bool TaskView::content_key(const ui::KeyInput& input)
	{
		using key = ::platform::key;
		if (input.key == key::down) scroller_offset_by(reviewScroll_, row_height());
		else if (input.key == key::up) scroller_offset_by(reviewScroll_, -row_height());
		else if (input.key == key::page_down) scroller_offset_by(reviewScroll_, reviewScroll_.client_bounds().height());
		else if (input.key == key::page_up) scroller_offset_by(reviewScroll_, -reviewScroll_.client_bounds().height());
		else if (input.key == key::home) reviewScroll_.reset();
		else if (input.key == key::end) reviewScroll_.scroll_offset({0, scroller_max(reviewScroll_)});
		else return false;
		invalidate();
		return true;
	}

	void TaskView::on_window_layout(render::measure_context& mc, core::sizei, const bool is_minimized)
	{
		if (is_minimized) return;
		dpi_ = ui::measure_dpi(mc);
		panel_.set_dpi(dpi_);
		const ui::CanvasRenderer measure(mc);
		layout(measure);
		for (const auto& field : fields_)
			if (field->visible()) field->element()->layout(mc, static_cast<core::recti>(field->bounds()));
	}

	void TaskView::on_window_paint(render::draw_context& dc)
	{
		const auto colors = theme::frame_colors();
		dc.colors.background = colors.background;
		dc.colors.foreground = colors.foreground;
		dc.colors.selected = colors.selected;
		const ui::CanvasRenderer renderer(dc);
		const app::recti client = ui::client_rect(pane_.frame());
		renderer.fill(client, theme::color_of(theme::Role::window));
		layout(renderer);
		renderer.fill(panelGround_, ui::panel_background());
		draw_content(renderer, contentBounds_);
		if (!panelSplitterHandle_.is_empty())
			::ui::draw_splitter_handle(dc, static_cast<core::recti>(panelSplitterHandle_),
			                           metric(render::measure_context::base_scroll_width),
			                           hoveringPanelSplitter_ || draggingPanelSplitter_, draggingPanelSplitter_, false);
		draw_panel(renderer);
		draw_status(renderer);
		// The text fields and whatever else the view hosts are drawn over its own drawing, where it placed them.
		for (const auto& field : fields_)
		{
			if (!field->visible()) continue;
			field->element()->layout(dc, static_cast<core::recti>(field->bounds()));
			field->element()->render(dc, {});
		}
		visit_hosted_elements([&dc](::ui::element& element)
		{
			if (element.is_visible()) element.render(dc, {});
		});
	}

	// The window holding the task has gone: it hears nothing more, and its work is let go.
	void TaskView::on_window_destroy()
	{
		const ::platform::dispatch_scope dispatching;
		runner_.invalidate();
		++thumbnailGeneration_;
		if (bubble_) bubble_->hide();
		bubble_.reset();
		analyzing_ = running_ = cancelling_ = closePending_ = false;
		attached_ = false;
	}

	void TaskView::update_bubble()
	{
		const auto* control = panel_.find(panel_.hot_id());
		if (!control || !control->symbolOnly || control->label.empty() || panel_.dragging())
		{
			if (bubble_ && bubbleId_) bubble_->hide();
			bubbleId_ = 0;
			return;
		}
		// Once per visit: a press hides it until the pointer moves to another button.
		if (bubbleId_ == control->id) return;
		bubbleId_ = control->id;
		if (!bubble_) bubble_ = pane_.frame().create_bubble();
		if (!bubble_) return;
		const auto origin = pane_.frame().client_to_screen({control->hit.x, control->hit.y});
		bubble_->show(std::make_unique<::ui::text_element>(desktop::utf8(control->label), render::font_face::dialog,
		                                                   render::text_style::single_line, ::ui::element_options{}),
		              {origin.x, origin.y, origin.x + control->hit.width, origin.y + control->hit.height}, -1, 200,
		              false);
	}

	void TaskView::visit_elements(core::function_ref<void(::ui::element&, core::pointi)> visit)
	{
		// By index, as what a field's element hears may take fields away.
		for (size_t index = 0; index < fields_.size(); ++index)
			if (const auto& field = fields_[index]; field->visible() && field->element()) visit(*field->element(), {});
		visit_hosted_elements([&visit](::ui::element& element) { visit(element, {}); });
	}

	void TaskView::tick()
	{
		content_tick();
	}

	ui::MouseInput TaskView::pointer_at(const core::pointi loc, const ::platform::key_state keys, const int wheel) const
	{
		return ui::mouse_input(pane_.frame(), loc, keys, leftButton_, wheel);
	}

	void TaskView::on_pointer_move(const ::platform::pointer_event& e)
	{
		pointer(ui::MouseMessage::move, pointer_at(e.loc, ::platform::current_key_state()));
	}

	void TaskView::on_pointer_down(const ::platform::pointer_event& e)
	{
		if (e.button == ::platform::pointer_button::left)
		{
			leftButton_ = true;
			pointer(ui::MouseMessage::leftButtonDown, pointer_at(e.loc, e.keys));
		}
		else if (e.button == ::platform::pointer_button::right)
		{
			pointer(ui::MouseMessage::rightButtonDown, pointer_at(e.loc, e.keys));
		}
	}

	void TaskView::on_pointer_up(const ::platform::pointer_event& e)
	{
		if (e.button == ::platform::pointer_button::left)
		{
			leftButton_ = false;
			pointer(ui::MouseMessage::leftButtonUp, pointer_at(e.loc, e.keys));
		}
		else if (e.button == ::platform::pointer_button::right)
		{
			pointer(ui::MouseMessage::rightButtonUp, pointer_at(e.loc, e.keys));
		}
	}

	void TaskView::on_double_click(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left) return;
		leftButton_ = true;
		pointer(ui::MouseMessage::leftButtonDoubleClick, pointer_at(e.loc, e.keys));
	}

	void TaskView::on_pointer_leave(const ::platform::pointer_event& /*e*/)
	{
		pointer(ui::MouseMessage::leave, {});
	}

	bool TaskView::on_wheel(const ::platform::wheel_event& e)
	{
		if (e.axis != ::platform::wheel_axis::vertical) return false;
		return pointer(ui::MouseMessage::wheel, pointer_at(e.loc, e.keys, e.delta));
	}

	bool TaskView::key_down(const ::platform::key key, const ::platform::key_state keys)
	{
		return this->key(ui::key_input(key, keys));
	}

	void TaskView::cancel_drags()
	{
		bool changed = false;
		if (draggingPanelSplitter_)
		{
			draggingPanelSplitter_ = false;
			panelWidth_ = panelSplitterStart_;
			changed = true;
		}
		if (draggedScroll_)
		{
			draggedScroll_->pointer_state(false, false);
			draggedScroll_ = nullptr;
			changed = true;
		}
		if (panelCapture_)
		{
			panel_.cancel_drag();
			panelCapture_ = false;
			changed = true;
		}
		if (content_dragging())
		{
			cancel_content_drag();
			changed = true;
		}
		hoveringPanelSplitter_ = false;
		panelScroll_.pointer_state(false, false);
		reviewScroll_.pointer_state(false, false);
		pane_.frame().set_cursor(::platform::cursor::normal);
		if (changed) invalidate();
	}

	bool TaskView::on_event(const ::ui::frame_event& event)
	{
		return ::ui::dispatch(event, [this](const ::ui::destroy_event&) { on_window_destroy(); },
		                      [this](const ::ui::capture_lost_event&) { cancel_drags(); },
		                      [this](const ::ui::pointer_move_event& e) { on_pointer_move(e); },
		                      [this](const ::ui::pointer_down_event& e) { on_pointer_down(e); },
		                      [this](const ::ui::pointer_up_event& e) { on_pointer_up(e); },
		                      [this](const ::ui::double_click_event& e) { on_double_click(e); },
		                      [this](const ::ui::pointer_leave_event& e) { on_pointer_leave(e); },
		                      [this](const ::ui::wheel_event& e) -> bool { return on_wheel(e); },
		                      [this](const ::ui::key_event& e) -> bool { return key_down(e.key, e.keys); },
		                      [this](const ::ui::tick_event&) { tick(); });
	}

	bool TaskView::pointer(const ui::MouseMessage message, const ui::MouseInput& input)
	{
		if (!attached_) return false;
		const ::platform::dispatch_scope dispatching;
		if (content_dragging() && (message == ui::MouseMessage::move || message == ui::MouseMessage::leftButtonUp))
			return content_mouse(message, input);
		const int panelViewportH = panelScroll_.client_bounds().height();
		const bool insidePanel = input.point.x >= panelBounds_.x && input.point.x < panelBounds_.right() &&
		                         input.point.y >= metric(8) && input.point.y < metric(8) + panelViewportH;
		switch (message)
		{
		case ui::MouseMessage::move:
			if (draggingPanelSplitter_)
			{
				const app::recti client = ui::client_rect(pane_.frame());
				const int scrollWidth = metric(render::measure_context::base_scroll_width);
				const int minPanel = metric(200);
				const int maxPanel = (std::max)(minPanel, client.width - metric(200) - scrollWidth);
				const int splitterRight = input.point.x - panelSplitterGrab_ + scrollWidth / 2;
				const int physicalPanel = std::clamp(client.width - splitterRight, minPanel, maxPanel);
				panelWidth_ = std::clamp(ui::unscale_metric(physicalPanel, dpi_), 200, 1200);
				pane_.frame().set_cursor(::platform::cursor::left_right);
				invalidate();
				break;
			}
			if (draggedScroll_)
			{
				const int next = std::clamp(draggedScroll_->scrollbar_pos_to_logical(input.point.y - scrollGrab_), 0,
				                            scroller_max(*draggedScroll_));
				draggedScroll_->scroll_offset({0, next});
				pane_.frame().set_cursor(::platform::cursor::up_down);
				invalidate();
				break;
			}
			{
				const bool overSplit = panelSplitterHandle_.contains(input.point);
				const bool overPanelScroll = panelScroll_.can_scroll() &&
				                             app::recti(panelScroll_.scroll_bounds()).contains(input.point);
				const bool overReviewScroll = reviewScroll_.can_scroll() &&
				                              app::recti(reviewScroll_.scroll_bounds()).contains(input.point);
				const bool chromeChanged = overSplit != hoveringPanelSplitter_ ||
				                           overPanelScroll != panelScroll_.is_active() ||
				                           overReviewScroll != reviewScroll_.is_active();
				hoveringPanelSplitter_ = overSplit;
				panelScroll_.pointer_state(overPanelScroll, false);
				reviewScroll_.pointer_state(overReviewScroll, false);
				if (overSplit) pane_.frame().set_cursor(::platform::cursor::left_right);
				else if (overPanelScroll || overReviewScroll) pane_.frame().set_cursor(::platform::cursor::up_down);
				else pane_.frame().set_cursor(::platform::cursor::normal);
				if (chromeChanged) invalidate();
				if (overSplit || overPanelScroll || overReviewScroll)
				{
					panel_.mouse_leave();
					update_bubble();
					break;
				}
			}
			if (panel_.dragging() || insidePanel) panel_.mouse_move(input.point);
			else
			{
				panel_.mouse_leave();
				content_mouse(message, input);
			}
			update_bubble();
			break;

		case ui::MouseMessage::leave:
			if (!draggingPanelSplitter_ && !draggedScroll_)
			{
				const bool chromeChanged = hoveringPanelSplitter_ || panelScroll_.is_active() ||
				                           reviewScroll_.is_active();
				hoveringPanelSplitter_ = false;
				panelScroll_.pointer_state(false, false);
				reviewScroll_.pointer_state(false, false);
				if (chromeChanged) invalidate();
			}
			panel_.mouse_leave();
			update_bubble();
			content_mouse(message, input);
			break;

		case ui::MouseMessage::leftButtonDown:
			pane_.frame().focus();
			if (bubble_) bubble_->hide();
			if (panelSplitterHandle_.contains(input.point))
			{
				draggingPanelSplitter_ = true;
				hoveringPanelSplitter_ = true;
				panelSplitterStart_ = panelWidth_;
				panelSplitterGrab_ = input.point.x - (panelSplitterColumn_.x + panelSplitterColumn_.width / 2);
				pane_.frame().capture_pointer(true);
				pane_.frame().set_cursor(::platform::cursor::left_right);
				invalidate();
				return true;
			}
			for (auto* scroll : {&panelScroll_, &reviewScroll_})
			{
				if (!scroll->can_scroll() || !app::recti(scroll->scroll_bounds()).contains(input.point)) continue;
				scrollStart_ = scroll->scroll_offset().y;
				if (!app::recti(scroll->thumb_bounds()).contains(input.point))
				{
					const auto track = scroll->track_bounds();
					const auto extent = scroll->scroll_extent();
					const int half = extent.cy > 0
					                     ? core::mul_div(scroll->client_bounds().height(), track.height(), extent.cy) /
					                           2
					                     : 0;
					const int jumped = std::clamp(scroll->scrollbar_pos_to_logical(input.point.y - half), 0,
					                              scroller_max(*scroll));
					scroll->scroll_offset({0, jumped});
				}
				draggedScroll_ = scroll;
				scrollGrab_ = input.point.y - scroll->thumb_origin();
				scroll->pointer_state(true, true);
				pane_.frame().capture_pointer(true);
				pane_.frame().set_cursor(::platform::cursor::up_down);
				invalidate();
				return true;
			}
			if (insidePanel && panel_.mouse_down(input.point))
			{
				if (panel_.dragging())
				{
					panelCapture_ = true;
					pane_.frame().capture_pointer(true);
				}
				break;
			}
			panel_.focus(0);
			content_mouse(message, input);
			break;

		case ui::MouseMessage::leftButtonUp:
		{
			if (draggingPanelSplitter_)
			{
				draggingPanelSplitter_ = false;
				hoveringPanelSplitter_ = panelSplitterHandle_.contains(input.point);
				pane_.frame().capture_pointer(false);
				invalidate();
				break;
			}
			if (draggedScroll_)
			{
				const bool over = draggedScroll_->can_scroll() &&
				                  app::recti(draggedScroll_->scroll_bounds()).contains(input.point);
				draggedScroll_->pointer_state(over, false);
				draggedScroll_ = nullptr;
				pane_.frame().capture_pointer(false);
				invalidate();
				break;
			}
			const bool captured = panelCapture_;
			const bool handled = panel_.mouse_up(input.point) || panelCapture_;
			panelCapture_ = false;
			if (captured) pane_.frame().capture_pointer(false);
			if (!handled) content_mouse(message, input);
			break;
		}
		case ui::MouseMessage::leftButtonDoubleClick:
			if (!insidePanel || !panel_.double_click(input.point)) content_mouse(message, input);
			break;

		case ui::MouseMessage::wheel:
			// The pointer decides which of the two scrolling regions moves (wheel on divider scrolls the review list).
			if (input.point.x >= panelGround_.x)
			{
				if (scroller_offset_by(panelScroll_, -input.wheelDelta / 2)) invalidate();
				return true;
			}
			return content_mouse(message, input);

		default: return content_mouse(message, input);
		}
		return true;
	}

	ui::TextField& TaskView::add_text_field(const int controlId, ui::TextField::Options options)
	{
		// The field is the task's, and calls these while both are there.
		if (!options.escaped)
			options.escaped = [this]
			{
				escape();
			};
		if (!options.tabbed)
			options.tabbed = [this, controlId](const bool backwards)
			{
				panel_.focus(controlId);
				ui::KeyInput input;
				input.key = ::platform::key::tab;
				input.shift = backwards;
				control_key(input);
			};
		return *fields_.emplace_back(std::make_unique<ui::TextField>(controlId, std::move(options)));
	}

	ui::TextField* TaskView::text_field(const int controlId) const
	{
		const auto found = std::ranges::find_if(fields_, [controlId](const auto& field)
		{ return field->control_id() == controlId; });
		return found == fields_.end() ? nullptr : found->get();
	}

	bool TaskView::set_control(const std::wstring_view label, const std::wstring_view value)
	{
		const auto plain = [](const std::wstring_view text)
		{
			std::wstring result;
			for (const auto character : text)
				if (character != L'&') result.push_back(static_cast<wchar_t>(std::towlower(character)));
			return result;
		};
		const auto wanted = plain(label);
		const auto found = std::ranges::find_if(panel_.controls(), [&](const ui::Control& control)
		{ return control.visible && plain(control.label) == wanted; });
		if (found == panel_.controls().end() || !found->enabled || !panel_.interactive()) return false;
		auto& control = *found;
		const auto id = control.id;
		const auto truth = plain(value);
		const auto on = truth == L"true" || truth == L"1" || truth == L"on" || truth == L"yes" || truth == L"checked";
		// A callback may rebuild the panel, including the function it is.
		const auto notify = [changed = control.changed]
		{
			if (changed) changed();
		};
		switch (control.kind)
		{
		case ui::ControlKind::checkBox:
			panel_.set_checked(id, on);
			notify();
			break;
		case ui::ControlKind::radio:
			if (!on) return false;
			panel_.set_checked(id, true);
			notify();
			break;
		case ui::ControlKind::slider:
			try
			{
				panel_.set_value(id, std::stoi(std::wstring(value)));
			}
			catch (...)
			{
				return false;
			}
			notify();
			break;
		case ui::ControlKind::choice:
		{
			const auto choice = std::ranges::find_if(control.choices,
			                                         [&](const std::wstring& text) { return plain(text) == truth; });
			if (choice == control.choices.end()) return false;
			control.value = static_cast<int>(choice - control.choices.begin());
			control.text = *choice;
			invalidate();
			notify();
			break;
		}
		case ui::ControlKind::text:
		case ui::ControlKind::folder:
		{
			if (auto* const field = text_field(id)) field->type(value);
			else
			{
				panel_.set_text(id, std::wstring(value));
				notify();
			}
			break;
		}
		case ui::ControlKind::button:
		case ui::ControlKind::link: control_activated(control); break;
		default: return false;
		}
		return true;
	}

	void TaskView::remove_text_field(const int controlId)
	{
		const auto found = std::ranges::find_if(fields_, [controlId](const auto& field)
		{ return field->control_id() == controlId; });
		if (found == fields_.end()) return;
		(*found)->show(false);
		fields_.erase(found);
		invalidate();
	}

	bool TaskView::control_key(const ui::KeyInput& input)
	{
		if (input.key == ::platform::key::tab && !input.control && !input.alt)
		{
			pane_.frame().focus();
			panel_.focus_next(input.shift);
			if (auto* control = panel_.find(panel_.focused_id()))
			{
				reveal_control(control->id);
				if (control->kind == ui::ControlKind::text) control_activated(*control);
			}
			invalidate();
			return true;
		}
		return panel_.key(input);
	}

	app::recti TaskView::panel_viewport() const
	{
		return {panelBounds_.x, metric(8), panelBounds_.width, panelScroll_.client_bounds().height()};
	}

	void TaskView::reveal_control(const int id)
	{
		const auto* control = panel_.find(id);
		if (!control) return;
		const int current = panelScroll_.scroll_offset().y;
		const int viewport = panelScroll_.client_bounds().height();
		const int top = (std::max)(0, control->bounds.y - metric(8) + current);
		if (top < current) panelScroll_.scroll_offset({0, top});
		else if (top + control->bounds.height > current + viewport)
			panelScroll_.scroll_offset(
				{0, (std::min)(scroller_max(panelScroll_), top + control->bounds.height - viewport)});
		invalidate();
	}

	bool TaskView::key(const ui::KeyInput& input)
	{
		if (!attached_) return false;
		const ::platform::dispatch_scope dispatching;
		if (input.key == ::platform::key::escape && !input.control && !input.alt && !input.shift)
		{
			escape();
			return true;
		}
		// Ctrl+C copies the review table as tab-separated text, matching Diffractor's review_list.
		if (input.control && !input.alt && !input.shift && input.key == ::platform::key::c && uses_plan() &&
		    !columns_.empty() && !plan_.rows.empty())
		{
			std::string text;
			for (size_t col = 0; col < columns_.size(); ++col)
			{
				if (col > 0) text.push_back('\t');
				text += desktop::utf8(columns_[col].title);
			}
			for (const auto& row : plan_.rows)
			{
				text.push_back('\n');
				for (size_t col = 0; col < columns_.size(); ++col)
				{
					if (col > 0) text.push_back('\t');
					text += desktop::utf8(review_cell(row, col));
				}
			}
			::platform::set_clipboard(text);
			return true;
		}
		if (content_key_first(input)) return content_key(input) || control_key(input);
		return control_key(input) || content_key(input);
	}

	void TaskView::escape()
	{
		if (draggingPanelSplitter_)
		{
			draggingPanelSplitter_ = false;
			panelWidth_ = panelSplitterStart_;
			pane_.frame().capture_pointer(false);
			invalidate();
			return;
		}
		if (draggedScroll_)
		{
			draggedScroll_->scroll_offset({0, scrollStart_});
			draggedScroll_->pointer_state(false, false);
			draggedScroll_ = nullptr;
			pane_.frame().capture_pointer(false);
			invalidate();
			return;
		}
		if (panel_.cancel_drag())
		{
			panelCapture_ = false;
			pane_.frame().capture_pointer(false);
			return;
		}
		if (content_dragging())
		{
			ui::KeyInput input;
			input.key = ::platform::key::escape;
			content_key(input);
		}
		else ask_host_to_close();
	}

	void TaskView::request_thumbnails()
	{
		thumbnails_.assign((std::min)(targets_.size(), maximumThumbnails), {});
		const auto generation = ++thumbnailGeneration_;
		const int edge = thumbnailDecode;
		// Made here, on the UI thread, and called there as each comes: nothing once the task has gone, or asked again.
		auto shown = scope_.guard([this, generation](const size_t index, files::DecodedImage decoded)
		{
			if (thumbnailGeneration_ != generation || index >= thumbnails_.size()) return;
			thumbnails_[index] = {decoded.width, decoded.height, std::move(decoded.pixels)};
			invalidate();
		});
		for (size_t index = 0; index < thumbnails_.size(); ++index)
		{
			work::queue(work::Queue::thumbnail, [shown, index, edge, path = targets_[index]]
			{
				auto decoded = files::load_thumbnail(path, edge, edge);
				::platform::run_ui([shown, index, decoded = std::move(decoded)]() mutable
				{ shown(index, std::move(decoded)); });
			});
		}
		invalidate();
	}
}
