// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "maybe_windows.h"
#include "test.h"
#include "test_util.h"
#include "tib.h"
#include "tib_private.h"

// DISABLED:  These tests end and restart the terminal session that the test
// harness itself uses.  See the TODO.md item about testing the terminal.
#if 0
static int32_t s_logged_key = -1;
static int32_t s_logged_key_count = 0;

static void log_read_key(int32_t key, const char* src)
{
    s_logged_key = key;
    ++s_logged_key_count;
}

TEST_CASE("Terminal read key logging")
{
    struct restore_log_hook
    {
        test_terminal_host::log_read_key_func_t old = get_test_terminal_host().m_log_read_key;
        ~restore_log_hook()
        {
            tib::term_end();
            get_test_terminal_host().m_log_read_key = old;
            tib::term_begin();
        }
    } restore;
    tib::term_end();
    get_test_terminal_host().m_log_read_key = log_read_key;
    tib::term_begin();
    s_logged_key = -1;
    s_logged_key_count = 0;

    test_input_stream input("ab");
    REQUIRE(tib::term_in_peek() == 'a');
    REQUIRE(tib::term_in_peek() == 'a');
    REQUIRE(s_logged_key_count == 0);
    REQUIRE(tib::term_in() == 'a');
    REQUIRE(s_logged_key == 'a');
    REQUIRE(s_logged_key_count == 1);
    REQUIRE(tib::term_in() == 'b');
    REQUIRE(s_logged_key == 'b');
    REQUIRE(s_logged_key_count == 2);

    REQUIRE(tib::term_push_macro("M", 1) > 0);
    REQUIRE(tib::term_in_peek() == 'M');
    REQUIRE(s_logged_key_count == 2);
    REQUIRE(tib::term_in() == 'M');
    REQUIRE(s_logged_key == 'M');
    REQUIRE(s_logged_key_count == 3);
}
#endif

static void reset_queued_input()
{
    tib::term_clear_playback();
    while (tib::term_in_available(0))
        tib::term_in();
}

TEST_CASE("Queued input and macro playback")
{
    reset_queued_input();
    MAKE_CLEANUP([]() { reset_queued_input(); });

    SECTION("macro text is read before older queued input")
    {
        test_input_stream input("L");
        REQUIRE(tib::term_unread("rq") > 0);
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(tib::term_push_macro("M") > 0);
        REQUIRE(tib::term_has_macro_input());
        REQUIRE(tib::term_in() == 'M');
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(tib::term_in() == 'r');
        REQUIRE(tib::term_in() == 'q');
        REQUIRE(tib::term_in() == 'L');
    }

    SECTION("the end of macro text lasts until the next read")
    {
        test_input_stream input("L");
        REQUIRE(tib::term_unread("q") > 0);
        REQUIRE(tib::term_push_macro("M") > 0);
        REQUIRE(!tib::term_at_end_of_playback());
        REQUIRE(tib::term_in() == 'M');
        REQUIRE(tib::term_at_end_of_playback());
        REQUIRE(tib::term_in_peek() == 'q');    // A peek is not a read.
        REQUIRE(tib::term_at_end_of_playback());
        REQUIRE(tib::term_in() == 'q');
        REQUIRE(!tib::term_at_end_of_playback());
        REQUIRE(tib::term_push_macro("M") > 0);
        REQUIRE(tib::term_in() == 'M');
        REQUIRE(tib::term_at_end_of_playback());
        REQUIRE(tib::term_in() == 'L');         // Reading live input.
        REQUIRE(!tib::term_at_end_of_playback());
    }

    SECTION("consecutive macros are separate playback blocks")
    {
        test_input_stream input("");
        REQUIRE(tib::term_push_macro("ab") > 0);
        REQUIRE(tib::term_push_macro("c") > 0);
        REQUIRE(tib::term_in() == 'c');
        REQUIRE(tib::term_at_end_of_playback());
        REQUIRE(tib::term_has_macro_input());
        REQUIRE(tib::term_in() == 'a');
        REQUIRE(!tib::term_at_end_of_playback());
        REQUIRE(tib::term_in() == 'b');
        REQUIRE(tib::term_at_end_of_playback());
        REQUIRE(!tib::term_has_macro_input());
    }

    SECTION("live input queued by the terminal is not macro input")
    {
        test_input_stream input("");
        REQUIRE(tib::term_push_macro("M") > 0);
        REQUIRE(tib::term_in() == 'M');
        REQUIRE(input.queue_live_input("L"));
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(tib::term_at_end_of_playback());
        REQUIRE(tib::term_in() == 'L');
        REQUIRE(!tib::term_at_end_of_playback());

        // Reading live input queued by the terminal ends the nesting.
        for (int32_t i = 0; i < tib::c_max_playback_depth; ++i)
        {
            REQUIRE(tib::term_push_macro("M") > 0);
            REQUIRE(tib::term_in() == 'M');
        }
        REQUIRE(input.queue_live_input("L"));
        REQUIRE(tib::term_in() == 'L');
        REQUIRE(tib::term_push_macro("M") > 0);
        REQUIRE(tib::term_in() == 'M');
    }

    SECTION("replay of macro text remains macro input")
    {
        test_input_stream input("");
        REQUIRE(tib::term_unread("q") > 0);
        REQUIRE(tib::term_push_macro("ab") > 0);
        REQUIRE(tib::term_in() == 'a');
        REQUIRE(tib::term_in() == 'b');
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(tib::term_unread("ab") > 0);
        REQUIRE(tib::term_has_macro_input());
        REQUIRE(tib::term_in() == 'a');
        REQUIRE(tib::term_in() == 'b');
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(tib::term_in() == 'q');
    }

    SECTION("clearing playback with macro input queued clears all queued input")
    {
        test_input_stream input("L");
        REQUIRE(tib::term_unread("q") > 0);
        REQUIRE(tib::term_push_macro("M") > 0);
        tib::term_clear_playback();
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(tib::term_in() == 'L');
    }

    SECTION("clearing playback without macro input keeps queued input")
    {
        test_input_stream input("");
        REQUIRE(tib::term_unread("q") > 0);
        tib::term_clear_playback();
        REQUIRE(tib::term_in() == 'q');
    }

    SECTION("a macro pushed after the previous one is consumed is nested")
    {
        test_input_stream input("LL");
        for (int32_t i = 0; i < tib::c_max_playback_depth; ++i)
        {
            REQUIRE(tib::term_push_macro("M") > 0);
            REQUIRE(tib::term_in() == 'M');
        }
        REQUIRE(tib::term_push_macro("M") < 0);
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(tib::term_in() == 'L');

        // Reading live input ends the nesting.
        REQUIRE(tib::term_push_macro("M") > 0);
        REQUIRE(tib::term_in() == 'M');
        REQUIRE(tib::term_in() == 'L');
    }

    SECTION("a peek at live input does not end the nesting")
    {
        test_input_stream input("L");
        for (int32_t i = 0; i < tib::c_max_playback_depth; ++i)
        {
            REQUIRE(tib::term_push_macro("M") > 0);
            REQUIRE(tib::term_in() == 'M');
        }
        REQUIRE(tib::term_in_peek() == 'L');
        REQUIRE(tib::term_push_macro("M") < 0);
        REQUIRE(tib::term_in() == 'L');

        // Reading the live input ended the nesting.
        REQUIRE(tib::term_push_macro("M") > 0);
        REQUIRE(tib::term_in() == 'M');
    }
}

TEST_CASE("Terminal output interface")
{
    tib::cstring output;
    test_output_stream stream(output);

    tib::term_out("abc");
    tib::term_out("defghi", 3);
    tib::ding();

    REQUIRE(output == "abcdef");
    REQUIRE(stream.get_ding_count() == 1);
}

static size_t count_crlf(const tib::cstring& output)
{
    size_t count = 0;
    for (const char* p = output.c_str(); (p = strstr(p, "\r\n")) != nullptr; p += 2)
        ++count;
    return count;
}

// Counts the rows that CRLF and CUD move down.
static size_t count_rows_down(const tib::cstring& output)
{
    size_t count = count_crlf(output);
    for (const char* p = output.c_str(); (p = strstr(p, "\x1b[")) != nullptr;)
    {
        p += 2;
        size_t n = 0;
        bool digits = false;
        for (; *p >= '0' && *p <= '9'; ++p, digits = true)
            n = n * 10 + (*p - '0');
        if (*p == 'B')
            count += digits ? n : 1;
    }
    return count;
}

static bool ends_with_lf(const tib::cstring& output)
{
    return output.length() && output.c_str()[output.length() - 1] == '\n';
}

TEST_CASE("End display")
{
    SECTION("preserves input and requires a fresh begin_new_display")
    {
        tib::cstring output;
        test_output_stream stream(output);
        tib::input_box box;
        box.initialize("abc");
        box.set_caret(1);
        box.display();
        output.clear();
        box.end_display_lf();
        REQUIRE(count_crlf(output) == 1);
        REQUIRE(ends_with_lf(output));
        REQUIRE(box.get_text() == "abc");
        REQUIRE(box.get_selection_state().get_caret() == 1);
        REQUIRE(!box.is_done());
        REQUIRE(box.get_extent().y == 0);
        output.clear();
        box.end_display_lf();
        box.force_redisplay();
        box.display();
        REQUIRE(output.empty());
        box.begin_new_display();
        box.display();
        REQUIRE(strstr(output.c_str(), "abc") != nullptr);
    }

    SECTION("does not render pending input changes")
    {
        tib::cstring output;
        test_output_stream stream(output);
        for (int previously_displayed = 0; previously_displayed < 2; ++previously_displayed)
        {
            tib::input_box box;
            box.initialize("abc");
            box.set_origin(1, 1);
            if (previously_displayed)
                box.display();
            box.set_caret(3);
            box.insert_text("def");
            output.clear();
            box.end_display_lf();
            REQUIRE(strstr(output.c_str(), "def") == nullptr);
            REQUIRE(ends_with_lf(output));
            REQUIRE(box.get_text() == "abcdef");
            REQUIRE(box.get_selection_state().get_caret() == 6);
            REQUIRE(box.get_extent().y == 0);
        }
    }

    SECTION("distinguishes phantom rows from intentional empty rows")
    {
        tib::cstring output;
        test_output_stream stream(output);
        for (int fixed = 0; fixed < 2; ++fixed)
        {
            for (int newline = 0; newline < 2; ++newline)
            {
                tib::input_box box;
                box.set_max_width(4);
                box.set_max_height(2);
                box.set_variable_height(!fixed);
                box.initialize(newline ? "abcd\n" : "abcd");
                box.set_origin(1, 1);
                box.display();
                REQUIRE(box.get_extent().y == 2);
                output.clear();
                box.end_display_lf();
                // The final LF advances beyond both phantom and intentional rows.
                REQUIRE(count_crlf(output) == 1);
                REQUIRE(ends_with_lf(output));
            }
        }
    }

    SECTION("clears only a visible phantom row")
    {
        tib::cstring output;
        test_output_stream stream(output);
        for (int fixed = 0; fixed < 2; ++fixed)
        for (int bordered = 0; bordered < 2; ++bordered)
        for (int additional = 0; additional < 2; ++additional)
        for (int at_end = 0; at_end < 2; ++at_end)
        {
            tib::input_box box;
            auto colors = std::make_shared<tib::color_table>();
            colors->set_color(tib::color_element::base, "44");
            box.set_color_table(colors);
            box.set_max_width(8);
            box.set_max_height(2);
            box.set_variable_height(!fixed);
            if (bordered)
                box.set_border(&tib::c_light_border);
            box.initialize("abcdefghijklmnopqrstuvwx");
            box.set_caret(at_end ? 24 : 0);
            box.set_origin(1);
            if (additional)
            {
                tib::additional_display_line line;
                line.text.set("status");
                line.width = 6;
                box.set_additional_lines({ line });
            }
            output.clear();
            box.display();
            const bool phantom = !fixed && !bordered && !additional && at_end;
            if (phantom)
            {
                REQUIRE(box.get_extent().y == 2);
                REQUIRE(box.get_relative_cursor().y == 1);
                REQUIRE(strstr(output.c_str(), "\x1b[44m        ") != nullptr);
            }
            const int32_t line_breaks = box.get_extent().y -
                box.get_relative_cursor().y;
            output.clear();
            box.end_display_lf();
            // Clear the painted phantom row with the terminal's default color.
            REQUIRE((strstr(output.c_str(), "\x1b[m        ") != nullptr) == phantom);
            if (phantom)
            {
                REQUIRE(strstr(output.c_str(), "\x1b[44m") == nullptr);
                // Return to the real bottom row, then CRLF into the phantom row.
                REQUIRE(strstr(output.c_str(), "\x1b[A") != nullptr);
                REQUIRE(count_crlf(output) == 1);
            }
            REQUIRE(count_rows_down(output) == size_t(line_breaks));
            REQUIRE(ends_with_lf(output));
        }
    }

    SECTION("does not paint a newly formed phantom row")
    {
        tib::cstring output;
        test_output_stream stream(output);
        tib::input_box box;
        auto colors = std::make_shared<tib::color_table>();
        colors->set_color(tib::color_element::base, "44");
        box.set_color_table(colors);
        box.set_max_width(4);
        box.set_max_height(2);
        box.set_variable_height(true);
        box.initialize("abc");
        box.display();
        box.set_caret(3);
        box.insert_text("d");
        output.clear();
        box.end_display_lf();
        // The pending "d" is not displayed, so neither is its phantom row.
        REQUIRE(strstr(output.c_str(), "d") == nullptr);
        REQUIRE(strstr(output.c_str(), "\x1b[44m    ") == nullptr);
        REQUIRE(count_crlf(output) == 1);
        REQUIRE(ends_with_lf(output));
    }

    SECTION("does not draw left text set after the last display")
    {
        tib::cstring output;
        test_output_stream stream(output);
        tib::input_box box;
        box.set_left_text("old> ");
        box.initialize("abc");
        box.display();
        box.set_left_text("new> ");
        output.clear();
        box.end_display_lf();
        REQUIRE(strstr(output.c_str(), "new> ") == nullptr);
        REQUIRE(strstr(output.c_str(), "abc") == nullptr);
        REQUIRE(count_crlf(output) == 1);
        REQUIRE(ends_with_lf(output));
    }

    SECTION("erases additional rows the host did not clear")
    {
        tib::cstring output;
        test_output_stream stream(output);
        tib::input_box box;
        box.set_max_width(8);
        box.initialize("abc");
        tib::additional_display_line line;
        line.text.set("hint");
        line.width = 4;
        box.set_additional_lines({ line });
        box.display();
        REQUIRE(box.get_extent().y == 2);
        output.clear();
        box.end_display_lf();
        REQUIRE(strstr(output.c_str(), "hint") == nullptr);
        // Erase the additional row with the default color, then return to
        // the input row for the LF.
        const char* const reset = strstr(output.c_str(), "\x1b[m");
        REQUIRE(reset != nullptr);
        REQUIRE(strstr(reset, "        ") != nullptr);
        REQUIRE(strstr(output.c_str(), "\x1b[A") != nullptr);
        REQUIRE(count_crlf(output) == 1);
        REQUIRE(ends_with_lf(output));
    }

    SECTION("erases additional rows when the host clears them")
    {
        tib::cstring output;
        test_output_stream stream(output);
        tib::input_box box;
        box.set_max_width(8);
        box.set_border(&tib::c_light_border);
        box.initialize("abc");
        box.set_origin(1, 1);
        tib::additional_display_line bounded;
        bounded.text.set("hint");
        bounded.width = 4;
        tib::additional_display_line unbounded;
        unbounded.text.set("status");
        unbounded.width = 6;
        unbounded.bounded = false;
        box.set_additional_lines({ bounded, unbounded });
        box.display();
        REQUIRE(box.get_extent().y == 5);
        output.clear();
        box.clear_additional_lines();
        box.end_display_lf();
        REQUIRE(strstr(output.c_str(), "\x1b[K") != nullptr);
        // Erase both additional rows, then return to the bottom border row
        // for the LF.
        REQUIRE(strstr(output.c_str(), "\x1b[3;1H") != nullptr);
        REQUIRE(count_crlf(output) == 1);
        REQUIRE(strstr(output.c_str(), "abc") == nullptr);
        box.begin_new_display();
        box.set_origin(1, 8);
        box.display();
        REQUIRE(box.get_extent().y == 3);
    }

    SECTION("retains a full width bottom border")
    {
        tib::cstring output;
        test_output_stream stream(output);
        tib::input_box box;
        box.set_max_width(tib::get_terminal_size().x);
        box.set_border(&tib::c_light_border);
        box.initialize("abc");
        box.display();
        output.clear();
        box.end_display_lf();
        REQUIRE(strstr(output.c_str(), tib::c_light_border.bottom_right) == nullptr);
        REQUIRE(strstr(output.c_str(), "\x1b[K") == nullptr);
        REQUIRE(strstr(output.c_str(), "abc") == nullptr);
    }

    SECTION("keeps host additional lines for the next display")
    {
        tib::cstring output;
        test_output_stream stream(output);
        tib::input_box box;
        box.initialize("abc");
        tib::additional_display_line line;
        line.text.set("status");
        line.width = 6;
        box.set_additional_lines({ line });
        box.end_display_lf();
        REQUIRE(strstr(output.c_str(), "status") == nullptr);
        box.begin_new_display();
        output.clear();
        box.display();
        REQUIRE(strstr(output.c_str(), "status") != nullptr);
        REQUIRE(box.get_extent().y == 2);
    }
}

TEST_CASE("Terminal size comes from the host")
{
    tib::cstring output;
    test_output_stream stream(output);

    // This is an unusual size so it won't match the real terminal by accident.
    test_terminal_host& host = get_test_terminal_host();
    const tib::coord old_size = host.m_terminal_size;
    host.m_terminal_size = { 97, 33 };
    const tib::coord size = tib::get_terminal_size();

    tib::input_box box;
    box.initialize("abc");
    box.set_origin(1);
    box.display();
    const tib::coord displayed_size = box.get_term_size();

    host.m_terminal_size = old_size;
    REQUIRE(size.x == 97);
    REQUIRE(size.y == 33);
    REQUIRE(displayed_size.x == 97);
    REQUIRE(displayed_size.y == 33);
}

TEST_CASE("Reflowed cursor row")
{
    tib::cstring output;
    test_output_stream stream(output);
    const int16_t w = tib::get_terminal_size().x;
    REQUIRE(w >= 20);
    const int16_t h = w / 2;

    auto make_text = [](int32_t len)
    {
        tib::cstring text;
        for (int32_t i = 0; i < len; ++i)
            text.append_char(char('a' + i % 26), 1);
        return text;
    };

    // Border whose right edge is a space, or not.
    tib::border_definition space_edge;
    space_edge.top_left = "+";
    space_edge.top = "-";
    space_edge.top_right = "+ ";
    space_edge.left = "|";
    space_edge.right = "| ";
    space_edge.bottom_left = "+";
    space_edge.bottom = "-";
    space_edge.bottom_right = "+ ";
    tib::border_definition solid_edge = space_edge;
    solid_edge.top_right = "+";
    solid_edge.right = "|";
    solid_edge.bottom_right = "+";

    SECTION("nothing displayed")
    {
        tib::input_box box;
        box.initialize("abc");
        REQUIRE(box.get_reflowed_cursor_row(h) == 0);
    }

    SECTION("same width")
    {
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize(make_text(w + 3).c_str());
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_term_size().x == w);
        REQUIRE(box.get_relative_cursor().y == 1);
        REQUIRE(box.get_reflowed_cursor_row(w) == 1);
    }

    SECTION("full width rows")
    {
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize(make_text(w * 2 + 3).c_str());
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_relative_cursor().y == 2);
        REQUIRE(box.get_relative_cursor().x == 3);
        // The full width rows are soft wrapped, so all three rows are one
        // logical line, which rejoins when wider.
        REQUIRE(box.get_reflowed_cursor_row(w * 2) == 1);
        REQUIRE(box.get_reflowed_cursor_row(w * 3) == 0);
        // The logical line splits when narrower.
        REQUIRE(box.get_reflowed_cursor_row(h) == (w * 2 + 3) / h);
        REQUIRE(box.get_reflowed_cursor_row(2) == (w * 2 + 3) / 2);
    }

    SECTION("caret within full width rows")
    {
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize(make_text(w * 2 + 3).c_str());
        box.set_caret(w + 5);
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_relative_cursor().y == 1);
        REQUIRE(box.get_reflowed_cursor_row(w * 2) == 0);
        REQUIRE(box.get_reflowed_cursor_row(h) == (w + 5) / h);
    }

    SECTION("line breaks")
    {
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize("abcdefghij\nab\nxyz");
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_relative_cursor().y == 2);
        REQUIRE(box.get_relative_cursor().x == 3);
        REQUIRE(box.get_reflowed_cursor_row(w * 2) == 2);
        // Narrower:  "abcdefghij" takes 3 rows, "ab" takes 1 row.
        REQUIRE(box.get_reflowed_cursor_row(4) == 4);
        // The cursor at column 3 moves to the next row.
        REQUIRE(box.get_reflowed_cursor_row(3) == 6);
    }

    SECTION("trailing spaces")
    {
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize("abc      \nxyz");
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_relative_cursor().y == 1);
        // Only "abc" counts, so it fits in 4 columns.
        REQUIRE(box.get_reflowed_cursor_row(4) == 1);
        REQUIRE(box.get_reflowed_cursor_row(2) == 2 + 3 / 2);
    }

    SECTION("left text")
    {
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize("xyz");
        box.set_left_text(make_text(w + 4).c_str());
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_relative_cursor().y == 1);
        REQUIRE(box.get_relative_cursor().x == 7);
        // The left text's first row is full width, so it is soft wrapped.
        REQUIRE(box.get_reflowed_cursor_row(w * 2) == 0);
        REQUIRE(box.get_reflowed_cursor_row(h) == (w + 7) / h);
    }

    SECTION("full width border")
    {
        tib::input_box box;
        box.set_max_width(w);
        box.set_max_height(5);
        box.set_variable_height(true);
        box.set_border(&tib::c_light_border);
        box.initialize("abc");
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_extent().x == w);
        REQUIRE(box.get_relative_cursor().y == 1);
        REQUIRE(box.get_relative_cursor().x == 4);
        // The top border is full width, so it is soft wrapped.
        REQUIRE(box.get_reflowed_cursor_row(w * 2) == 0);
        REQUIRE(box.get_reflowed_cursor_row(h) == (w + 4) / h);
    }

    SECTION("narrower border")
    {
        tib::input_box box;
        box.set_max_width(10);
        box.set_max_height(5);
        box.set_variable_height(true);
        box.set_border(&tib::c_light_border);
        box.initialize("abc");
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_extent().x == 12);
        REQUIRE(box.get_relative_cursor().y == 1);
        REQUIRE(box.get_reflowed_cursor_row(w * 2) == 1);
        REQUIRE(box.get_reflowed_cursor_row(6) == 2 + 4 / 6);
        REQUIRE(box.get_reflowed_cursor_row(4) == 3 + 4 / 4);
    }

    SECTION("border edge")
    {
        for (int solid = 0; solid < 2; ++solid)
        {
            tib::input_box box;
            box.set_max_width(w);
            box.set_max_height(5);
            box.set_variable_height(true);
            box.set_border(solid ? &solid_edge : &space_edge);
            box.initialize("a\nb\nc");
            box.set_origin(1);
            box.display();
            REQUIRE(box.get_extent().x == w);
            REQUIRE(box.get_relative_cursor().y == 3);
            REQUIRE(box.get_relative_cursor().x == 2);
            // The top border and two input rows are above the cursor.  Each
            // reaches the right edge (a space at the edge is printed, too), so
            // they are soft wrapped into one logical line with the cursor's
            // row.
            REQUIRE(box.get_reflowed_cursor_row(w - 1) == (w * 3 + 2) / (w - 1));
        }
    }
}

TEST_CASE("Displayed row counts")
{
    tib::cstring output;
    test_output_stream stream(output);
    const int16_t w = tib::get_terminal_size().x;
    REQUIRE(w >= 20);

    auto make_text = [](int32_t len)
    {
        tib::cstring text;
        text.append_char('x', len);
        return text;
    };

    auto verify = [](const tib::input_box& box, const tib::displayed_row_counts& expected)
    {
        const tib::displayed_row_counts counts = box.get_displayed_row_counts();
        REQUIRE(counts.top_border == expected.top_border);
        REQUIRE(counts.left_text == expected.left_text);
        REQUIRE(counts.input == expected.input);
        REQUIRE(counts.phantom == expected.phantom);
        REQUIRE(counts.bottom_border == expected.bottom_border);
        REQUIRE(counts.additional_lines == expected.additional_lines);
        REQUIRE(box.get_extent().y == counts.top_border + counts.left_text + counts.input +
                counts.phantom + counts.bottom_border + counts.additional_lines);
    };

    tib::input_box box;
    box.set_max_height(5);
    box.set_variable_height(true);

    SECTION("not displayed")
    {
        box.initialize("abc");
        verify(box, {});
        box.set_origin(1);
        box.display();
        verify(box, { 0, 0, 1, 0, 0, 0 });
        box.end_display_lf();
        verify(box, {});
    }

    SECTION("left text")
    {
        box.initialize("abc");
        box.set_left_text(make_text(w + 4).c_str());
        box.set_origin(1);
        box.display();
        verify(box, { 0, 1, 1, 0, 0, 0 });
    }

    SECTION("phantom row")
    {
        box.initialize(make_text(w).c_str());
        box.set_origin(1);
        box.display();
        verify(box, { 0, 0, 1, 1, 0, 0 });
    }

    SECTION("everything else")
    {
        tib::additional_display_line line;
        line.text.set("status");
        line.width = 6;
        box.set_border(&tib::c_light_border);
        box.initialize("abc\ndef");
        box.set_left_text(make_text(w + 4).c_str());
        box.set_additional_lines({ line });
        box.set_origin(1);
        box.display();
        verify(box, { 1, 1, 2, 0, 1, 1 });
    }

    SECTION("scrolled")
    {
        box.set_max_height(2);
        box.initialize("a\nb\nc\nd");
        box.set_origin(1);
        box.display();
        verify(box, { 0, 0, 2, 0, 0, 0 });
    }
}

// Drawing the border must leave the cursor at the origin column, even when no
// top or left border forces moving the cursor before drawing the input.
TEST_CASE("Input starts at the origin after drawing the border")
{
    tib::cstring output;
    test_output_stream stream(output);

    tib::border_definition bottom_only;
    bottom_only.bottom = "=";
    tib::border_definition right_only;
    right_only.right = "=";

    for (const auto* border : { &bottom_only, &right_only })
    {
        for (int16_t origin : { 1, 4 })
        {
            tib::input_box box;
            box.set_max_width(10);
            box.set_border(border);
            box.initialize("abc");
            box.set_origin(origin);
            output.clear();
            box.display();

            const char* const edge = strrchr(output.c_str(), '=');
            const char* const text = strstr(output.c_str(), "abc");
            REQUIRE(edge != nullptr);
            REQUIRE(text != nullptr);
            REQUIRE(edge < text);
            const char* const col = strstr(edge, tib::term_col(origin));
            REQUIRE(col != nullptr);
            REQUIRE(col < text);
        }
    }
}

TEST_CASE("Soft wraps at the right edge")
{
    tib::cstring output;
    test_output_stream stream(output);
    const int16_t w = tib::get_terminal_size().x;
    REQUIRE(w >= 20);

    tib::cstring text;
    for (int32_t i = 0; i < w + 3; ++i)
        text.append_char(char('a' + i % 26), 1);

    SECTION("full width input row")
    {
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize(text.c_str());
        box.set_origin(1);
        output.clear();
        box.display();
        // Re-printing the next row's first character finishes the pending
        // wrap, so no CRLF is needed to move to the next row.
        REQUIRE(strstr(output.c_str(), "\r\n") == nullptr);
        REQUIRE(box.get_relative_cursor().y == 1);
    }

    SECTION("moving down keeps soft wraps")
    {
        tib::cstring long_text;
        for (int32_t i = 0; i < w * 2 + 3; ++i)
            long_text.append_char(char('a' + i % 26), 1);
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize(long_text.c_str());
        box.set_caret(0);
        box.set_origin(1);
        box.display();
        REQUIRE(box.get_relative_cursor().y == 0);
        // An LF would clear the soft wraps of the rows it leaves, so moving
        // down through rows that exist already uses CUD.
        box.set_caret(w * 2 + 3);
        output.clear();
        box.display();
        REQUIRE(box.get_relative_cursor().y == 2);
        REQUIRE(strstr(output.c_str(), "\n") == nullptr);
        REQUIRE(strstr(output.c_str(), "\x1b[2B") != nullptr);
    }

    SECTION("full width last row")
    {
        // An unbounded additional line as wide as the terminal is the last
        // row, and it reaches the right edge.
        tib::input_box box;
        box.set_max_height(5);
        box.set_variable_height(true);
        box.initialize("abc");
        tib::additional_display_line line;
        line.text.set(tib::cstring(text.c_str(), w).c_str());
        line.width = w;
        line.bounded = false;
        box.set_additional_lines({ line });
        box.set_origin(1);
        output.clear();
        box.display();
        REQUIRE(box.get_extent().y == 2);
        // Finishing the last row's pending wrap would print a placeholder
        // below the display, which could scroll the terminal, so a CR clears
        // it instead.
        REQUIRE(strstr(output.c_str(), "\x1b[m \x08") == nullptr);
        REQUIRE(box.get_relative_cursor().y == 0);
    }
}

TEST_CASE("Origin moved by the host")
{
    tib::cstring output;
    test_output_stream stream(output);

    tib::input_box box;
    box.set_max_width(8);
    box.initialize("abc");
    tib::additional_display_line line;
    line.text.set("hint");
    line.width = 4;
    box.set_additional_lines({ line });
    box.set_origin(1);
    box.display();
    REQUIRE(box.get_extent().y == 2);

    // The rows exist already, so CUD moves down.
    output.clear();
    box.force_redisplay();
    box.display();
    REQUIRE(count_crlf(output) == 0);
    REQUIRE(count_rows_down(output) == 1);

    // The rows might not exist below the new origin, so CRLF moves down.
    box.move_to_origin();
    box.reset_origin_row();
    output.clear();
    box.display();
    REQUIRE(strstr(output.c_str(), "abc") != nullptr);
    REQUIRE(strstr(output.c_str(), "hint") != nullptr);
    REQUIRE(count_crlf(output) == 1);
    REQUIRE(count_rows_down(output) == 1);
    REQUIRE(box.get_relative_cursor().y == 0);
}

TEST_CASE("Base background color")
{
    tib::cstring output;
    test_output_stream stream(output);
    auto colors = std::make_shared<tib::color_table>();
    colors->set_color(tib::color_element::base, "44");

    SECTION("incremental update that begins with FACE_EMPTY")
    {
        struct callbacks : tib::editor_callbacks
        {
            void provide_faces(const tib::input_buffer&, tib::cstring& faces) override
            {
                for (size_t i = 0; i < faces.length(); ++i)
                    faces.set_at(i, tib::FACE_EMPTY);
            }
        } cb;

        tib::input_box box;
        box.set_callbacks(&cb);
        box.set_color_table(colors);
        box.set_max_width(20);
        box.initialize("ab");
        box.set_caret(2);
        box.display();
        box.insert_text("c");
        output.clear();
        box.display();
        REQUIRE(strstr(output.c_str(), "\x1b[44mc") != nullptr);
    }

    SECTION("pending wrap placeholder in an empty input row")
    {
        tib::cstring text;
        text.append_char('x', tib::get_terminal_size().x);
        tib::input_box box;
        box.set_color_table(colors);
        box.set_max_height(3);
        box.set_variable_height(true);
        box.initialize(text.c_str());
        box.set_caret(tib::textpos_t(text.length()));
        box.set_origin(1);
        output.clear();
        box.display();
        REQUIRE(box.get_extent().y == 2);
        REQUIRE(strstr(output.c_str(), "\x1b[44m \x08") != nullptr);
        REQUIRE(strstr(output.c_str(), "\x1b[m \x08") == nullptr);
    }
}

// DISABLED:  These tests end and restart the terminal session that the test
// harness itself uses.  See the TODO.md item about testing the terminal.
#if 0
namespace {
tib::cstring s_shutdown_events;

class shutdown_test_input final : public tib::terminal_in
{
public:
    ~shutdown_test_input() override { s_shutdown_events.append("I"); }
    bool enable_mouse_input(tib::mouse_input_mode mode, bool) noexcept override
    {
        if (mode == tib::mouse_input_mode::none)
            s_shutdown_events.append("M");
        return true;
    }
    int32_t read() noexcept override { return -1; }
    bool available(uint32_t) noexcept override { return false; }
};

class shutdown_test_output final : public tib::terminal_out
{
public:
    ~shutdown_test_output() override { s_shutdown_events.append("O"); }
    void write(const char* s, size_t len) noexcept override { s_shutdown_events.append(s, len); }
    void ding() noexcept override {}
};

class shutdown_test_host final : public tib::terminal_host
{
public:
    tib::terminal_in* new_terminal_in(tib::pushed_input&) override { return new shutdown_test_input; }
    tib::terminal_out* new_terminal_out() override { return new shutdown_test_output; }
    void on_terminal_end() noexcept override { s_shutdown_events.append("E"); }
};
}

namespace {
class trace_test_host : public test_terminal_host
{
public:
    bool wants_input_trace() const noexcept override { return m_wants_trace; }
    void on_input_trace(const char*, int32_t, size_t) noexcept override { ++m_trace_count; }
    bool m_wants_trace = false;
    int32_t m_trace_count = 0;
};
}

TEST_CASE("Terminal input trace is only sent when the host wants it")
{
    trace_test_host host;
    tib::term_end();
    tib::set_terminal_host(&host);

    int32_t quiet_count = -1;
    {
        tib::term_begin();
        host.m_wants_trace = true; // Not seen until the next term_begin().
        {
            test_input_stream input("ab");
            tib::term_in();
            tib::term_in();
        }
        quiet_count = host.m_trace_count;
        tib::term_end();
    }

    int32_t traced_count = -1;
    {
        tib::term_begin();
        {
            test_input_stream input("ab");
            tib::term_in();
            tib::term_in();
        }
        traced_count = host.m_trace_count;
        tib::term_end();
    }

    install_test_terminal();
    tib::term_begin();
    REQUIRE(quiet_count == 0);
    REQUIRE(traced_count > 0);
}

TEST_CASE("Terminal shutdown runs before interface destruction and only on the final end")
{
    shutdown_test_host host;
    tib::term_end();
    tib::set_terminal_host(&host);
    s_shutdown_events.clear();
    tib::term_begin();
    const bool mouse_enabled = tib::enable_mouse_input(tib::mouse_input_mode::DRAG);
    tib::term_begin();
    tib::term_end();
    const bool deferred = s_shutdown_events.empty();
    tib::term_end();
    const bool ordered = s_shutdown_events == "M\x1b[?25h\x1b[mEIO";
    tib::term_out("unexpected");
    const bool detached = s_shutdown_events == "M\x1b[?25h\x1b[mEIO";
    install_test_terminal();
    tib::term_begin();
    REQUIRE(mouse_enabled);
    REQUIRE(deferred);
    REQUIRE(ordered);
    REQUIRE(detached);
}

TEST_CASE("Terminal end notifies the host when shutdown is forced")
{
    shutdown_test_host host;
    tib::term_end();
    tib::set_terminal_host(&host);
    s_shutdown_events.clear();
    tib::term_begin();
    tib::term_begin();
    tib::term_sigint();
    const bool ordered = s_shutdown_events == "M\x1b[?25h\x1b[mEIO";
    install_test_terminal();
    tib::term_begin();
    REQUIRE(ordered);
}
#endif

TEST_CASE("Pushed input indexing, truncation, and swap")
{
    tib::pushed_input a;
    REQUIRE(a.push("xabc"));
    REQUIRE(a.read() == 'x');           // Move the head off zero.
    REQUIRE(a.push(tib::c_input_error));
    REQUIRE(a.size() == 4);
    REQUIRE(a.at(0) == 'a');
    REQUIRE(a.at(2) == 'c');
    REQUIRE(a.at(3) == tib::c_input_error);

    a.truncate(2);
    REQUIRE(a.size() == 2);
    REQUIRE(a.at(1) == 'b');
    a.truncate(5);
    REQUIRE(a.size() == 2);

    tib::pushed_input b;
    REQUIRE(b.push("z"));
    a.swap(b);
    REQUIRE(a.size() == 1);
    REQUIRE(a.read() == 'z');
    REQUIRE(b.size() == 2);
    REQUIRE(b.read() == 'a');
    REQUIRE(b.read() == 'b');
    REQUIRE(b.empty());
}

TEST_CASE("Pushed input blocks keep their source")
{
    tib::pushed_input a;
    REQUIRE(a.push("lv"));
    REQUIRE(a.push_playback("pq", 2));
    REQUIRE(a.playback_depth() == 1);
    REQUIRE(a.next_is_playback());
    REQUIRE(a.size() == 4);
    REQUIRE(a.at(0) == 'p');
    REQUIRE(a.at(2) == 'l');

    // Truncating drops values, not sources.
    a.truncate(3);
    REQUIRE(a.size() == 3);
    REQUIRE(a.at(2) == 'l');

    // Swapping moves the blocks with their sources.
    tib::pushed_input b;
    a.swap(b);
    REQUIRE(a.empty());
    REQUIRE(!a.next_is_playback());
    REQUIRE(b.next_is_playback());
    REQUIRE(b.read() == 'p');
    REQUIRE(b.read() == 'q');
    REQUIRE(b.at_end_of_playback());
    REQUIRE(!b.next_is_playback());

    // Live input appended behind exhausted playback text is live.
    REQUIRE(b.push("x"));
    REQUIRE(!b.next_is_playback());
    REQUIRE(b.at_end_of_playback());
    REQUIRE(b.read() == 'l');
    REQUIRE(!b.at_end_of_playback());
    REQUIRE(b.playback_depth() == 0);
    REQUIRE(b.read() == 'x');
    REQUIRE(b.empty());
}
