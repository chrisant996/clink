// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>

//------------------------------------------------------------------------------
// Clink's console input driver reports mouse input using the SGR mouse
// encoding:  ESC [ < button ; x ; y M for a press, wheel, or drag.  Releases are
// not reported.  The button includes modifier flags (4 is Shift, 8 is Alt, 16
// is Ctrl).  The x and y coordinates are 1-based; see
// TIB_USE_MOUSE_BUFFER_COORDS in bldopts.h.
enum class mouse_action : uint8
{
    none,
    left_click,
    right_click,
    drag,
    wheel_up,
    wheel_down,
    wheel_left,
    wheel_right,
};

// Decodes the final byte (key) and button parameter of an SGR mouse sequence.
mouse_action decode_mouse_action(int32 key, uint32 button);

// Returns the number of lines to scroll for one notch of the mouse wheel.
uint32 get_mouse_wheel_lines();

//------------------------------------------------------------------------------
// The SGR mouse encoding has no double click, so consumers that need one detect
// it from the timing and position of left clicks.
class mouse_click_tracker
{
public:
    // Returns true if a left click at (x, y) completes a double click.  The
    // next click after a double click starts over.
    bool            on_left_click(uint32 x, uint32 y);

private:
    uint32          m_tick = 0;
    uint32          m_x = 0;
    uint32          m_y = 0;
    bool            m_pending = false;
};
