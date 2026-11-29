// ImageWalker by Zac Walker
// The pointer and keys as ImageWalker's drawn views take them: what happened, where, and with which keys held. A pane
// builds these from what libdesktop's frame tells its host. Key codes are libdesktop's (platform::keys), the
// Windows virtual keys on every system: a letter's is its capital, a digit's the digit.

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
		char32_t key{};
		bool control{};
		bool shift{};
		bool alt{};
	};

	inline KeyInput key_input(const char32_t key, const ::platform::key_state keys)
	{
		return {key, keys.control, keys.shift, keys.alt};
	}

	// Where loc in frame's client pixels is, with the keys held and whether the left button is down.
	inline MouseInput mouse_input(const ::ui::frame_ptr& frame, const core::pointi loc, const ::platform::key_state keys,
	                              const bool leftButton, const int wheelDelta = 0)
	{
		MouseInput input;
		input.point = {loc.x, loc.y};
		const auto screen = frame ? frame->client_to_screen(loc) : loc;
		input.screenPoint = {screen.x, screen.y};
		input.leftButton = leftButton;
		input.control = keys.control;
		input.shift = keys.shift;
		input.wheelDelta = wheelDelta;
		return input;
	}

	// A frame's client area as a rectangle at its origin.
	inline app::recti client_rect(const ::ui::frame_ptr& frame)
	{
		if (!frame) return {};
		const auto extent = frame->client_extent();
		return {0, 0, extent.cx, extent.cy};
	}

	// The scale a frame draws at, as dots per inch.
	inline unsigned int frame_dpi(const ::ui::frame_ptr& frame)
	{
		return frame ? static_cast<unsigned int>(frame->scale_factor() * 96.0 + 0.5) : 96;
	}
}
