// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include "terminal.h"
#include "terminal_in.h"
#include "terminal_out.h"
#include "terminal_helpers.h"
#include <core/settings.h>

#include <tib_terminal.h>

#include <utility>

class str_base;
class key_tester;
class input_idle;
enum find_line_mode : int32;

//------------------------------------------------------------------------------
// Tib owns the terminal objects for a terminal session:  the outermost
// tib::term_begin() asks the terminal host to create them, and the outermost
// tib::term_end() deletes them.  Clink's terminal host creates Clink terminal
// objects (Clink's terminal_in and terminal_out are tib's terminal_in and
// terminal_out), and makes them the active terminal (see
// get_active_terminal_in() and get_active_terminal_out()) for the duration of
// the session.
//
// Tib's global functions are the path for anything tib exposes, such as
// tib::term_out(), tib::term_in(), tib::term_in_available(), tib::term_in_peek(),
// tib::term_redirect(), and tib::ding().  The global functions below provide
// Clink's additional terminal capabilities.

//------------------------------------------------------------------------------
extern setting_bool g_debug_log_terminal;
const char* get_bell_string();

//------------------------------------------------------------------------------
class clink_terminal_host : public tib::terminal_host
{
public:
                        clink_terminal_host(bool cursor_visibility=true) : m_cursor_visibility(cursor_visibility) {}
    tib::terminal_in*   new_terminal_in(tib::pushed_input& pushed) override;
    tib::terminal_out*  new_terminal_out() override;
    void                on_terminal_end() noexcept override;
    tib::coord          get_terminal_size() const override;
    bool                wants_read_key_log() const noexcept override;
    bool                wants_input_trace() const noexcept override;
    void                on_read_key(int32_t key, const char* src) noexcept override;
    void                on_input_trace(const char* event, int32_t value, size_t count) noexcept override;

protected:
    // Creates a Clink terminal_in and makes it the active input.
    template <class T, class... Args>
    static tib::terminal_in* make_terminal_in(Args&&... args)
    {
        auto* in = new T(std::forward<Args>(args)...);
        register_terminal_in(in);
        return in;
    }

    // Creates a Clink terminal_out and makes it the active output.
    template <class T, class... Args>
    static tib::terminal_out* make_terminal_out(Args&&... args)
    {
        auto* out = new T(std::forward<Args>(args)...);
        register_terminal_out(out);
        return out;
    }

    const bool          m_cursor_visibility;

private:
    static void         register_terminal_in(terminal_in* in);
    static void         register_terminal_out(terminal_out* out);
};

//------------------------------------------------------------------------------
// Installs Clink's terminal host into tib.  The host passed in must outlive
// the call to uninit_terminal().  Tib must not have an active terminal session.
void                init_terminal();
void                init_terminal(bool cursor_visibility);
void                init_terminal(clink_terminal_host* host);

// Ends any terminal session still in progress, and removes Clink's terminal
// host from tib.
void                uninit_terminal();

// Begins or ends a (possibly nested) terminal session.  The cursor flags apply
// at each nesting level.
void                terminal_begin(bool can_hide_cursor=true);
void                terminal_end(bool can_show_cursor=true);

// Whether a terminal session is active.
bool                term_active();

// Screen queries.  These flush any accumulated tib output first.  When no
// terminal session is active they return defaults:  80 columns, 25 rows, and
// false for the others.
int32               term_get_columns();
int32               term_get_rows();
int32               term_get_top();
bool                term_get_cursor_pos(int16& x, int16& y);
bool                term_get_line_text(int32 line, str_base& out);
int32               term_is_line_default_color(int32 line);
int32               term_line_has_color(int32 line, const BYTE* attrs, int32 num_attrs, BYTE mask=0xff);
int32               term_find_line(int32 starting_line, int32 distance, const char* text, find_line_mode mode, const BYTE* attrs=nullptr, int32 num_attrs=0, BYTE mask=0xff);

// Input capabilities beyond tib's.
void                term_select(input_idle* idle=nullptr, uint32 timeout=INFINITE);
bool                term_send_request(const char* request, const char* response_prefix, const char* response_final, str_base& out, uint32 timeout1=500, uint32 timeout2=500);
key_tester*         term_set_key_tester(key_tester* keys);

//------------------------------------------------------------------------------
// Begins a terminal session for the lifetime of the object.
class terminal_context
{
public:
                    terminal_context() { terminal_begin(false); }
                    ~terminal_context() { terminal_end(false); }
};
