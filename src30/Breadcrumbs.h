// ImageWalker by Zac Walker
// Declares the breadcrumbs the title bar's address box shows: the folder shown, one part for each folder down to it.

#pragma once

#include "FolderTree.h"
#include "Icons.h"

#include <libdesktop/ui/controls.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace iw
{
	// A part for each folder from the root down to the one shown, each opening its folder, and a chevron after each
	// dropping down its subfolders. The folders nearest the root give way first, behind a menu of them, so the one
	// shown always is. A press beside the parts asks for the path to be typed in its place.
	class Breadcrumbs final : public ::ui::control
	{
	public:
		struct Events
		{
			std::function<void(const std::filesystem::path&)> open;
			std::function<void()> edit;
			// The subfolders of a folder, for its chevron's menu; none where it cannot be read.
			std::function<std::optional<std::vector<folders::Folder>>(const std::filesystem::path&)> list;
		};

		struct Crumb
		{
			std::filesystem::path path;
			std::wstring label;
			core::recti bounds;
			core::recti chevron;
		};

		explicit Breadcrumbs(Events events);

		void folder(const std::filesystem::path& path);
		const std::filesystem::path& folder() const { return folder_; }
		const std::vector<Crumb>& crumbs() const { return crumbs_; }
		// The folders that gave way at the start, behind the overflow part; none where all show.
		size_t hidden() const { return hidden_; }
		core::recti overflow() const { return overflow_; }

		// What a press at loc does, as a click there: for the window's tests.
		void press(core::pointi loc);

		core::sizei measure_content(render::measure_context& mc, int width_limit) const override;
		void paint(render::draw_context& dc, bool focused) const override;
		bool can_focus() const override { return false; }
		void on_placed(render::measure_context& mc) override;
		void on_pointer_down(const ::platform::pointer_event& e) override;
		void on_pointer_move(const ::platform::pointer_event& e) override;
		void on_pointer_leave(const ::platform::pointer_event& e) override;
		::platform::cursor cursor_at(core::pointi loc) const override;

	private:
		struct Part
		{
			std::filesystem::path path;
			std::wstring label;
		};

		std::vector<Part> parts() const;
		void arrange(render::measure_context& mc);
		void show_menu(const std::vector<::ui::command_ptr>& rows, core::recti anchor);
		void show_subfolders(size_t index);
		void show_hidden();

		Events events_;
		std::filesystem::path folder_;
		std::vector<Crumb> crumbs_;
		core::recti overflow_;
		core::recti icon_;
		size_t hidden_{};
		int hot_{-1};
		bool hotChevron_{};
	};

	using BreadcrumbsPtr = std::shared_ptr<Breadcrumbs>;
}
