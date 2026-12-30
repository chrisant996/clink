// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "terminal_host.h"
#include "key_dispatcher.h"
#include "terminal.h"
#include "terminal_helpers.h"
#include "screen_buffer.h"
#include "find_line.h"
#include "win_terminal_in.h"
#include "win_screen_buffer.h"
#include "ecma48_terminal_out.h"

#include <core/base.h>
#include <core/log.h>
#include <core/os.h>
#include <core/settings.h>

#include <tib_display.h>

#include <assert.h>
#include <memory>

//------------------------------------------------------------------------------
static clink_terminal_host* s_host = nullptr;
static int32 s_began = 0;
static bool s_end_show_cursor = true;
static key_tester* s_key_tester = nullptr;

//------------------------------------------------------------------------------
static bool get_cursor_visibility_mode()
{
#ifdef DEBUG
    // For this to take effect, it must be set before host is instantiated, so
    // before `clink inject`.
    str<16> value;
    return !(os::get_env("DEBUG_NO_HIDE_CURSOR", value) && atoi(value.c_str()) != 0);
#else
    return true;
#endif
}



//------------------------------------------------------------------------------
const char* get_bell_string()
{
    const char* bell = nullptr;

    switch (g_bell_preference)
    {
    default:
        assert(false && "unrecognized bell preference");
    case bell_preference::none:
        break;
    case bell_preference::visible:
        bell = tgetstr("vb", nullptr);
        break;
    case bell_preference::audible:
        bell = "\x07";
        break;
    }

    return bell;
}

//------------------------------------------------------------------------------
void terminal_out::ding() noexcept
{
    if (const char* bell = get_bell_string())
        write(bell, strlen(bell));
}



//------------------------------------------------------------------------------
// An ecma48_terminal_out that owns the screen buffer it uses.  The screen
// buffer is in a base class so that it's constructed before
// ecma48_terminal_out.
struct win_screen_buffer_holder
{
    win_screen_buffer m_owned_screen;
};

class session_terminal_out : private win_screen_buffer_holder, public ecma48_terminal_out
{
public:
                    session_terminal_out() : ecma48_terminal_out(m_owned_screen) {}
};

//------------------------------------------------------------------------------
tib::terminal_in* clink_terminal_host::new_terminal_in(tib::pushed_input& pushed)
{
    return make_terminal_in<win_terminal_in>(m_cursor_visibility, &pushed);
}

//------------------------------------------------------------------------------
void clink_terminal_host::register_terminal_in(terminal_in* in)
{
    in->set_key_tester(s_key_tester);
    set_active_terminal_in(in);
}

//------------------------------------------------------------------------------
void clink_terminal_host::register_terminal_out(terminal_out* out)
{
    set_active_terminal_out(out);
}

//------------------------------------------------------------------------------
tib::terminal_out* clink_terminal_host::new_terminal_out()
{
    return make_terminal_out<session_terminal_out>();
}

//------------------------------------------------------------------------------
void clink_terminal_host::on_terminal_end() noexcept
{
    terminal_in* const in = get_active_terminal_in();
    terminal_out* const out = get_active_terminal_out();
    assert(in);
    assert(out);

    // End any nesting levels still active, e.g. when the session is ended by
    // tib::term_sigint().  Input ends before output, because ending input can
    // show the cursor, which writes output.
    while (s_began > 0)
    {
        const bool show_cursor = (s_began > 1 || s_end_show_cursor);
        in->end(show_cursor);
        out->end();
        --s_began;
    }
    s_end_show_cursor = true;

    set_active_terminal_in(nullptr);
    set_active_terminal_out(nullptr);

    g_key_dispatcher.reset_session();
}

//------------------------------------------------------------------------------
tib::coord clink_terminal_host::get_terminal_size() const
{
    // This doesn't use term_get_columns() and term_get_rows() because they
    // flush accumulated output, but tib can call this while it's accumulating
    // output for a display.
    const terminal_out* const out = get_active_terminal_out();
    if (!out)
        return tib::terminal_host::get_terminal_size();

    tib::coord size;
    size.x = int16(out->get_columns());
    size.y = int16(out->get_rows());
    return size;
}

//------------------------------------------------------------------------------
bool clink_terminal_host::wants_read_key_log() const noexcept
{
    return g_debug_log_terminal.get();
}

//------------------------------------------------------------------------------
bool clink_terminal_host::wants_input_trace() const noexcept
{
    return g_debug_log_input_pipeline;
}

//------------------------------------------------------------------------------
void clink_terminal_host::on_read_key(int32_t key, const char* src) noexcept
{
    log_read_key(key, src);
}

//------------------------------------------------------------------------------
void clink_terminal_host::on_input_trace(const char* event, int32_t value, size_t count) noexcept
{
    LOG("INPUT tib.%s value=%d (0x%02x '%c') count=%zu", event, value, value, value, count);
}



//------------------------------------------------------------------------------
void init_terminal()
{
    init_terminal(get_cursor_visibility_mode());
}

//------------------------------------------------------------------------------
void init_terminal(bool cursor_visibility)
{
    static std::unique_ptr<clink_terminal_host> s_default_host;
    s_default_host = std::make_unique<clink_terminal_host>(cursor_visibility);
    init_terminal(s_default_host.get());
}

//------------------------------------------------------------------------------
void init_terminal(clink_terminal_host* host)
{
    assert(host);
    assert(!s_host);
    assert(!s_began);
    s_host = host;
    tib::set_terminal_host(host);
}

//------------------------------------------------------------------------------
void uninit_terminal()
{
    assert(s_host);
    while (s_began > 0)
        terminal_end();
    tib::set_terminal_host(nullptr);
    s_host = nullptr;
}

//------------------------------------------------------------------------------
void terminal_begin(bool can_hide_cursor)
{
    assert(s_host);
    if (!s_began)
        g_key_dispatcher.reset_session();

    tib::term_begin();
    ++s_began;

    terminal_in* const in = get_active_terminal_in();
    terminal_out* const out = get_active_terminal_out();
    assert(in);
    assert(out);

    // Output begins before input, because beginning input can hide the
    // cursor, which writes output.
    out->begin();
    in->begin(can_hide_cursor);
}

//------------------------------------------------------------------------------
void terminal_end(bool can_show_cursor)
{
    assert(s_began > 0);
    if (s_began <= 0)
        return;

    if (s_began == 1)
    {
        // The outermost level ends in on_terminal_end(), after tib's final
        // output and before tib deletes the terminal objects.
        s_end_show_cursor = can_show_cursor;
        tib::term_end();
        assert(!s_began);
        return;
    }

    terminal_in* const in = get_active_terminal_in();
    terminal_out* const out = get_active_terminal_out();
    assert(in);
    assert(out);

    // Input ends before output; see on_terminal_end().
    in->end(can_show_cursor);
    out->end();
    --s_began;
    tib::term_end();
}

//------------------------------------------------------------------------------
bool term_active()
{
    return !!get_active_terminal_out();
}



//------------------------------------------------------------------------------
static terminal_out* get_out_for_query()
{
    terminal_out* const out = get_active_terminal_out();
    if (out)
        tib::display_accumulator::flush();
    return out;
}

//------------------------------------------------------------------------------
int32 term_get_columns()
{
    terminal_out* const out = get_out_for_query();
    return out ? out->get_columns() : 80;
}

//------------------------------------------------------------------------------
int32 term_get_rows()
{
    terminal_out* const out = get_out_for_query();
    return out ? out->get_rows() : 25;
}

//------------------------------------------------------------------------------
int32 term_get_top()
{
    terminal_out* const out = get_out_for_query();
    return out ? out->get_top() : 0;
}

//------------------------------------------------------------------------------
bool term_get_cursor_pos(int16& x, int16& y)
{
    terminal_out* const out = get_out_for_query();
    assert(out);
    return out ? out->get_cursor_pos(x, y) : false;
}

//------------------------------------------------------------------------------
bool term_get_line_text(int32 line, str_base& text)
{
    terminal_out* const out = get_out_for_query();
    return out ? out->get_line_text(line, text) : false;
}

//------------------------------------------------------------------------------
int32 term_is_line_default_color(int32 line)
{
    terminal_out* const out = get_out_for_query();
    return out ? out->is_line_default_color(line) : -1;
}

//------------------------------------------------------------------------------
int32 term_line_has_color(int32 line, const BYTE* attrs, int32 num_attrs, BYTE mask)
{
    terminal_out* const out = get_out_for_query();
    return out ? out->line_has_color(line, attrs, num_attrs, mask) : -1;
}

//------------------------------------------------------------------------------
int32 term_find_line(int32 starting_line, int32 distance, const char* text, find_line_mode mode, const BYTE* attrs, int32 num_attrs, BYTE mask)
{
    terminal_out* const out = get_out_for_query();
    return out ? out->find_line(starting_line, distance, text, mode, attrs, num_attrs, mask) : -2;
}

//------------------------------------------------------------------------------
void term_select(input_idle* idle, uint32 timeout)
{
    terminal_in* const in = get_active_terminal_in();
    if (in)
        in->select(idle, timeout);
}

//------------------------------------------------------------------------------
bool term_send_request(const char* request, const char* response_prefix, const char* response_final, str_base& out, uint32 timeout1, uint32 timeout2)
{
    terminal_in* const in = get_active_terminal_in();
    return in ? in->send_terminal_request(request, response_prefix, response_final, out, timeout1, timeout2) : false;
}

//------------------------------------------------------------------------------
key_tester* term_set_key_tester(key_tester* keys)
{
    key_tester* const old = s_key_tester;
    s_key_tester = keys;
    if (terminal_in* const in = get_active_terminal_in())
        in->set_key_tester(keys);
    return old;
}
