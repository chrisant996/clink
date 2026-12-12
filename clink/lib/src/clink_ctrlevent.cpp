// Copyright (c) 2015 Martin Ridgers
// Portions Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"

#include "clink_ctrlevent.h"

#include <terminal/terminal.h>

#include <tib.h>

#include <signal.h>
#include <assert.h>

//------------------------------------------------------------------------------
static volatile int32 clink_signal = 0;
static int32 s_ctrlevent_install_count = 0;
static ctrlevent_mode s_ctrlevent_mode = ctrlevent_mode::observe;

//------------------------------------------------------------------------------
int32 clink_is_signaled()
{
    return clink_signal;
}

//------------------------------------------------------------------------------
void clink_set_signaled(int32 sig)
{
    clink_signal = sig;
    if (sig)
        interrupt_input();
}

//------------------------------------------------------------------------------
void clink_clear_signaled()
{
    clink_signal = 0;
    clear_interrupt_input();
}

//------------------------------------------------------------------------------
static BOOL WINAPI clink_ctrlevent_handler(DWORD ctrl_type)
{
    switch (ctrl_type)
    {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        if (s_ctrlevent_mode != ctrlevent_mode::ignore)
            clink_set_signaled((ctrl_type == CTRL_C_EVENT) ? SIGINT : SIGBREAK);
        return (s_ctrlevent_mode != ctrlevent_mode::observe);
    case CTRL_CLOSE_EVENT:
        // Issue 296 reported that on some computers the addition of signal
        // handling caused the OS to show a dialog box because CMD takes too
        // long to exit.  I have no idea how the signal handler could cause
        // that; docs for SetConsoleCtrlHandler state that regardless what the
        // handler returns for CTRL_CLOSE_EVENT, the OS will terminate the
        // process.  But on at least one computer that is not proving to be
        // true for some unknown reason.  I think there has to be external
        // software involved somehow.  The issue was reported on a work computer
        // that has antivirus and other software installed by policy, so it is a
        // plausible hypothesis.
        //
        // Surprisingly, the C runtime treats CTRL_CLOSE_EVENT the same as
        // CTRL_BREAK_EVENT.  So, there is effectively a signal handler
        // installed for CTRL_CLOSE_EVENT, even though there is no intent to
        // do anything in response to CTRL_CLOSE_EVENT, and it ends up returning
        // TRUE instead of FALSE.  That shouldn't have any effect, but it's the
        // only observable difference within Clink, so maybe it's somehow
        // interfering with some other software that participates in system
        // operations.  Since the CTRL_CLOSE_EVENT should result in guaranteed
        // termination, there's no need to preserve installed signal handlers.
        // So, by removing the SIGBREAK handler, it should remove the TRUE vs
        // FALSE difference and restore the previous behavior.
        signal(SIGBREAK, nullptr);
#ifdef _WIN32
        __fallthrough;
#endif
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        tib::term_sigclose();
        return false;
    }
    return false;
}

//------------------------------------------------------------------------------
ctrlevent_scope::ctrlevent_scope(ctrlevent_mode mode)
: m_prev_mode(s_ctrlevent_mode)
{
    s_ctrlevent_mode = mode;
    if (!s_ctrlevent_install_count++)
        SetConsoleCtrlHandler(clink_ctrlevent_handler, true);
}

//------------------------------------------------------------------------------
ctrlevent_scope::~ctrlevent_scope()
{
    if (s_ctrlevent_install_count > 0 && !--s_ctrlevent_install_count)
        SetConsoleCtrlHandler(clink_ctrlevent_handler, false);
    s_ctrlevent_mode = m_prev_mode;
}

//------------------------------------------------------------------------------
void clink_shutdown_ctrlevent()
{
    if (s_ctrlevent_install_count)
    {
        s_ctrlevent_install_count = 0;
        SetConsoleCtrlHandler(clink_ctrlevent_handler, false);
    }
}
