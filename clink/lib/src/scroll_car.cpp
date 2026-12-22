// Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "scroll_car.h"

#include <core/str.h>
#include <core/os.h>
#include <core/settings.h>
#include <terminal/wcwidth.h>

#ifdef SHOW_VERT_SCROLLBARS

static setting_bool g_terminal_scrollbars(
    "terminal.scrollbars",
    "Show scrollbars in lists",
    "When enabled, lists show vertical scrollbars using extended Unicode box\n"
    "drawing characters.  Some terminals or fonts may be incompatible with this.",
    true);

#define USE_HALF_CHARS

//------------------------------------------------------------------------------
// Returns true if any of the Unicode box drawing characters that Clink uses
// for borders and scrollbars do not occupy exactly 1 cell (for example in
// some East Asian code pages), in which case ASCII characters must be used
// instead.
bool use_ascii_box_drawing()
{
    static const char32_t c_box_chars[] = {
        0x2500,                                                         // ─
        0x2502,                                                         // │
        0x250c,                                                         // ┌
        0x2510,                                                         // ┐
        0x2514,                                                         // └
        0x2518,                                                         // ┘
        0x251c,                                                         // ├
        0x2524,                                                         // ┤
#ifdef SHOW_VERT_SCROLLBARS
        0x2503,                                                         // ┃
#ifdef USE_HALF_CHARS
        0x2575,                                                         // ╵
        0x2577,                                                         // ╷
        0x257d,                                                         // ╽
        0x257f,                                                         // ╿
#endif
#endif
    };

    for (char32_t c : c_box_chars)
    {
        if (wcwidth(c) != 1)
            return true;
    }
    return false;
}

//------------------------------------------------------------------------------
// The Unicode box drawing characters can show the scroll car in half cell
// steps.  The ASCII characters can only show it in whole cell steps.
static int32 get_scale_positions()
{
    if (use_ascii_box_drawing())
        return 1;
#ifdef USE_HALF_CHARS
    return 2;
#else
    return 1;
#endif
}

//------------------------------------------------------------------------------
inline int32 round(int32 pos) { return (pos & ~1); }

//------------------------------------------------------------------------------
bool use_vert_scrollbars()
{
    return g_terminal_scrollbars.get();
}

//------------------------------------------------------------------------------
int32 calc_scroll_car_size(int32 rows, int32 total)
{
    if (!use_vert_scrollbars() || rows <= 0 || rows >= total)
        return 0;

    const int32 scale_positions = get_scale_positions();
    const int32 min_car_size = scale_positions;
    const int car_size = max(min_car_size, min(scale_positions * rows, (scale_positions * rows * rows + (total / 2)) / total));
    return car_size;
}

//------------------------------------------------------------------------------
int32 calc_scroll_car_offset(int32 top, int32 rows, int32 total, int32 car_size)
{
    if (car_size <= 0)
        return 0;

    const int32 scale_positions = get_scale_positions();
    const int32 car_positions = ((rows * scale_positions) + 1 - car_size);
    if (car_positions <= 0)
        return 0;

    const double per_car_position = double(total - rows) / double(car_positions);
    if (per_car_position <= 0)
        return 0;

    const int32 car_offset = min((rows * scale_positions) - car_size, int32(double(top) / per_car_position));
    return car_offset;
}

//------------------------------------------------------------------------------
const char* get_scroll_car_char(int32 row, int32 car_offset, int32 car_size, bool floating)
{
    if (car_size <= 0)
        return nullptr;

    if (use_ascii_box_drawing())
    {
        if (row >= car_offset && row < car_offset + car_size)
            return floating ? "|" : "#";
        return nullptr;
    }

    row *= get_scale_positions();

#ifdef USE_HALF_CHARS
    int32 full_car_size = car_size;
    if (car_offset != round(car_offset))
        ++full_car_size;
    if (car_offset + car_size != round(car_offset + car_size))
        ++full_car_size;
    full_car_size = round(full_car_size + 1);

    if (row >= round(car_offset) && row < round(car_offset) + full_car_size)
    {
        static const char* const c_car_chars[] = {
            "\xe2\x95\xbd",                                             // ╽
            "\xe2\x94\x83",                                             // ┃
            "\xe2\x95\xbf",                                             // ╿
            "\xe2\x95\xb7",                                             // ╷
            "\xe2\x94\x82",                                             // │
            "\xe2\x95\xb5",                                             // ╵
        };

        int32 index;
        if (row == round(car_offset) && // This is the first cell of the scroll car...
            row != car_offset)          // ...and the first half is not part of the car.
        {
            index = 0;
        }
        else if (row == round(car_offset + car_size) && // This is the last cell of the scroll car...
                 row != car_offset + car_size)          // ...and the second half is not part of the car.
        {
            index = 2;
        }
        else
        {
            index = 1;
        }

        if (floating)
            index += 3;

        return c_car_chars[index];
    }
#else
    if (row >= car_offset && row < car_offset + car_size)
        return floating ? "\xe2\x94\x82" : "\xe2\x94\x83";              // │ or ┃
#endif

    return nullptr;
}

//------------------------------------------------------------------------------
const char* get_scroll_track_char()
{
    return use_ascii_box_drawing() ? "|" : "\xe2\x94\x82";                  // │
}

//------------------------------------------------------------------------------
int32 hittest_scroll_car(int32 row, int32 rows, int32 total)
{
    if (rows <= 1 || total <= 1)
        return 0;

    return row * (total - 1) / (rows - 1);
}

#endif
