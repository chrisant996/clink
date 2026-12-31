// Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>

//------------------------------------------------------------------------------
// Signal detection and response.
//
// While a ctrlevent_scope is active, Ctrl-C and Ctrl-Break console events set
// an internal flag (SIGINT or SIGBREAK) and interrupt any pending input wait.
// Nothing else happens asynchronously; code participates by polling the flag.
//
//  - Scope:  A ctrlevent_scope in consume mode is active while editing; the
//    console event is not passed on to other handlers (e.g. CMD's).  A scope
//    in observe mode is active while the Lua end-of-edit events run; the
//    console event is still passed on to other handlers.  A scope in ignore
//    mode is active while an external program runs from within editing (e.g.
//    edit-and-execute-command); the flag is not set, and the console event is
//    not passed on to other handlers.
//
//  - Detect:  A long-running native loop (printing output, filtering, or
//    searching) may poll clink_is_signaled(), every iteration or every N
//    iterations.  When signaled it stops early and returns a canceled (or not
//    found) result.  It must not clear the flag and must not print anything
//    in response to the signal.
//
//  - Nested input loops:  Stop when input_dispatcher::dispatch() returns
//    false, or when a direct input read returns input_abort (or 0) while
//    clink_is_signaled() is true.  Then return without redisplaying.  The
//    exception is a popup list, which can overlay the input line and must
//    temporarily clear the flag to erase itself and redisplay the input line.
//
//  - Respond:  Only top-level owners clear the flag.  The line editor's
//    maybe_handle_signal() calls editor_module::on_signal() so each module
//    can clean up its own state, and then calls clink_handle_signal() (which
//    echoes the signal character, moves below the input line, erases the rest
//    of the screen, runs after_signal_hook_fn, and clears the flag).  The
//    display is disabled while the flag is set, so modules must not try to
//    clean up what they displayed.  The host's dequeue functions call
//    clink_clear_signaled() for signals received outside of editing.
//
//  - Lua:  Lua APIs do not check for signals.  Scripts can opt in by calling
//    os.issignaled().  The exception is the os.globfiles() and os.globdirs()
//    family, which stop early when signaled.

//------------------------------------------------------------------------------
enum class ctrlevent_mode : uint8 { consume, observe, ignore };

//------------------------------------------------------------------------------
class ctrlevent_scope : public no_copy
{
public:
                    ctrlevent_scope(ctrlevent_mode mode);
                    ~ctrlevent_scope();
private:
    ctrlevent_mode  m_prev_mode;
};

// Unconditionally removes the console ctrl handler, if installed.
void clink_shutdown_ctrlevent();

//------------------------------------------------------------------------------
int32 clink_is_signaled();
void clink_set_signaled(int32 sig);     // SIGINT, etc.
void clink_clear_signaled();            // Also clears the input interrupt.

#ifdef DEBUG
extern bool g_suppress_signal_assert;
#endif
