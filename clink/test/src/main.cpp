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
#include <lua/lua_state.h>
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
static const char c_norm[] = "\x1b[m";
static const char c_lua_time[] = "\x1b[48;2;33;33;33;38;2;100;100;100m";
static const char c_lua_time_warn[] = "\x1b[48;2;33;33;33;93m";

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
    int32 times = 0;
    bool capture_callstacks = false;
    int32 d_flag = 0;

    while (argc > 0)
    {
        if (!strcmp(argv[0], "-?") || !strcmp(argv[0], "--help"))
        {
            puts("Options:\n"
                 "  -?        Show this help.\n"
                 "  -d        Load Lua debugger.\n"
                 "  -dd       Force break on Lua errors (implies -d).\n"
#ifdef DEBUG
                 "  -k        Capture allocation callstacks in the debug heap.\n"
#endif
                 "  -o        Use stdout for native assertions instead of GUI.\n"
                 "  -t        Show individual test times.\n"
                 "  -tt       Show Lua initialization times (implies -t).\n"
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
            times = max(times, 1);
        }
        else if (!strcmp(argv[0], "-tt"))
        {
            times = max(times, 2);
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

    if (!_isatty(_fileno(stdout)))
        g_use_gui_assertions = false;

#ifdef DEBUG
    if (!g_use_gui_assertions)
    {
        _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDOUT);
    }
#endif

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

    // Cache bytecode for clink's own Lua scripts, so each lua_state doesn't
    // need to parse them again, gaining a huge performance improvement for
    // the tests.  This also enables lua_state timings.
    init_lua_state_timings_and_cache();

    double lua_clock = 0;
    uint32 old_lua_init_count = 0;
    clatch::prepare_test::get_pre_func() = [&]() {
        clear_history();
        if (times >= 2)
        {
            lua_clock = get_lua_init_total_seconds();
            old_lua_init_count = get_lua_init_count();
        }
    };
    clatch::prepare_test::get_post_func() = [&]() {
        if (times >= 2)
        {
            const uint32 lua_elapsed = uint32((get_lua_init_total_seconds() - lua_clock) * 1000);
            const char* lua_elapsed_color = (lua_elapsed > 50) ? c_lua_time_warn : c_lua_time;
            printf("\x1b[A\x1b[53G%s(lua: %s%5u%s ms, %3u inits)%s\x1b[K\n",
                   c_lua_time, lua_elapsed_color, lua_elapsed, c_lua_time, get_lua_init_count() - old_lua_init_count, c_norm);
        }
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

    const lua_init_timings* const t = get_lua_init_timings();
    if (times >= 2 && t)
    {
        const uint32 n = t->init_count;
        const double total_secs = elapsed / 1000.0;
        auto row = [&](const char* name, double secs) {
            printf("  %-12s %9.1f ms  %6.2f ms/init  %5.1f%%\n", name, secs * 1000,
                   n ? secs * 1000 / n : 0.0, total_secs > 0 ? 100 * secs / total_secs : 0.0);
        };
        printf("\nLua init timings (%u inits; %% of elapsed):\n", n);
        row("newstate", t->newstate);
        row("c_api", t->c_api);
        row("core_load", t->core_load);
        row("core_exec", t->core_exec);
        row("extra_load", t->extra_load);
        row("extra_exec", t->extra_exec);
        row("shutdown", t->shutdown);
        row("TOTAL", t->total());
        printf("  bytecode cache: %u hits, %u misses\n", t->cache_hits, t->cache_misses);
        print_lua_script_load_timings();
    }

    return result;
}
