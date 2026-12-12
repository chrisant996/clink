// Copyright (c) 2015 Martin Ridgers
// Portions Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clink_signal.h"
#include "clink_ctrlevent.h"
#include "rl_integration.h"
#include "display_readline.h"

#include <signal.h>

extern "C" {
#include <readline/readline.h>
#include <readline/rldefs.h>
#include <readline/rlprivate.h>
}

//------------------------------------------------------------------------------
#ifdef DEBUG
bool g_suppress_signal_assert = false;
#endif
void (*after_signal_hook_fn)() = nullptr;

//------------------------------------------------------------------------------
// Lets Readline's RL_SIG_RECEIVED() macro report Clink's signal flag.
extern "C" int clink_rl_is_signaled(void)
{
    return clink_is_signaled();
}

//------------------------------------------------------------------------------
static void echo_signal_char(int32 sig)
{
    if (!_rl_echo_control_chars)
        return;

    int32 c;
    switch (sig)
    {
    case SIGINT:
    case SIGBREAK:
        c = _rl_intr_char;
        break;
    default:
        return;
    }

    char s[3];
    if (CTRL_CHAR(c) || c == RUBOUT)
    {
        s[0] = '^';
        s[1] = CTRL_CHAR(c) ? UNCTRL(c) : '?';
        s[2] = '\0';
    }
    else
    {
        s[0] = char(c);
        s[1] = '\0';
    }

    clink_write(s, uint32(strlen(s)));
}

//------------------------------------------------------------------------------
// See the comment in clink_ctrlevent.h for how code participates in signal
// detection and response.
//
// This is the response to a signal received while editing:  it echoes the
// signal character, moves to the end of the display, prints a newline, runs
// after_signal_hook_fn, and clears the signal.  Returns true if there was a
// signal.
bool clink_handle_signal()
{
    const int32 sig = clink_is_signaled();
    if (!sig)
        return false;

    echo_signal_char(sig);
    move_to_end_of_display(true);
    clink_write("\n", 1);

    if (after_signal_hook_fn)
        after_signal_hook_fn();

    clink_clear_signaled();
    return true;
}
