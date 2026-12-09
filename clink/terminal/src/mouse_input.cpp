// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "mouse_input.h"

//------------------------------------------------------------------------------
mouse_action decode_mouse_action(int32 key, uint32 button)
{
    if (key != 'M')
        return mouse_action::none;

    switch (button & ~uint32(4|8|16))
    {
    case 0:     return mouse_action::left_click;
    case 2:     return mouse_action::right_click;
    case 32:    return mouse_action::drag;
    case 64:    return mouse_action::wheel_up;
    case 65:    return mouse_action::wheel_down;
    case 66:    return mouse_action::wheel_left;
    case 67:    return mouse_action::wheel_right;
    default:    return mouse_action::none;
    }
}

//------------------------------------------------------------------------------
uint32 get_mouse_wheel_lines()
{
    UINT lines = 3;
    SystemParametersInfo(SPI_GETWHEELSCROLLLINES, 0, &lines, false);
    return max<uint32>(lines, 1);
}

//------------------------------------------------------------------------------
bool mouse_click_tracker::on_left_click(uint32 x, uint32 y)
{
    const uint32 now = GetTickCount();
    const bool double_click = (m_pending &&
                               m_x == x &&
                               m_y == y &&
                               now - m_tick <= GetDoubleClickTime());

    m_pending = !double_click;
    m_tick = now;
    m_x = x;
    m_y = y;
    return double_click;
}
