// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include <terminal/mouse_input.h>

//------------------------------------------------------------------------------
TEST_CASE("mouse_input : decode_mouse_action")
{
    REQUIRE(decode_mouse_action('M', 0) == mouse_action::left_click);
    REQUIRE(decode_mouse_action('M', 2) == mouse_action::right_click);
    REQUIRE(decode_mouse_action('M', 32) == mouse_action::drag);
    REQUIRE(decode_mouse_action('M', 64) == mouse_action::wheel_up);
    REQUIRE(decode_mouse_action('M', 65) == mouse_action::wheel_down);
    REQUIRE(decode_mouse_action('M', 66) == mouse_action::wheel_left);
    REQUIRE(decode_mouse_action('M', 67) == mouse_action::wheel_right);

    // Modifier flags are ignored.
    REQUIRE(decode_mouse_action('M', 0|4|8|16) == mouse_action::left_click);
    REQUIRE(decode_mouse_action('M', 32|16) == mouse_action::drag);
    REQUIRE(decode_mouse_action('M', 64|4) == mouse_action::wheel_up);

    // Unsupported buttons and keys.
    REQUIRE(decode_mouse_action('M', 1) == mouse_action::none);
    REQUIRE(decode_mouse_action('M', 35) == mouse_action::none);
    REQUIRE(decode_mouse_action('x', 0) == mouse_action::none);
    REQUIRE(decode_mouse_action('m', 0) == mouse_action::none);
}

//------------------------------------------------------------------------------
TEST_CASE("mouse_input : mouse_click_tracker")
{
    mouse_click_tracker clicks;

    // A second click at the same position is a double click, and the next
    // click starts over.
    REQUIRE(!clicks.on_left_click(5, 7));
    REQUIRE(clicks.on_left_click(5, 7));
    REQUIRE(!clicks.on_left_click(5, 7));
    REQUIRE(clicks.on_left_click(5, 7));

    // A click at a different position starts over.
    REQUIRE(!clicks.on_left_click(5, 7));
    REQUIRE(!clicks.on_left_click(6, 7));
    REQUIRE(clicks.on_left_click(6, 7));
}
