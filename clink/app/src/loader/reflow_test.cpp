// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// Probes how the terminal reflows existing content when the console width
// changes.  Each case writes some content, then the console is resized
// according to a schedule, and after each step the console buffer is read
// back and written to a report.
//
// Modes:
//  - Default:  resizes the process's own console.  Run it in a classic conhost
//    window, e.g. "conhost.exe clink_x64.exe reflowtest --out report.txt".
//  - --conpty:  hosts a pseudoconsole and runs itself inside it as a child.
//    The host resizes the pseudoconsole and logs the VT stream that conhost
//    sends to the terminal; the child writes the content and reads back the
//    buffer.

#include "pch.h"
#include "utils/usage.h"
#include "console_test_util.h"

#include <core/base.h>
#include <core/os.h>
#include <core/str.h>
#include <lib/rl_integration.h>
#include <lib/display_readline.h>

#include <getopt.h>
#include <vector>
#include <string>

//------------------------------------------------------------------------------
namespace {

//------------------------------------------------------------------------------
struct handle_holder
{
                    handle_holder() = default;
                    handle_holder(HANDLE h) { m_h = (h == INVALID_HANDLE_VALUE) ? nullptr : h; }
                    ~handle_holder() { close(); }
                    handle_holder(const handle_holder&) = delete;
    handle_holder&  operator=(const handle_holder&) = delete;
    handle_holder&  operator=(HANDLE h) { close(); m_h = (h == INVALID_HANDLE_VALUE) ? nullptr : h; return *this; }
                    operator HANDLE() const { return m_h; }
    HANDLE*         ptr() { close(); return &m_h; }
    void            close() { if (m_h) CloseHandle(m_h); m_h = nullptr; }
    HANDLE          m_h = nullptr;
};

//------------------------------------------------------------------------------
static std::string repeat(char c, int32 n)
{
    return std::string(max<int32>(n, 0), c);
}

//------------------------------------------------------------------------------
// Each case builds its content from the width at the start of the case.  The
// content ends with the cursor left where a prompt would leave it.
struct probe_case
{
    const char*     name;
    const char*     desc;
    std::string     (*build)(int32 w);
};

static const probe_case c_cases[] =
{
    { "baseline", "Short rows that never reach the edge.",
        [](int32) { return std::string("hello\r\nworld"); } },

    { "full_cr", "Row through the last column, then CR CRLF (tib's output).",
        [](int32 w) { return repeat('A', w) + "\r\r\n" + "marker"; } },

    { "short_cr", "Row one cell short of the last column, then CRLF.",
        [](int32 w) { return repeat('B', w - 1) + "\r\n" + "marker"; } },

    { "space_edge", "Row with a space in the last column, then CR CRLF.",
        [](int32 w) { return repeat('C', w - 1) + " \r\r\n" + "marker"; } },

    { "bg_spaces", "Row ending with 10 spaces with a blue background, then CR CRLF.",
        [](int32 w) { return repeat('D', w - 10) + "\x1b[44m" + repeat(' ', 10) + "\x1b[m\r\r\n" + "marker"; } },

    { "short2_cr", "Row two cells short of the last column, then CRLF.",
        [](int32 w) { return repeat('E', w - 2) + "\r\n" + "marker"; } },

    { "wrapped", "Text that wraps naturally (w+7 cells), then CRLF.",
        [](int32 w) { return repeat('F', w + 7) + "\r\n" + "marker"; } },

    { "edge_lf", "Row through the last column, then LF (no CR) and CR.",
        [](int32 w) { return repeat('G', w) + "\n\r" + "marker"; } },

    { "cursor_mid", "Cursor left at column 10 of a row one cell short of the edge.",
        [](int32 w) { return repeat('H', w - 1) + "\x1b[10G"; } },

    { "cursor_far", "Cursor left at column w-2 of a row one cell short of the edge.",
        [](int32 w) { return repeat('I', w - 1) + "\x1b[" + std::to_string(w - 2) + "G"; } },

    { "two_rows_cr", "Two rows through the last column, each followed by CR CRLF.",
        [](int32 w) { return repeat('J', w) + "\r\r\n" + repeat('K', w) + "\r\r\n" + "marker"; } },

    { "trail_fit", "Row ending with spaces, one cell short of the last column, then CRLF.",
        [](int32 w) { return "abc" + repeat(' ', w - 4) + "\r\n" + "marker"; } },

    { "trail_wrap", "Row ending with spaces that wrap naturally (w+7 cells), then CRLF.",
        [](int32 w) { return "abc" + repeat(' ', w + 4) + "\r\n" + "marker"; } },

    { "border_solid", "Border box with a non-space right edge; cursor inside the box.",
        [](int32 w) {
            return "+" + repeat('-', w - 2) + "+\r\r\n" +
                   "|abc" + repeat(' ', w - 5) + "|\r\r\n" +
                   "+" + repeat('-', w - 2) + "+\r" +
                   "\x1b[A\x1b[5G"; } },

    { "border_space", "Border box with a space at the right edge; cursor inside the box.",
        [](int32 w) {
            return "+" + repeat('-', w - 3) + "+ \r\r\n" +
                   "|abc" + repeat(' ', w - 6) + "| \r\r\n" +
                   "+" + repeat('-', w - 3) + "+ \r" +
                   "\x1b[A\x1b[5G"; } },
};

//------------------------------------------------------------------------------
// A schedule is a sequence of widths, relative to the width at the start.
struct probe_schedule
{
    const char*     name;
    std::vector<int32> deltas;
};

static const probe_schedule c_schedules[] =
{
    { "shrink1",    { -1, 0 } },
    { "shrink2",    { -2, 0 } },
    { "shrink5",    { -5, 0 } },
    { "step",       { -1, -2, -3, -4, -5, -6, 0 } },
    { "grow3",      { 3, 0 } },
};

//------------------------------------------------------------------------------
struct probe_step
{
    const probe_case* pcase;
    const probe_schedule* schedule;
    int32           width;
    bool            start;
};

//------------------------------------------------------------------------------
static bool matches(const char* filter, const char* name)
{
    return !filter || !*filter || strstr(name, filter);
}

//------------------------------------------------------------------------------
static void build_steps(const char* case_filter, const char* schedule_filter, int32 width, std::vector<probe_step>& steps)
{
    for (const auto& pcase : c_cases)
    {
        if (!matches(case_filter, pcase.name))
            continue;
        for (const auto& schedule : c_schedules)
        {
            if (!matches(schedule_filter, schedule.name))
                continue;
            steps.push_back({ &pcase, &schedule, width, true });
            for (int32 delta : schedule.deltas)
                steps.push_back({ &pcase, &schedule, width + delta, false });
        }
    }
}

//------------------------------------------------------------------------------
static std::string to_utf8(const wchar_t* s, int32 len)
{
    std::string out;
    if (len > 0)
    {
        const int32 needed = WideCharToMultiByte(CP_UTF8, 0, s, len, nullptr, 0, nullptr, nullptr);
        out.resize(needed);
        WideCharToMultiByte(CP_UTF8, 0, s, len, &out[0], needed, nullptr, nullptr);
    }
    return out;
}

//------------------------------------------------------------------------------
static std::wstring to_utf16(const char* s)
{
    std::wstring out;
    const int32 needed = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (needed > 0)
    {
        out.resize(needed);
        MultiByteToWideChar(CP_UTF8, 0, s, -1, &out[0], needed);
        out.resize(needed - 1);
    }
    return out;
}

//------------------------------------------------------------------------------
static std::string escape_vt(const char* s, size_t len)
{
    std::string out;
    for (size_t i = 0; i < len; ++i)
    {
        const char c = s[i];
        if (c == 0x1b)
            out += "\\e";
        else if (c == '\r')
            out += "\\r";
        else if (c == '\n')
            out += "\\n\n";
        else if (uint8(c) < ' ')
        {
            char tmp[8];
            sprintf_s(tmp, "\\x%02x", uint8(c));
            out += tmp;
        }
        else
            out += c;
    }

    // Collapse runs of identical lines, and indent the lines.
    std::string collapsed;
    std::string prev;
    int32 count = 0;
    auto flush = [&]()
    {
        if (count)
        {
            collapsed += "        ";
            collapsed += prev;
            if (count > 1)
                collapsed += "    (x" + std::to_string(count) + ")";
            collapsed += "\n";
        }
    };
    size_t begin = 0;
    while (begin < out.length())
    {
        size_t end = out.find('\n', begin);
        if (end == std::string::npos)
            end = out.length();
        std::string line = out.substr(begin, end - begin);
        if (count && line == prev)
        {
            ++count;
        }
        else
        {
            flush();
            prev = line;
            count = 1;
        }
        begin = end + 1;
    }
    flush();
    return collapsed;
}

//------------------------------------------------------------------------------
class console
{
public:
    bool            open();
    void            write(const std::string& s);
    bool            get_info(CONSOLE_SCREEN_BUFFER_INFO& csbi) const;
    bool            set_width(int32 width, int32 height);
    bool            wait_for_width(int32 width, DWORD timeout_ms);
    void            snapshot(std::string& out) const;
    std::string     row_text(int32 y) const;
private:
    handle_holder   m_out;
};

//------------------------------------------------------------------------------
bool console::open()
{
    m_out = CreateFileW(L"CONOUT$", GENERIC_READ|GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!m_out)
        return false;

    // Leave the console mode alone, so that the line editor sees the mode the
    // console started with.  write() enables VT processing for its own output.
    return true;
}

//------------------------------------------------------------------------------
void console::write(const std::string& s)
{
    // The console mode belongs to the screen buffer, so the line editor's
    // terminal emulation may have turned off VT processing.
    DWORD mode;
    const bool restore = !!GetConsoleMode(m_out, &mode);
    if (restore)
        SetConsoleMode(m_out, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);

    const std::wstring w = to_utf16(s.c_str());
    DWORD written;
    WriteConsoleW(m_out, w.c_str(), DWORD(w.length()), &written, nullptr);

    if (restore)
        SetConsoleMode(m_out, mode);
}

//------------------------------------------------------------------------------
bool console::get_info(CONSOLE_SCREEN_BUFFER_INFO& csbi) const
{
    return !!GetConsoleScreenBufferInfo(m_out, &csbi);
}

//------------------------------------------------------------------------------
bool console::set_width(int32 width, int32 height)
{
    // Same approach as test_console::resize() in draw_test.cpp:  the window
    // must always fit within the buffer.  The buffer has scrollback, so that
    // reflowing doesn't discard rows from the top of the buffer.
    SMALL_RECT rect = { 0, 0, short(width - 1), short(height - 1) };
    COORD size = { short(width), short(height * 10) };
    SetConsoleWindowInfo(m_out, TRUE, &rect);
    const bool ok = !!SetConsoleScreenBufferSize(m_out, size);
    SetConsoleWindowInfo(m_out, TRUE, &rect);
    return ok;
}

//------------------------------------------------------------------------------
bool console::wait_for_width(int32 width, DWORD timeout_ms)
{
    const DWORD start = GetTickCount();
    while (true)
    {
        CONSOLE_SCREEN_BUFFER_INFO csbi;
        if (get_info(csbi) && csbi.dwSize.X == width)
            return true;
        if (GetTickCount() - start >= timeout_ms)
            return false;
        Sleep(10);
    }
}

//------------------------------------------------------------------------------
void console::snapshot(std::string& out) const
{
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (!get_info(csbi))
    {
        out += "    (GetConsoleScreenBufferInfo failed)\n";
        return;
    }

    char tmp[128];
    sprintf_s(tmp, "    buffer %dx%d, window top=%d, cursor x=%d y=%d\n",
              csbi.dwSize.X, csbi.dwSize.Y, csbi.srWindow.Top, csbi.dwCursorPosition.X, csbi.dwCursorPosition.Y);
    out += tmp;

    // Rows are shown between [ and ], which marks the right edge.  Trailing
    // spaces are shown as ~.
    const int32 last = min<int32>(csbi.dwCursorPosition.Y + 2, csbi.dwSize.Y - 1);
    std::wstring row(csbi.dwSize.X, L' ');
    for (int32 y = 0; y <= last; ++y)
    {
        DWORD read = 0;
        COORD pos = { 0, short(y) };
        ReadConsoleOutputCharacterW(m_out, &row[0], csbi.dwSize.X, pos, &read);
        int32 len = int32(read);
        int32 trimmed = len;
        while (trimmed > 0 && row[trimmed - 1] == L' ')
            --trimmed;
        std::string text = to_utf8(row.c_str(), trimmed) + repeat('~', len - trimmed);
        sprintf_s(tmp, "    %2d %c[", y, (y == csbi.dwCursorPosition.Y) ? '>' : ' ');
        out += tmp;
        out += text;
        out += "]\n";
    }
}

//------------------------------------------------------------------------------
// Returns the text of row y, with trailing spaces removed.
std::string console::row_text(int32 y) const
{
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (!get_info(csbi) || y < 0 || y >= csbi.dwSize.Y)
        return std::string();

    std::wstring row(csbi.dwSize.X, L' ');
    DWORD read = 0;
    COORD pos = { 0, short(y) };
    ReadConsoleOutputCharacterW(m_out, &row[0], csbi.dwSize.X, pos, &read);
    int32 trimmed = int32(read);
    while (trimmed > 0 && row[trimmed - 1] == L' ')
        --trimmed;
    return to_utf8(row.c_str(), trimmed);
}

//------------------------------------------------------------------------------
static const char* c_clear = "\x1b[m\x1b[2J\x1b[3J\x1b[H";

//------------------------------------------------------------------------------
static void describe_step(const probe_step& step, int32 index, std::string& out)
{
    char tmp[256];
    if (step.start)
    {
        sprintf_s(tmp, "\n=== %s / %s -- %s\n", step.pcase->name, step.schedule->name, step.pcase->desc);
        out += tmp;
        sprintf_s(tmp, "  step %d: write content at width %d\n", index, step.width);
    }
    else
    {
        sprintf_s(tmp, "  step %d: resize to width %d\n", index, step.width);
    }
    out += tmp;
}

//------------------------------------------------------------------------------
static bool write_report(const char* path, const std::string& report)
{
    if (!path || !*path)
    {
        fputs(report.c_str(), stdout);
        return true;
    }

    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") || !f)
        return false;
    fwrite(report.c_str(), 1, report.length(), f);
    fclose(f);
    return true;
}

//------------------------------------------------------------------------------
// Runs the steps against the process's own console.  When sync_name is set,
// another process (the --conpty host) performs the resizes, and the steps are
// synchronized through named events.
static int32 run_steps(const std::vector<probe_step>& steps, int32 height, const char* sync_name, const char* out_path)
{
    console con;
    if (!con.open())
    {
        fputs("Unable to open CONOUT$.\n", stderr);
        return 1;
    }

    handle_holder go;
    handle_holder ready;
    if (sync_name)
    {
        go = OpenEventA(SYNCHRONIZE|EVENT_MODIFY_STATE, false, (std::string(sync_name) + "_go").c_str());
        ready = OpenEventA(SYNCHRONIZE|EVENT_MODIFY_STATE, false, (std::string(sync_name) + "_ready").c_str());
        if (!go || !ready)
            return 1;
    }

    std::string report;
    for (size_t i = 0; i < steps.size(); ++i)
    {
        const probe_step& step = steps[i];

        if (sync_name)
            WaitForSingleObject(go, INFINITE);
        else
            con.set_width(step.width, height);

        describe_step(step, int32(i), report);
        if (!con.wait_for_width(step.width, 2000))
            report += "    (timed out waiting for the width)\n";

        if (step.start)
        {
            con.write(c_clear);
            con.write(step.pcase->build(step.width));
        }
        else
        {
            // Let the terminal finish processing the resize.
            Sleep(50);
        }

        con.snapshot(report);

        if (sync_name)
            SetEvent(ready);
    }

    con.write(c_clear);
    return write_report(out_path, report) ? 0 : 1;
}

//------------------------------------------------------------------------------
struct conpty_host
{
    std::string     vt;
    CRITICAL_SECTION cs;
    HANDLE          out_read = nullptr;

    static DWORD WINAPI reader(void* param)
    {
        auto* self = static_cast<conpty_host*>(param);
        char buffer[4096];
        DWORD read;
        while (ReadFile(self->out_read, buffer, sizeof(buffer), &read, nullptr) && read)
        {
            EnterCriticalSection(&self->cs);
            self->vt.append(buffer, read);
            LeaveCriticalSection(&self->cs);
        }
        return 0;
    }

    std::string take()
    {
        EnterCriticalSection(&cs);
        std::string s;
        s.swap(vt);
        LeaveCriticalSection(&cs);
        return s;
    }
};

//------------------------------------------------------------------------------
// A step as the --conpty host sees it:  the width to resize to before letting
// the child run the step, and a description for the VT report.
struct host_step
{
    int32           width;
    std::string     desc;
    bool            settle = true;  // False:  go on to the next step at once.
};

//------------------------------------------------------------------------------
// The pseudoconsole functions are loaded at runtime so that Clink can still
// load on Windows versions that don't have them.
typedef HRESULT (WINAPI* CreatePseudoConsole_t)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
typedef HRESULT (WINAPI* ResizePseudoConsole_t)(HPCON, COORD);
typedef void (WINAPI* ClosePseudoConsole_t)(HPCON);

//------------------------------------------------------------------------------
static int32 run_conpty_host(const std::vector<host_step>& steps, int32 height, int32 argc, char** argv, const char* out_path)
{
    if (steps.empty())
        return 0;
    if (!out_path || !*out_path)
    {
        fputs("--conpty requires --out.\n", stderr);
        return 1;
    }

    char sync_name[64];
    sprintf_s(sync_name, "clink_reflowtest_%u", GetCurrentProcessId());
    handle_holder go = CreateEventA(nullptr, false, false, (std::string(sync_name) + "_go").c_str());
    handle_holder ready = CreateEventA(nullptr, false, false, (std::string(sync_name) + "_ready").c_str());

    handle_holder in_read, in_write, out_read, out_write;
    if (!CreatePipe(in_read.ptr(), in_write.ptr(), nullptr, 0) ||
        !CreatePipe(out_read.ptr(), out_write.ptr(), nullptr, 0))
    {
        fputs("Unable to create pipes.\n", stderr);
        return 1;
    }

    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    auto pfnCreatePseudoConsole = CreatePseudoConsole_t(GetProcAddress(kernel32, "CreatePseudoConsole"));
    auto pfnResizePseudoConsole = ResizePseudoConsole_t(GetProcAddress(kernel32, "ResizePseudoConsole"));
    auto pfnClosePseudoConsole = ClosePseudoConsole_t(GetProcAddress(kernel32, "ClosePseudoConsole"));
    if (!pfnCreatePseudoConsole || !pfnResizePseudoConsole || !pfnClosePseudoConsole)
    {
        fputs("This version of Windows does not support pseudoconsoles.\n", stderr);
        return 1;
    }

    HPCON hpc = nullptr;
    COORD size = { short(steps[0].width), short(height) };
    if (FAILED(pfnCreatePseudoConsole(size, in_read, out_write, 0, &hpc)))
    {
        fputs("Unable to create a pseudoconsole.\n", stderr);
        return 1;
    }
    in_read.close();
    out_write.close();

    conpty_host host;
    InitializeCriticalSection(&host.cs);
    host.out_read = out_read;
    handle_holder reader = CreateThread(nullptr, 0, conpty_host::reader, &host, 0, nullptr);

    // Build the child's command line:  this exe, the verb, --child, the sync
    // name, and the host's own arguments except --conpty.  The child writes
    // the buffer report to the --out path.
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, _countof(exe));
    std::wstring cmdline = L"\"";
    cmdline += exe;
    cmdline += L"\" reflowtest --child ";
    cmdline += to_utf16(sync_name);
    for (int32 i = 1; i < argc; ++i)
    {
        if (strcmp(argv[i], "--conpty") == 0 || strcmp(argv[i], "-p") == 0)
            continue;
        cmdline += L" \"";
        cmdline += to_utf16(argv[i]);
        cmdline += L"\"";
    }

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<uint8> attr_buffer(attr_size);
    auto* attrs = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attr_buffer.data());
    InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size);
    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(hpc), nullptr, nullptr);

    STARTUPINFOEXW si = {};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = attrs;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, &cmdline[0], nullptr, nullptr, false, EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi))
    {
        fputs("Unable to start the child process.\n", stderr);
        pfnClosePseudoConsole(hpc);
        return 1;
    }
    handle_holder process = pi.hProcess;
    handle_holder thread = pi.hThread;

    // The host's report is the VT stream that conhost sent after each step.
    std::string report;
    int32 width = steps[0].width;
    int32 result = 0;
    for (size_t i = 0; i < steps.size(); ++i)
    {
        const host_step& step = steps[i];
        if (step.width != width)
        {
            COORD new_size = { short(step.width), short(height) };
            pfnResizePseudoConsole(hpc, new_size);
            width = step.width;
        }

        SetEvent(go);
        HANDLE waits[] = { ready, process };
        if (WaitForMultipleObjects(2, waits, false, 30000) != WAIT_OBJECT_0)
        {
            fputs("The child process did not respond.\n", stderr);
            result = 1;
            break;
        }

        report += step.desc;
        if (!step.settle)
            continue;

        // Give conhost a moment to send its output for the step.
        Sleep(100);
        const std::string vt = host.take();
        report += "    vt:\n";
        report += escape_vt(vt.c_str(), vt.length());
    }

    WaitForSingleObject(process, 10000);
    pfnClosePseudoConsole(hpc);
    WaitForSingleObject(reader, 2000);
    DeleteCriticalSection(&host.cs);

    if (out_path && *out_path)
    {
        // The child writes the buffer report to the --out path, so the host
        // writes the VT report next to it.  Without --out, the child's report
        // would go into the pseudoconsole, so the host requires --out.
        std::string vt_path = std::string(out_path) + ".vt.txt";
        if (!write_report(vt_path.c_str(), report))
            result = 1;
    }

    DWORD child_exit = 1;
    GetExitCodeProcess(process, &child_exit);
    return result ? result : int32(child_exit);
}

#ifdef DEBUG
//------------------------------------------------------------------------------
// Dynamic tests:  run the real line editor, resize the console, and compare
// where resize_readline_display() predicted the top of the prompt would be
// against where the terminal actually put it.

static const char* const c_marker = "PFX-TOP";
static const int32 c_filler_rows = 5;

struct dyn_prompt
{
    const char*     name;
    std::string     (*build)(int32 w);
};

static const dyn_prompt c_dyn_prompts[] =
{
    { "short",  [](int32) { return std::string(c_marker) + " short prefix\nsecond prefix line\n$ "; } },
    { "exact",  [](int32 w) { return std::string(c_marker) + repeat('=', w - 7) + "\nsecond prefix line\n$ "; } },
    { "spaces", [](int32 w) { return std::string(c_marker) + " prefix" + repeat(' ', w - 15) + "\nsecond prefix line\n$ "; } },
    { "long",   [](int32 w) { return std::string(c_marker) + repeat('=', w + 3) + "\nsecond prefix line\n$ "; } },
};

struct dyn_border
{
    const char*     name;
    tib::border_definition def;
    bool            has_border;
};

static dyn_border make_border(const char* name, const char* right_edge)
{
    dyn_border b = { name };
    if (!right_edge)
        return b;
    b.has_border = true;
    b.def.top_left = "+";
    b.def.top = "-";
    b.def.left = "|";
    b.def.bottom_left = "+";
    b.def.bottom = "-";
    if (*right_edge == ' ')
    {
        b.def.top_right = "+ ";
        b.def.right = "| ";
        b.def.bottom_right = "+ ";
    }
    else
    {
        b.def.top_right = "+";
        b.def.right = "|";
        b.def.bottom_right = "+";
    }
    return b;
}

static const dyn_border c_dyn_borders[] =
{
    make_border("none", nullptr),
    make_border("space", " "),
    make_border("solid", "|"),
};

struct dyn_input
{
    const char*     name;
    std::string     (*build)(int32 w);
};

static const dyn_input c_dyn_inputs[] =
{
    { "short",  [](int32) { return std::string("echo hello world"); } },
    { "long",   [](int32 w) {
        std::string s = "echo";
        for (int32 i = 0; int32(s.length()) < w * 5 / 2; ++i)
            s += " word" + std::to_string(i);
        return s; } },
};

struct dyn_delta
{
    int32           delta;
    bool            settle;
};

struct dyn_schedule
{
    const char*     name;
    std::vector<dyn_delta> deltas;
};

static const dyn_schedule c_dyn_schedules[] =
{
    { "step1",  { {-1,1}, {-2,1}, {-3,1}, {-4,1}, {-5,1}, {-6,1}, {-5,1}, {-4,1}, {-3,1}, {-2,1}, {-1,1}, {0,1} } },
    { "jump3",  { {-3,1}, {-6,1}, {-9,1}, {-6,1}, {-3,1}, {0,1} } },
    { "burst",  { {-1,0}, {-2,0}, {-3,0}, {-4,0}, {-5,0}, {-6,0}, {-7,0}, {-8,1}, {-6,0}, {-4,0}, {-2,0}, {0,1} } },
};

struct dyn_step
{
    const dyn_prompt* prompt;
    const dyn_border* border;
    const dyn_input* input;
    const dyn_schedule* schedule;
    int32           width;
    bool            start;
    bool            settle;
};

//------------------------------------------------------------------------------
static void build_dyn_steps(const char* case_filter, const char* schedule_filter, int32 width, std::vector<dyn_step>& steps)
{
    for (const auto& prompt : c_dyn_prompts)
        for (const auto& border : c_dyn_borders)
            for (const auto& input : c_dyn_inputs)
            {
                str<> name;
                name.format("%s/%s/%s", prompt.name, border.name, input.name);
                if (!matches(case_filter, name.c_str()))
                    continue;
                for (const auto& schedule : c_dyn_schedules)
                {
                    if (!matches(schedule_filter, schedule.name))
                        continue;
                    steps.push_back({ &prompt, &border, &input, &schedule, width, true, true });
                    for (const auto& d : schedule.deltas)
                        steps.push_back({ &prompt, &border, &input, &schedule, width + d.delta, false, d.settle });
                }
            }
}

//------------------------------------------------------------------------------
static void describe_dyn_step(const dyn_step& step, int32 index, std::string& out)
{
    char tmp[256];
    if (step.start)
    {
        sprintf_s(tmp, "\n=== prompt=%s border=%s input=%s / %s\n",
                  step.prompt->name, step.border->name, step.input->name, step.schedule->name);
        out += tmp;
        sprintf_s(tmp, "  step %d: start editor at width %d\n", index, step.width);
    }
    else
    {
        sprintf_s(tmp, "  step %d: resize to width %d%s\n", index, step.width, step.settle ? "" : " (no settle)");
    }
    out += tmp;
}

//------------------------------------------------------------------------------
// Progress is appended to <out>.progress.txt as it happens, to help find where
// a run stops responding.
static std::string s_progress_path;

static void progress(const char* format, ...)
{
    if (s_progress_path.empty())
        return;
    FILE* f = nullptr;
    if (fopen_s(&f, s_progress_path.c_str(), "ab") || !f)
        return;
    char tmp[512];
    va_list args;
    va_start(args, format);
    vsprintf_s(tmp, format, args);
    va_end(args);
    fprintf(f, "%u: %s\n", GetTickCount(), tmp);
    fclose(f);
}

//------------------------------------------------------------------------------
static const console* s_hook_console = nullptr;

// Finds the actual top row of the prompt:  the lowest row at or above the
// cursor that starts with the marker.
static int32 find_prompt_top(const console& con, int32 from_y)
{
    for (int32 y = from_y; y >= 0; --y)
    {
        const std::string text = con.row_text(y);
        if (strncmp(text.c_str(), c_marker, strlen(c_marker)) == 0)
            return y;
    }
    return -1;
}

static void resize_hook(dbg_resize_record& r)
{
    if (s_hook_console && r.cursor_y >= 0)
        r.actual_top = find_prompt_top(*s_hook_console, r.cursor_y);
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (s_hook_console && s_hook_console->get_info(csbi))
        r.window_top = csbi.srWindow.Top;
}

//------------------------------------------------------------------------------
struct dyn_totals
{
    std::string     name;
    int32           records = 0;
    int32           mispredicted = 0;
    int32           final_top = -1;
    int32           markers = 0;
    bool            fillers_ok = true;
};

//------------------------------------------------------------------------------
// Waits until the console has the width and no resize has been handled for a
// while.
static void wait_settled(console& con, int32 width)
{
    con.wait_for_width(width, 2000);
    long last = g_dbg_resize_count;
    const DWORD start = GetTickCount();
    DWORD changed = start;
    while (GetTickCount() - start < 5000)
    {
        Sleep(20);
        const long count = g_dbg_resize_count;
        if (count != last)
        {
            last = count;
            changed = GetTickCount();
        }
        else if (GetTickCount() - changed >= 700)
        {
            break;
        }
    }
}

//------------------------------------------------------------------------------
static void report_records(long& seen, dyn_totals& totals, std::string& out)
{
    const long count = g_dbg_resize_count;
    long first = seen;
    if (count - first > c_dbg_resize_records)
    {
        char tmp[96];
        sprintf_s(tmp, "    (%ld records were overwritten)\n", count - first - c_dbg_resize_records);
        out += tmp;
        first = count - c_dbg_resize_records;
    }
    for (long i = first; i < count; ++i)
    {
        const dbg_resize_record& r = g_dbg_resize_records[i % c_dbg_resize_records];
        const int32 predicted = (r.cursor_y >= 0) ? r.cursor_y - r.cursor_line : -1;
        const int32 error = (r.actual_top >= 0 && predicted >= 0) ? predicted - r.actual_top : 0;
        char tmp[384];
        sprintf_s(tmp, "    resize #%ld: width %d->%d, cursor x=%d y=%d, window top=%d, prefix_rows=%d tib_rows=%d%s cursor_line=%d, predicted top=%d actual top=%d%s\n",
                  i, r.old_width, r.new_width, r.cursor_x, r.cursor_y, r.window_top, r.prefix_rows, r.tib_rows,
                  r.trailing_space ? " +trailing" : "", r.cursor_line, predicted, r.actual_top,
                  error ? (error > 0 ? "  <-- MISPREDICTED (too low)" : "  <-- MISPREDICTED (too high)") : "");
        out += tmp;
        ++totals.records;
        if (error)
            ++totals.mispredicted;
    }
    if (first == count)
        out += "    (no resize was handled)\n";
    seen = count;
}

//------------------------------------------------------------------------------
static void check_screen(const console& con, dyn_totals& totals, std::string& out)
{
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (!con.get_info(csbi))
        return;

    bool fillers_ok = true;
    for (int32 y = 0; y < c_filler_rows; ++y)
        if (con.row_text(y) != "filler " + std::to_string(y))
            fillers_ok = false;

    std::string rows;
    int32 markers = 0;
    for (int32 y = 0; y < csbi.dwSize.Y; ++y)
    {
        const std::string text = con.row_text(y);
        if (strncmp(text.c_str(), c_marker, strlen(c_marker)) == 0)
        {
            ++markers;
            rows += " " + std::to_string(y);
        }
    }
    const int32 top = find_prompt_top(con, csbi.dwCursorPosition.Y);

    char tmp[256];
    sprintf_s(tmp, "    check: fillers %s, marker rows:%s, prompt top=%d (drift %+d)\n",
              fillers_ok ? "intact" : "OVERWRITTEN", rows.c_str(), top, top - c_filler_rows);
    out += tmp;

    totals.fillers_ok = totals.fillers_ok && fillers_ok;
    totals.final_top = top;
    totals.markers = markers;
}

//------------------------------------------------------------------------------
// Drives one scenario while the editor runs on the main thread:  types the
// input, performs (or, with --conpty, waits for) the resizes, records what
// happened, and finally accepts the line so the editor returns.
struct dyn_driver
{
    console*        con;
    const std::vector<dyn_step>* steps;
    size_t          first;
    size_t          last;
    int32           height;
    HANDLE          go;
    HANDLE          ready;
    std::string*    report;
    dyn_totals*     totals;
    test_editor*    editor;

    static DWORD WINAPI proc(void* param)
    {
        auto* self = static_cast<dyn_driver*>(param);
        self->drive();
        return 0;
    }

    void drive()
    {
        const dyn_step& start = (*steps)[first];
        progress("pressing keys");
        editor->press_keys(start.input->build(start.width).c_str());
        Sleep(500);
        progress("checking screen");
        long seen = g_dbg_resize_count;
        check_screen(*con, *totals, *report);
        con->snapshot(*report);
        if (go)
            SetEvent(ready);

        for (size_t i = first + 1; i < last; ++i)
        {
            const dyn_step& step = (*steps)[i];
            progress("step %d", int32(i));
            if (go)
                WaitForSingleObject(go, INFINITE);
            else
                con->set_width(step.width, height);

            describe_dyn_step(step, int32(i), *report);

            if (step.settle)
            {
                progress("waiting to settle at width %d", step.width);
                wait_settled(*con, step.width);
                progress("settled; %ld resizes handled", g_dbg_resize_count);
                report_records(seen, *totals, *report);
                check_screen(*con, *totals, *report);
                con->snapshot(*report);
            }

            if (go)
                SetEvent(ready);
        }

        progress("accepting the line");
        editor->press_keys("\r");
    }
};

//------------------------------------------------------------------------------
static int32 run_dyn_steps(const std::vector<dyn_step>& steps, int32 height, const char* sync_name, const char* out_path)
{
    console con;
    if (!con.open())
    {
        fputs("Unable to open CONOUT$.\n", stderr);
        return 1;
    }

    handle_holder go;
    handle_holder ready;
    if (sync_name)
    {
        go = OpenEventA(SYNCHRONIZE|EVENT_MODIFY_STATE, false, (std::string(sync_name) + "_go").c_str());
        ready = OpenEventA(SYNCHRONIZE|EVENT_MODIFY_STATE, false, (std::string(sync_name) + "_ready").c_str());
        if (!go || !ready)
            return 1;
    }

    // With --out, the summary goes to <out> and the details (records and
    // snapshots) go to <out>.details.txt.
    std::string details_path;
    if (out_path && *out_path)
    {
        s_progress_path = std::string(out_path) + ".progress.txt";
        DeleteFileA(s_progress_path.c_str());
        details_path = std::string(out_path) + ".details.txt";
        DeleteFileA(details_path.c_str());
    }

    s_hook_console = &con;
    g_dbg_resize_hook = resize_hook;

    // The editor must run on the main thread, so each scenario runs the editor
    // here and drives the resizes from a separate thread.
    std::string report;
    std::vector<dyn_totals> all_totals;
    size_t i = 0;
    while (i < steps.size())
    {
        const dyn_step& step = steps[i];
        assert(step.start);
        size_t last = i + 1;
        while (last < steps.size() && !steps[last].start)
            ++last;

        progress("step %d", int32(i));
        if (sync_name)
            WaitForSingleObject(go, INFINITE);
        else
            con.set_width(step.width, height);

        describe_dyn_step(step, int32(i), report);

        progress("waiting for width %d", step.width);
        con.wait_for_width(step.width, 2000);
        std::string fill = c_clear;
        for (int32 y = 0; y < c_filler_rows; ++y)
            fill += "filler " + std::to_string(y) + "\r\n";
        con.write(fill);

        all_totals.emplace_back();
        dyn_totals& totals = all_totals.back();
        totals.name = std::string(step.prompt->name) + "/" + step.border->name + "/" + step.input->name + " " + step.schedule->name;

        const std::string prompt = step.prompt->build(step.width);
        const dyn_border* border = step.border;
        test_editor editor;
        progress("creating editor");
        editor.create(prompt.c_str(), nullptr, true, [border]() {
            clink_set_border(border->has_border ? &border->def : nullptr);
        });

        dyn_driver driver;
        driver.con = &con;
        driver.steps = &steps;
        driver.first = i;
        driver.last = last;
        driver.height = height;
        driver.go = go;
        driver.ready = ready;
        driver.report = &report;
        driver.totals = &totals;
        driver.editor = &editor;
        handle_holder thread = CreateThread(nullptr, 0, dyn_driver::proc, &driver, 0, nullptr);

        progress("running editor");
        editor.run();
        progress("editor returned");
        WaitForSingleObject(thread, INFINITE);
        editor.end();

        // Append each scenario's details to the details file as it finishes,
        // so the report never builds up into one huge allocation.
        if (!details_path.empty())
        {
            FILE* f = nullptr;
            if (!fopen_s(&f, details_path.c_str(), "ab") && f)
            {
                fwrite(report.c_str(), 1, report.length(), f);
                fclose(f);
            }
            report.clear();
        }

        i = last;
    }
    progress("done");

    g_dbg_resize_hook = nullptr;
    s_hook_console = nullptr;
    con.write(c_clear);

    std::string summary = "Summary (prompt/border/input schedule: handled resizes, mispredicted, final prompt top, markers, fillers):\n";
    for (const auto& t : all_totals)
    {
        char tmp[256];
        sprintf_s(tmp, "  %-28s resizes=%-3d mispredicted=%-3d top=%d (drift %+d) markers=%d fillers=%s\n",
                  t.name.c_str(), t.records, t.mispredicted, t.final_top, t.final_top - c_filler_rows,
                  t.markers, t.fillers_ok ? "ok" : "OVERWRITTEN");
        summary += tmp;
    }

    if (!details_path.empty())
        summary += "\nDetails are in " + details_path + "\n";
    return write_report(out_path, summary + report) ? 0 : 1;
}
#endif // DEBUG

} // namespace

//------------------------------------------------------------------------------
int32 reflow_test(int32 argc, char** argv)
{
    static const char* help_usage = "Usage: reflowtest [options]\n";

    static const struct option options[] = {
        { "conpty",     no_argument,        nullptr, 'p' },
        { "dynamic",    no_argument,        nullptr, 'd' },
        { "child",      required_argument,  nullptr, 'c' },
        { "case",       required_argument,  nullptr, 'k' },
        { "schedule",   required_argument,  nullptr, 's' },
        { "width",      required_argument,  nullptr, 'w' },
        { "emulation",  required_argument,  nullptr, 'e' },
        { "out",        required_argument,  nullptr, 'o' },
        { "list",       no_argument,        nullptr, 'l' },
        { "help",       no_argument,        nullptr, 'h' },
        {}
    };

    static const char* const help[] = {
        "-d, --dynamic",            "Run the line editor and resize it, instead of the static probes.",
        "-e, --emulation <mode>",   "With --dynamic, the terminal emulation mode (native, emulate, auto).",
        "-k, --case <text>",        "Run only cases whose names contain <text>.  Dynamic case names are prompt/border/input.",
        "-l, --list",               "List the cases and schedules.",
        "-o, --out <file>",         "Write the report to <file>.  With --conpty, the VT report goes to <file>.vt.txt.",
        "-p, --conpty",             "Host a pseudoconsole and run the probes inside it.",
        "-s, --schedule <text>",    "Run only schedules whose names contain <text>.",
        "-w, --width <cols>",       "Width at the start of each case (default 40).",
        "-h, --help",               "Shows this help text.",
        nullptr
    };

    bool conpty = false;
    bool dynamic = false;
    bool list = false;
    const char* child = nullptr;
    const char* case_filter = nullptr;
    const char* schedule_filter = nullptr;
    const char* out_path = nullptr;
    const char* emulation = nullptr;
    int32 width = 40;

    // The --conpty host passes its own arguments through to the child.
    const int32 orig_argc = argc;
    char** const orig_argv = argv;

    int32 i;
    while ((i = getopt_long(argc, argv, "?hpdlc:k:s:w:o:e:", options, nullptr)) != -1)
    {
        switch (i)
        {
        case 'p':   conpty = true; break;
        case 'd':   dynamic = true; break;
        case 'l':   list = true; break;
        case 'c':   child = optarg; break;
        case 'k':   case_filter = optarg; break;
        case 's':   schedule_filter = optarg; break;
        case 'w':   width = atoi(optarg); break;
        case 'o':   out_path = optarg; break;
        case 'e':
            emulation = optarg;
            os::set_env("CLINK_ANSI_HOST", nullptr); // Let the -e flag win.
            break;

        case '?':
        case 'h':
        default:
            puts_clink_header();
            puts(help_usage);
            puts("Options:");
            puts_help(help);
            puts("This probes how the terminal reflows content when the console width changes.");
            return (i == 'h' || i == '?') ? 0 : 1;
        }
    }

    if (list)
    {
        puts("Cases:");
        for (const auto& pcase : c_cases)
            printf("  %-14s %s\n", pcase.name, pcase.desc);
        puts("Schedules (width deltas from the start width):");
        for (const auto& schedule : c_schedules)
        {
            printf("  %-14s", schedule.name);
            for (int32 delta : schedule.deltas)
                printf(" %+d", delta);
            puts("");
        }
#ifdef DEBUG
        puts("Dynamic prompts:");
        for (const auto& p : c_dyn_prompts)
            printf("  %s\n", p.name);
        puts("Dynamic borders:");
        for (const auto& b : c_dyn_borders)
            printf("  %s\n", b.name);
        puts("Dynamic inputs:");
        for (const auto& in : c_dyn_inputs)
            printf("  %s\n", in.name);
        puts("Dynamic schedules (width deltas; * means no settle delay):");
        for (const auto& schedule : c_dyn_schedules)
        {
            printf("  %-14s", schedule.name);
            for (const auto& d : schedule.deltas)
                printf(" %+d%s", d.delta, d.settle ? "" : "*");
            puts("");
        }
#endif
        return 0;
    }

    width = max<int32>(width, 20);
    const int32 height = 30;

    if (emulation)
    {
        // Clear =clink.id so that a parent process's =clink.ansihost can't
        // override the --emulation mode.
        os::set_env("=clink.id", nullptr);
        settings::find("terminal.emulation")->set(emulation);
    }

    if (dynamic)
    {
#ifndef DEBUG
        fputs("--dynamic requires a debug build.\n", stderr);
        return 1;
#else
        std::vector<dyn_step> steps;
        build_dyn_steps(case_filter, schedule_filter, width, steps);
        if (conpty)
        {
            std::vector<host_step> host_steps;
            for (size_t n = 0; n < steps.size(); ++n)
            {
                host_step hs = { steps[n].width };
                describe_dyn_step(steps[n], int32(n), hs.desc);
                hs.settle = steps[n].settle;
                host_steps.push_back(std::move(hs));
            }
            return run_conpty_host(host_steps, height, orig_argc, orig_argv, out_path);
        }
        return run_dyn_steps(steps, height, child, out_path);
#endif
    }

    std::vector<probe_step> steps;
    build_steps(case_filter, schedule_filter, width, steps);

    if (conpty)
    {
        std::vector<host_step> host_steps;
        for (size_t n = 0; n < steps.size(); ++n)
        {
            host_step hs = { steps[n].width };
            describe_step(steps[n], int32(n), hs.desc);
            host_steps.push_back(std::move(hs));
        }
        return run_conpty_host(host_steps, height, orig_argc, orig_argv, out_path);
    }
    return run_steps(steps, height, child, out_path);
}
