// Copyright (c) 2015 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "fs_fixture.h"

#include <core/str.h>
#include <core/settings.h>
#include <core/os.h>
#include <core/debugheap.h>
#include <lib/history_list.h>
#include <lib/recognizer.h>
#include <lua/lua_task_manager.h>
#include <rl/rl_commands.h>
#include <terminal/terminal_helpers.h>
#include <terminal/wcwidth.h>

extern "C" {
#include <readline/readline.h>
#include <readline/rldefs.h>
#include <readline/rlprivate.h>
}

extern "C" {
#define lua_c
#include <lua.h>
};

#include <list>
#include <io.h>
#include <assert.h>

//------------------------------------------------------------------------------
void set_noasync_recognizer();
void set_test_harness();
extern bool g_force_load_debugger;
extern bool g_force_break_on_error;

//------------------------------------------------------------------------------
// NOTE:  If you get a linker error about symbols that are "already defined",
// or about unresolved symbols that don't make sense (especially
// MiniDumpWriteDump or symbols from the host\ directory) then probably a new
// global was added in app/src/.  Ideally, don't allow globals in the app/src/
// layer.  But if it's really necessary, then add a stub function or stub
// variable here.

//------------------------------------------------------------------------------
void before_read_stdin(lua_saved_console_mode* saved, void* stream)
{
    saved->h = 0;
    HANDLE h = HANDLE(_get_osfhandle(_fileno((FILE*)stream)));
    if (h && GetConsoleMode(h, &saved->mode))
    {
        saved->h = h;
        DWORD new_mode = saved->mode;
        new_mode |= ENABLE_PROCESSED_INPUT|ENABLE_LINE_INPUT|ENABLE_ECHO_INPUT;
        new_mode &= ~(ENABLE_WINDOW_INPUT|ENABLE_MOUSE_INPUT);
        SetConsoleMode(h, new_mode);
    }
}
void after_read_stdin(lua_saved_console_mode* saved)
{
    if (saved->h)
        SetConsoleMode(saved->h, saved->mode);
}
static lua_clink_callbacks g_lua_callbacks = { before_read_stdin, after_read_stdin };

//------------------------------------------------------------------------------
int32 main(int32 argc, char** argv)
{
    argc--, argv++;

    install_crt_invalid_parameter_handler();

#ifdef DEBUG
    settings::TEST_set_ever_loaded();
#endif

    // Set a controlled PATH to inhibit system configuration from affecting
    // the unit tests.
    os::set_env("PATH", "%SystemRoot%\\system32");
    os::set_env("NoDefaultCurrentDirectoryInExePath", nullptr);

    os::set_shellname(L"clink_test_harness");
    set_noasync_recognizer();
    set_test_harness();
    reset_wcwidths();

    extern bool g_direct_lua_fwrite;
    g_direct_lua_fwrite = true; // Otherwise Lua print() is swallowed by test_terminal_out.

    _rl_bell_preference = VISIBLE_BELL;     // Because audible is annoying.

    bool list = false;
    bool times = false;
    bool capture_callstacks = false;
    int32 d_flag = 0;

    while (argc > 0)
    {
        if (!strcmp(argv[0], "-?") || !strcmp(argv[0], "--help"))
        {
            puts("Options:\n"
                 "  -?        Show this help.\n"
                 "  -d        Load Lua debugger.\n"
                 "  -dd       Force break on Lua errors.\n"
#ifdef DEBUG
                 "  -k        Capture allocation callstacks in the debug heap.\n"
#endif
                 "  -o        Use stdout for native assertions instead of GUI.\n"
                 "  -t        Show individual test times.\n"
                 "  --list    List tests.");
            return 1;
        }
        else if (!strcmp(argv[0], "-d"))
        {
            d_flag++;
            g_force_load_debugger = true;
            g_force_break_on_error = (d_flag > 1);
        }
        else if (!strcmp(argv[0], "-dd"))
        {
            d_flag = 2;
            g_force_break_on_error = true;
        }
        else if (!strcmp(argv[0], "-k"))
        {
            capture_callstacks = true;
        }
        else if (!strcmp(argv[0], "-o"))
        {
            g_use_gui_assertions = false;
        }
        else if (!strcmp(argv[0], "-t"))
        {
            times = true;
        }
        else if (!strcmp(argv[0], "--list"))
        {
            list = true;
        }
        else if (!strcmp(argv[0], "--"))
        {
        }
        else
        {
            break;
        }

        argc--, argv++;
    }

    if (_isatty(_fileno(stdout)))
        g_use_gui_assertions = false;

#ifdef DEBUG
    dbgcapturecallstacks(capture_callstacks); // Only exists in debug builds.
#endif

    if (list)
    {
        clatch::list();
        return 0;
    }

    init_editor_commands();

    // Prevent loading a live .inputrc file, which could interfere with test
    // outcomes.
    os::set_env("clink_inputrc", "dummy_to_use_defaults");

    // Make console input work, e.g. for the Lua debugger.
    console_config cc(nullptr, false);
    __lua_set_clink_callbacks(&g_lua_callbacks);

    DWORD start = GetTickCount();

    clatch::colors::initialize();

    clatch::prepare_test::get_func() = []() {
        clear_history();
    };

    const char* prefix = (argc > 0) ? argv[0] : "";
    int32 result = (clatch::run(prefix, times) != true);

    shutdown_recognizer();
    shutdown_task_manager(true/*final*/);

    DWORD elapsed = GetTickCount() - start;
    const DWORD slept = fs_fixture::get_total_retry_sleep_duration();
    if (times || slept > 250)
    {
        const char* num_color = (slept > 250) ? clatch::colors::get_warning() : clatch::colors::get_normal();
        printf("\nElapsed time for unlink/rmdir retries %s%u%s ms.",
               num_color, slept, clatch::colors::get_normal());
    }
    printf("\nElapsed time %u.%03u seconds.\n", elapsed / 1000, elapsed % 1000);

    return result;
}
