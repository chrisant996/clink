// Copyright (c) 2017 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "utils/usage.h"

#include <core/os.h>
#include <core/str_iter.h>
#include <core/settings.h>
#include <lib/line_editor.h>
#include <terminal/terminal.h>
#include <terminal/terminal_in.h>
#include <terminal/terminal_out.h>
#include <terminal/terminal_helpers.h>

#include "console_test_util.h"

#include <getopt.h>

//#define LOAD_SETTINGS

#if defined(LOAD_SETTINGS)
#include <utils/app_context.h>
#endif

extern "C" {
#include <compat/config.h>
#include <readline/readline.h>
#include <readline/rlprivate.h>
};

//------------------------------------------------------------------------------
#define CSI(x) "\x1b[" #x
static const char SPC_msg[] = CSI(0;7m) "SPC" CSI(0m) "=continue, ";
static const char RET_msg[] = CSI(0;7m) "RET" CSI(0m) "=stop";
static const char done_msg[] = CSI(0m) "\nAll done.  " CSI(0;7m) "RET" CSI(0m) "=exit";
#undef CSI



//------------------------------------------------------------------------------
struct terminal_scope
{
    terminal_scope() { init_terminal(); terminal_begin(); }
    ~terminal_scope() { terminal_end(); uninit_terminal(); }
};


//------------------------------------------------------------------------------
class test_console
{
public:
            test_console();
            ~test_console();
    void    resize(int32 columns) { resize(columns, m_rows); }
    void    resize(int32 columns, int32 rows);
    int32   get_columns() const { return m_columns; }
    int32   get_rows() const    { return m_rows; }

private:
    handle  m_handle;
    HANDLE  m_prev_handle;
    int32   m_columns;
    int32   m_rows;
};

//------------------------------------------------------------------------------
test_console::test_console()
: m_prev_handle(GetStdHandle(STD_OUTPUT_HANDLE))
{
    m_handle = CreateConsoleScreenBuffer(GENERIC_WRITE|GENERIC_READ, 3, nullptr,
        CONSOLE_TEXTMODE_BUFFER, nullptr);

    COORD cursor_pos = { 0, 0 };
    SetConsoleCursorPosition(m_handle, cursor_pos);

    CONSOLE_SCREEN_BUFFER_INFO csbi;
    GetConsoleScreenBufferInfo(m_handle , &csbi);
    m_columns = csbi.dwSize.X;
    m_rows = csbi.dwSize.Y;

    SetConsoleActiveScreenBuffer(m_handle);
    SetStdHandle(STD_OUTPUT_HANDLE, m_handle);
}

//------------------------------------------------------------------------------
test_console::~test_console()
{
    SetStdHandle(STD_OUTPUT_HANDLE, m_prev_handle);
}

//------------------------------------------------------------------------------
void test_console::resize(int32 columns, int32 rows)
{
    SMALL_RECT rect = { 0, 0, short(columns - 1), short(rows - 1) };
    COORD size = { short(columns), short(rows) };

    SetConsoleWindowInfo(m_handle, TRUE, &rect);
    SetConsoleScreenBufferSize(m_handle, size);
    SetConsoleWindowInfo(m_handle, TRUE, &rect);

    m_columns = columns;
    m_rows = rows;
}



//------------------------------------------------------------------------------
class stepper
{
public:
                    stepper(int32 timeout_ms);
                    ~stepper();
    void            init(bool pause=false);
    void            reset();
    bool            paused();
    bool            done();
    // A negative timeout_ms uses the stepper's own timeout.
    bool            step(int32 timeout_ms=-1);

private:
    enum state
    {
        state_running,
        state_step,
        state_paused,
        state_quit,
    };

    static DWORD WINAPI thunk(void* param);
    void            run_input_thread();
    handle          m_input_thread;
    volatile state  m_state;
    int32           m_timeout_ms;
};

//------------------------------------------------------------------------------
DWORD WINAPI stepper::thunk(void* param)
{
    auto* self = (stepper*)param;
    self->run_input_thread();
    return 0;
}

//------------------------------------------------------------------------------
stepper::stepper(int32 timeout_ms)
: m_input_thread(nullptr)
, m_state(state_running)
, m_timeout_ms(timeout_ms)
{
}

//------------------------------------------------------------------------------
stepper::~stepper()
{
    reset();
}

//------------------------------------------------------------------------------
void stepper::init(bool pause)
{
    if (!m_input_thread)
    {
        m_state = pause ? state_paused : state_running;
        m_input_thread = CreateThread(nullptr, 0, thunk, this, 0, nullptr);
    }
}

//------------------------------------------------------------------------------
void stepper::reset()
{
    if (m_input_thread)
    {
        TerminateThread(m_input_thread, 0);
        m_input_thread = nullptr;
        m_state = state_running;
    }
}

//------------------------------------------------------------------------------
void stepper::run_input_thread()
{
    HANDLE stdin_handle = GetStdHandle(STD_INPUT_HANDLE);
    while (true)
    {
        DWORD count;
        INPUT_RECORD record;
        if (!ReadConsoleInputW(stdin_handle, &record, 1, &count))
        {
            m_state = state_quit;
            break;
        }

        if (record.EventType != KEY_EVENT)
            continue;

        const auto& key_event = record.Event.KeyEvent;
        if (!key_event.bKeyDown)
            continue;

        switch (key_event.wVirtualKeyCode)
        {
        case VK_ESCAPE:
        case VK_RETURN:
            m_state = state_quit;
            break;
        case VK_SPACE:
            m_state = state_step;
            break;
        }
    }
}

//------------------------------------------------------------------------------
bool stepper::paused()
{
    return m_state == state_paused;
}

//------------------------------------------------------------------------------
bool stepper::done()
{
    return m_state == state_quit;
}

//------------------------------------------------------------------------------
bool stepper::step(int32 timeout_ms)
{
    switch (m_state)
    {
    case state_paused:  while (m_state == state_paused) Sleep(10); break;
    case state_running: Sleep((timeout_ms < 0) ? m_timeout_ms : timeout_ms); break;
    }

    if (m_state == state_step)
        m_state = state_paused;

    return (m_state != state_quit);
}



//------------------------------------------------------------------------------
class runner
{
public:
                        runner(int32 width=0, int32 timeout_ms=0);
    void                go(bool pause=false);

private:
    bool                step(int32 timeout_ms=-1);
    bool                ecma48_test();
    bool                line_test();
    bool                line_test_drive(test_editor& editor);
    void                wait_for_exit();
    test_console        m_console;
    stepper             m_stepper;
};

//------------------------------------------------------------------------------
runner::runner(int32 width, int32 timeout_ms)
: m_stepper((timeout_ms <= 0) ? 200 : timeout_ms)
{
    srand(0xa9e);
    width = (width <= 0) ? 80 : min<int32>(max<int32>(width, 20), 80);
    m_console.resize(width, 25);
}

//------------------------------------------------------------------------------
void runner::go(bool pause)
{
    m_stepper.init(pause);

    if (!ecma48_test())
        return;

    m_stepper.reset();

    if (!line_test())
        return;

    wait_for_exit();
}

//------------------------------------------------------------------------------
void runner::wait_for_exit()
{
    {
        terminal_scope scope;
        get_active_terminal_out()->write(done_msg);
    }

    HANDLE stdin_handle = GetStdHandle(STD_INPUT_HANDLE);
    while (true)
    {
        DWORD count;
        INPUT_RECORD record;
        if (!ReadConsoleInputW(stdin_handle, &record, 1, &count))
            break;

        if (record.EventType == KEY_EVENT &&
            record.Event.KeyEvent.bKeyDown &&
            record.Event.KeyEvent.wVirtualKeyCode == VK_RETURN)
            break;
    }
}

//------------------------------------------------------------------------------
bool runner::step(int32 timeout_ms)
{
    return m_stepper.step(timeout_ms);
}

//------------------------------------------------------------------------------
bool runner::ecma48_test()
{
#define CSI(x) "\x1b[" #x
    terminal_scope scope;
    terminal_out& output = *get_active_terminal_out();

    if (m_stepper.paused())
        output.write(SPC_msg);
    output.write(RET_msg);

    if (!step())
        return false;

    // Clear screen after
    output.write(CSI(3;4H) "CSI J -> " CSI(97;41m) "X!!\b\b" CSI(J));
    if (!step())
        return false;

    // Clear screen before
    output.write(CSI(97;42m) CSI(5;4H) "\b\b!!X\b\b" CSI(1J) CSI(2C) " <- CSI 1J");
    if (!step())
        return false;

    // Clear screen all
    output.write(CSI(30;43m) CSI(2J) CSI(2;4H) "CSI 2J");
    if (!step())
        return false;

    // Clear line after
    output.write(CSI(4;4H) "CSI K -> " CSI(97;44m) "X!!\b\b" CSI(K));
    if (!step())
        return false;

    // Clear line before
    output.write(CSI(97;45m) CSI(5;4H) "\b\b!!X\b\b" CSI(1K) CSI(2C) " <- CSI 1K");
    if (!step())
        return false;

    // All line
    output.write(CSI(0m) "\n\n" CSI(30;43m) "\n!!" CSI(A) CSI(4G) "CSI 2K (next line)\n" CSI(30;46m) CSI(2K));
    if (!step())
        return false;

    output.write(CSI(0m) CSI(1;1H) CSI(J));
    return true;
#undef CSI
}

//------------------------------------------------------------------------------
bool runner::line_test()
{
    test_editor editor;

    // The line editor requires Readline to be initialized, because that
    // creates g_tib.
    const bool init_readline = true;

    str<> banner;
    banner << RET_msg << "\n";
    editor.create("\x1b[m\n"
                  "\x1b[32;7mprompt\x1b[27m "
                  "\x1b[44;96mcontext\x1b[m "
                  "\x1b[1m\xe2\x80\xa2\x1b[m "
                  "\x1b[3;35minformation\x1b[m "
                  "\x1b[1;7m$\x1b[m ",
                  banner.c_str(), init_readline);

    // The editor must run on the main thread, so a separate thread types the
    // input and resizes the console, and finally accepts the line so the
    // editor returns.
    struct driver
    {
        runner*         self;
        test_editor*    editor;
        bool            ret = false;

        static DWORD WINAPI proc(void* param)
        {
            auto* d = static_cast<driver*>(param);
            d->ret = d->self->line_test_drive(*d->editor);
            d->editor->press_keys("\r");
            return 0;
        }
    };

    driver d = { this, &editor };
    handle thread = CreateThread(nullptr, 0, driver::proc, &d, 0, nullptr);
    editor.run();
    WaitForSingleObject(thread, INFINITE);

    editor.end();
    return d.ret;
}

//------------------------------------------------------------------------------
// Runs on a separate thread while the editor runs on the main thread.
bool runner::line_test_drive(test_editor& editor)
{
    const char word[] = "9876543210";
    for (int32 i = 0; i < 100;)
    {
        editor.press_keys("_");
        int32 j = rand() % (sizeof(word) - 2);
        editor.press_keys(word + j);
        i += sizeof(word) - j;
    }

    // Resize steps alternate between waiting a little less than the editor's
    // resize redisplay delay four times, and waiting a little longer than it
    // the fifth time.  So most resizes pile up before the editor handles them,
    // and every fifth resize is handled on its own.
    const int32 short_ms = int32(line_editor::c_resize_redisplay_delay) * 3 / 4;
    const int32 long_ms = int32(line_editor::c_resize_redisplay_delay) * 3 / 2;
    int32 count = 0;
    auto resize_step = [&] () {
        return step((++count % 5) ? short_ms : long_ms);
    };

    int32 columns = m_console.get_columns();
    for (; columns > 16 && !editor.done() && resize_step(); --columns)
        m_console.resize(columns);

    for (; columns < 60 && !editor.done() && resize_step(); ++columns)
        m_console.resize(columns);

    // Wait longer than the resize redisplay delay, so the editor handles the
    // last resize before the line is accepted.
    return !editor.done() && step(long_ms);
}



//------------------------------------------------------------------------------
int32 draw_test(int32 argc, char** argv)
{
    static const char* help_usage = "Usage: drawtest [options]\n";

    static const struct option options[] = {
        { "pause",      no_argument,        nullptr, 'p' },
        { "speed",      required_argument,  nullptr, 's' },
        { "width",      required_argument,  nullptr, 'w' },
        { "emulation",  required_argument,  nullptr, 'e' },
        { "help",       no_argument,        nullptr, 'h' },
        {}
    };

    static const char* const help[] = {
        "-e, --emulation <mode>",   "Emulation mode (native, emulate, auto).",
        "-p, --pause",              "Pause before starting.",
        "-s, --speed <ms>",         "Step speed in milliseconds.",
        "-w, --width <cols>",       "Initial width for the terminal.",
        "-h, --help",               "Shows this help text.",
        nullptr
    };

    bool pause = false;
    int32 timeout_ms = 0;
    int32 width = 0;
    str_moveable emulation("emulate");

    int32 i;
    int32 ret = 1;
    while ((i = getopt_long(argc, argv, "?hps.w.e.", options, nullptr)) != -1)
    {
        switch (i)
        {
        case 'p':
            pause = true;
            break;

        case 's':
            timeout_ms = atoi(optarg);
            break;

        case 'w':
            width = atoi(optarg);
            break;

        case 'e':
            emulation = optarg;
            os::set_env("CLINK_ANSI_HOST", nullptr); // Let the -e flag win.
            break;

        case '?':
        case 'h':
            ret = 0;
            // fall through
        default:
            puts_clink_header();
            puts(help_usage);
            puts("Options:");
            puts_help(help);
            puts("This starts some drawing tests.");
            return ret;
        }
    }

    ret = 0;

#ifdef LOAD_SETTINGS
    str_moveable settings_file;
    str_moveable default_settings_file;
    app_context::get()->get_settings_path(settings_file);
    app_context::get()->get_default_settings_file(default_settings_file);
    settings::load(settings_file.c_str(), default_settings_file.c_str());
#endif

    // Clear =clink.id so that a parent process's =clink.ansihost can't
    // override the --emulation mode.
    os::set_env("=clink.id", nullptr);

    settings::find("terminal.emulation")->set(emulation.c_str());

    runner(width, timeout_ms).go(pause);
    return ret;
}
