// ImageWalker by Zac Walker
// Shows the selection on another screen: a presentation window - no taskbar button, never the keyboard's - covering the
// screen, the picture on black, and a video's subtitles over its foot, as the window shows them. A photo zooms there
// apart from the window, each framing on its picture what the other shows of it, and Close fades in at its top right
// while the pointer moves over it.

#include "OtherScreen.h"
#include "DesktopServices.h"
#include "Icons.h"

#include <libdesktop/render/software.h>

#include <algorithm>
#include <cmath>

namespace iw
{
	namespace
	{
		// How long the pointer rests before Close fades out again.
		constexpr auto closeRest = std::chrono::seconds(3);

		// What of a picture drawn at destination a viewport shows, as fractions of it; none where it shows all of it.
		std::optional<::core::rectd> shown_part(const app::recti destination, const app::recti viewport)
		{
			if (destination.width <= 0 || destination.height <= 0) return std::nullopt;
			const int left = (std::max)(viewport.x, destination.x);
			const int top = (std::max)(viewport.y, destination.y);
			const int right = (std::min)(viewport.right(), destination.right());
			const int bottom = (std::min)(viewport.bottom(), destination.bottom());
			if (right - left >= destination.width - 1 && bottom - top >= destination.height - 1) return std::nullopt;
			const double width = destination.width;
			const double height = destination.height;
			return ::core::rectd{(left - destination.x) / width, (top - destination.y) / height,
			                     (std::max)(0, right - left) / width, (std::max)(0, bottom - top) / height};
		}
	}

	void draw_shown_frame(render::draw_context& dc, const core::recti bounds)
	{
		if (bounds.is_empty()) return;
		const auto line = (std::max)(1, core::round(2.0 * dc.scale_factor));
		const auto edge = (std::max)(1, core::round(dc.scale_factor));
		const auto white = core::color(1.0f, 1.0f, 1.0f, dc.colors.alpha * 0.9f);
		const auto black = core::color(0.0f, 0.0f, 0.0f, dc.colors.alpha * 0.5f);
		dc.draw_border(bounds.inflate(-edge), bounds, black, black);
		dc.draw_border(bounds, bounds.inflate(line), white, white);
		dc.draw_border(bounds.inflate(line), bounds.inflate(line + edge), black, black);
	}

	OtherScreen::OtherScreen()
	{
		::ui::surface_element::style style;
		style.background = core::color(0.0f, 0.0f, 0.0f, 1.0f);
		style.sampler = render::texture_sampler::bilinear;
		surface_ = std::make_unique<::ui::surface_element>(style);
		emptyIcon_.present(::platform::load_app_icon(), ::ui::no_frame());
		zoom_.set_enlarge(true);
	}

	OtherScreen::~OtherScreen()
	{
		hide();
		::ui::stop_animation(this);
	}

	bool OtherScreen::show(::ui::frame& owner, const core::recti monitor)
	{
		if (!frame_)
		{
			::ui::frame_style style;
			style.hardware_accelerated = true;
			style.presentation = true;
			// Ticked, so Close fades out once the pointer rests.
			style.timer = std::chrono::milliseconds(200);
			style.colors = {core::rgba(0, 0, 0), core::rgba(255, 255, 255), core::rgba(0, 120, 215)};
			frame_ = owner.create_frame(*this, style);
			if (!frame_) return false;
			monitor_ = {};
		}
		if (monitor_ != monitor)
		{
			monitor_ = monitor;
			frame_->window_bounds(monitor, true);
		}
		frame_->invalidate();
		return true;
	}

	void OtherScreen::hide()
	{
		frame_.reset();
		monitor_ = {};
		drag_ = Drag::none;
		closeHover_ = closePressed_ = false;
		closeAlpha_.reset(0.0f);
	}

	app::recti OtherScreen::viewport() const
	{
		const auto extent = frame_ ? frame_->client_extent() : core::sizei{};
		if (extent.cx > 0 && extent.cy > 0) return {0, 0, extent.cx, extent.cy};
		return {0, 0, monitor_.width(), monitor_.height()};
	}

	bool OtherScreen::zooms() const
	{
		const auto& picture = surface_->picture();
		return still_ && picture && !picture->empty();
	}

	int OtherScreen::zoom_percent() const
	{
		return zooms() ? static_cast<int>(std::lround(zoom_.effective_scale(viewport()) * 100.0)) : 0;
	}

	bool OtherScreen::zoomed_in() const
	{
		const auto view = viewport();
		return zooms() && zoom_.effective_scale(view) > zoom_.fit_scale(view) + 1e-9;
	}

	std::optional<::core::pointd> OtherScreen::close_at() const
	{
		const auto extent = frame_ ? frame_->client_extent() : core::sizei{};
		if (extent.cx < 1 || extent.cy < 1 || closeBounds_.is_empty()) return std::nullopt;
		const auto centre = closeBounds_.center();
		return ::core::pointd(centre.x / static_cast<double>(extent.cx), centre.y / static_cast<double>(extent.cy));
	}

	void OtherScreen::present(const ::core::const_surface_ptr& picture, const bool still)
	{
		if (picture == surface_->picture() && (still && picture) == still_) return;
		if (drag_ != Drag::none)
		{
			// A gesture's saved zoom belongs to the old source, not the photo or decode replacing it.
			if (drag_ == Drag::inspect) zoom_ = dragFrom_;
			drag_ = Drag::none;
			if (frame_) frame_->capture_pointer(false);
		}
		const bool same = picture && surface_->picture() && picture->dimensions() == surface_->picture()->dimensions();
		if (!picture) subtitle_.clear();
		still_ = still && picture;
		// A photo of another size is shown at the scale the last was, or fitted where that is smaller than fitting it,
		// as the window carries its zoom from one to the next.
		if (still_ && (!same || zoom_.source() != app::sizei(picture->dimensions())))
			zoom_.carry_to_source(picture->dimensions(), viewport());
		surface_->present(picture, frame_ ? *frame_ : ::ui::no_frame());
		zoom_changed();
		// A picture of another size, or none, lays the screen out again around it.
		if (frame_ && !same) frame_->invalidate();
	}

	void OtherScreen::subtitle(const std::wstring_view text)
	{
		auto utf8 = desktop::utf8(text);
		if (utf8 == subtitle_) return;
		subtitle_ = std::move(utf8);
		if (frame_) frame_->invalidate();
	}

	void OtherScreen::window_shown(const std::optional<::core::rectd> part)
	{
		const auto same = part.has_value() == windowShown_.has_value() &&
		                  (!part || (part->X == windowShown_->X && part->Y == windowShown_->Y &&
		                             part->Width == windowShown_->Width && part->Height == windowShown_->Height));
		if (same) return;
		windowShown_ = part;
		if (frame_) frame_->invalidate();
	}

	void OtherScreen::set_shown_handler(std::function<void(std::optional<::core::rectd>)> handler)
	{
		shownHandler_ = std::move(handler);
		shownTold_.reset();
		if (shownHandler_) shownHandler_(shownTold_);
		zoom_changed();
	}

	void OtherScreen::move_shown(const ::core::pointd delta, const bool begin)
	{
		if (!zooms()) return;
		if (begin) dragFrom_ = zoom_;
		const auto view = viewport();
		const auto destination = dragFrom_.destination(view);
		zoom_ = dragFrom_;
		// Moving the frame right shows what is right of it: the picture moves the other way under the screen.
		zoom_.pan_by(view, -static_cast<int>(std::lround(delta.X * destination.width)),
		             -static_cast<int>(std::lround(delta.Y * destination.height)));
		zoom_changed();
	}

	void OtherScreen::place()
	{
		const auto view = viewport();
		if (!zooms() || view.width <= 0 || view.height <= 0) surface_->place(std::nullopt);
		else surface_->place(static_cast<core::recti>(zoom_.destination(view)));
	}

	void OtherScreen::zoom_changed()
	{
		place();
		std::optional<::core::rectd> shown;
		if (zooms()) shown = shown_part(zoom_.destination(viewport()), viewport());
		const auto same = shown.has_value() == shownTold_.has_value() &&
		                  (!shown || (shown->X == shownTold_->X && shown->Y == shownTold_->Y &&
		                              shown->Width == shownTold_->Width && shown->Height == shownTold_->Height));
		if (!same)
		{
			shownTold_ = shown;
			if (shownHandler_) shownHandler_(shown);
		}
		if (frame_) frame_->invalidate();
	}

	void OtherScreen::show_close(const bool show)
	{
		const auto target = show ? 1.0f : 0.0f;
		if (closeAlpha_.target() == target) return;
		closeAlpha_.target(target);
		::ui::animate(this, [this]
		{
			const auto moving = closeAlpha_.step();
			if (frame_) frame_->invalidate();
			return moving;
		});
	}

	void OtherScreen::update_cursor(const core::pointi loc)
	{
		if (!frame_) return;
		auto cursor = ::platform::cursor::normal;
		if (closeAlpha_.target() > 0.0f && closeBounds_.contains(loc)) cursor = ::platform::cursor::link;
		else if (drag_ == Drag::pan) cursor = ::platform::cursor::hand_down;
		else if (drag_ == Drag::inspect) cursor = ::platform::cursor::zoom;
		else if (zoomed_in()) cursor = ::platform::cursor::hand_up;
		else if (zooms() && surface_->picture_point(loc)) cursor = ::platform::cursor::zoom;
		frame_->set_cursor(cursor);
	}

	void OtherScreen::on_window_layout(render::measure_context& mc, const core::sizei extent, bool)
	{
		surface_->bounds = core::recti{0, 0, extent.cx, extent.cy};
		const auto size = mc.icon_cxy + mc.padding2 * 2;
		const auto edge = mc.padding2 * 2;
		closeBounds_ = {extent.cx - edge - size, edge, extent.cx - edge, edge + size};
		zoom_changed();
	}

	void OtherScreen::on_window_paint(render::draw_context& dc)
	{
		const auto extent = frame_ ? frame_->client_extent() : core::sizei{};
		const core::recti client{0, 0, extent.cx, extent.cy};
		surface_->bounds = client;
		place();
		surface_->render(dc, {});
		if (!surface_->picture() || surface_->picture()->empty())
		{
			const auto size = (std::max)(0, (std::min)({core::round(128 * dc.scale_factor), extent.cx, extent.cy}));
			emptyIcon_.bounds = core::center_rect(core::sizei{size, size}, client);
			emptyIcon_.render(dc, {});
		}

		const auto picture = surface_->picture_bounds();
		if (still_ && windowShown_ && !picture.is_empty())
		{
			// Where the window shows less than all of the photo, a frame round what it shows.
			const auto& part = *windowShown_;
			const core::recti framed{picture.left + core::round(part.X * picture.width()),
			                         picture.top + core::round(part.Y * picture.height()),
			                         picture.left + core::round((part.X + part.Width) * picture.width()),
			                         picture.top + core::round((part.Y + part.Height) * picture.height())};
			const render::scoped_clip clip(dc, client);
			draw_shown_frame(dc, framed);
		}

		if (!subtitle_.empty() && !picture.is_empty())
		{
			// White on a dark band over the foot of the picture, its lines an eighteenth of the picture's height, as a
			// player shows them however large the screen: drawn once at that size, as the window's fonts are fixed.
			const auto size = std::clamp(picture.height() / 18, 16, 160);
			const auto most = picture.width() * 9 / 10;
			if (subtitleSize_ != size || subtitleWidth_ != most || subtitleText_ != subtitle_)
			{
				subtitleSize_ = size;
				subtitleWidth_ = most;
				subtitleText_ = subtitle_;
				subtitlePicture_ = draw_subtitle(subtitle_, size, most);
			}
			if (subtitlePicture_)
			{
				const auto band = subtitlePicture_->dimensions();
				const core::recti place(picture.left + (picture.width() - band.cx) / 2, picture.bottom - size - band.cy,
				                        picture.left + (picture.width() + band.cx) / 2, picture.bottom - size);
				render::draw_surface(dc, subtitlePicture_, place, 1.0f, render::texture_sampler::point);
			}
		}

		if (const auto alpha = closeAlpha_.val() * dc.colors.alpha; alpha > 0.0f && !closeBounds_.is_empty())
		{
			// Grey, so it reads on the black round a picture as well as on the picture.
			const auto shade = closeHover_ ? 0.38f : 0.25f;
			dc.draw_rounded_rect(closeBounds_, core::color(shade, shade, shade, alpha * 0.85f), dc.padding1);
			::ui::draw_icon(dc, icon_index::close, closeBounds_, core::color(1.0f, 1.0f, 1.0f, alpha), {});
		}
	}

	void OtherScreen::on_pointer_move(const ::platform::pointer_event& e)
	{
		pointerMoved_ = std::chrono::steady_clock::now();
		if (const bool hover = closeBounds_.contains(e.loc); hover != closeHover_)
		{
			closeHover_ = hover;
			if (frame_) frame_->invalidate();
		}
		show_close(true);

		const auto view = viewport();
		if (drag_ == Drag::pan)
		{
			const int ramp = frame_ ? core::round(120.0 * frame_->scale_factor()) : 120;
			zoom_ = dragFrom_;
			zoom_.pan_by(view, ui::ZoomModel::accelerated_pan_offset(e.loc.x - dragStart_.x, ramp),
			             ui::ZoomModel::accelerated_pan_offset(e.loc.y - dragStart_.y, ramp));
			zoom_changed();
		}
		else if (drag_ == Drag::inspect)
		{
			// The centre follows the pointer, so crossing the screen sweeps the whole photo.
			zoom_.set_center(std::clamp(e.loc.x / static_cast<double>((std::max)(1, view.width)), 0.0, 1.0),
			                 std::clamp(e.loc.y / static_cast<double>((std::max)(1, view.height)), 0.0, 1.0));
			zoom_changed();
		}
		update_cursor(e.loc);
	}

	void OtherScreen::on_pointer_down(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left) return;
		if (closeAlpha_.target() > 0.0f && closeBounds_.contains(e.loc))
		{
			closePressed_ = true;
			return;
		}
		if (!zooms()) return;
		dragStart_ = e.loc;
		dragFrom_ = zoom_;
		if (zoomed_in())
		{
			drag_ = Drag::pan;
		}
		else
		{
			// Held, a press looks at the photo at 100% - or twice its fit where that is 100% or more already - about
			// the pointer, until let go.
			const auto view = viewport();
			const double fit = zoom_.fit_scale(view);
			drag_ = Drag::inspect;
			zoom_.set_explicit(fit < 1.0 ? 1.0 : fit * 2.0, view, e.loc);
			zoom_changed();
		}
		if (frame_) frame_->capture_pointer(true);
		update_cursor(e.loc);
	}

	void OtherScreen::on_pointer_up(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left) return;
		if (closePressed_)
		{
			closePressed_ = false;
			if (closeBounds_.contains(e.loc) && closeHandler_) closeHandler_();
			return;
		}
		if (drag_ == Drag::none) return;
		if (drag_ == Drag::inspect)
		{
			zoom_ = dragFrom_;
			zoom_changed();
		}
		drag_ = Drag::none;
		if (frame_) frame_->capture_pointer(false);
		update_cursor(e.loc);
	}

	void OtherScreen::on_double_click(const ::platform::pointer_event& e)
	{
		if (e.button != ::platform::pointer_button::left || !zooms() || closeBounds_.contains(e.loc)) return;
		const auto view = viewport();
		if (zoomed_in()) zoom_.set_fit();
		else if (const double fit = zoom_.fit_scale(view); fit < 1.0) zoom_.set_explicit(1.0, view, e.loc);
		else zoom_.step(1, view, e.loc);
		zoom_changed();
		update_cursor(e.loc);
	}

	void OtherScreen::on_pointer_leave(const ::platform::pointer_event&)
	{
		closeHover_ = false;
		show_close(false);
	}

	bool OtherScreen::on_event(const ::ui::frame_event& event)
	{
		return ::ui::dispatch(event, [this](const ::ui::destroy_event&) { on_window_destroy(); },
		                      [this](const ::ui::pointer_move_event& e) { on_pointer_move(e); },
		                      [this](const ::ui::pointer_down_event& e) { on_pointer_down(e); },
		                      [this](const ::ui::pointer_up_event& e) { on_pointer_up(e); },
		                      [this](const ::ui::double_click_event& e) { on_double_click(e); },
		                      [this](const ::ui::pointer_leave_event& e) { on_pointer_leave(e); },
		                      [this](const ::ui::wheel_event& e) -> bool { return on_wheel(e); },
		                      [this](const ::ui::tick_event&) { tick(); });
	}

	bool OtherScreen::on_wheel(const ::platform::wheel_event& e)
	{
		if (!zooms()) return false;
		const auto view = viewport();
		if (e.axis == ::platform::wheel_axis::horizontal)
		{
			if (zoomed_in())
			{
				zoom_.pan_by(view, -e.delta / 2, 0);
				zoom_changed();
			}
			return true;
		}
		// A notch is a step of the window's ladder, about the pointer, a precise wheel's fractions of one carried until
		// they make one; stepping out ends at Fit.
		wheelRemainder_ += e.delta;
		const int steps = wheelRemainder_ / 120;
		wheelRemainder_ -= steps * 120;
		for (int i = 0; i < std::abs(steps); ++i) zoom_.step(steps > 0 ? 1 : -1, view, e.loc);
		if (steps) zoom_changed();
		update_cursor(e.loc);
		return true;
	}

	void OtherScreen::tick()
	{
		if (closeAlpha_.target() > 0.0f && !closeHover_ && std::chrono::steady_clock::now() - pointerMoved_ > closeRest)
			show_close(false);
	}

	core::surface_ptr OtherScreen::draw_subtitle(const std::string& text, const int size, const int most)
	{
		// The text's size first, measured at the font size it is drawn at.
		auto probe = std::make_shared<core::surface>();
		const auto measure = render::create_surface_context(probe);
		if (!measure) return {};
		measure->begin_draw({8, 8}, size, {});
		const auto lines = measure->measure_text(text, render::font_face::dialog, render::text_style::multiline_center,
		                                         most);
		const auto pad = size / 3;
		const core::sizei extent{lines.cx + pad * 2, lines.cy + pad};
		if (extent.cx <= pad * 2 || extent.cy <= pad) return {};

		auto band = std::make_shared<core::surface>();
		const auto context = render::create_surface_context(band);
		if (!context) return {};
		context->begin_draw(extent, size, {});
		context->clear(core::color(0.0f, 0.0f, 0.0f, 0.0f));
		context->draw_rounded_rect(core::recti(extent), core::color(0.0f, 0.0f, 0.0f, 0.66f), pad);
		context->draw_text(text, core::recti(extent).inflate(-pad, -pad / 2), render::font_face::dialog,
		                   render::text_style::multiline_center, core::color(1.0f, 1.0f, 1.0f, 1.0f), {});
		if (context->render().failed) return {};
		return band;
	}

	void OtherScreen::on_window_destroy()
	{
		// Its window went with its owner's: the frame, which goes once the event has returned, is let go.
		frame_.reset();
	}

	void OtherScreen::visit_elements(core::function_ref<void(::ui::element&, core::pointi)> visit)
	{
		if (surface_) visit(*surface_, {});
		visit(emptyIcon_, {});
	}
}
