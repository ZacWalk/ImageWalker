// ImageWalker by Zac Walker
// The pointer and keys as ImageWalker's drawn views take them: what happened, where, and with which keys held. A pane
// builds these from what libdesktop's frame tells its host. Key codes are libdesktop's (platform::key).

#pragma once

#include "Geometry.h"

#include <libdesktop/ui.h>

namespace iw::ui
{
	enum class MouseMessage
	{
		leftButtonDown,
		leftButtonDoubleClick,
		rightButtonDown,
		rightButtonUp,
		leftButtonUp,
		move,
		wheel,
		leave,
		contextMenu
	};

	struct MouseInput
	{
		app::pointi point;
		app::pointi screenPoint;
		bool leftButton{};
		bool control{};
		bool shift{};
		int wheelDelta{};
	};

	struct KeyInput
	{
		::platform::key key{::platform::key::none};
		bool control{};
		bool shift{};
		bool alt{};
	};

	inline KeyInput key_input(const ::platform::key key, const ::platform::key_state keys)
	{
		return {key, keys.primary(), keys.shift, keys.alt};
	}

	// Where loc in frame's client pixels is, with the keys held and whether the left button is down.
	inline MouseInput mouse_input(const ::ui::frame& frame, const core::pointi loc, const ::platform::key_state keys,
	                              const bool leftButton, const int wheelDelta = 0)
	{
		MouseInput input;
		input.point = {loc.x, loc.y};
		const auto screen = frame.client_to_screen(loc);
		input.screenPoint = {screen.x, screen.y};
		input.leftButton = leftButton;
		input.control = keys.primary();
		input.shift = keys.shift;
		input.wheelDelta = wheelDelta;
		return input;
	}

	// A frame's client area as a rectangle at its origin.
	inline app::recti client_rect(const ::ui::frame& frame)
	{
		const auto extent = frame.client_extent();
		return {0, 0, extent.cx, extent.cy};
	}

	// The scale a frame draws at, as dots per inch.
	inline unsigned int frame_dpi(const ::ui::frame& frame)
	{
		return static_cast<unsigned int>(frame.scale_factor() * 96.0 + 0.5);
	}

	// The scale a layout measures at, as dots per inch: the frame's it lays out, or a test's.
	inline unsigned int measure_dpi(const render::measure_context& mc)
	{
		return mc.scale_factor > 0 ? static_cast<unsigned int>(mc.scale_factor * 96.0 + 0.5) : 96;
	}
}
