/*

    Custom display routines for the Readline prompt and input buffer,
    as well as the Clink auto-suggestions.

*/

#include "pch.h"
#include <assert.h>

#define READLINE_LIBRARY
#define BUILD_READLINE

#ifdef DEBUG
// Define REPORT_REDISPLAY to show how many times display_manager::display()
// is called and how many times update_line() skips identical lines.  To show
// the statistics, set the envvar DEBUG_REPORT_REDISPLAY=1.
#define REPORT_REDISPLAY
#endif

#if defined(__MINGW32__) || defined(__MINGW64__)
#undef REPORT_REDISPLAY
#endif

#include "display_readline.h"
#include "line_buffer.h"
#include "ellipsify.h"
#include "line_editor_integration.h"
#include "rl_integration.h"
#include "selectcomplete_impl.h"
#include "suggestionlist_impl.h"
#include "hinter.h"
#include "recognizer.h"
#include "clink_ctrlevent.h"
#include "rl/rl_commands.h"

#include <core/base.h>
#include <core/os.h>
#include <core/log.h>
#include <core/settings.h>
#include <core/debugheap.h>
#include <core/callstack.h>
#include <terminal/ecma48_iter.h>
#include <terminal/wcwidth.h>
#include <terminal/terminal.h>
#include <terminal/terminal_helpers.h>
#include <terminal/terminal_host.h>
#include <terminal/screen_buffer.h>
#include <terminal/scroll.h>

#include <memory>

extern "C" {

#if defined (HAVE_CONFIG_H)
#  include <config.h>
#endif

/* System-specific feature definitions and include files. */
#include "readline/rldefs.h"
#include "readline/rlmbutil.h"

/* Some standard library routines. */
#include "readline/readline.h"
#include "readline/history.h"
#include "readline/xmalloc.h"
#include "readline/rlprivate.h"
#include "readline/rlshell.h"

#include "hooks.h"

extern void (*rl_fwrite_function)(FILE*, const char*, int);
extern void (*rl_fflush_function)(FILE*);
} // extern "C"

#ifndef HANDLE_MULTIBYTE
#error HANDLE_MULTIBYTE is required.
#endif

#ifdef WIDE_HORZ_SCROLL_MARKERS
const uint32 c_horz_scroll_indicator_chars = 2;
#else
const uint32 c_horz_scroll_indicator_chars = 1;
#endif

//------------------------------------------------------------------------------
extern void end_task_manager();
extern int32 g_prompt_redisplay;
static uint32 s_defer_clear_lines = 0;
static uint32 s_defer_erase_extra_lines = 0;
static bool s_want_redisplay = false;
static bool s_force_redisplay = false;
static bool s_force_fresh_display_after_debugging = false;
static bool s_ever_input_hint = false;
static bool s_transient_prompt_context = false;
static bool s_displayed = false;
static str_moveable s_marker_text_for_next_display;

static bool s_apply_border_definition[2] = {}; // {normal, transient}
static std::unique_ptr<tib::owned_border_definition> s_border_definition[2]; // {normal, transient}

bool g_display_manager_no_comment_row = false;

//------------------------------------------------------------------------------
static setting_int g_input_rows(
    "clink.max_input_rows",
    "Maximum rows for the input line",
    "This limits how many rows the input line can use, up to the terminal height.\n"
    "When this is 0, the terminal height is the limit.",
    0);

setting_bool g_history_show_preview(
    "history.show_preview",
    "Show preview of history expansion at cursor",
    "When the text at the cursor is subject to history expansion, this shows a\n"
    "preview of the expanded result below the input line.",
    true);

static setting_bool g_rl_hide_stderr(
    "readline.hide_stderr",
    "Suppress stderr from the Readline library",
    false);

extern setting_bool g_debug_log_terminal;
extern setting_bool g_history_autoexpand;
extern setting_enum g_expand_mode;
extern setting_color g_color_comment_row;
extern setting_bool g_suggestionlist_hide_hints;
#ifdef _MSC_VER
extern setting_bool g_debug_log_output_callstacks;
#endif

//------------------------------------------------------------------------------
static bool has_erase_in_line(const char* text, size_t len)
{
    ecma48_state state;
    ecma48_iter iter(text, state, len);
    ecma48_code::csi<32> csi;
    while (const ecma48_code& code = iter.next())
    {
        if (code.decode_csi(csi) && csi.final == 'K')
            return true;
    }
    return false;
}

//------------------------------------------------------------------------------
static void clear_to_end_of_screen()
{
    static const char* const termcap_cd = tgetstr("cd", nullptr);
    clink_write(termcap_cd, strlen(termcap_cd));
    notify_suggestion_list_cleared();
}

//------------------------------------------------------------------------------
static void tputs(const char* s)
{
    clink_write(s, strlen(s));
}

//------------------------------------------------------------------------------
static void append_expand_ctrl(tib::cstring& out, wcwidth_iter& iter)
{
    while (const uint32 c = iter.next())
    {
        if (iter.character_wcwidth_signed() < 0)
        {
            char sz[3] = "^?";
            if (CTRL_CHAR(c))
                sz[1] = UNCTRL(c);
            out.append(sz, 2);
        }
        else
        {
            out.append(iter.character_pointer(), iter.character_length());
        }
    }
}

//------------------------------------------------------------------------------
static void append_expand_ctrl(tib::cstring& out, const char* in)
{
    wcwidth_iter iter(in);
    append_expand_ctrl(out, iter);
}

//------------------------------------------------------------------------------
static void append_expand_ctrl(tib::cstring& out, const char* in, size_t len)
{
    wcwidth_iter iter(in, len);
    append_expand_ctrl(out, iter);
}

//------------------------------------------------------------------------------
int32 prompt_contains_problem_codes(const char* prompt, std::vector<prompt_problem_details>* out)
{
    const char* const lf = strrchr(prompt, '\n');
    const char* const last_line = lf ? lf + 1 : prompt;

    int32 ret = 0;
    ecma48_state state;
    ecma48_iter iter(prompt, state);
    const char* begin = prompt;
    while (const ecma48_code& code = iter.next())
    {
        if (code.get_type() == ecma48_code::type_c1 &&
            code.get_code() == ecma48_code::c1_csi)
        {
            ecma48_code::csi<32> csi;
            if (code.decode_csi(csi))
            {
                int32 problem = 0;
                switch (csi.final)
                {
                case 'A':               // CUU  Cursor Up
                case 'B':               // CUD  Cursor Down
                case 'C':               // CUF  Cursor Forward
                case 'D':               // CUB  Cursor Back
                case 'E':               // CNL  Cursor Next Line
                case 'F':               // CPL  Cursor Previous Line
                case 'G':               // CHA  Cursor Horizontal Absolute
                case 'H':               // CUP  Cursor Position
                case 'd':               // VPA  Vertical Line Position Absolute
                case 'f':               // HVP  Horizontal Vertical Position
                case 's':               // SCP  Save Cursor Position
                case 'u':               // RCP  Restore Cursor Position
                    problem = BIT_PROMPT_MAYBE_PROBLEM;
                    break;
                case 'S':               // SU   Scroll Up
                case 'T':               // SD   Scroll Down
                    problem = BIT_PROMPT_PROBLEM;
                    break;
                case 'J':               // ED   Erase In Display
                case 'K':               // EL   Erase In Line
                case 'L':               // IL   Insert Line
                case 'M':               // DL   Delete Line
                case 'P':               // DCH  Delete Character
                case 'X':               // ECH  Erase Character
                    if (begin >= last_line)
                        problem = BIT_PROMPT_PROBLEM;
                    else
                        problem = BIT_PROMPT_MAYBE_PROBLEM;
                    break;
                }

                if (problem)
                {
                    ret |= problem;
                    if (!out)
                        goto done;

                    prompt_problem_details details;
                    details.type = problem;
                    details.code.concat(code.get_pointer(), code.get_length());
                    details.offset = int32(begin - prompt);
                    out->emplace_back(std::move(details));
                }
            }
        }
        else if (code.get_type() == ecma48_code::type_c0)
        {
            if (begin >= last_line)
            {
                int32 problem = 0;
                switch (code.get_code())
                {
                case '\x08':    // BS   Backspace
                case '\x09':    // HT   Tab
                case '\x0c':    // FF   Form Feed
                    problem = BIT_PROMPT_PROBLEM;
                    break;
                }

                if (problem)
                {
                    ret |= problem;
                    if (!out)
                        goto done;

                    prompt_problem_details details;
                    details.type = problem;
                    details.code.concat(code.get_pointer(), code.get_length());
                    details.offset = int32(begin - prompt);
                    out->emplace_back(std::move(details));
                }
            }
        }

        begin = iter.get_pointer();
    }

done:
    return ret;
}



//------------------------------------------------------------------------------
class measure_columns
{
public:
    enum measure_mode { print, resize };
                    measure_columns(measure_mode mode, uint32 width=0);
    void            measure(const char* text, size_t len, bool is_prompt);
    void            measure(const char* text, bool is_prompt);
    int32           get_column() const { return m_col; }
    int32           get_line_count() const { return m_line_count; }
    bool            get_force_wrap() const { return m_force_wrap; }
    bool            has_autowrap_at_end() const { return m_has_autowrap_at_end; }
private:
    void            measure(ecma48_iter& iter, bool is_prompt);
    const measure_mode m_mode;
    const uint32    m_width;
    int32           m_col = 0;
    int32           m_line_count = 1;
    bool            m_force_wrap = false;
    bool            m_has_autowrap_at_end = false;
};

//------------------------------------------------------------------------------
measure_columns::measure_columns(measure_mode mode, uint32 width)
: m_mode(mode)
, m_width(width ? width : _rl_screenwidth)
{
}

//------------------------------------------------------------------------------
void measure_columns::measure(const char* text, size_t length, bool is_prompt)
{
    ecma48_state state;
    ecma48_iter iter(text, state, length);
    measure(iter, is_prompt);
}

//------------------------------------------------------------------------------
void measure_columns::measure(const char* text, bool is_prompt)
{
    ecma48_state state;
    ecma48_iter iter(text, state);
    measure(iter, is_prompt);
}

//------------------------------------------------------------------------------
void measure_columns::measure(ecma48_iter& iter, bool is_prompt)
{
    const char* last_lf = nullptr;
    bool wrapped = false;
    m_has_autowrap_at_end = false;
    while (const ecma48_code &code = iter.next())
    {
        switch (code.get_type())
        {
        case ecma48_code::type_chars:
            for (wcwidth_iter i(code.get_pointer(), code.get_length()); i.more();)
            {
                const uint32 c = i.next();
                assert(c != '\n');          // See ecma48_code::c0_lf below.
                assert(!CTRL_CHAR(c)); // See ecma48_code::type_c0 below.
                if (!is_prompt && i.character_wcwidth_signed() < 0)
                {
                    // Control characters.
                    goto ctrl_char;
                }
                else
                {
                    if (wrapped)
                    {
                        wrapped = false;
                        ++m_line_count;
                    }
                    int32 n = i.character_wcwidth_onectrl();
                    m_col += n;
                    if (m_col >= m_width)
                    {
                        if (is_prompt && m_mode == print && m_col == m_width)
                            wrapped = true; // Defer, for accurate measurement.
                        else
                            ++m_line_count;
                        m_col = (m_col > m_width) ? n : 0;
                    }
                }
            }
            break;

        case ecma48_code::type_c0:
            if (!is_prompt)
            {
#if defined(DISPLAY_TABS)
                if (code.get_code() != ecma48_code::c0_ht)
#endif
                {
ctrl_char:
                    assert(!is_prompt);
                    m_col += 2;
                    while (m_col >= m_width)
                    {
                        m_col -= m_width;
                        ++m_line_count;
                    }
                    break;
                }
            }
            switch (code.get_code())
            {
            case ecma48_code::c0_lf:
                last_lf = iter.get_pointer();
                ++m_line_count;
                // fall through
            case ecma48_code::c0_cr:
                m_col = 0;
                wrapped = false;
                break;

            case ecma48_code::c0_ht:
#if !defined(DISPLAY_TABS)
                if (!is_prompt)
                    goto ctrl_char;
#endif
                if (wrapped)
                {
                    wrapped = false;
                    ++m_line_count;
                }
                if (int32 n = 8 - (m_col & 7))
                {
                    m_col = min<int32>(m_col + n, m_width);
                    m_col = min<int32>(m_col + n, m_width);
                    // BUGBUG:  What wrapping behavior does TAB ellicit?
                }
                break;

            case ecma48_code::c0_bs:
                // Doesn't consider full-width.
                if (m_col > 0)
                    --m_col;
                break;
            }
            break;
        }
    }

    if (wrapped)
    {
        wrapped = false;
        m_has_autowrap_at_end = true;
        ++m_line_count;
    }

    m_force_wrap = (m_col == 0 && m_line_count > 1 && last_lf != iter.get_pointer());
}

//------------------------------------------------------------------------------
static COORD measure_readline_display(const char* prompt, const char* buffer, const size_t* len)
{
    measure_columns mc(measure_columns::print);

    if (prompt)
        mc.measure(prompt, true);
    if (buffer)
    {
        if (len)
            mc.measure(buffer, *len, false);
        else
            mc.measure(buffer, false);
    }

    COORD ret;
    ret.X = mc.get_column();
    ret.Y = mc.get_line_count();
    return ret;
}

//------------------------------------------------------------------------------
COORD measure_readline_display(const char* prompt, const char* buffer)
{
    return measure_readline_display(prompt, buffer, nullptr);
}

//------------------------------------------------------------------------------
COORD measure_readline_display(const char* prompt, const char* buffer, size_t len)
{
    return measure_readline_display(prompt, buffer, &len);
}

//------------------------------------------------------------------------------
void init_display_accumulator()
{
    bool coalesce = true;

    str<> value;
#ifdef DEBUG
    if (os::get_env("DEBUG_NO_DISPLAY_ACCUMULATOR", value))
        coalesce = (atoi(value.c_str()) == 0);
    else
#endif
    if (os::get_env("CLINK_NO_DISPLAY_ACCUMULATOR", value))
        coalesce = (atoi(value.c_str()) != 0);

    tib::g_coalesce_output = coalesce;
    tib::display_accumulator::synchronize_output(terminal_has_synchronize_output());
}



//------------------------------------------------------------------------------
// Use constant values to make readline calls go through an extra layer of
// indirection, to enable differentiation between readline and other callers.
FILE* const thunk_null_stream = (FILE*)1;
FILE* const thunk_out_stream = (FILE*)2;

//------------------------------------------------------------------------------
void terminal_fwrite_thunk(FILE* stream, const char* chars, int32 char_count)
{
    if (stream == thunk_out_stream)
    {
        assert(term_active());
        tib::term_out(chars, char_count);
        return;
    }

    if (stream == thunk_null_stream)
        return;

    if (stream == stderr || stream == stdout)
    {
        if (stream == stderr && g_rl_hide_stderr.get())
            return;

        tib::display_accumulator::flush();

        DWORD dw;
        HANDLE h = GetStdHandle(stream == stderr ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
        if (GetConsoleMode(h, &dw))
        {
            wstr<32> s;
            str_iter tmpi(chars, char_count);
            to_utf16(s, tmpi);
            WriteConsoleW(h, s.c_str(), s.length(), &dw, nullptr);
        }
        else
        {
            WriteFile(h, chars, char_count, &dw, nullptr);
        }
        return;
    }

    assert(false);
#pragma push_macro("fwrite")
#undef fwrite // Break out of the BUILD_READLINE cycle that defines fwrite.
    fwrite(chars, char_count, 1, stream);
#pragma pop_macro("fwrite")
}

//------------------------------------------------------------------------------
void terminal_log_fwrite_thunk(FILE* stream, const char* chars, int32 char_count)
{
    suppress_implicit_write_console_logging nolog;

    if (stream == thunk_out_stream)
    {
        // Logging here would bypass the display_accumulator and misrepresent
        // the actual output; not logging here loses the context of WHO wrote
        // each substring while the display_accumulator is coalescing writes.
        terminal_fwrite_context ctx("fwrite OUT");
        tib::term_out(chars, char_count);
        return;
    }

    if (stream == thunk_null_stream)
        return;

    if (stream == stderr || stream == stdout)
    {
        if (stream == stderr && g_rl_hide_stderr.get())
            return;

        tib::display_accumulator::flush();

        DWORD dw;
        HANDLE h = GetStdHandle(stream == stderr ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
        if (GetConsoleMode(h, &dw))
        {
            LOGCURSORPOS(h);
            LOG("%s \"%.*s\", %d", (stream == stderr) ? "CONERR" : "CONOUT", char_count, chars, char_count);
            wstr<32> s;
            str_iter tmpi(chars, char_count);
            to_utf16(s, tmpi);
            WriteConsoleW(h, s.c_str(), s.length(), &dw, nullptr);
        }
        else
        {
            LOG("%s \"%.*s\", %d", (stream == stderr) ? "FILEERR" : "FILEOUT", char_count, chars, char_count);
            WriteFile(h, chars, char_count, &dw, nullptr);
        }
        return;
    }

    assert(false);
    LOGCURSORPOS(GetStdHandle(STD_OUTPUT_HANDLE));
    LOG("FWRITE \"%.*s\", %d", char_count, chars, char_count);
#pragma push_macro("fwrite")
#undef fwrite // Break out of the BUILD_READLINE cycle that defines fwrite.
    fwrite(chars, char_count, 1, stream);
#pragma pop_macro("fwrite")
}

//------------------------------------------------------------------------------
void terminal_fflush_thunk(FILE* stream)
{
    static int32 s_depth = 0;
    if (stream != thunk_out_stream && stream != thunk_null_stream)
    {
        ++s_depth;
        assert(s_depth < 5);
        tib::display_accumulator::flush();
#pragma push_macro("fflush")
#undef fflush // Break out of the BUILD_READLINE cycle that defines fflush.
        fflush(stream);
#pragma pop_macro("fflush")
        --s_depth;
    }
}

//------------------------------------------------------------------------------
void init_rl_terminal_thunks()
{
    const bool log = g_debug_log_terminal.get();
    rl_fwrite_function = log ? terminal_log_fwrite_thunk : terminal_fwrite_thunk;
    rl_fflush_function = terminal_fflush_thunk;
    rl_outstream = thunk_out_stream;
}



//------------------------------------------------------------------------------
transient_prompt_context::transient_prompt_context(const bool is_transient)
{
    m_was_transient = s_transient_prompt_context;
    m_switching = (is_transient != m_was_transient);
    s_transient_prompt_context = is_transient;
    maybe_apply_border();
    maybe_apply_colors();
}

//------------------------------------------------------------------------------
transient_prompt_context::~transient_prompt_context()
{
    s_transient_prompt_context = m_was_transient;
    maybe_apply_border();
    maybe_apply_colors();
}

//------------------------------------------------------------------------------
bool transient_prompt_context::is_transient()
{
    return s_transient_prompt_context;
}

//------------------------------------------------------------------------------
void transient_prompt_context::maybe_apply_border()
{
    // Apply the border to g_tib if switching between normal and transient,
    // or if the corresponding border for the current prompt context changed
    // since last time.
    const bool is_transient = s_transient_prompt_context;
    if (m_switching || s_apply_border_definition[is_transient])
    {
        g_tib->set_border(s_border_definition[is_transient].get());
        s_apply_border_definition[is_transient] = false;
    }
}

//------------------------------------------------------------------------------
void transient_prompt_context::maybe_apply_colors()
{
    if (m_switching)
    {
        void maybe_apply_tib_color_table();
        maybe_apply_tib_color_table();
    }
}



//------------------------------------------------------------------------------
class display_manager
{
public:
    void                initialize() { m_initialized = true; assert(g_tib); }
    void                uninitialize() { m_initialized = false; }
    bool                is_initialized() const { return m_initialized; }
    bool                is_displayed() const { return is_initialized() && s_displayed; }

    void                begin_new_display();
    void                display();
    void                clear_comment_row();
    void                end_prompt_lf();
    void                clear_to_end_of_screen_on_next_display();

    void                set_history_expansions(history_expansion* list);
    void                force_comment_row(const char* text);
    int32               measure(int32* prefix_rows=nullptr);
    int32               measure_displayed_prefix() const;
    const displayed_prompt& get_displayed_prompt();
    displayed_prompt    take_displayed_prompt();
    void                restore_displayed_prompt(displayed_prompt&& prompt) { m_prompt = std::move(prompt); }

    void                on_terminal_resize();
#ifdef DEBUG
    void                ignore_column_on_uninit() { m_ignore_column_on_uninit = true; }
#endif

private:
    int32               write_with_clear(const char* text, int32 length);
    void                update_displayed_prompt();

    bool                m_initialized = false;

    history_expansion*  m_histexpand = nullptr;
    bool                m_clear_to_end_of_screen_on_next_display = false;
    bool                m_is_transient = false;

    displayed_prompt    m_prompt;       // Outlives end_prompt(), until the next begin_new_display().

    bool                m_has_comment_row_text = false;
    str_moveable        m_forced_comment_row;
    int32               m_forced_comment_row_cursorpos = -1;

    bool                m_modal_input = false;

#ifdef DEBUG
    bool                m_ignore_column_on_uninit = false;
#endif
};

//------------------------------------------------------------------------------
static display_manager s_display_manager;
static bool s_busy = false;

//------------------------------------------------------------------------------
bool is_display_readline_busy()
{
    return s_busy;
}

//------------------------------------------------------------------------------
void display_manager::begin_new_display()
{
    // This must not move the cursor.  This resets the display_manager for a
    // new display, but the caller owns positioning the cursor appropriately.
    // Moving the cursor here breaks the transient prompt, the clear-display
    // command, the clear-screen command, and likely other things as well.

    assert(!s_defer_clear_lines);
    assert(!s_defer_erase_extra_lines);

    s_displayed = true;

// TODO-TIB: ?
#ifdef TIB_TODO
    m_last_prompt_line.clear();
    m_last_prompt_line_width = -1;
    m_last_prompt_line_botlin = -1;
#endif

    m_clear_to_end_of_screen_on_next_display = false;
    m_is_transient = false;

    m_prompt = displayed_prompt();

    m_has_comment_row_text = false;
    m_forced_comment_row.clear();
    m_forced_comment_row_cursorpos = -1;

    m_modal_input = false;

    s_force_redisplay = true; // Make sure the prompt prefix gets redrawn.

    g_tib->set_origin(1);
    g_tib->begin_new_display();

    if (!g_tib->get_length())
        history_free_expansions(&m_histexpand);
}

//------------------------------------------------------------------------------
void display_manager::end_prompt_lf()
{
    if (!m_initialized)
        return;

    // Erase comment row if present.
    clear_comment_row();

    // Ending the display erases the blank row that's only for the caret, and
    // moves to the last remaining row.  Then it prints a newline, but that
    // moves the cursor outside the input area, where it isn't tracked.
    update_displayed_prompt();
    m_prompt.input_rows -= g_tib->get_displayed_row_counts().phantom;
    m_prompt.cursor_row = m_prompt.input_offset + m_prompt.input_rows - 1;

    g_tib->end_display_lf();

    // Hide suggestion list until the input line is changed by something else.
    hide_suggestion_list();
}

//------------------------------------------------------------------------------
void display_manager::clear_to_end_of_screen_on_next_display()
{
    if (!m_initialized)
        return;

    m_clear_to_end_of_screen_on_next_display = true;
}

//------------------------------------------------------------------------------
// Returns whether the cursor is in the first column.  If the cursor position
// isn't available, this returns false, because an extra blank line is better
// than overwriting output.
static bool is_first_column()
{
    assert(!tib::display_accumulator::active());

    // Flush stdout first so that the cursor position is accurate.
    fflush(stdout);

    COORD cursor;
    if (!term_get_cursor_pos(cursor.X, cursor.Y) || cursor.X > 0)
        return false;

    return true;
}

//------------------------------------------------------------------------------
// If forget_display() was called, this prepares for displaying the whole
// prompt at the cursor position.
static void prepare_fresh_display_after_debugging()
{
    assert(!tib::display_accumulator::active());

    assert(s_force_fresh_display_after_debugging);
    s_force_fresh_display_after_debugging = false;

    if (!is_first_column())
        clink_write("\n", 1);

    if (!s_marker_text_for_next_display.empty())
    {
        s_marker_text_for_next_display.concat("\n");
        clink_write(s_marker_text_for_next_display.c_str(), s_marker_text_for_next_display.length());
        s_marker_text_for_next_display.clear();
    }

    force_redisplay_readline();
}

//------------------------------------------------------------------------------
void display_manager::display()
{
    // Handle a pending terminal resize first; it redisplays from the top of
    // the prompt.
    if (!s_busy && s_display_manager.is_initialized() && !clink_is_signaled())
        flush_pending_terminal_resize();

    if (s_busy || !s_display_manager.is_initialized())
        return;
    rollback<bool> rb(s_busy, true);

    // Disable redisplay while signaled, so Clink can be intentional about
    // when to redisplay.
    if (clink_is_signaled())
        return;

    s_displayed = true;

    // Terminal shell integration.  The caller doesn't have to worry about
    // redundant calls; the terminal_begin_command and terminal_end_command
    // functions internally track the state and ensure that only one begin
    // code is printed, and that an end code is only printed if a command
    // scope is currently active (begin without end yet).
    terminal_end_command();

    assert(term_active());

    if (g_tib->is_read_parameter())
    {
        m_modal_input = true;
        allow_suggestion_list(0);
    }
    else if (m_modal_input)
    {
        m_modal_input = false;
        allow_suggestion_list(1);
    }

#ifdef REPORT_REDISPLAY
    {
        str<> value;
        const bool report = (os::get_env("DEBUG_REPORT_REDISPLAY", value) && atoi(value.c_str()) != 0);
        tib::show_display_manager_statistics(report);
        if (report)
        {
            char stk[DEFAULT_CALLSTACK_LEN];
            format_callstack(1, 16, stk, _countof(stk), true);
            LOG("DISPLAY() CALLSTACK:");
            LOG("%s", stk);
        }
    }
#endif

    tib::preserve_window_horiz_scroll_position preserve(tib::is_horizpos_workaround_needed());

#ifdef DEBUG
    tib::g_can_optimize_display_lines = !dbg_get_env_int("DEBUG_NOOPT_UPDATE_LINE");
#endif

// TODO-TIB: how to fit this into the display optimizations properly?
    // Let the application have a chance to do processing; for example to parse
    // the input line and update font faces for the line.  This can run Lua
    // scripts, which can print output and call forget_display().  So this
    // must happen before anything is displayed.
    before_display_readline();
    if (s_force_fresh_display_after_debugging)
        prepare_fresh_display_after_debugging();

    tib::display_accumulator coalesce;

    // Latch the display_manager into transient mode until the next reset.
    // This ensures the comment row cannot accidentally show up during a
    // transient prompt (e.g. from an input hint).
    if (s_transient_prompt_context)
        m_is_transient = true;

    // Is history expansion preview desired?
    const bool can_show_comment_row = (!m_is_transient &&
                                       !g_display_manager_no_comment_row &&
                                       !g_tib->is_read_parameter() &&
                                       (!is_suggestion_list_enabled() || !g_suggestionlist_hide_hints.get()));
    const bool want_histexpand_preview = (can_show_comment_row &&
                                          g_history_show_preview.get() &&
                                          g_history_autoexpand.get() &&
                                          g_expand_mode.get() > 0);

    // Max number of rows to use when displaying the input line.
    uint32 max_rows = g_input_rows.get();
    if (!max_rows)
        max_rows = 999999;
    max_rows = min<uint32>(max_rows, _rl_screenheight - (want_histexpand_preview && _rl_screenheight > 1));
    max_rows = max<uint32>(max_rows, 1);

    const char* prompt = g_prompt.c_str();
    const char* prompt_prefix = g_prompt_prefix.c_str();

    const bool forced_display = s_force_redisplay;
    s_force_redisplay = false;

    // The suggestion list must be redrawn when the display is forced or when
    // the area below the input is erased.
    bool clear_suggestion_list = forced_display;

    if (m_clear_to_end_of_screen_on_next_display)
    {
        m_clear_to_end_of_screen_on_next_display = false;
        clear_to_end_of_screen();
        clear_suggestion_list = true;
    }

    assert(s_defer_clear_lines >= 0);
    if (s_defer_clear_lines > 0)
    {
        // Clear the lines within the display_accumulator scope.
        clink_write("\r", 1);
        for (int32 lines = s_defer_clear_lines; lines--;)
        {
            tputs(tib::term_erase_to_eol());
            if (lines)
                clink_write("\n", 1);
        }
        // Go back up to where the cursor was before clearing lines.
        if (s_defer_clear_lines > 1)
            tputs(tib::term_move_up(s_defer_clear_lines - 1));
        s_defer_clear_lines = 0;
    }

    // At this point, forced_display means to print a whole new prompt.  The
    // caller is responsible for positioning the cursor appropriately already.
    // The last line of the prompt is handled by tib in set_left_text().
    int32 prompt_prefix_lines = 0;
    if (forced_display)
    {
        dbg_ignore_scope(snapshot, "display_readline");
        m_prompt.prefix = prompt_prefix;
        m_prompt.prompt = prompt;
        m_prompt.rprompt = g_rprompt.c_str();
        m_prompt.screen_width = _rl_screenwidth;
        if (prompt_prefix && *prompt_prefix)
        {
            prompt_prefix_lines = write_with_clear(prompt_prefix, strlen(prompt_prefix));
            // The prompt prefix may have a different number of lines than
            // before, which moves tib's origin row.
            g_tib->reset_origin_row();
        }
    }

    // Modmark.  The modmark is part of the left text, so update the left text
    // if the modification state has changed.
    refresh_prompt_modmark();

#ifdef TIB_TODO
    // Optimization:  can skip updating the display if someone said it's already
    // updated, unless someone is forcing an update.
    const bool need_update = (!rl_display_fixed || forced_display || was_horz_scroll != m_horz_scroll || rl_point != m_last_point);
#endif

#ifdef TIB_TODO
    // Optimization:  can skip updating the display if someone said it's already
    // updated, unless someone is forcing an update.
#endif

    // Maybe show input hint.
// TODO-TIB: optimize to avoid regenerating comment row when unnecessary.
    if (can_show_comment_row)
    {
        const tib::textpos_t caret = g_tib->get_caret();
        const tib::textpos_t end = g_tib->get_length();

        tib::cstring in;
        if (m_forced_comment_row_cursorpos == caret)
            in = m_forced_comment_row.c_str();
        else
        {
            m_forced_comment_row.free();
            m_forced_comment_row_cursorpos = -1;
        }

        const input_hint* hint = in.empty() ? get_input_hint() : nullptr;
        const int32 pos = hint ? hint->pos() : -1;

        if (want_histexpand_preview && in.empty())
        {
            const history_expansion* e;
            for (e = m_histexpand; e; e = e->next)
            {
                if (e->start <= caret && caret <= e->start + e->len)
                {
                    if (e->start >= pos)
                    {
                        const char* expanded = e->result;
                        if (!expanded || !*expanded)
                            expanded = "(empty)";
                        in.append("History expansion for \"");
                        append_expand_ctrl(in, g_tib->get_text().c_str() + e->start, e->len);
                        in.append("\": ");
                        append_expand_ctrl(in, expanded);
                    }
                    break;
                }
            }
        }

        if (hint || !in.empty() || s_ever_input_hint)
        {
            dbg_ignore_scope(snapshot, "display_readline");

            if (hint && in.empty())
            {
                if (m_has_comment_row_text || int32(hint->get_timeout()) <= 0)
                    in = hint->c_str();
            }

            if (!in.empty())
                s_ever_input_hint = true;

            // To avoid recurring jitter on the bottom row, if an input hint
            // has been shown in this session before, then force reserving
            // space for the comment row even if it's blank.
            m_has_comment_row_text = false;
            if (!in.empty() || s_ever_input_hint)
            {
                tib::additional_display_line addl;
                if (!in.empty())
                {
                    // tib draws the line starting at the origin column, so
                    // indent it to align with the inner input area.  The
                    // line may extend to the right edge of the inner input
                    // area, but not into the last column of the terminal.
                    input_area_columns area;
                    get_input_area_columns(area);
                    const int32 origin_left = max<int32>(g_tib->get_origin().x, 1) - 1;
                    const int32 indent = max<int32>(area.left - origin_left, 0);
                    const int32 right = min<int32>(area.left + area.width, area.screen_cols - 1);
                    const int32 limit = max<int32>(right - (origin_left + indent), 0);

                    str<> out;
                    const int32 width = ellipsify(in.c_str(), limit, out, false);
                    if (width)
                    {
                        str<> spaces;
                        concat_spaces(spaces, indent);
                        addl.width = indent + width;
                        addl.text.append(spaces.c_str(), spaces.length());
                        addl.text.append_color(g_color_comment_row.get());
                        addl.text.append(out.c_str(), out.length());
                        addl.text.append_color("");
                    }
                    m_has_comment_row_text = !!width;
                }
                std::vector<tib::additional_display_line> addls;
                addls.emplace_back(std::move(addl));
                g_tib->set_additional_lines(addls);
            }
        }
    }
    else if (m_is_transient)
    {
        // A transient prompt never has a comment row, so it doesn't need the
        // placeholder row reserved for input hints.
        g_tib->clear_additional_lines();
    }

    // Update the display.

    const int32 old_input_height = get_input_height();
    const uint32 old_height = min<uint32>(_rl_screenheight, s_defer_erase_extra_lines + old_input_height);

    {
        dbg_ignore_scope(snapshot, "display_readline");
        g_tib->display();
    }

    // Erase lingering extra lines.  This handles when the number of lines
    // used by the prompt prefix shrinks (e.g. from 1 line to 0 lines).
    if (s_defer_erase_extra_lines)
    {
        assert(forced_display);
        const uint32 new_height = prompt_prefix_lines + get_input_height();
        if (old_height > new_height)
        {
            g_tib->move_to_end_of_display(true);
            clink_write("\n", 1);
#ifdef DEBUG
            const int32 dbgrow = dbg_get_env_int("DEBUG_ERASE_EXTRA_LINES");
            if (dbgrow)
            {
                dbg_printf_row(dbgrow, "old_height %u (%u), new_height %u (%u)", old_height, s_defer_erase_extra_lines, new_height, prompt_prefix_lines);
                if (dbgrow < 0)
                {
                    dbg_printf_row(dbgrow, "%s", prompt_prefix);
                }
                else
                {
                    // Note: this is printed through the display accumulator,
                    // so bugs in the erase loop below can potentially affect
                    // what row it ends up on.
                    str<16> tmp;
                    tmp.format("\x1b[s\x1b[%uH", dbgrow + 1);
                    clink_write(tmp.c_str(), tmp.length());
                    write_with_clear(prompt_prefix, strlen(prompt_prefix));
                    clink_write("\x1b[u", 3);
                }
            }
#endif
            const int32 delta = old_height - new_height;
            for (int32 lines = delta; lines--;)
            {
                clink_write(tib::term_erase_to_eol());
                if (lines)
                    clink_write("\n", 1);
            }
            // Go back up to the end of the display, where tib expects the
            // cursor to be after move_to_end_of_display().
            clink_write(tib::term_move_up(delta));
            g_tib->move_to_caret_position();
        }
        clear_suggestion_list = true;
        s_defer_erase_extra_lines = 0;
    }

    if (is_suggestion_list_active(false/*even_if_hidden*/))
    {
        // The suggestion list is drawn below the input, so it must be redrawn
        // when the input height changes.
        if (get_input_height() != old_input_height)
            clear_suggestion_list = true;
        update_suggestion_list_display(clear_suggestion_list);
    }

    coalesce.flush();
    coalesce.end();

    init_deduce_scroll_mode();
}

//------------------------------------------------------------------------------
void display_manager::set_history_expansions(history_expansion* list)
{
    if (!m_initialized)
        return;

    history_free_expansions(&m_histexpand);
    m_histexpand = list;
}

//------------------------------------------------------------------------------
void display_manager::force_comment_row(const char* text)
{
    if (!m_initialized)
        return;

    if (text && *text)
    {
        m_forced_comment_row = text;
        m_forced_comment_row_cursorpos = g_tib->get_caret();
        display();
    }
}

//------------------------------------------------------------------------------
// Counts the number of screen lines that text takes after it's displayed in a
// terminal that is width columns wide, and then the terminal is resized to be
// new_width columns wide.
//
// When the width changes, the terminal reflows the text.  Rows that wrapped
// are rejoined, and they keep their full width even if they end with spaces.
// But spaces at the end of a row that ends with a newline are discarded.
// This can be observed with "clink reflowtest".
//
// Note:  This only counts whole lines; i.e. caused by newline or wrapping.
int32 count_prompt_lines(const char* text, int32 width, int32 new_width)
{
    if (!text || !*text)
        return 0;

    assert(width > 0);
    assert(new_width > 0);

    int32 lines = 0;
    int32 wrapped = 0;  // Rows before the current row, in the same line.
    int32 cells = 0;    // Cells in the current row.
    int32 used = 0;     // Cells through the last non-space in the current row.

    ecma48_state state;
    ecma48_iter iter(text, state);
    while (const ecma48_code& code = iter.next())
    {
        switch (code.get_type())
        {
        case ecma48_code::type_chars:
            for (wcwidth_iter i(code.get_pointer(), code.get_length()); const uint32 c = i.next();)
            {
                const int32 w = i.character_wcwidth_onectrl();
                if (cells + w > width)
                {
                    wrapped++;
                    cells = 0;
                    used = 0;
                }
                cells += w;
                if (c != ' ')
                    used = max<int32>(used, cells);
            }
            break;

        case ecma48_code::type_c0:
            switch (code.get_code())
            {
            case ecma48_code::c0_lf:
                if (width == new_width)
                    lines += wrapped + 1;
                else
                    lines += max<int32>(1, (wrapped * width + used + new_width - 1) / new_width);
                wrapped = 0;
                cells = 0;
                used = 0;
                break;
            case ecma48_code::c0_cr:
                cells = 0;
                break;
            case ecma48_code::c0_ht:
                cells = min<int32>(cells + 8 - (cells & 7), width);
                break;
            case ecma48_code::c0_bs:
                if (cells > 0)
                    --cells;
                break;
            }
            break;
        }
    }

    // Text after the last newline only counts if it wrapped.
    return lines + wrapped;
}

//------------------------------------------------------------------------------
// Returns the number of rows from the top of the prompt to the cursor, after
// the terminal reflows what was previously displayed to the current terminal
// width.  If prefix_rows isn't null, it receives the number of those rows that
// belong to the prompt prefix.
int32 display_manager::measure(int32* prefix_rows)
{
    assert(m_initialized);

    // Measure the prompt prefix.  It ends with a line feed, so tib's origin
    // row is the row after it.
    int32 rows = measure_displayed_prefix();
    if (prefix_rows)
        *prefix_rows = rows;

    // Measure tib's display (the last line of the prompt, and the input rows)
    // from its origin row to the cursor.
    rows += g_tib->get_reflowed_cursor_row(int16(_rl_screenwidth));

    return rows;
}

//------------------------------------------------------------------------------
// Returns the number of rows the already-displayed prompt prefix takes on the
// screen, or 0 if it hasn't been displayed yet or has ended.  This uses what
// was displayed instead of g_prompt_prefix, because the prompt can be changed
// before this is called.
int32 display_manager::measure_displayed_prefix() const
{
    // After the prompt has ended, callers must not move the cursor up over it.
    if (!g_tib->is_displayed())
        return 0;
    return count_prompt_lines(m_prompt.prefix.c_str(), m_prompt.screen_width, _rl_screenwidth);
}

//------------------------------------------------------------------------------
// Refreshes the row counts from what's on the screen.  If nothing is displayed,
// then m_prompt already describes the reset state or the prompt that ended.
void display_manager::update_displayed_prompt()
{
    if (!g_tib->is_displayed())
        return;

    const tib::displayed_row_counts counts = g_tib->get_displayed_row_counts();
    m_prompt.prefix_rows = measure_displayed_prefix();
    m_prompt.input_offset = counts.top_border + counts.left_text;
    m_prompt.input_rows = counts.input + counts.phantom + counts.bottom_border;
    m_prompt.cursor_row = get_relative_cursor_row();
}

//------------------------------------------------------------------------------
const displayed_prompt& display_manager::get_displayed_prompt()
{
    update_displayed_prompt();
    return m_prompt;
}

//------------------------------------------------------------------------------
displayed_prompt display_manager::take_displayed_prompt()
{
    // This does nothing after end_prompt_lf(), which already updated m_prompt
    // and ended the display.
    update_displayed_prompt();
    return std::move(m_prompt);
}

//------------------------------------------------------------------------------
int32 display_manager::write_with_clear(const char* text, int32 length)
{
    const char* const orig_text = text;
    int32 remaining = length;
    int32 lines = 0;
    int32 wraps_immediately = -1;
    while (remaining > 0)
    {
        bool erase_in_line = true;
        uint32 erase_length = _rl_screenwidth;

        const char* eol = strpbrk(text, "\r\n");
        length = eol ? int(eol - text) : remaining;
        if (length > 0)
        {
            measure_columns mc(measure_columns::print);
            mc.measure(text, length, true/*is_prompt*/);
            if (eol)
                lines += mc.get_line_count() - 1;
            if (!mc.get_column() && mc.get_line_count() > 1)
                erase_in_line = false;
            else
                erase_length -= mc.get_column();
            if (eol && erase_in_line && has_erase_in_line(text, length))
                erase_in_line = false;
            clink_write(text, length);
            text += length;
            remaining -= length;

            // When the terminal wraps immediately, if a line in a multiline
            // prompt reaches the right edge of the terminal and is followed
            // by a CR or LF then the cursor ends on the wrong line.
            // Compensate by first moving the cursor up a line.
            if (eol && mc.has_autowrap_at_end())
            {
                if (wraps_immediately < 0)
                    wraps_immediately = tib::term_wraps_immediately();
                if (wraps_immediately)
                    clink_write(tib::term_move_up(1));
            }
        }

        if (eol)
        {
            ++lines;
            while (remaining > 0 && (*text == '\r' || *text == '\n'))
                ++text, --remaining;
            length = int(text - eol);
            if (erase_in_line)
                clink_write(tib::term_erase_to_eol());
            if (length > 0)
            {
                // Reset the color before the final newline, so that if the
                // terminal scrolls then the new row isn't filled with the
                // background color from the end of the text.
                if (remaining <= 0)
                    clink_write("\x1b[m", 3);

                clink_write(eol, length);

                // Make sure we are at column zero even after a newline,
                // regardless of the state of terminal output processing.
                if (remaining <= 0)
                {
                    const int32 total_length = int32(eol + length - orig_text);
                    if (total_length > 0 && orig_text[total_length - 1] == '\n')
                    {
                        if (total_length < 2 || orig_text[total_length - 2] != '\r')
                            clink_write("\r", 1);
                    }
                }
            }
        }
    }

    return lines;
}

//------------------------------------------------------------------------------
void display_manager::clear_comment_row()
{
    if (!m_initialized || clink_is_signaled())
        return;

    m_has_comment_row_text = false;
    m_forced_comment_row.clear();
    m_forced_comment_row_cursorpos = -1;

    // Redisplay through tib, because display() would reserve space for the
    // comment row again.
    if (g_tib->get_displayed_row_counts().additional_lines > 0)
    {
        g_tib->clear_additional_lines();
        g_tib->display();
    }
}



//------------------------------------------------------------------------------
extern "C" void clear_comment_row()
{
    s_display_manager.clear_comment_row();
}

//------------------------------------------------------------------------------
// The optional marker_text is printed immediately before the fresh prompt is
// displayed, with a newline added.
void forget_display(const char* marker_text)
{
    s_force_fresh_display_after_debugging = true;
    s_want_redisplay = true;
    if (marker_text)
    {
        dbg_ignore_scope(snapshot, "display_readline");
        s_marker_text_for_next_display = marker_text;
    }

    // Forget the old display now, so that nothing can move the cursor relative
    // to it and overwrite the output.  This doesn't move the cursor.  If the
    // prompt has been ended then the old display is already forgotten, and
    // begin_new_display() would wrongly mark the prompt as displayed again.
    if (s_display_manager.is_displayed())
    {
        s_defer_clear_lines = 0;
        s_defer_erase_extra_lines = 0;
        s_display_manager.begin_new_display();
    }
}

//------------------------------------------------------------------------------
// Moves the cursor to the top of the displayed prompt, and prepares for the
// next display to clear the lines that were displayed.
void defer_clear_lines(bool transient)
{
    // Measure first, because resetting forgets what is displayed.
    const int32 prompt_lines = s_display_manager.measure_displayed_prefix();
    const int32 input_height = get_input_height();

    // Move before resetting, otherwise the origin gets lost.
    g_tib->move_to_origin(true);
    if (transient)
        reset_display_readline();

    if (prompt_lines > 0)
        clink_write(tib::term_move_up(prompt_lines));

    if (transient)
    {
        s_defer_clear_lines = prompt_lines + input_height + 1;
        s_defer_erase_extra_lines = 0;
    }
    else
    {
        if (is_sparse_prompt_spacing())
            s_defer_clear_lines = max<uint32>(s_defer_clear_lines, 1);
        s_defer_erase_extra_lines = s_display_manager.is_displayed() ? prompt_lines : 0;
    }
}

//------------------------------------------------------------------------------
extern "C" void reset_display_readline(void)
{
    s_display_manager.begin_new_display();

    // Terminal shell integration.
    terminal_end_command();
}

//------------------------------------------------------------------------------
void move_to_caret_position(bool force_column)
{
    assert(g_tib);
    if (g_tib)
        g_tib->move_to_caret_position(force_column);
}

//------------------------------------------------------------------------------
extern "C" void move_to_end_of_display(int cr)
{
    assert(g_tib);
    if (!clink_is_signaled())
        flush_pending_terminal_resize();
    if (g_tib)
        g_tib->move_to_end_of_display(!!cr);
}

//------------------------------------------------------------------------------
const displayed_prompt& get_displayed_prompt()
{
    return s_display_manager.get_displayed_prompt();
}

//------------------------------------------------------------------------------
int32 get_input_height()
{
    assert(g_tib);
    return g_tib ? g_tib->get_extent().y : 0;
}

//------------------------------------------------------------------------------
void get_input_area_columns(input_area_columns& area)
{
    assert(g_tib);
    area.screen_cols = _rl_screenwidth;
    area.left = 0;
    area.width = area.screen_cols;
    area.left_border = 0;
    area.right_border = 0;
    if (g_tib)
    {
        const tib::coord max_size = g_tib->get_effective_max_size();
        if (max_size.x > 0)
        {
            const tib::owned_border_definition* border = g_tib->get_border();
            if (border)
            {
                area.left_border = border->get_left_column_width();
                area.right_border = border->get_right_column_width();
            }
            area.left = max<int32>(g_tib->get_origin().x, 1) - 1 + area.left_border;
            area.width = max_size.x;
        }
    }
}

//------------------------------------------------------------------------------
void get_inner_input_columns(int32& left, int32& width)
{
    input_area_columns area;
    get_input_area_columns(area);

    const int32 screen_cols = area.screen_cols;
    left = area.left;
    width = area.width;

    // Clamp left edge to a minimum indent of 2.
    if (left < 2)
    {
        width -= (2 - left);
        left = 2;
    }

    // Clamp right edge to screen width minus 2.
    if (left + width > screen_cols - 2)
        width = max<int32>(screen_cols - 2 - left, 0);
}

//------------------------------------------------------------------------------
int32 get_relative_cursor_row()
{
    assert(g_tib);
    return g_tib ? g_tib->get_relative_cursor().y : 0;
}

//------------------------------------------------------------------------------
int32 get_relative_cursor_column()
{
    assert(g_tib);
    return g_tib ? g_tib->get_relative_cursor().x : 0;
}

//------------------------------------------------------------------------------
void end_prompt(int32 crlf)
{
    allow_suggestion_list(0);
    clear_suggestion();
    clear_comment_row();

    if (crlf < 0)
    {
        end_task_manager();
        end_recognizer();
    }

    if (!is_display_readline_initialized())
        return;

    host_filter_transient_prompt(crlf);

    move_to_end_of_display(0);
    if (crlf != 0)
        s_display_manager.end_prompt_lf();
#ifdef TIB_TODO
    if (crlf > 0)
        _rl_last_c_pos = 0;
#endif

    // Must ensure display_manager gets reset, so it doesn't try to optimize
    // away printing the next prompt.  But rl.getpromptinfo() still needs to
    // report about the prompt that ended (e.g. in onendedit), so remember it.
    displayed_prompt ended = s_display_manager.take_displayed_prompt();
    reset_display_readline();
    s_display_manager.restore_displayed_prompt(std::move(ended));

    // Terminal shell integration.
    terminal_begin_command();

    // Block any further prompt display if this is final.
    if (crlf < 0)
        uninit_display_readline();
    s_displayed = false;
}

//------------------------------------------------------------------------------
void end_prompt_for_signal()
{
    displayed_prompt ended = s_display_manager.take_displayed_prompt();

    // The signal character was printed at the cursor.  If that's in the blank
    // row that's only for the caret, then the row isn't blank anymore.
    // Otherwise the next output can go in the blank row.
    const int32 blank_row = ended.input_offset + ended.input_rows - 1;
    if (g_tib->get_displayed_row_counts().phantom && ended.cursor_row < blank_row)
        --ended.input_rows;

    // Move below the input line, and erase everything after it.
    const int32 last_row = ended.input_offset + ended.input_rows - 1;
    if (last_row > ended.cursor_row)
    {
        str<16> s;
        s.format("\x1b[%dB", last_row - ended.cursor_row);
        clink_write(s.c_str(), s.length());
    }
    clink_write("\r\n", 2);
    clear_to_end_of_screen();

    // Nothing is displayed anymore, but rl.getpromptinfo() still needs to
    // report about the prompt that ended.
    ended.cursor_row = last_row;
    reset_display_readline();
    s_display_manager.restore_displayed_prompt(std::move(ended));
}

//------------------------------------------------------------------------------
extern "C" void rl_end_prompt(int32 crlf)
{
    end_prompt(crlf);
}

//------------------------------------------------------------------------------
extern "C" void _rl_refresh_line(void)
{
    refresh_input_line();
}

//------------------------------------------------------------------------------
void refresh_input_line()
{
    display_readline();
    g_tib->clear_auto_deactivate_mark();
}

//------------------------------------------------------------------------------
void fixup_prompt(str_moveable& prompt)
{
    bool need_fixup = false;
    const char* p = prompt.c_str();
    while (*p)
    {
        if (*p == RL_PROMPT_START_IGNORE || *p == RL_PROMPT_END_IGNORE)
        {
            need_fixup = true;
            break;
        }
        ++p;
    }

    if (need_fixup)
    {
        str_moveable fixup;
        fixup.concat(prompt.c_str(), int32(p - prompt.c_str()));
        while (*(++p))
        {
            if (*p != RL_PROMPT_START_IGNORE && *p != RL_PROMPT_END_IGNORE)
                fixup.concat(p, 1);
        }
        prompt = std::move(fixup);
    }
}

//------------------------------------------------------------------------------
void fixup_rprompt(str_moveable& rprompt)
{
    for (const char* p = rprompt.c_str(); *p; ++p)
    {
        if (*p == '\r' || *p == '\n')
        {
            rprompt.clear();
            return;
        }
    }

    fixup_prompt(rprompt);
}

//------------------------------------------------------------------------------
void refresh_terminal_size()
{
    assert(term_active());
    if (!term_active())
        return;

    const int32 width = term_get_columns();
    const int32 height = term_get_rows();

    if (_rl_screenheight != height || _rl_screenwidth != width)
    {
        // Readline would ask the console for the size, but the active terminal
        // might not be the console (e.g. in tests).
        rl_set_screen_size(height, width);
        // Like _rl_get_screen_size(), update %LINES% and %COLUMNS%.
        sh_set_lines_and_columns(height, width);
        if (g_debug_log_terminal.get())
            LOG("terminal size %u x %u", _rl_screenwidth, _rl_screenheight);
    }
}

//------------------------------------------------------------------------------
void clear_to_end_of_screen_on_next_display()
{
    s_display_manager.clear_to_end_of_screen_on_next_display();
}

//------------------------------------------------------------------------------
extern "C" void init_display_readline(void)
{
    s_display_manager.initialize();
}

//------------------------------------------------------------------------------
extern "C" void uninit_display_readline(void)
{
    s_display_manager.uninitialize();
}

//------------------------------------------------------------------------------
extern "C" int32 is_display_readline_initialized(void)
{
    return s_display_manager.is_initialized();
}

//------------------------------------------------------------------------------
extern "C" int32 is_display_readline_displayed(void)
{
    return s_display_manager.is_displayed();
}

//------------------------------------------------------------------------------
#ifdef DEBUG
void ignore_column_in_uninit_display_readline()
{
    s_display_manager.ignore_column_on_uninit();
}

dbg_resize_record g_dbg_resize_records[c_dbg_resize_records];
volatile long g_dbg_resize_count = 0;
void (*g_dbg_resize_hook)(dbg_resize_record& record) = nullptr;
#endif

//------------------------------------------------------------------------------
void display_readline()
{
    s_display_manager.display();
    s_want_redisplay = false;
}

//------------------------------------------------------------------------------
void want_redisplay_readline()
{
    s_want_redisplay = true;
    g_tib->invalidate();
}

//------------------------------------------------------------------------------
void maybe_redisplay_readline()
{
    if (s_want_redisplay)
    {
        display_readline();
        assert(!s_want_redisplay);
    }
}

//------------------------------------------------------------------------------
void force_redisplay_readline()
{
    s_force_redisplay = true;
    s_want_redisplay = true;
    g_tib->force_redisplay();
}

//------------------------------------------------------------------------------
extern "C" int rl_reset_line_state(void)
{
    force_redisplay_readline();
    return 0;
}


//------------------------------------------------------------------------------
extern "C" int rl_forced_update_display(void)
{
    force_redisplay_readline();
    display_readline();
    return 0;
}

//------------------------------------------------------------------------------
void set_history_expansions(history_expansion* list)
{
    s_display_manager.set_history_expansions(list);
}

//------------------------------------------------------------------------------
void force_comment_row(const char* text)
{
    s_display_manager.force_comment_row(text);
}

//------------------------------------------------------------------------------
void resize_readline_display(const char* prompt, const line_buffer& buffer, const char* _prompt, const char* _rprompt)
{
    assert(term_active());

    if (!s_display_manager.is_initialized())
        return;

    // Clink tries to put the cursor on the original top row, compensating for
    // terminal wrapping behavior, and redisplay the prompt and input buffer.
    //
    // DISCLAIMER:  Windows captures various details about output it received
    // in order to improve its line wrapping behavior.  Those supplemental
    // details are not available outside of conhost itself, so there's no
    // reliable way for Clink to predict the actual exact wrapping that will
    // occur.  However, based on extensive empirical testing, it seems that
    // the rules are fairly simple and hinge on whether \n was printed on the
    // line.  Clink is careful about when/whether \n gets printed, and waits
    // until a certain threshold of idle (no more resizes) before responding
    // to a resize.  This strategy enables Clink to predict line lengths very
    // accurately and dodge asynchronous race conditions, resulting in near
    // perfect response to terminal resize.

// TODO-TIB: update tib.
    // Update Readline's perception of the terminal dimensions.
    COORD cursor;
    const bool has_cursor = term_get_cursor_pos(cursor.X, cursor.Y);
    refresh_terminal_size();

    // Measure what was previously displayed.
#ifdef DEBUG
    const int16 dbg_old_width = g_tib->get_term_size().x;
#endif
    int32 prefix_rows = 0;
    int32 cursor_line = s_display_manager.measure(&prefix_rows);
#ifdef DEBUG
    const int32 dbg_measured = cursor_line;
#endif

    // WORKAROUND FOR OS ISSUE:  If the buffer ends with one trailing space and
    // the cursor is at the end of the input line, then the OS can wrap the line
    // strangely and end up inserting an extra blank line between the cursor and
    // the preceding text.  Test for a blank line above the cursor, and
    // increment cursor_line to compensate.
    if (has_cursor && cursor_line > 0 && cursor.X == 1)
    {
        const uint32 cur = buffer.get_cursor();
        const uint32 len = buffer.get_length();
        const char* buffer_ptr = buffer.get_buffer();
        if (len > 0 &&
            cur == len &&
            buffer_ptr[len - 1] == ' ' &&
            (len == 1 || buffer_ptr[len - 2] != ' '))
        {
            ++cursor_line;
        }
    }

#ifdef DEBUG
    {
        dbg_resize_record& r = g_dbg_resize_records[g_dbg_resize_count % c_dbg_resize_records];
        r.old_width = dbg_old_width;
        r.new_width = int16(_rl_screenwidth);
        r.cursor_x = has_cursor ? cursor.X : -1;
        r.cursor_y = has_cursor ? cursor.Y : -1;
        r.prefix_rows = prefix_rows;
        r.tib_rows = dbg_measured - prefix_rows;
        r.cursor_line = cursor_line;
        r.trailing_space = (cursor_line != dbg_measured);
        r.actual_top = -1;
        r.window_top = -1;
        if (g_dbg_resize_hook)
            g_dbg_resize_hook(r);
        InterlockedIncrement(&g_dbg_resize_count);
    }
#endif

    // Coalesce these into a single WriteConsoleW call to help minimize
    // collision with async terminal resize.
    {
        const bool need_newline = !is_first_column();

        tib::display_accumulator coalesce;

        // Move cursor to where the top line should be.  If nothing is
        // displayed, then skip moving the cursor.
        if (g_tib->is_displayed())
        {
            if (cursor_line > 0)
                clink_write(tib::term_move_up(cursor_line));
            clink_write("\r", 1);
        }
        else
        {
            if (need_newline)
                clink_write("\n", 1);
        }

        // Clear to end of screen.
        clear_to_end_of_screen();
    }

    // The cursor was moved without tib, so reset tib's tracking of the cursor
    // and of what it displayed.  The prompt prefix is redisplayed from here,
    // and tib's origin becomes the row after it.
    g_tib->set_origin(1);
    g_tib->begin_new_display();

    // Refresh the display.
    g_prompt_redisplay++;
    force_redisplay_readline();
    display_readline();
}

//------------------------------------------------------------------------------
SHORT calc_max_y_scroll_pos(SHORT y)
{
    // The input height includes the input hint row, if any.  The suggestion
    // list is drawn below the input.
    const int32 rows_below_cursor = get_input_height() - 1 - g_tib->get_relative_cursor().y;
    return y + rows_below_cursor + get_suggestion_list_height();
}

//------------------------------------------------------------------------------
void clink_set_border(const tib::border_definition* b, bool transient)
{
    s_apply_border_definition[transient] = true;
    if (!b)
        s_border_definition[transient] = nullptr;
    else
        s_border_definition[transient] = std::make_unique<tib::owned_border_definition>(*b);

    if (g_tib && s_transient_prompt_context == transient)
        g_tib->set_border(s_border_definition[transient].get());
}

//------------------------------------------------------------------------------
const tib::border_definition* clink_get_border(bool transient)
{
    return s_border_definition[transient].get();
}

//------------------------------------------------------------------------------
// Iterates over SGR parameters.  Extended colors (38, 48, 58) are returned as
// one item that includes their arguments.
class sgr_param_iter
{
public:
                    sgr_param_iter(const char* params, size_t len) : m_next(params), m_end(params + len) {}
    bool            next();
    const char*     get_pointer() const { return m_ptr; }
    uint32          get_length() const { return m_len; }
    int32           get_code() const { return m_code; }         // An empty field is 0.
    bool            is_complete() const { return m_complete; }  // False if arguments are missing or invalid.
private:
    int32           next_field(); // Returns -1 if the field isn't a number.
    const char*     m_next;
    const char*     m_end;
    const char*     m_ptr = nullptr;
    uint32          m_len = 0;
    int32           m_code = 0;
    bool            m_complete = true;
    bool            m_more = true;
};

//------------------------------------------------------------------------------
int32 sgr_param_iter::next_field()
{
    int32 value = 0;
    for (; m_next < m_end && *m_next != ';'; ++m_next)
    {
        if (value >= 0 && *m_next >= '0' && *m_next <= '9')
            value = min<int32>(value * 10 + (*m_next - '0'), 9999);
        else
            value = -1;
    }
    m_more = (m_next < m_end);
    return value;
}

//------------------------------------------------------------------------------
bool sgr_param_iter::next()
{
    if (!m_more)
        return false;

    if (m_ptr)
        ++m_next; // Skip the separator.

    m_ptr = m_next;
    m_code = next_field();
    m_complete = (m_code >= 0);

    if (m_code == 38 || m_code == 48 || m_code == 58)
    {
        m_complete = false;
        if (m_more)
        {
            ++m_next;
            const int32 type = next_field();
            int32 num_args = (type == 5) ? 1 : (type == 2) ? 3 : 0;
            m_complete = (num_args > 0);
            while (num_args-- > 0)
            {
                if (!m_more)
                {
                    m_complete = false;
                    break;
                }
                ++m_next;
                const int32 arg = next_field();
                if (arg < 0 || arg > 255)
                    m_complete = false;
            }
        }
    }

    m_len = uint32(m_next - m_ptr);
    return true;
}

//------------------------------------------------------------------------------
bool normalize_sgr_background(const char* sgr, str_base& out)
{
    out.clear();
    if (!sgr)
        return false;

    size_t len = strlen(sgr);
    if (len >= 3 && sgr[0] == '\x1b' && sgr[1] == '[' && sgr[len - 1] == 'm')
    {
        sgr += 2;
        len -= 3;
    }

    sgr_param_iter iter(sgr, len);
    while (iter.next())
    {
        const int32 code = iter.get_code();
        if (code == 0 || code == 49)
            out.clear();
        else if (iter.is_complete() &&
                 ((code >= 40 && code <= 48) || (code >= 100 && code <= 107)))
        {
            out.clear();
            out.concat(iter.get_pointer(), iter.get_length());
        }
    }
    return !out.empty();
}

//------------------------------------------------------------------------------
// When complete is true, the parameters are a complete color definition, so
// not specifying a background color means the default background color.
static void append_override_sgr_params(const char* params, size_t len, const char* bg, bool complete, str_base& out)
{
    bool first = true;
    sgr_param_iter iter(params, len);
    while (iter.next())
    {
        const int32 code = iter.get_code();
        if (!first)
            out << ";";
        else if (complete && code != 0)
            out << bg << ";";
        first = false;

        if (code == 0)
            out << "0;" << bg;
        else if (code == 49)
            out << bg;
        else
            out.concat(iter.get_pointer(), iter.get_length());
    }
}

//------------------------------------------------------------------------------
static void append_override_text(const char* text, const char* bg, bool complete, str_base& out)
{
    tib::ecma48_cell_iter iter(text);
    while (iter.next())
    {
        if (iter.kind() == tib::ecma48_kind::sgr)
        {
            // Skip the 2 byte introducer and the final byte.
            assert(iter.length() >= 3);
            out << "\x1b[";
            append_override_sgr_params(iter.pointer() + 2, iter.length() - 3, bg, complete, out);
            out << "m";
            complete = false; // Subsequent codes modify the first one.
        }
        else
        {
            out.concat(iter.pointer(), iter.length());
        }
    }
}

//------------------------------------------------------------------------------
void override_sgr_background(const char* sgr, const char* bg, str_base& out)
{
    out.clear();
    if (sgr[0] == '\x1b')
        append_override_text(sgr, bg, true/*complete*/, out);
    else
        append_override_sgr_params(sgr, strlen(sgr), bg, true/*complete*/, out);
}

//------------------------------------------------------------------------------
void override_text_background(const char* text, const char* bg, str_base& out)
{
    out.clear();
    out << "\x1b[0;" << bg << "m";
    append_override_text(text, bg, false/*complete*/, out);
}
