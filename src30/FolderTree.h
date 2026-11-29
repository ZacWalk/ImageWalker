// ImageWalker by Zac Walker
// Declares the folder tree ImageWalker 3.0 draws itself: its lazily listed model and the control that shows it.

#pragma once

#include <libdesktop/ui.h>
#include <libdesktop/ui/views/view_base.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace iw::folders
{
	// A folder the tree shows: a drive at the top, or a subfolder listed when its parent first opens.
	struct Folder
	{
		std::filesystem::path path;
		std::wstring label;
		bool drive{};
	};

	// The folders a tree shows and which of them is selected. A folder's subfolders are unknown until it is
	// first expanded: the model then asks for them and shows the folder expanding until they arrive. Nothing
	// here touches the file system.
	class FolderTreeModel
	{
	public:
		struct Row
		{
			const Folder* folder{};
			int depth{};
			// Its subfolders are unknown, or there are some.
			bool expandable{};
			bool expanded{};
			// Its subfolders were asked for and have not arrived.
			bool listing{};
		};

		using ListRequest = std::function<void(const std::filesystem::path&)>;
		// The folders' storage, private to the model's implementation.
		struct Node;

		explicit FolderTreeModel(ListRequest request = {});
		~FolderTreeModel();
		FolderTreeModel(const FolderTreeModel&) = delete;
		FolderTreeModel& operator=(const FolderTreeModel&) = delete;

		// Replaces the top level and collapses everything; the folder that was selected, or was being
		// revealed, is revealed again.
		void set_roots(std::vector<Folder> roots);
		// The subfolders a request asked for, in the order shown; a folder that could not be read has none.
		void listed(const std::filesystem::path& folder, std::vector<Folder> subfolders);

		const std::vector<Row>& rows() const { return rows_; }
		std::optional<size_t> selected_row() const;
		std::optional<std::filesystem::path> selected_path() const;

		// What the user does. Each stops a reveal in progress; select and move answer whether the
		// selection changed, expand, collapse and toggle whether the rows did. Collapsing a folder that
		// holds the selection selects it.
		bool select(size_t row);
		bool expand(size_t row);
		bool collapse(size_t row);
		bool toggle(size_t row);

		enum class Move
		{
			up,
			down,
			left,
			right,
			home,
			end,
			pageUp,
			pageDown
		};
		// As a native tree moves: Left collapses an open folder or goes to its parent, Right opens a closed
		// one or goes to its first subfolder. A page is `page` rows.
		bool move(Move move, size_t page = 1);

		// Opens the folders above path, listing them as needed, and selects it once it is shown. A folder
		// the tree cannot show - hidden, or under no root - leaves nothing selected.
		void reveal(const std::filesystem::path& path);
		bool revealing() const { return !reveal_.empty(); }

	private:
		void rebuild();
		void add_rows(Node& node, int depth);
		void open(Node& node);
		void continue_reveal();
		Node* find_listing(std::vector<std::unique_ptr<Node>>& nodes, const std::filesystem::path& folder) const;

		ListRequest request_;
		std::vector<std::unique_ptr<Node>> roots_;
		std::vector<Row> rows_;
		std::vector<Node*> rowNodes_;
		Node* selected_{};
		std::filesystem::path reveal_;
	};

	// The tree, drawn: a row for each shown folder with its expander and glyph, the selection and the row
	// under the pointer, scrolled by the wheel, the keys and its scroll bar. A click or a key that moves the
	// selection reports the folder chosen; one revealed from outside is selected without a report.
	class FolderTreeView final : public ::ui::view_base
	{
	public:
		struct Events
		{
			std::function<void(const std::filesystem::path&)> selected;
			// The subfolders of a folder are wanted, through listed().
			std::function<void(const std::filesystem::path&)> list;
		};

		explicit FolderTreeView(Events events);

		void set_roots(std::vector<Folder> roots);
		void listed(const std::filesystem::path& folder, std::vector<Folder> subfolders);
		void reveal(const std::filesystem::path& path);
		const FolderTreeModel& model() const { return model_; }

		// The folder drawn at loc, in the control's own coordinates.
		std::optional<std::filesystem::path> folder_at(core::pointi loc) const;
		int row_height() const { return rowHeight_; }
		// Where a row's folder is drawn now, after its expander, in the control's own coordinates: outside the view
		// where it is scrolled away, until reveal_row scrolls it into view.
		core::recti row_bounds(size_t row) const;
		void reveal_row(size_t row) { ensure_visible(row); }

		void on_placed(render::measure_context& mc) override;
		void paint(render::draw_context& dc, bool focused) const override;
		bool on_key(char32_t key, ::platform::key_state keys) override;
		void on_pointer_down(const ::platform::pointer_event& e) override;
		void on_pointer_move(const ::platform::pointer_event& e) override;
		void on_double_click(const ::platform::pointer_event& e) override;
		void on_pointer_leave(const ::platform::pointer_event& e) override;
		bool on_wheel(const ::platform::wheel_event& e) override;
		void scale_changed() override;

	private:
		enum class Part
		{
			none,
			expander,
			folder
		};

		struct Hit
		{
			size_t row{};
			Part part{Part::none};
		};

		void update_metrics(render::measure_context& mc);
		void rows_changed();
		void ensure_visible(size_t row);
		Hit hit_test(core::pointi loc) const;
		void report_if_changed(const std::optional<std::filesystem::path>& before);

		FolderTreeModel model_;
		Events events_;
		render::font_face font_{render::font_face::dialog};
		double scale_{1.0};
		int rowHeight_{20};
		int indent_{16};
		int iconSize_{16};
		int padding_{4};
		int hot_{-1};
	};

	// The folders a tree starts from: the drives on Windows; on Linux the home folder, then the mounted drives and the
	// root last, so a folder is shown under the nearest of them.
	std::vector<Folder> folder_roots();
	// The folders in folder that are not hidden, in the order shown; none where it cannot be read.
	std::optional<std::vector<Folder>> list_subfolders(const std::filesystem::path& folder, const std::stop_token& stop);

	// The tree in a pane of its own beside the window's body: drives and folders listed off the UI thread, and files
	// dropped on a folder handed to the window, which copies them there, or moves them with Shift.
	class FolderPane final : public ::ui::frame_host, public std::enable_shared_from_this<FolderPane>
	{
	public:
		struct Events
		{
			std::function<void(const std::filesystem::path&)> selected;
			std::function<void(std::vector<std::filesystem::path> files, const std::filesystem::path& folder, bool move)>
				dropped;
		};

		explicit FolderPane(Events events);
		~FolderPane() override;
		FolderPane(const FolderPane&) = delete;
		FolderPane& operator=(const FolderPane&) = delete;

		// Makes its pane in parent; false where there is none.
		bool create(const ::ui::frame_ptr& parent);
		const ::ui::frame_ptr& frame() const { return frame_; }
		const std::shared_ptr<FolderTreeView>& view() const { return view_; }
		// Selects path once it is shown, opening the folders above it.
		void reveal(const std::filesystem::path& path);
		// Lists the drives again; the folder selected is shown again under them.
		void refresh();
		bool has_focus() const;
		void focus();

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		void visit_elements(const std::function<void(const ::ui::element_ptr&, core::pointi)>& visit) override;
		::platform::drop_effect drag_over(const ::platform::clipboard_data& data, ::platform::key_state keys,
		                                  core::pointi loc) override;
		::platform::drop_effect drag_drop(::platform::clipboard_data& data, ::platform::key_state keys,
		                                  core::pointi loc) override;

	private:
		void list(const std::filesystem::path& folder);
		std::optional<std::filesystem::path> drop_target(core::pointi loc) const;

		Events events_;
		::ui::frame_ptr frame_;
		std::shared_ptr<FolderTreeView> view_;
		std::uint64_t rootsGeneration_{};
	};
}
