// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#include "pch.h"
#include "maybe_windows.h"
#include "tib_base.h"
#include "tib_bindings.h"
#include "tib_commands.h"
#include "tib_context.h"
#include "tib_private.h"
#include <algorithm>
#include <assert.h>
#include <chrono>
#include <functional>

namespace tib {

static const char c_cursor_column_operation_var_name[] = "cursor_column_operation";
static const char c_mouse_left_down[] = "mouse_input_left_down";
static const char c_mouse_x[] = "mouse_input_x";
static const char c_mouse_y[] = "mouse_input_y";
static const char c_mouse_top[] = "mouse_input_top";
static const char c_mouse_left[] = "mouse_input_left";
static const char c_mouse_button[] = "mouse_input_button";
static const char c_mouse_click_x[] = "mouse_input_click_x";
static const char c_mouse_click_y[] = "mouse_input_click_y";
static const char c_last_click_tick[] = "mouse_input_last_click_tick";
static const char c_mouse_click_count[] = "mouse_input_click_count";

uint32_t g_add_to_kill_ring = 0;

static const char* s_trick_the_linker = 0;
extern "C" void prevent_COMDAT_folding(const char* str)
{
    s_trick_the_linker = str;
}

static bool is_in_string_list(const char* s, const char* const* list)
{
    while (*list)
    {
        if (!strcmp(s, *list))
            return true;
        ++list;
    }
    return false;
}

static int16_t cursor_column_continuation(editor_context& ctx, const char* command_name, const char* operation, const char* const* alt_command_names=nullptr)
{
    static const char c_continuation_var_name[] = "cursor_column_continuation";

    const char* const have_operation = ctx.get_named_value(c_cursor_column_operation_var_name);
    const bool continuing = (ctx.get_named_value(c_continuation_var_name) &&
                             (!operation || (operation && have_operation && !strcmp(have_operation, operation))) &&
                             (!strcmp(ctx.get_last_command_name(), command_name) ||
                              (alt_command_names && is_in_string_list(ctx.get_last_command_name(), alt_command_names))));

    int32_t cursor_column;
    if (continuing)
    {
        cursor_column = ctx.get_named_value_int(c_continuation_var_name);
    }
    else
    {
        cursor_column = ctx.get_relative_cursor().x;
        ctx.set_named_value_int(c_continuation_var_name, cursor_column);
    }

    ctx.set_named_value(c_cursor_column_operation_var_name, operation);

    return int16_t(cursor_column);
}

int32_t do_with_numeric_argument(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved, editor_command_func_t inverted, std::function<bool(void)> doit, uint8_t flags) noexcept
{
    int32_t n = ctx.get_numeric_argument();
    if (inverted && n < 0)
    {
        ctx.invert_argument_sign();
        return inverted(ctx, key, name, nullptr);
    }

    bool did = false;
    if (n > 0)
    {
        const bool had_selection = ctx.get_selection_state().has_selection();
        const bool group = ((flags & UNDO_GROUP) && n > 1);
        const bool kill_ring = ((flags & KILL_RING) || ((flags & KILL_RING_MULTI) && n > 1));

        if (kill_ring)
            ++g_add_to_kill_ring;

        if (group)
            ctx.begin_undo_group();

        while (n-- > 0)
        {
            did = doit();
            if (!did || (had_selection && !ctx.get_selection_state().has_selection()))
                break;
        }

        if (group)
            ctx.end_undo_group();

        if (kill_ring)
            --g_add_to_kill_ring;
    }

    if (!did && !(flags & NO_DING))
        ding();
    return 0;

}

//------------------------------------------------------------------------------

int32_t abort(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.reset_state();
    term_clear_playback();
    return 0;
}

int32_t accept_line(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.set_done();
    if (ctx.is_mark_active())
    {
        ctx.set_mark_active(false);
        ctx.display();
    }
    return 0;
}

//------------------------------------------------------------------------------

static const char* const c_screen_line_commands[] =
{
    "cua-screen-line-down",
    "cua-screen-line-up",
    "screen-line-down",
    "screen-line-up",
    nullptr
};

int32_t begin_of_line(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.begin_of_input();
    return 0;
}

int32_t end_of_line(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.end_of_input();
    return 0;
}

int32_t backward_char(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, forward_char, [&]() {
        return ctx.move_left();
    });
}

int32_t forward_char(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, backward_char, [&]() {
        return ctx.move_right();
    });
}

int32_t backward_word(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, forward_word, [&]() {
        return ctx.move_left(true/*word*/);
    }, NO_DING);
}

int32_t forward_word(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, backward_word, [&]() {
        return ctx.move_right(true/*word*/);
    }, NO_DING);
}

int32_t backward_bigword(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, forward_bigword, [&]() {
        return ctx.move_left(2/*bigword*/);
    }, NO_DING);
}

int32_t forward_bigword(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, backward_bigword, [&]() {
        return ctx.move_right(2/*bigword*/);
    }, NO_DING);
}

int32_t screen_line_down(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, screen_line_up, [&]() {
        return ctx.move_caret_vertically(1, cursor_column_continuation(ctx, "screen-line-down", nullptr, c_screen_line_commands));
    });
}

int32_t screen_line_up(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, screen_line_down, [&]() {
        return ctx.move_caret_vertically(-1, cursor_column_continuation(ctx, "screen-line-up", nullptr, c_screen_line_commands));
    });
}

//------------------------------------------------------------------------------

int32_t del_char_left(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    if (ctx.is_read_parameter() && ctx.get_caret() == 0 && ctx.get_length() == 0)
    {
        ctx.cancel_read_parameter();
        return 0;
    }

    return do_with_numeric_argument(ctx, key, name, resolved, del_char_right, [&]() {
        return ctx.backspace();
    }, UNDO_GROUP|KILL_RING_MULTI);
}

int32_t del_char_right(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, del_char_left, [&]() {
        return ctx.del();
    }, NO_DING|UNDO_GROUP|KILL_RING_MULTI);
}

int32_t del_line(editor_context& ctx, int32_t, const char*, const resolved_binding*) noexcept
{
    ++g_add_to_kill_ring;
    ctx.del_line();
    --g_add_to_kill_ring;
    return 0;
}

int32_t del_word_left(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, del_word_right, [&]() {
        return ctx.backspace(true/*word*/);
    }, NO_DING|UNDO_GROUP|KILL_RING);
}

int32_t del_word_right(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, del_word_left, [&]() {
        return ctx.del(true/*word*/);
    }, NO_DING|UNDO_GROUP|KILL_RING);
}

int32_t del_bigword_left(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, del_bigword_right, [&]() {
        return ctx.backspace(2/*bigword*/);
    }, NO_DING|UNDO_GROUP|KILL_RING);
}

int32_t del_bigword_right(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, del_bigword_left, [&]() {
        return ctx.del(2/*bigword*/);
    }, NO_DING|UNDO_GROUP|KILL_RING);
}

//------------------------------------------------------------------------------

int32_t redo(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, undo, [&]() {
        return ctx.redo();
    });
}

int32_t undo(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, redo, [&]() {
        return ctx.undo();
    });
}

int32_t undo_all(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.undo_all();
    return 0;
}

//------------------------------------------------------------------------------

int32_t clear_selection(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.clear_selection();
    return 0;
}

int32_t select_all(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.set_selection(0, uint16_t(ctx.get_text().length()));
    return 0;
}

int32_t select_word(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.select_word();
    return 0;
}

int32_t select_bigword(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.select_word(true/*bigword*/);
    return 0;
}

int32_t cua_begin_of_line(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.begin_of_input(true/*select*/);
    return 0;
}

int32_t cua_end_of_line(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.end_of_input(true/*select*/);
    return 0;
}

int32_t cua_backward_char(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, cua_forward_char, [&]() {
        return ctx.move_left(false/*word*/, true/*select*/);
    });
}

int32_t cua_forward_char(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, cua_backward_char, [&]() {
        return ctx.move_right(false/*word*/, true/*select*/);
    });
}

int32_t cua_backward_bigword(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, cua_forward_bigword, [&]() {
        return ctx.move_left(2/*bigword*/, true/*select*/);
    }, false/*ding*/);
}

int32_t cua_forward_bigword(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, cua_backward_bigword, [&]() {
        return ctx.move_right(2/*bigword*/, true/*select*/);
    }, false/*ding*/);
}

int32_t cua_backward_word(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, cua_forward_word, [&]() {
        return ctx.move_left(true/*word*/, true/*select*/);
    }, false/*ding*/);
}

int32_t cua_forward_word(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, cua_backward_word, [&]() {
        return ctx.move_right(true/*word*/, true/*select*/);
    }, false/*ding*/);
}

int32_t cua_screen_line_down(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, cua_screen_line_up, [&]() {
        return ctx.move_caret_vertically(1, cursor_column_continuation(ctx, "screen-line-down", nullptr, c_screen_line_commands), true/*select*/);
    });
}

int32_t cua_screen_line_up(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, cua_screen_line_down, [&]() {
        return ctx.move_caret_vertically(-1, cursor_column_continuation(ctx, "screen-line-up", nullptr, c_screen_line_commands), true/*select*/);
    });
}

//------------------------------------------------------------------------------

int32_t set_mark(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    const textpos_t mark = ctx.has_numeric_argument() ? ctx.get_numeric_argument() : ctx.get_caret();
    if (!ctx.set_mark(mark))
        ding();
    return 0;
}

int32_t exchange_caret_and_mark(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    if (!ctx.exchange_caret_and_mark())
        ding();
    return 0;
}

//------------------------------------------------------------------------------

int32_t cut(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.cut_to_clipboard();
    return 0;
}

int32_t copy(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.copy_to_clipboard();
    return 0;
}

int32_t paste(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.paste_from_clipboard();
    return 0;
}

int32_t self_insert(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    if (!is_self_insertable(key))
    {
ding:
        ding();
        return 0;
    }

    const char c = char(key);
    const bool input_unit = resolved && resolved->is_input_unit();
    const char* const sequence = input_unit ? resolved->sequence.c_str() : &c;
    const size_t sequence_length = input_unit ? resolved->sequence.length() : 1;
    if (!sequence_length)
        goto ding;

#ifdef DEBUG
    if (input_unit)
    {
        for (size_t i = 0; i < sequence_length; ++i)
            assert(is_self_insertable(uint8_t(sequence[0])));
    }
#endif

    bool handled = false;

    // The self-insert optimization collects as much raw insertable input as
    // possible into a single insert operation, requiring only a single
    // display refresh operation for the whole batch.
    //
    // However, the optimization may be turned off globally.  It may also be
    // suppressed for some scope in a specific input box, for example to
    // ensure that within some scope (perhaps for an extensibility framework)
    // any invocations of the self_insert editor command insert only a single
    // character without reading any further input from the terminal.
    if (!ctx.has_numeric_argument() &&
        g_optimize_self_insert &&
        ctx.get_allow_optimized_self_insert() &&
        input_unit &&
        ctx.find_available_command(resolved->binding_target.get_text()) == self_insert)
    {
        // Yield to the editor periodically even when input keeps arriving.
        const auto batch_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        if (resolved)
        {
            binding_prober probe(resolved);
            cstring input(sequence, sequence_length);
            cstring pending;

            // The end of macro text ends the lookahead, so a batch never
            // continues from macro text into live input.
            const auto peek_next = []() {
                return term_at_end_of_playback() ? int32_t(c_input_error) : term_in_peek();
            };

            int32_t peek = peek_next();
            while (is_self_insertable(peek) &&
                   std::chrono::steady_clock::now() < batch_deadline)
            {
                const auto next = probe.step(uint8_t(peek));
                if (next.more() && (pending.length() || uint8_t(peek) >= 0x80))
                {
                    const int32_t cin = term_in();
                    assert(cin == peek);
                    suppress_unused_var(cin);
                    const char byte = char(peek);
                    pending.append(&byte, 1);
                    peek = peek_next();
                    continue;
                }

                if (!next.is_input_unit() ||
                    !next.is_func_name(resolved->binding_target.get_text()) ||
                    next.has_binding_fallback() ||
                    next.dispatcher_target.lock().get() != &ctx ||
                    next.sequence.length() != pending.length() + 1 ||
                    memcmp(next.sequence.c_str(), pending.c_str(), pending.length()) != 0 ||
                    uint8_t(next.sequence.c_str()[pending.length()]) != peek)
                    break;

                const int32_t cin = term_in();
                assert(cin == peek);
                suppress_unused_var(cin);

                input.append(next.sequence.c_str(), next.sequence.length());
                pending.clear();
                peek = peek_next();
            }

            // If lookahead did not finish as self-insert, restore the bytes
            // already read so the normal resolver can handle them.
            if (pending.length() && term_unread(pending.c_str(), pending.length()) <= 0)
                ding();

            if (input.length() > sequence_length)
            {
                if (term_input_trace_enabled())
                {
                    for (size_t i = 0; i < input.length(); ++i)
                        term_input_trace("insert batch byte", uint8_t(input.c_str()[i]), i);
                }

                ctx.insert_typed_text(input.c_str(), input.length(), ctx.get_overwrite_mode());
                if (auto recorder = resolved->get_macro_recorder_if_recording())
                {
                    if (!recorder->record_kbd_macro_input(input.c_str() + sequence_length, input.length() - sequence_length))
                        ding();
                }

                handled = true;
            }
        }
    }

    if (!handled)
    {
        // FUTURE: and if n > 1 and c & 0x80 then it could collect a full
        // grapheme, and it's ok to use the 500 ms timeout for that.
        int32_t n = ctx.get_numeric_argument();
        if (n > 0)
        {
            // A repeated insert is its own undo entry; a single insert is
            // typed input that may join the preceding typed input.
            const bool repeated = (n > 1);
            if (repeated)
                ctx.begin_undo_group();
            while (n-- > 0)
            {
                if (term_input_trace_enabled())
                {
                    for (size_t i = 0; i < sequence_length; ++i)
                        term_input_trace("insert char", uint8_t(sequence[i]), n);
                }
                ctx.insert_typed_text(sequence, sequence_length, ctx.get_overwrite_mode());
            }
            if (repeated)
                ctx.end_undo_group();
        }
    }

    return 0;
}

binding_handle editor_context::start_quoted_insert()
{
    // All input during a quote is literal, including the quoted-insert key.

    // Nested quoted-insert shouldn't be possible, and would be nonsensical.
    if (m_quoted_insert_mode)
        return {};

    // Quoting is byte oriented, but a complete UTF8 codepoint is quoted as a
    // unit.  %s matches a complete codepoint and %b is the one-byte fallback
    // for anything else (control bytes, invalid UTF8, or a partial codepoint
    // followed by a mismatch or a timeout); the resolver picks the longest.
    static const auto tables = []() {
        auto table = std::make_shared<key_table>();
        table->add("%s", binding_target_func("quoted-insert-byte"), true);
        table->add("%b", binding_target_func("quoted-insert-byte"), true);
        auto list = std::make_shared<key_table_list>();
        list->push_back(table);
        return list;
    }();
    static const editor_command commands[] = {
        { "quoted-insert-byte", quoted_insert_byte_command },
    };

    auto mode = std::make_shared<contextual_mode>();
    mode->bindings = tables;
    mode->policy = binding_policy::exclusive;
    mode->set_commands(commands);
    auto handle = add_mode(mode, "quoted-insert");
    if (handle)
    {
        m_quoted_insert_mode = handle;
        // Preserve any numeric argument and mark; the byte command consumes
        // the numeric argument.
        set_auto_clear_numeric_argument(false);
        clear_auto_deactivate_mark();
    }
    return handle;
}

int32_t editor_context::quoted_insert_byte_command(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    // The sequence is either one byte (%b) or one complete UTF8 codepoint
    // (%s), which is at most 4 bytes.
    if (!resolved || !resolved->sequence.length() || resolved->sequence.length() > 4)
    {
        tib::ding();
        return 0;
    }

    const char* const sequence = resolved->sequence.c_str();
    const size_t sequence_length = resolved->sequence.length();
    // Positive counts repeat one quoted unit; negative counts consume that
    // many units once each, retaining the remaining argument between
    // dispatches.  A unit is a complete UTF8 codepoint, or else one byte.
    int32_t repeat = ctx.get_numeric_argument();
    // FUTURE: I don't understand the difference between negative and
    // positive numeric argument here...
    if (repeat < -1)
    {
        ctx.set_numeric_argument(repeat + 1);
        ctx.set_auto_clear_numeric_argument(false);
    }
    else
    {
        ctx.end_mode(ctx.m_quoted_insert_mode, false);
    }
    if (repeat < 0)
        repeat = 1;

    // Consume NUL as a quoted byte without inserting it into the text buffer.
    if (repeat > 0 && (sequence_length > 1 || sequence[0]))
    {
        // A repeated insert is its own undo entry; a single insert is typed
        // input that may join the preceding typed input.
        const bool repeated = (repeat > 1);
        if (repeated)
            ctx.begin_undo_group();
        while (repeat-- > 0)
            ctx.insert_typed_text(sequence, sequence_length, ctx.get_overwrite_mode());
        if (repeated)
            ctx.end_undo_group();
    }

    // Record the public command, rather than the private byte consumer, while
    // respecting a dispatch callback's request to exclude this invocation.
    if (!ctx.m_exclude_from_last_command)
        ctx.set_last_command("quoted-insert", quoted_insert);
    ctx.exclude_from_last_command();
    return 0;
}

int32_t quoted_insert(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.start_quoted_insert();
    return 0;
}

int32_t toggle_overwrite_mode(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.toggle_overwrite_mode();
    return 0;
}

//------------------------------------------------------------------------------

int32_t transpose_chars(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, nullptr, [&]() {
        return ctx.transpose();
    });
}

int32_t transpose_words(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, nullptr, [&]() {
        return ctx.transpose(true/*word*/);
    });
}

int32_t transpose_bigwords(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return do_with_numeric_argument(ctx, key, name, resolved, nullptr, [&]() {
        return ctx.transpose(2/*bigword*/);
    });
}

//------------------------------------------------------------------------------

static bool range_equals(const char* input, size_t len, const cstring& transformed)
{
    return len == transformed.length() && !memcmp(input, transformed.c_str(), len);
}

static int32_t transform_case(editor_context& ctx, transform_mode mode, bool toggle) noexcept
{
    const auto& selection = ctx.get_selection_state();
    const textpos_t anchor = selection.get_anchor();
    const textpos_t caret = selection.get_caret();

    textpos_t begin;
    textpos_t end;
    if (selection.has_selection())
    {
        begin = selection.get_sel_begin();
        end = selection.get_sel_end();
    }
    else
    {
        ctx.move_right(true/*word*/);
        end = ctx.get_caret();
        ctx.move_left(true/*word*/);
        begin = max(ctx.get_caret(), caret);
        ctx.set_selection(anchor, caret);
    }

    if (begin >= end)
        return 0;

    const char* const input = ctx.get_text().c_str() + begin;
    const size_t len = size_t(end - begin);
    cstring transformed;

    if (toggle)
    {
        if (!str_transform(input, len, transformed, transform_mode::upper))
            return -1;

        if (range_equals(input, len, transformed))
        {
            if (!str_transform(input, len, transformed, transform_mode::title))
                return -1;
        }
        else
        {
            cstring title;
            if (!str_transform(input, len, title, transform_mode::title))
                return -1;
            if (range_equals(input, len, title) &&
                !str_transform(input, len, transformed, transform_mode::lower))
                return -1;
        }
    }
    else if (!str_transform(input, len, transformed, mode))
    {
        return -1;
    }

    ctx.begin_undo_group();

    ctx.set_selection(begin, end);
    ctx.insert_text(transformed.c_str(), transformed.length());

    if (anchor != caret)
    {
        textpos_t new_anchor = begin;
        textpos_t new_caret = begin + uint32_t(transformed.length());
        if (anchor > caret)
        {
            new_anchor = new_caret;
            new_caret = begin;
        }
        ctx.set_selection(new_anchor, new_caret);
    }
    else if (toggle)
    {
        // Restore the caret to allow repeated toggling.
        ctx.set_caret(caret);
        if (caret > 0)
        {
            // Move left and right to snap to a grapheme boundary in case the
            // transformation alter where grapheme boundaries lie.
            ctx.move_left();
            ctx.move_right();
        }
    }

    ctx.end_undo_group();
    return 0;
}

int32_t upper_case(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return transform_case(ctx, transform_mode::upper, false/*toggle*/);
}

int32_t lower_case(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return transform_case(ctx, transform_mode::lower, false/*toggle*/);
}

int32_t capitalize(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return transform_case(ctx, transform_mode::title, false/*toggle*/);
}

int32_t toggle_case(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    return transform_case(ctx, transform_mode::upper, true/*toggle*/);
}

//------------------------------------------------------------------------------

int32_t digit_argument(tib::editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.exclude_from_last_command();
    if (!ctx.numeric_digit(key))
        ding();
    return 0;
}

int32_t universal_argument(tib::editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.exclude_from_last_command();
    if (!ctx.universal_argument())
        ding();
    return 0;
}

int32_t prefix_meta(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.exclude_from_last_command();
    static const char prefix = 0x1b;
    if (term_unread(&prefix, 1) <= 0)
        ding();
    return 0;
}

int32_t do_lowercase_version(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    // Invoke the binding for the key sequence with its final byte converted
    // to lowercase, as though that key sequence had been input.  The input
    // itself is not changed.
    ctx.exclude_from_last_command();

    resolved_binding lowercase;
    if (resolved && resolved->sequence.length())
    {
        cstring sequence = resolved->sequence;
        const size_t last = sequence.length() - 1;
        const char c = sequence.c_str()[last];
        if (c >= 'A' && c <= 'Z')
        {
            sequence.set_at(last, char(c + ('a' - 'A')));
            lowercase = ctx.lookup_keyseq(live_bindings, sequence.c_str(), sequence.length());
        }
    }

    if (lowercase.outcome != dispatch_outcome::match)
    {
        // No binding:  dispatch nothing, the same as an unbound key sequence.
        static const cstring c_empty;
        ctx.dispatch(resolved ? resolved->sequence : c_empty, key, nullptr, resolved);
    }
    else if (lowercase.binding_target.get_type() == binding_type::macro)
    {
        ctx.push_macro_text(lowercase.binding_target.get_text(), lowercase.binding_target.get_length());
    }
    else
    {
        // A lookup result cannot be dispatched, and dispatching it would
        // record it into a keyboard macro again.  Instead dispatch its target
        // directly, passing a copy of the original resolved_binding (which
        // provides the macro recorder) updated to describe the lowercase key
        // sequence.
        resolved_binding redirect(*resolved);
        redirect.sequence = lowercase.sequence;
        redirect.key = lowercase.key;
        redirect.binding_target = lowercase.binding_target;
        redirect.dispatcher_target = lowercase.dispatcher_target;
        redirect.params = std::move(lowercase.params);
        ctx.dispatch(redirect.sequence, redirect.key, &redirect.binding_target, &redirect);
    }

    return 0;
}

#ifdef INCLUDE_BRACKETED_PASTE
#error NYI.
int32_t bracketed_paste_begin(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    // TODO: this specific command is trivial to implement, but the hard part
    // is making bracketed paste work correctly for all input scenarios, not
    // just this one.  Hosts will need help hooking up support everywhere.
    return 0;
}
#endif

//------------------------------------------------------------------------------

int32_t start_kbd_macro(tib::editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    auto recorder = resolved ? resolved->get_macro_recorder() : nullptr;
    if (!recorder)
    {
ding:
        ding();
        return 0;
    }

    const bool append = ctx.has_numeric_argument();
    if (recorder->start_kbd_macro(append, &ctx) <= 0)
    {
        if (recorder->is_recording_kbd_macro())
            recorder->discard_last_recorded_keyseq();
        goto ding;
    }

    return 0;
}

int32_t end_kbd_macro(tib::editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    auto recorder = resolved ? resolved->get_macro_recorder_if_recording() : nullptr;
    if (!recorder)
    {
ding:
        ding();
        return 0;
    }

    const int32_t count = ctx.get_numeric_argument();
    recorder->discard_last_recorded_keyseq();
    if (!recorder->end_kbd_macro())
        goto ding;

    if (recorder->play_last_kbd_macro(count > 1 ? count - 1 : 0, &ctx) <= 0)
        goto ding;

    return 0;
}

int32_t call_last_kbd_macro(tib::editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    auto recorder = resolved ? resolved->get_macro_recorder() : nullptr;
    if (!recorder)
    {
ding:
        ding();
        return 0;
    }

    if (recorder->is_recording_kbd_macro())
    {
        recorder->discard_last_recorded_keyseq();
        goto ding;
    }

    if (recorder->play_last_kbd_macro(ctx.get_numeric_argument(), &ctx) <= 0)
        goto ding;

    return 0;
}

//------------------------------------------------------------------------------

static uint32_t get_scroll_lines(const editor_context& ctx)
{
    uint32_t scroll_lines = 3;

#ifdef _WIN32
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &scroll_lines, 0);
    if (scroll_lines == UINT_MAX)
    {
        // Page scrolling.
        scroll_lines = uint32_t(max(ctx.get_inner_extent().y - 1, 1));
        return scroll_lines;
    }
#endif

    // Constrain to one less than the number of visible rows.
    scroll_lines = uint32_t(max(min<int32_t>(ctx.get_inner_extent().y - 1, scroll_lines), 1));
    return scroll_lines;
}

static uint32_t get_scroll_chars(const editor_context& ctx)
{
    uint32_t scroll_chars = 3;

#ifdef _WIN32
    SystemParametersInfoW(SPI_GETWHEELSCROLLCHARS, 0, &scroll_chars, 0);
    if (scroll_chars == UINT_MAX)
    {
        scroll_chars = uint32_t(max(ctx.get_inner_extent().x - 1, 1));
        return scroll_chars;
    }
#endif

    // Constrain to half the number of visible columns.
    scroll_chars = uint32_t(max(min<int32_t>(ctx.get_inner_extent().x / 2, scroll_chars), 1));
    return scroll_chars;
}

int32_t mouse_input(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    if (!resolved || resolved->params.size() < 3)
    {
        ctx.clear_named_value(c_cursor_column_operation_var_name);
        return -1;
    }

    const uint32_t button = uint32_t(strtoul(resolved->params[0].c_str(), nullptr, 10));
    const uint32_t base_button = button & ~uint32_t(4 | 8 | 16);
    const uint32_t x = uint32_t(strtoul(resolved->params[1].c_str(), nullptr, 10));
    const uint32_t y = uint32_t(strtoul(resolved->params[2].c_str(), nullptr, 10));

    // Consecutive clicks cycle through 1 (set caret), 2 (select word), and 3
    // (select all).
    int32_t clicks = 1;
    if (key == 'M' && base_button == 0)
    {
        const auto now = std::chrono::steady_clock::now();
        const auto tick = int32_t(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count())|1; // Never 0.
#ifdef _WIN32
        const int32_t double_click_time = min(GetDoubleClickTime(), uint32_t(3000));
#else
        constexpr uint32_t double_click_time = 500;
#endif
        const int32_t last_click_tick = ctx.get_named_value_int(c_last_click_tick);
        const bool rapid_click = (last_click_tick &&
                                  ctx.get_named_value_int(c_mouse_button, -1) == base_button &&
                                  ctx.get_named_value_int(c_mouse_click_x, int32_min) == x &&
                                  ctx.get_named_value_int(c_mouse_click_y, int32_min) == y &&
                                  tick - last_click_tick <= double_click_time);
        const bool rapid_click_scrolled = (rapid_click &&
                                           (ctx.get_named_value_int(c_mouse_top, int32_min) != ctx.get_top() ||
                                            ctx.get_named_value_int(c_mouse_left, int32_min) != ctx.get_left()));
        if (rapid_click && !rapid_click_scrolled)
            clicks = ctx.get_named_value_int(c_mouse_click_count, 1) % 3 + 1;
        ctx.set_named_value_int(c_mouse_click_count, clicks);
        ctx.set_named_value_int(c_last_click_tick, tick);
        ctx.set_named_value_int(c_mouse_button, base_button);
        ctx.set_named_value_int(c_mouse_click_x, x);
        ctx.set_named_value_int(c_mouse_click_y, y);
        ctx.set_named_value_int(c_mouse_top, ctx.get_top());
        ctx.set_named_value_int(c_mouse_left, ctx.get_left());
    }

    switch (base_button)
    {
    case 64:
    case 65:
        // Mouse WHEEL.
        {
            const int16_t cursor_column = cursor_column_continuation(ctx, name, "wheel");
            const uint32_t scroll_lines = get_scroll_lines(ctx);
            if (scroll_lines)
                ctx.move_caret_vertically((base_button == 64 ? -1 : 1) * int32_t(scroll_lines), cursor_column);
            return 0;
        }

    case 66:
    case 67:
        // Mouse HWHEEL.
        {
            const int16_t cursor_column = cursor_column_continuation(ctx, name, "hwheel");
            const uint32_t scroll_chars = get_scroll_chars(ctx);
            if (scroll_chars)
                ctx.scroll_horizontally((base_button == 66 ? -1 : 1) * int32_t(scroll_chars), cursor_column);
            return 0;
        }

    case 0:
        // Left click.  Clicking within the inner extents sets the caret;
        // clicking outside is ignored (and returns -1 so something else can
        // opt to provide a fallback handler).
        if (key == 'M' || key == 'm')
            ctx.set_named_value_int(c_mouse_left_down, 0);
        if (key == 'M')
        {
            if (!ctx.set_caret_from_screen(x, y))
                goto unhandled;
            ctx.set_named_value_int(c_mouse_left_down, 1);

            ctx.set_named_value_int(c_mouse_x, x);
            ctx.set_named_value_int(c_mouse_y, y);
            if (clicks == 3)
            {
                ctx.set_selection(0, uint16_t(ctx.get_text().length()));
                ctx.set_named_value(c_cursor_column_operation_var_name, "triple_click");
            }
            else if (clicks == 2)
            {
                ctx.select_word();
                ctx.set_named_value(c_cursor_column_operation_var_name, "double_click");
            }
            else
            {
                ctx.reset_word_anchor();
                ctx.clear_named_value(c_cursor_column_operation_var_name);
            }
            return 0;
        }
        break;

    case 32:
        if (key == 'M')
        {
            if (!ctx.get_named_value_int(c_mouse_left_down))
                return 0;

            // No-op unless mouse actually moved.  Windows console can send
            // the sequence if the mouse moves even 1 pixel after clicking,
            // which is too sensitive.
            if (ctx.get_named_value_int(c_mouse_x) == x &&
                ctx.get_named_value_int(c_mouse_y) == y)
                return 0;

            // Dragging after a triple click keeps all of the text selected.
            const char* operation = ctx.get_named_value(c_cursor_column_operation_var_name);
            if (operation && strcmp(operation, "triple_click") == 0)
                return 0;

            const bool word = (operation && strcmp(operation, "double_click") == 0);
            textpos_t pos;
            screen_scroll_info scroll;
            if (!ctx.get_pos_from_screen(x, y, pos, &scroll))
                goto unhandled;

            switch (scroll.direction)
            {
            case screen_scroll_direction::up:
            case screen_scroll_direction::down:
                ctx.move_caret_vertically(scroll.vertical_row_delta, scroll.cursor_column);
                pos = ctx.get_caret();
                break;

            case screen_scroll_direction::left:
            case screen_scroll_direction::right:
                {
                    const int32_t direction = scroll.direction == screen_scroll_direction::left ? -1 : 1;
                    const uint32_t scroll_chars = get_scroll_chars(ctx);
                    if (scroll_chars)
                        ctx.scroll_horizontally(direction * int32_t(scroll_chars), scroll.cursor_column, !word);
                    pos = (word && scroll.direction == screen_scroll_direction::left) ?
                          ctx.get_left() : ctx.get_caret();
                }
                break;

            case screen_scroll_direction::none:
                break;
            }

            ctx.extend_selection(pos, word);
            if (!word)
                ctx.suppress_auto_horizontal_scroll();
            return 0;
        }
        break;

    case 2:
        // Right click.  Copies and clears any selection to the clipboard,
        // otherwise it pastes from the clipboard.
        if (key == 'M')
        {
            ctx.clear_named_value(c_cursor_column_operation_var_name);
            if (ctx.get_selection_state().has_selection())
            {
                ctx.copy_to_clipboard();
                ctx.set_selection(ctx.get_caret(), ctx.get_caret());
            }
            else
            {
                ctx.paste_from_clipboard();
            }
            return 0;
        }
        break;
    }

unhandled:
    ctx.clear_named_value(c_cursor_column_operation_var_name);
    return -1;
}

void reset_mouse_input(editor_context& ctx) noexcept
{
    ctx.clear_named_value(c_mouse_left_down);
}

//------------------------------------------------------------------------------

int32_t redisplay(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.force_redisplay();
    ctx.invalidate_border();
    ctx.display();
    return 0;
}

//------------------------------------------------------------------------------

int32_t lorem_ipsum(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept
{
    ctx.insert_text(
        "Lorem ipsum dolor sit amet, consectetur adipiscing elit, sed do "
        "eiusmod tempor incididunt ut labore et dolore magna aliqua.  Ut enim "
        "ad minim veniam, quis nostrud exercitation ullamco laboris nisi ut "
        "aliquip ex ea commodo consequat.  Duis aute irure dolor in "
        "reprehenderit in voluptate velit esse cillum dolore eu fugiat nulla "
        "pariatur.  Excepteur sint occaecat cupidatat non proident, sunt in "
        "culpa qui officia deserunt mollit anim id est laborum.");
    return 0;
}

//------------------------------------------------------------------------------

std::shared_ptr<key_table> make_default_key_table(bool numeric_argument)
{
    auto t = std::make_shared<key_table>();
    t->add("%s", binding_target_func("self-insert"), true);

    t->add("\000", 1, binding_target_func("set-mark"));     // Ctrl-@ (Ctrl-2)
    t->add("\001", binding_target_func("select-all"));      // Ctrl-A
    t->add("\003", binding_target_func("copy"));            // Ctrl-C
    t->add("\007", binding_target_func("abort"));           // Ctrl-G
    t->add("\010", binding_target_func("del-word-left"));   // VT sends 0x08 for Ctrl-Backspace.
    t->add("\r", binding_target_func("accept-line"));       // Ctrl-M / Enter
    t->add("\024", binding_target_func("transpose-chars")); // Ctrl-T
    t->add("\026", binding_target_func("paste"));           // Ctrl-V
    t->add("\027", binding_target_func("select-word"));     // Ctrl-W
    t->add("\030", binding_target_func("cut"));             // Ctrl-X
    t->add("\031", binding_target_func("redo"));            // Ctrl-Y
    t->add("\032", binding_target_func("undo"));            // Ctrl-Z

    t->add("\033c", binding_target_func("capitalize"));         // Alt-C (c)
    t->add("\033l", binding_target_func("lower-case"));         // Alt-L (l)
    t->add("\033t", binding_target_func("transpose-words"));    // Alt-T (t)
    t->add("\033u", binding_target_func("upper-case"));         // Alt-U (u)

    t->add("\033\024", binding_target_func("toggle-case"));     // Alt-Ctrl-T

    t->add("\177", binding_target_func("del-char-left"));       // VT sends 0x7F for Backspace.

    t->add("\033[H", binding_target_func("begin-of-line"));     // Home
    t->add("\033[F", binding_target_func("end-of-line"));       // End
    t->add("\033[D", binding_target_func("backward-char"));     // Left
    t->add("\033[C", binding_target_func("forward-char"));      // Right
    t->add("\033[1;5D", binding_target_func("backward-word"));  // Ctrl-Left
    t->add("\033[1;5C", binding_target_func("forward-word"));   // Ctrl-Right
    t->add("\033[B", binding_target_func("screen-line-down"));  // Down
    t->add("\033[A", binding_target_func("screen-line-up"));    // Up

    t->add("\033[1;2H", binding_target_func("cua-begin-of-line"));      // Shift-Home
    t->add("\033[1;2F", binding_target_func("cua-end-of-line"));        // Shift-End
    t->add("\033[1;2D", binding_target_func("cua-backward-char"));      // Shift-Left
    t->add("\033[1;2C", binding_target_func("cua-forward-char"));       // Shift-Right
    t->add("\033[1;6D", binding_target_func("cua-backward-word"));      // Shift-Ctrl-Left
    t->add("\033[1;6C", binding_target_func("cua-forward-word"));       // Shift-Ctrl-Right
    t->add("\033[1;2B", binding_target_func("cua-screen-line-down"));   // Shift-Down
    t->add("\033[1;2A", binding_target_func("cua-screen-line-up"));     // Shift-Up

    t->add("\033[2~", binding_target_func("toggle-overwrite-mode"));    // Ins
    t->add("\033[3~", binding_target_func("del-char-right"));           // Del
    t->add("\033[3;5~", binding_target_func("del-word-right"));         // Ctrl-Del

    t->add("\033[<%#;%#;%#M", binding_target_func("mouse-input"), true/*pattern*/); // Mouse press
    t->add("\033[<%#;%#;%#m", binding_target_func("mouse-input"), true/*pattern*/); // Mouse release

    for (char seq[3] = { '\033', 'A', 0 }; seq[1] <= 'Z'; ++seq[1])
        t->add(seq, binding_target_func("do-lowercase-version"));

    if (numeric_argument)
    {
        for (char seq[3] = { '\033', '0', 0 }; seq[1] <= '9'; ++seq[1])
            t->add(seq, binding_target_func("digit-argument"));
        t->add("\033-", binding_target_func("digit-argument"));
    }

    return t;
}

//------------------------------------------------------------------------------

static const editor_command c_commands[] =
{
    { "abort", abort },
    { "accept-line", accept_line },
    { "backward-bigword", backward_bigword },
    { "backward-char", backward_char },
    { "backward-word", backward_word },
    { "begin-of-line", begin_of_line },
#ifdef INCLUDE_BRACKETED_PASTE
    { "bracketed-paste-begin", bracketed_paste_begin },
#endif
    { "call-last-kbd-macro", call_last_kbd_macro },
    { "capitalize", capitalize },
    { "clear-selection", clear_selection },
    { "copy", copy },
    { "cua-backward-char", cua_backward_char },
    { "cua-backward-word", cua_backward_word },
    { "cua-begin-of-line", cua_begin_of_line },
    { "cua-end-of-line", cua_end_of_line },
    { "cua-forward-char", cua_forward_char },
    { "cua-forward-word", cua_forward_word },
    { "cua-screen-line-down", cua_screen_line_down },
    { "cua-screen-line-up", cua_screen_line_up },
    { "cut", cut },
    { "del-bigword-left", del_bigword_left },
    { "del-bigword-right", del_bigword_right },
    { "del-char-left", del_char_left },
    { "del-char-right", del_char_right },
    { "del-line", del_line },
    { "del-word-left", del_word_left },
    { "del-word-right", del_word_right },
    { "digit-argument", digit_argument },
    { "do-lowercase-version", do_lowercase_version },
    { "end-kbd-macro", end_kbd_macro },
    { "end-of-line", end_of_line },
    { "exchange-caret-and-mark", exchange_caret_and_mark },
    { "forward-bigword", forward_bigword },
    { "forward-char", forward_char },
    { "forward-word", forward_word },
    { "lorem-ipsum", lorem_ipsum },
    { "lower-case", lower_case },
    { "mouse-input", mouse_input },
    { "paste", paste },
    { "prefix-meta", prefix_meta },
    { "quoted-insert", quoted_insert },
    { "redisplay", redisplay },
    { "redo", redo },
    { "screen-line-down", screen_line_down },
    { "screen-line-up", screen_line_up },
    { "self-insert", self_insert },
    { "select-all", select_all },
    { "select-bigword", select_bigword },
    { "select-word", select_word },
    { "set-mark", set_mark },
    { "start-kbd-macro", start_kbd_macro },
    { "toggle-case", toggle_case },
    { "toggle-overwrite-mode", toggle_overwrite_mode },
    { "transpose-bigwords", transpose_bigwords },
    { "transpose-chars", transpose_chars },
    { "transpose-words", transpose_words },
    { "undo", undo },
    { "undo-all", undo_all },
    { "universal-argument", universal_argument },
    { "upper-case", upper_case },
};

void editor_context::ensure_commands()
{
    if (!s_commands.empty())
        return;

    for (const auto& command : c_commands)
        s_commands.emplace(command.name, command.func);
}

void editor_context::clear_all_commands()
{
    s_commands.clear();
    s_command_names.clear();
}

void editor_context::register_command(const char* name, editor_command_func_t func)
{
    assert(name);
    if (!name)
        return;

    const auto found = s_commands.find(name);

    if (found != s_commands.end() && strcmp(found->first, name) == 0)
    {
        if (func)
            found->second = func;
        else
            s_commands.erase(found);
    }
    else
    {
        s_command_names.emplace_back(name);
        name = s_command_names.back().c_str();
        s_commands.emplace(name, func);
    }
}

const std::map<const char*, editor_command_func_t, editor_context::stricmp_less>& editor_context::get_registered_commands()
{
    return s_commands;
}

editor_command_func_t editor_context::lookup_registered_command(const char* name)
{
    if (!name)
        return nullptr;

    const auto found = s_commands.find(name);

    if (found == s_commands.end() || _stricmp(found->first, name) != 0)
        return nullptr;

    return found->second;
}

editor_command_func_t editor_context::find_available_command(const char* name) const
{
    for (auto mode = m_modes.rbegin(); mode != m_modes.rend(); ++mode)
        if (auto func = (*mode)->find_command(name))
            return func;
    return lookup_registered_command(name);
}

std::vector<cstring> editor_context::s_command_names;
std::map<const char*, editor_command_func_t, editor_context::stricmp_less> editor_context::s_commands;

//------------------------------------------------------------------------------

}
