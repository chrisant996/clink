// Copyright (c) 2020 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "line_buffer.h"
#include "line_state.h"
#include "word_collector.h"
#include "popup.h"
#include "editor_module.h"
#include "rl_commands.h"
#include "rl_vi_mode.h"
#include "doskey.h"
#include "textlist_impl.h"
#include "suggestionlist_impl.h"
#include "history_db.h"
#include "history_list.h"
#include "ellipsify.h"
#include "host_callbacks.h"
#include "display_readline.h"
#include "recognizer.h"
#include "wakeup_chars.h"
#include "clink_ctrlevent.h"
#include "clink_signal.h"
#include "rl_integration.h"
#include "line_editor_integration.h"
#include "char_reader.h"
#include "suggestions.h"
#include "line_queue.h"

#include <core/base.h>
#include <core/log.h>
#include <core/path.h>
#include <core/settings.h>
#include <core/str_compare.h>
#include <core/debugheap.h>
#include <terminal/wcwidth.h>
#include <terminal/scroll.h>
#include <terminal/screen_buffer.h>
#include <terminal/terminal.h>
#include <terminal/terminal_out.h>
#include <terminal/terminal_helpers.h>
#include <terminal/terminal_host.h>
#include <terminal/key_dispatcher.h>
#include <terminal/ecma48_iter.h>

extern "C" {
#include <readline/history.h>
#include <readline/readline.h>
#include <readline/rldefs.h>
#include <readline/rlprivate.h>
extern int32 find_streqn (const char *a, const char *b, int32 n);
}

#include <tib.h>

#include <functional>

#ifdef DEBUG
#include <core/assert_improved.h>
#endif
#include <core/callstack.h>
#include <core/linear_allocator.h>

#include <list>
#include <unordered_set>
#include <unordered_map>
#include <signal.h>

#include "../../../clink/app/src/version.h" // Ugh.

#define CSI(x) "\x1b[" #x

extern "C" const int32 c_clink_version = CLINK_VERSION_ENCODED;

extern bool is_test_harness();



//------------------------------------------------------------------------------
// Internal ConHost system menu command IDs.
#define ID_CONSOLE_COPY         0xFFF0
#define ID_CONSOLE_PASTE        0xFFF1
#define ID_CONSOLE_MARK         0xFFF2
#define ID_CONSOLE_SCROLL       0xFFF3
#define ID_CONSOLE_FIND         0xFFF4
#define ID_CONSOLE_SELECTALL    0xFFF5
#define ID_CONSOLE_EDIT         0xFFF6
#define ID_CONSOLE_CONTROL      0xFFF7
#define ID_CONSOLE_DEFAULTS     0xFFF8



//------------------------------------------------------------------------------
enum { paste_crlf_delete, paste_crlf_space, paste_crlf_ampersand, paste_crlf_crlf };
static setting_enum g_paste_crlf(
    "clink.paste_crlf",
    "Strips CR and LF chars on paste",
    "Setting this to 'space' makes Clink strip CR and LF characters from text\n"
    "pasted into the current line.  Set this to 'delete' to strip all newline\n"
    "characters to replace them with a space.  Set this to 'ampersand' to replace\n"
    "all newline characters with an ampersand.  Or set this to 'crlf' to paste all\n"
    "newline characters as-is (executing commands that end with newline).",
    "delete,space,ampersand,crlf",
    paste_crlf_crlf);

extern setting_bool g_adjust_cursor_style;
extern setting_bool g_match_wild;
extern setting_bool g_fuzzy_accent;



//------------------------------------------------------------------------------
extern line_buffer* g_rl_buffer;
extern word_collector* g_word_collector;

//------------------------------------------------------------------------------
bool expand_history(const char* in, str_base& out)
{
    return history_db::expand(in, out) >= history_db::expand_result::expand_ok;
}

//------------------------------------------------------------------------------
static void strip_crlf(char* line, std::list<str_moveable>& overflow, int32 setting, bool* _done)
{
    bool has_overflow = false;
    int32 prev_was_crlf = 0;
    char* write = line;
    const char* read = line;
    bool done = false;
    while (*read)
    {
        char c = *read;
        if (c != '\n' && c != '\r')
        {
            prev_was_crlf = 0;
            *write = c;
            ++write;
        }
        else if (!prev_was_crlf)
        {
            switch (setting)
            {
            default:
                assert(false);
                // fall through
            case paste_crlf_delete:
                break;
            case paste_crlf_space:
                prev_was_crlf = 1;
                *write = ' ';
                ++write;
                break;
            case paste_crlf_ampersand:
                prev_was_crlf = 1;
                *write = '&';
                ++write;
                break;
            case paste_crlf_crlf:
                has_overflow = true;
                if (c == '\n')
                {
                    *write = '\n';
                    ++write;
                }
                break;
            }
        }

        ++read;
    }

    *write = '\0';

    if (has_overflow)
    {
        bool first = true;
        char* start = line;
        while (*start)
        {
            char* end = start;
            while (*end)
            {
                char c = *end;
                ++end;
                if (c == '\n')
                {
                    done = true;
                    if (first)
                        *(end - 1) = '\0';
                    break;
                }
            }

            if (first)
            {
                first = false;
            }
            else
            {
                uint32 len = (uint32)(end - start);
                overflow.emplace_back();
                str_moveable& back = overflow.back();
                back.reserve(len);
                back.concat(start, len);
            }

            start = end;
        }
    }

    if (_done)
        *_done = done;
}

//------------------------------------------------------------------------------
static void get_word_bounds(const line_buffer& buffer, int32* left, int32* right)
{
    const char* str = buffer.get_buffer();
    uint32 cursor = buffer.get_cursor();

    // Determine the word delimiter depending on whether the word's quoted.
    int32 delim = 0;
    for (uint32 i = 0; i < cursor; ++i)
    {
        char c = str[i];
        delim += (c == '\"');
    }

    // Search outwards from the cursor for the delimiter.
    delim = (delim & 1) ? '\"' : ' ';
    *left = 0;
    for (int32 i = cursor - 1; i >= 0; --i)
    {
        char c = str[i];
        if (c == delim)
        {
            *left = i + 1;
            break;
        }
    }

    const char* post = strchr(str + cursor, delim);
    if (post != nullptr)
        *right = int32(post - str);
    else
        *right = int32(strlen(str));
}

//------------------------------------------------------------------------------
bool toggle_slashes_in_rl_buffer(int32 offset, int32 length)
{
    str<1024> word;
    word.concat(g_rl_buffer->get_buffer() + offset, length);

    int32 sep = 0;
    for (uint32 i = 0; i < word.length(); ++i)
    {
        if (path::is_separator(word[i]))
        {
            const int32 was = sep;
            sep = word[i];
            // If all separators are the same, then toggle to the other kind.
            // If mixed separators exist, normalize all to the first kind.
            if (was && was != sep)
                break;
        }
    }

    switch (sep)
    {
    case '/':   sep = '\\'; break;
    case '\\':  sep = '/'; break;
    default:    return false;
    }

    path::normalise_separators(word, sep);

    g_rl_buffer->begin_undo_group();
    g_rl_buffer->remove(offset, offset + length);
    g_rl_buffer->set_cursor(offset);
    g_rl_buffer->insert(word.c_str());
    g_rl_buffer->end_undo_group();
    return true;
}

//------------------------------------------------------------------------------
static void enqueue_lines(std::list<str_moveable>& lines)
{
    auto* const queue = line_queue::get();
    assert(queue);
    if (queue)
    {
        for (const auto& line : lines)
            queue->enqueue_back(line.c_str());
    }
}



//------------------------------------------------------------------------------
extern "C" extern int rl_complete_point;
static int32 do_rl_command(rl_command_func_t* func, int32 invoking_key)
{
    rl_sync_with_clink sync;
    func(g_tib->get_numeric_argument(), invoking_key);
    return 0;
}
static char* copystring(const char* s, size_t len=tib::c_auto_length)
{
    if (!s)
        return nullptr;
    len = tib::resolve_auto_length(len, s);
    char* copy = (char*)malloc(len + 1);
    memcpy(copy, s, len);
    copy[len] = 0;
    return copy;
}
extern "C" char* rl_complete_copy_text(int start, int end)
{
    assert(start <= end);
    return copystring(g_tib->get_text().c_str() + start, end - start);
}
extern "C" int rl_set_complete_point(int point)
{
    g_tib->set_caret(point);
    rl_complete_point = g_tib->get_caret();
    return rl_complete_point;
}
extern "C" int rl_set_complete_mark(int mark)
{
    g_tib->set_mark(mark);
    return g_tib->get_mark();
}
extern "C" void rl_complete_begin_undo_group(void)
{
    g_tib->begin_undo_group();
}
extern "C" void rl_complete_end_undo_group(void)
{
    g_tib->end_undo_group();
}
extern "C" void rl_complete_insert_text(const char *text)
{
    g_tib->insert_text(text);

    rl_sync_with_clink::sync();
}
extern "C" void rl_complete_delete_text(int start, int end)
{
    assert(start <= end);

    g_tib->remove_text(start, end);

    rl_sync_with_clink::sync();
}
extern "C" void rl_complete_replace_text(const char *text, int start, int end)
{
    g_tib->begin_undo_group();
    if (start <= end)
        g_tib->remove_text(start, end + 1);
    g_tib->insert_text(text);
    g_tib->end_undo_group();

    rl_sync_with_clink::sync();
}



//------------------------------------------------------------------------------
static bool do_add_history(const char* line, bool apply_dupe_mode)
{
    // NOTE:  This intentionally does not send the "onhistory" Lua event.
    // Since this command explicitly manipulates the history it's reasonable
    // for it to override scripts.

    history_database* h = history_database::get();
    return h && h->add(line, apply_dupe_mode);
}

//------------------------------------------------------------------------------
bool do_remove_history(int32 history_index)
{
    history_database* h = history_database::get();
    if (!h || !h->remove(history_index))
        return false;

    extern bool remove_suggestion_list_history_index(int32 rl_history_index);
    remove_suggestion_list_history_index(history_index);
    return true;
}



//------------------------------------------------------------------------------
class history_infos
{
public:
                    history_infos() = default;
                    ~history_infos();
    bool            make(const char* prefix=nullptr, int32 search_len=0, int32 orig_pos=-1);
    popup_results   activate_history_text_list(bool win_history);
private:
    const char**    m_history = nullptr;
    entry_info*     m_infos = nullptr;
    int32           m_total = 0;
    int32           m_current = -1;
    bool            m_in_history_entry = false;
};

//------------------------------------------------------------------------------
history_infos::~history_infos()
{
    free(m_history);
    free(m_infos);
}

//------------------------------------------------------------------------------
bool history_infos::make(const char* prefix, int32 search_len, int32 orig_pos)
{
    history_list* list = history_list::get();
    if (!list || !list->length())
        return false;
    const auto history_length = list->length();

    m_in_history_entry = (list->get_index() < history_length);

    m_history = (const char**)malloc(sizeof(*m_history) * history_length);
    m_infos = (entry_info*)malloc(sizeof(*m_infos) * history_length);
    m_current = -1;

    // Copy the history list (just a shallow copy of the line pointers, which
    // remain valid while the popup is active, since nothing is edited).
    m_total = 0;
    for (int32 i = 0; i < history_length; i++)
    {
        const char* line = list->get_line(i, history_text::navigation);
        if (prefix && search_len > 0 && !find_streqn(prefix, line, search_len))
            continue;
        m_history[m_total] = line;
        m_infos[m_total].index = i;
        m_infos[m_total].marked = list->is_modified(i);
        if (i == orig_pos)
            m_current = m_total;
        ++m_total;
    }

    if (m_current < 0 && orig_pos < 0)
        m_current = list->get_index();
    if (m_current < 0 || m_current > m_total - 1)
        m_current = m_total - 1;

    return m_total > 0;
}

//------------------------------------------------------------------------------
popup_results history_infos::activate_history_text_list(bool win_history)
{
    if (m_total <= 0)
        return popup_results();

    popup_results results = ::activate_history_text_list(const_cast<const char**>(m_history), m_total, m_current, m_infos, win_history);

    switch (results.m_result)
    {
    case popup_result::cancel:
        if (results.m_reset_history_index)
        {
            if (m_in_history_entry)
                history_list::get()->navigate_to_empty_new_line();
            results.m_reset_history_index = false;
        }
        break;
    case popup_result::error:
        break;
    case popup_result::select:
    case popup_result::use:
        results.m_index = m_infos[results.m_index].index;
        break;
    }

    return results;
}



//------------------------------------------------------------------------------
static bool s_reading_named_command = false;
bool is_reading_named_command() { return s_reading_named_command; }

//------------------------------------------------------------------------------
static int32_t readstr_complete(tib::editor_context& ctx, int32_t key, const char*, const tib::resolved_binding*) noexcept
{
// TODO: need a way to let the user override TAB during parameter requests.
    auto resolved = g_tib->lookup_keyseq(tib::root_bindings, "\t", 1);
    const char* command = "complete";

    if (resolved.outcome == tib::dispatch_outcome::match &&
        (resolved.is_func_name("complete") ||
         resolved.is_func_name("menu-complete") ||
         resolved.is_func_name("menu-complete-backward") ||
         resolved.is_func_name("old-menu-complete") ||
         resolved.is_func_name("old-menu-complete-backward") ||
         resolved.is_func_name("clink-select-complete")))
        command = resolved.binding_target.get_text();

    const auto func = ctx.find_available_command(command);
    if (func)
    {
        const auto resolved = make_named_command_binding(command);
        const auto ret = func(ctx, key, command, &resolved);
        override_last_command(command, func);
        return ret;
    }

    tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
static int32_t readstr_ding_cancel(tib::editor_context& ctx, int32_t key, const char*, const tib::resolved_binding*) noexcept
{
    ctx.cancel_read_parameter();
    tib::ding();
    return 0;
}



//------------------------------------------------------------------------------
int32_t clink_accept_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.set_mark_active(false);

    if (_rl_history_preserve_point)
    {
        const tib::textpos_t caret = ctx.get_caret();
        _rl_history_saved_point = (caret == ctx.get_length()) ? -1 : int32(caret);
    }

    ctx.set_done();

    vi_on_accept_line(ctx);

    end_prompt(-1/*crlf*/);
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_reload(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return force_reload_scripts();
}

//------------------------------------------------------------------------------
int32_t clink_reset_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    g_rl_buffer->reset();
    clear_suggestion();

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_exit(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    clink_reset_line(ctx, 0, nullptr, nullptr);
    ctx.insert_text("exit 0");
    clink_accept_line(ctx, 0, nullptr, nullptr);

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_ctrl_c(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (ctx.has_selection())
    {
        tib::copy(ctx, key, nullptr, nullptr);
        ctx.clear_selection();
        return 0;
    }

    // Stop recording a keyboard macro, and save it.  Discard this key
    // sequence from the macro first, so that playing the macro doesn't raise
    // a signal.
    if (auto recorder = resolved ? resolved->get_macro_recorder_if_recording() : nullptr)
    {
        recorder->discard_last_recorded_keyseq();
        recorder->end_kbd_macro();
    }

    clink_set_signaled(SIGINT);

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_paste(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    str<1024> utf8;
    if (!os::get_clipboard_text(utf8))
        return 0;

    dbg_ignore_scope(snapshot, "clink_paste");

    bool done = false;
    std::list<str_moveable> overflow;
    strip_crlf(utf8.data(), overflow, g_paste_crlf.get(), &done);
    strip_wakeup_chars(utf8);

    ctx.begin_undo_group();
    ctx.set_mark(ctx.get_sel_begin());
    ctx.insert_text(utf8.c_str());
    ctx.end_undo_group();

    enqueue_lines(overflow);
    if (done)
    {
        display_readline();
        clink_accept_line(ctx, '\r', nullptr, nullptr);
    }

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_copy_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    os::set_clipboard_text(g_rl_buffer->get_buffer(), g_rl_buffer->get_length());

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_copy_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (ctx.get_numeric_argument() < 0 || !g_rl_buffer)
    {
Nope:
        tib::ding();
        return 0;
    }

    words words;
    collect_words(*g_rl_buffer, words, collect_words_mode::whole_command);
    if (words.empty())
        goto Nope;

    if (!ctx.has_numeric_argument())
    {
        uint32 line_cursor = g_rl_buffer->get_cursor();
        for (auto const& word : words)
        {
            if (line_cursor >= word.offset &&
                line_cursor <= word.offset + word.length)
            {
                os::set_clipboard_text(g_rl_buffer->get_buffer() + word.offset, word.length);
                return 0;
            }
        }
    }
    else
    {
        auto count = ctx.get_numeric_argument();
        for (auto const& word : words)
        {
            if (count-- == 0)
            {
                os::set_clipboard_text(g_rl_buffer->get_buffer() + word.offset, word.length);
                return 0;
            }
        }
    }

    goto Nope;
}

//------------------------------------------------------------------------------
int32_t clink_copy_cwd(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    str<> cwd;
    if (os::get_current_dir(cwd))
    {
        cwd << PATH_SEP;
        path::normalise(cwd);
    }
    os::set_clipboard_text(cwd.c_str(), cwd.length());
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_expand_env_var(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // Extract the word under the cursor.
    int32 word_left, word_right;
    get_word_bounds(*g_rl_buffer, &word_left, &word_right);

    str<1024> in;
    in.concat(g_rl_buffer->get_buffer() + word_left, word_right - word_left);

    str<> out;
    os::expand_env(in.c_str(), in.length(), out);

    // Update the input line with the resulting expansion.
    g_rl_buffer->begin_undo_group();
    g_rl_buffer->remove(word_left, word_right);
    g_rl_buffer->set_cursor(word_left);
    g_rl_buffer->insert(out.c_str());
    g_rl_buffer->end_undo_group();

    return 0;
}

//------------------------------------------------------------------------------
enum { el_alias = 1, el_envvar = 2, el_history = 4 };
static int32 do_expand_line(int32 flags)
{
    bool expanded = false;
    str<> in;
    str<> out;
    int32 point = g_rl_buffer->get_cursor();

    in = g_rl_buffer->get_buffer();

    if (flags & el_history)
    {
        if (expand_history(in.c_str(), out))
        {
            in = out.c_str();
            point = -1;
            expanded = true;
        }
    }

    if (flags & el_alias)
    {
        doskey_alias alias;
        doskey doskey("cmd.exe");
        doskey.resolve(in.c_str(), alias, point < 0 ? nullptr : &point);
        if (alias)
        {
            alias.next(out);
            in = out.c_str();
            expanded = true;
        }
    }

    if (flags & el_envvar)
    {
        if (os::expand_env(in.c_str(), in.length(), out, point < 0 ? nullptr : &point))
        {
            in = out.c_str();
            expanded = true;
        }
    }

    if (!expanded)
    {
        tib::ding();
        return 0;
    }

    g_rl_buffer->begin_undo_group();
    g_rl_buffer->remove(0, ~0);
    if (!out.empty())
        g_rl_buffer->insert(out.c_str());
    g_rl_buffer->set_cursor(point);
    g_rl_buffer->end_undo_group();

    return 0;
}

//------------------------------------------------------------------------------
// Expands a doskey alias (but only the first line, if $T is present).
int32_t clink_expand_doskey_alias(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_expand_line(el_alias);
}

//------------------------------------------------------------------------------
// Performs history expansion.
int32_t clink_expand_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_expand_line(el_history);
}

//------------------------------------------------------------------------------
// Performs history and doskey alias expansion.
int32_t clink_expand_history_and_alias(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_expand_line(el_history|el_alias);
}

//------------------------------------------------------------------------------
// Performs history, doskey alias, and environment variable expansion.
int32_t clink_expand_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_expand_line(el_history|el_alias|el_envvar);
}

//------------------------------------------------------------------------------
int32_t clink_up_directory(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    g_rl_buffer->begin_undo_group();
    g_rl_buffer->remove(0, ~0u);
    g_rl_buffer->insert(" cd ..");
    g_rl_buffer->end_undo_group();
    clink_accept_line(ctx, key, nullptr, nullptr);

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_insert_dot_dot(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    str<> str;

    if (uint32 cursor = g_rl_buffer->get_cursor())
    {
        char last_char = g_rl_buffer->get_buffer()[cursor - 1];
        if (last_char != ' ' && !path::is_separator(last_char))
            str << PATH_SEP;
    }

    str << ".." << PATH_SEP;

    g_rl_buffer->insert(str.c_str());

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_shift_space(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return tib::self_insert(ctx, ' ', nullptr, nullptr);
}

//------------------------------------------------------------------------------
int32_t clink_magic_suggest_space(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    insert_suggestion(suggestion_action::insert_next_full_word);
    g_rl_buffer->insert(" ");
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_toggle_slashes(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (ctx.get_numeric_argument() < 0 || !g_rl_buffer)
    {
Nope:
        tib::ding();
        return 0;
    }

    words words;
    collect_words(*g_rl_buffer, words, collect_words_mode::whole_command);
    if (words.empty())
        goto Nope;

    if (!ctx.has_numeric_argument())
    {
        uint32 line_cursor = g_rl_buffer->get_cursor();
        for (auto const& word : words)
        {
            if (line_cursor >= word.offset &&
                line_cursor <= word.offset + word.length)
            {
                if (!toggle_slashes_in_rl_buffer(word.offset, word.length))
                    break;
                return 0;
            }
        }
    }
    else
    {
        auto count = ctx.get_numeric_argument();
        for (auto const& word : words)
        {
            if (count-- == 0)
            {
                if (!toggle_slashes_in_rl_buffer(word.offset, word.length))
                    break;
                return 0;
            }
        }
    }

    goto Nope;
}



//------------------------------------------------------------------------------
int32_t clink_scroll_line_up(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ScrollConsoleRelative(GetStdHandle(STD_OUTPUT_HANDLE), -1, SCR_BYLINE);
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_scroll_line_down(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ScrollConsoleRelative(GetStdHandle(STD_OUTPUT_HANDLE), 1, SCR_BYLINE);
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_scroll_page_up(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ScrollConsoleRelative(GetStdHandle(STD_OUTPUT_HANDLE), -1, SCR_BYPAGE);
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_scroll_page_down(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ScrollConsoleRelative(GetStdHandle(STD_OUTPUT_HANDLE), 1, SCR_BYPAGE);
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_scroll_top(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ScrollConsoleRelative(GetStdHandle(STD_OUTPUT_HANDLE), -1, SCR_TOEND);
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_scroll_bottom(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ScrollConsoleRelative(GetStdHandle(STD_OUTPUT_HANDLE), 1, SCR_TOEND);
    return 0;
}



//------------------------------------------------------------------------------
int32_t clink_find_conhost(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    HWND hwndConsole = GetConsoleWindow();
    if (!hwndConsole)
    {
        tib::ding();
        return 0;
    }

    // Invoke conhost's Find command via the system menu.
    SendMessage(hwndConsole, WM_SYSCOMMAND, ID_CONSOLE_FIND, 0);

    deduce_scroll_mode(GetStdHandle(STD_OUTPUT_HANDLE));
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_mark_conhost(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    HWND hwndConsole = GetConsoleWindow();
    if (!hwndConsole)
    {
        tib::ding();
        return 0;
    }

    // Conhost's Mark command is asynchronous and saves/restores the cursor
    // info and position.  So we need to trick the cursor into being visible,
    // so that it gets restored as visible since that's the needed state after
    // the Mark command finishes.
    show_cursor(true);

    // Invoke conhost's Mark command via the system menu.
    SendMessage(hwndConsole, WM_SYSCOMMAND, ID_CONSOLE_MARK, 0);

    deduce_scroll_mode(GetStdHandle(STD_OUTPUT_HANDLE));
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_selectall_conhost(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (ctx.get_sel_begin() != 0 || ctx.get_sel_end() != ctx.get_length())
        return tib::select_all(ctx, key, nullptr, nullptr);

    HWND hwndConsole = GetConsoleWindow();
    if (!hwndConsole)
    {
        tib::ding();
        return 0;
    }

    if (ctx.get_caret() == 0)
    {
        g_tib->set_selection(0, ~0);
        display_readline();
    }

    // Invoke conhost's Select All command via the system menu.
    SendMessage(hwndConsole, WM_SYSCOMMAND, ID_CONSOLE_SELECTALL, 0);

    deduce_scroll_mode(GetStdHandle(STD_OUTPUT_HANDLE));
    return 0;
}



//------------------------------------------------------------------------------
int32_t clink_popup_directories(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // Copy the directory list (just a shallow copy of the dir pointers).
    int32 total = 0;
    const char** history = host_copy_dir_history(&total);
    if (!history || !total)
    {
        free(history);
        tib::ding();
        return 0;
    }

    // Popup list.
    const popup_results results = activate_directories_text_list(history, total);

    // Handle results.
    switch (results.m_result)
    {
    case popup_result::cancel:
        break;
    case popup_result::error:
        tib::ding();
        break;
    case popup_result::select:
    case popup_result::use:
        {
            bool end_sep = (results.m_text.c_str()[0] &&
                            path::is_separator(results.m_text.c_str()[results.m_text.length() - 1]));

            char qs[2] = {};
            if (rl_basic_quote_characters &&
                rl_basic_quote_characters[0] &&
                rl_filename_quote_characters &&
                _rl_strpbrk(results.m_text.c_str(), rl_filename_quote_characters) != 0)
            {
                qs[0] = rl_basic_quote_characters[0];
            }

            str<> dir;
            dir.format("%s%s%s", qs, results.m_text.c_str(), qs);

            bool use = (results.m_result == popup_result::use);
            g_rl_buffer->begin_undo_group();
            if (use)
            {
                if (!end_sep)
                    dir.concat(PATH_SEP);
                g_rl_buffer->remove(0, ~0);
                g_rl_buffer->insert(dir.c_str());
                g_rl_buffer->set_cursor(g_rl_buffer->get_length());
            }
            else
            {
                g_rl_buffer->insert(dir.c_str());
            }
            g_rl_buffer->end_undo_group();
            display_readline();
            if (use)
                clink_accept_line(ctx, 0, nullptr, nullptr);
        }
        break;
    }

    free(history);

    return 0;
}



//------------------------------------------------------------------------------
int32_t clink_complete_numbers(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!host_call_lua_rl_global_function("clink._internal._complete_numbers"))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_menu_complete_numbers(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!host_call_lua_rl_global_function("clink._internal._menu_complete_numbers"))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_menu_complete_numbers_backward(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!host_call_lua_rl_global_function("clink._internal._menu_complete_numbers_backward"))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_old_menu_complete_numbers(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!host_call_lua_rl_global_function("clink._internal._old_menu_complete_numbers"))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_old_menu_complete_numbers_backward(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!host_call_lua_rl_global_function("clink._internal._old_menu_complete_numbers_backward"))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_popup_complete_numbers(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!host_call_lua_rl_global_function("clink._internal._popup_complete_numbers"))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_popup_show_help(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!host_call_lua_rl_global_function("clink._internal._popup_show_help"))
        tib::ding();
    return 0;
}



//------------------------------------------------------------------------------
int32_t clink_select_complete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    extern bool activate_select_complete(bool reactivate);
    if (!activate_select_complete(ctx.get_last_command_func() == clink_select_complete))
        tib::ding();
    return 0;
}



//------------------------------------------------------------------------------
int32_t clink_toggle_suggestion_list(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    extern bool toggle_suggestion_list(int8 mode);
    if (!toggle_suggestion_list(-1/*toggles on/off*/))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_show_suggestion_list(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    extern bool toggle_suggestion_list(int8 mode);
    if (!toggle_suggestion_list(true/*turns on*/))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_cancel_suggestion_list(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    extern bool toggle_suggestion_list(int8 mode);
    if (!toggle_suggestion_list(false/*turns off*/))
        tib::ding();
    return 0;
}



//------------------------------------------------------------------------------
int32_t cua_forward_char(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    int32_t count = ctx.get_numeric_argument();
    if (count != 0)
    {
        bool sugg = false;
another_word:
        if (insert_suggestion(suggestion_action::insert_next_full_word))
        {
            sugg = true;
            count--;
            if (count > 0)
                goto another_word;
            return 0;
        }
        if (sugg)
            return 0;
    }

    return tib::cua_forward_char(ctx, key, name, resolved);
}



//------------------------------------------------------------------------------
int32_t clink_forward_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    int32_t count = ctx.get_numeric_argument();
    if (count != 0)
    {
        bool sugg = false;
another_word:
        if (insert_suggestion(suggestion_action::insert_next_word))
        {
            sugg = true;
            count--;
            if (count > 0)
                goto another_word;
        }
        if (sugg)
            return 0;
    }

    return tib::forward_word(ctx, key, name, resolved);
}

//------------------------------------------------------------------------------
int32_t clink_forward_bigword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    int32_t count = ctx.get_numeric_argument();
    if (count != 0)
    {
        bool sugg = false;
another_word:
        if (insert_suggestion(suggestion_action::insert_next_full_word))
        {
            sugg = true;
            count--;
            if (count > 0)
                goto another_word;
        }
        if (sugg)
            return 0;
    }

    return tib::forward_bigword(ctx, key, name, resolved);
}

//------------------------------------------------------------------------------
int32_t clink_forward_char(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (insert_suggestion(suggestion_action::insert_to_end))
        return 0;

    return tib::forward_char(ctx, key, name, resolved);
}

//------------------------------------------------------------------------------
int32_t clink_end_of_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (insert_suggestion(suggestion_action::insert_to_end))
        return 0;

    return tib::end_of_line(ctx, key, name, resolved);
}

//------------------------------------------------------------------------------
int32_t clink_insert_suggested_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!insert_suggestion(suggestion_action::insert_to_end))
        tib::ding();

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_insert_suggested_full_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!insert_suggestion(suggestion_action::insert_next_full_word))
        tib::ding();

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_insert_suggested_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!insert_suggestion(suggestion_action::insert_next_word))
        tib::ding();

    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_accept_suggested_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (insert_suggestion(suggestion_action::insert_to_end))
        return clink_accept_line(ctx, key, nullptr, nullptr);

    tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_popup_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    history_list* list = history_list::get();

    int32 current = -1;
    int32 orig_pos = list->get_index();
    int32 search_len = g_tib->get_caret();

    history_infos hi;
    if (!hi.make(g_rl_buffer->get_buffer(), search_len, orig_pos))
    {
ding:
        tib::ding();
        return 0;
    }

    // Popup list.
    const popup_results results = hi.activate_history_text_list(false/*win_history*/);

    switch (results.m_result)
    {
    case popup_result::cancel:
        break;
    case popup_result::error:
        goto ding;
    case popup_result::select:
    case popup_result::use:
        {
            replace_from_history(results.m_index);

            const tib::textpos_t end = g_tib->get_length();
            const bool point_at_end = (!search_len || _rl_history_point_at_end_of_anchored_search);
            g_tib->set_caret(point_at_end ? end : search_len);
            g_tib->set_mark(point_at_end ? search_len : end);

            display_readline();
            if (results.m_result == popup_result::use)
                clink_accept_line(ctx, 0, nullptr, nullptr);
        }
        break;
    }

    return 0;
}



//------------------------------------------------------------------------------
static int32_t navigate_history_internal(tib::editor_context& ctx, int32_t count) noexcept
{
    if (!count)
        return 0;

    assert(!ctx.is_read_parameter());
    if (ctx.is_read_parameter())
        return -1;

    history_list* list = history_list::get();
    if (list->length() <= 0)
        return -1;

    const int32 old_index = list->get_index();
    const bool use_current = count < 0 && history_prev_use_curr;
    history_prev_use_curr = 0;
    const auto requested = old_index + count + (use_current ? 1 : 0);
    const auto new_index = int32(max(0, min(list->length(), requested)));
    if (new_index == old_index && !use_current)
        return -1;

    // Capture a non-end cursor position, matching history-preserve-point.
    if (_rl_history_saved_point == -1 && ctx.get_caret() != ctx.get_length())
        _rl_history_saved_point = ctx.get_caret();

    assert(g_tib.get() == &ctx);
    replace_from_history(new_index);

    // The saved point applies to history entries, but not to the new input
    // line at the end of history.
    tib::textpos_t caret;
    if (_rl_history_preserve_point && _rl_history_saved_point >= 0 && new_index < list->length())
        caret = _rl_history_saved_point;
    else
        caret = ctx.get_length();
    ctx.set_caret(min<tib::textpos_t>(caret, ctx.get_length()));
    // TODO-VI: Readline sets the caret to the beginning in vi command mode?

    // TODO-VI: Readline doesn't set the mark in vi mode?
    ctx.set_mark(ctx.get_caret() == ctx.get_length() ? 0 : tib::textpos_t(ctx.get_length()));
    return 0;
}

//------------------------------------------------------------------------------
static int32_t do_navigate_history(tib::editor_context& ctx, int32_t count) noexcept
{
    const int32_t ret = navigate_history_internal(ctx, count);
    if (ret < 0)
    {
        tib::ding();
        return 0;
    }
    return ret;
}

//------------------------------------------------------------------------------
static history_searcher s_history_searcher;
static bool s_noninc_search_active = false;
bool is_noninc_search_history_active() { return s_noninc_search_active; }

//------------------------------------------------------------------------------
static int32_t search_history_internal(tib::editor_context& ctx, int32_t count, history_search_mode mode, const tib::cstring* search_string=nullptr, bool next=false) noexcept
{
    if (!count)
        return 0;

    assert(!ctx.is_read_parameter());
    if (ctx.is_read_parameter())
        return -1;

    const bool incremental = (mode == history_search_mode::incremental);
    history_list* list = history_list::get();
    if (list->length() <= 0 && !incremental)
        return -1;

    const auto last_func = ctx.get_last_command_func();
    switch (mode)
    {
    default:
    case history_search_mode::anchored:
        search_string = nullptr;
        if (last_func != history_search_backward && last_func != history_search_forward)
            search_string = &ctx.get_text();
        break;
    case history_search_mode::substring:
        search_string = nullptr;
        if (last_func != history_substr_search_backward && last_func != history_substr_search_forward)
            search_string = &ctx.get_text();
        break;
    case history_search_mode::noninc:
    case history_search_mode::incremental:
        // Uses search_string as-is.
        break;
    }

    const bool substring = (mode != history_search_mode::anchored);
    history_searcher& searcher = s_history_searcher;
    searcher.init(*list, search_string ? search_string->c_str() : nullptr, ctx.get_caret(), mode, !incremental);

    if (!incremental && !searcher.has_search_string())
    {
        if (mode == history_search_mode::noninc)
            return -1;
        const auto old_index = list->get_index();
        if (navigate_history_internal(ctx, count) < 0)
            return -1;
        return list->get_index() != old_index;
    }

    if (history_prev_use_curr)
        list->reset_cursor();

    const int32 scope = _rl_search_case_fold ? str_compare_scope::caseless : str_compare_scope::exact;
    str_compare_scope compare(scope, g_fuzzy_accent.get());

    const auto direction = (count < 0) ? -1 : 1;
    const auto old_index = list->get_index();
    auto new_index = old_index;
    tib::textpos_t new_caret = -1;
    tib::textpos_t new_mark = -1;
    bool activate_mark = false;
    if (mode == history_search_mode::incremental)
    {
        const auto found = searcher.search(*list, old_index, direction, new_caret, new_mark, next);
        if (found < 0)
            return 0;

        new_index = found;
        activate_mark = (!!_rl_enable_active_region && new_caret != new_mark);
    }
    else
    {
        while (count)
        {
            // TODO: check for signaled.

            const auto found = searcher.search(*list, new_index, direction, new_caret, new_mark);
            if (found < 0)
                break;

            new_index = found;
            if (!substring)
                new_caret = new_mark;
            count -= direction;
        }

        if (old_index == new_index)
            return -1;
    }

    replace_from_history(new_index);

    tib::textpos_t mark;
    bool swap;
    if (substring)
    {
        mark = new_mark;
        swap = !!_rl_history_point_at_end_of_substring_search;
    }
    else
    {
        mark = ctx.get_length();
        swap = !!_rl_history_point_at_end_of_anchored_search;
    }
    if (swap)
        std::swap(new_caret, mark);
    ctx.set_caret(new_caret);
    ctx.set_mark(mark);

    // replace_from_history() deactivates the mark when it switches to a
    // different history entry, so activate the mark afterwards.
    if (mode == history_search_mode::incremental)
    {
        ctx.set_mark_active(activate_mark);
        ctx.clear_auto_deactivate_mark();
    }
    return 1;
}

//------------------------------------------------------------------------------
static bool do_search_history(tib::editor_context& ctx, int32_t count, history_search_mode mode, const tib::cstring* search_string=nullptr, bool next=false) noexcept
{
    const int32_t ret = search_history_internal(ctx, count, mode, search_string, next);
    if (ret < 0)
    {
        tib::ding();
        return false;
    }
    return ret > 0;
}

//------------------------------------------------------------------------------
template<bool reverse>
static int32_t noninc_search_accept(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    tib::cstring search_string;
    if (!ctx.accept_read_parameter(search_string))
    {
        tib::ding();
        return 0;
    }

    if (search_string.empty())
    {
        tib::ding();
        return 0;
    }

    const auto count = ctx.get_numeric_argument();
    do_search_history(ctx, reverse ? -count : count, history_search_mode::noninc, &search_string);
    return 0;
}

//------------------------------------------------------------------------------
struct noninc_search_request : tib::parameter_request
{
    typedef tib::parameter_request base;
    void on_end(tib::editor_context& ctx, bool canceled) override
    {
        base::on_end(ctx, canceled);
        s_noninc_search_active = false;
    }
};

//------------------------------------------------------------------------------
static int32_t do_noninc_search_history(tib::editor_context& ctx, bool reverse) noexcept
{
    static const tib::editor_command c_commands[] =
    {
        // { "readstr-complete", readstr_complete },
        { "readstr-ding-cancel", readstr_ding_cancel },
        { "noninc-reverse-search-accept", noninc_search_accept<true> },
        { "noninc-forward-search-accept", noninc_search_accept<false> },
    };

    auto bindings = std::make_shared<tib::key_table>();
    const auto accept = tib::binding_target_func(reverse ? "noninc-reverse-search-accept" : "noninc-forward-search-accept");
    bindings->add("\r", accept);
    bindings->add("\n", accept);

    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(std::move(bindings));
    auto request = std::make_shared<noninc_search_request>();
    request->prompt.set(":");
    request->bindings = std::move(tables);
    request->set_commands(c_commands);
    if (ctx.start_read_parameter(request))
        s_noninc_search_active = true;
    else
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
// Vi search accepts an empty search string to repeat the previous search, and
// leaves the cursor at the beginning of the line.
template<bool reverse>
static int32_t vi_search_accept(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    tib::cstring search_string;
    if (!ctx.accept_read_parameter(search_string))
    {
        tib::ding();
        return 0;
    }

    const auto count = reverse ? -1 : 1;
    if (do_search_history(ctx, count, history_search_mode::noninc, search_string.empty() ? nullptr : &search_string))
    {
        ctx.set_caret(0);
        ctx.set_mark(tib::textpos_t(ctx.get_length()));
    }
    return 0;
}

//------------------------------------------------------------------------------
int32 vi_noninc_search(tib::editor_context& ctx, bool reverse, const char* prompt)
{
    static const tib::editor_command c_commands[] =
    {
        { "readstr-ding-cancel", readstr_ding_cancel },
        { "vi-search-reverse-accept", vi_search_accept<true> },
        { "vi-search-forward-accept", vi_search_accept<false> },
    };

    auto bindings = std::make_shared<tib::key_table>();
    const auto accept = tib::binding_target_func(reverse ? "vi-search-reverse-accept" : "vi-search-forward-accept");
    bindings->add("\r", accept);
    bindings->add("\n", accept);

    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(std::move(bindings));
    auto request = std::make_shared<noninc_search_request>();
    request->prompt.set(prompt);
    request->bindings = std::move(tables);
    request->set_commands(c_commands);
    if (ctx.start_read_parameter(request))
        s_noninc_search_active = true;
    else
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32 vi_noninc_search_again(tib::editor_context& ctx, bool reverse)
{
    if (do_search_history(ctx, reverse ? -1 : 1, history_search_mode::noninc))
    {
        ctx.set_caret(0);
        ctx.set_mark(tib::textpos_t(ctx.get_length()));
    }
    return 0;
}

//------------------------------------------------------------------------------
static int32 s_saved_history = -1; // History number to fetch at the next prompt.
bool has_saved_history()
{
    return s_saved_history >= 0;
}

//------------------------------------------------------------------------------
void restore_saved_history(tib::editor_context& ctx)
{
    if (!has_saved_history())
        return;

    history_list* list = history_list::get();
    const auto index = max(0, min(list->length(), s_saved_history - list->get_base()));
    s_saved_history = -1;

    // Start from the new input line, rather than the previously accepted entry.
    list->clear_saved_entry();
    list->reset_cursor();
    do_navigate_history(ctx, index - list->get_index());
}

//------------------------------------------------------------------------------
int32_t operate_and_get_next(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    history_list* list = history_list::get();
    int32 index = get_suggestion_list_selected_history_index();
    if (index < 0)
        index = list->get_index();

    s_saved_history = ctx.has_numeric_argument() ? ctx.get_numeric_argument() : index + list->get_base() + 1;
    suppress_sticky_search_position();
    return clink_accept_line(ctx, key, name, resolved);
}

//------------------------------------------------------------------------------
int32_t add_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!ctx.get_length() || history_prev_use_curr)
    {
ding:
        tib::ding();
        return 0;
    }

    if (!do_add_history(ctx.get_text().c_str(), false/*apply_dupe_mode*/))
        goto ding;

    // Replace the input line with an empty line at the end of history,
    // discarding the saved entry (as Readline did, rather than restoring it).
    history_list::get()->navigate_to_empty_new_line();
    return 0;
}

//------------------------------------------------------------------------------
int32_t remove_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // Keep the previous command as the last command, so that history search
    // commands can continue their current search.
    ctx.exclude_from_last_command();

    history_list* list = history_list::get();
    int32 index = get_suggestion_list_selected_history_index();
    const bool from_suggestion = (index >= 0);
    if (!from_suggestion)
        index = list->get_index();

    // Refuse if the entry is modified, even if its text matches.
    const char* line = list->get_line(index, history_text::original);
    if (history_prev_use_curr || !line || list->is_modified(index) || strcmp(ctx.get_text().c_str(), line) != 0)
    {
ding:
        tib::ding();
        return 0;
    }

    // Removing the entry from the host also removes it from the history list
    // and from the suggestion list (which applies its next selection to the
    // input line).
    if (from_suggestion)
    {
        if (!do_remove_history(index))
            goto ding;
        return 0;
    }

    // Move to the next entry along the current history route, while the entry
    // to be removed is still in the history list.  Removing the entry adjusts
    // the history list's cursor so it stays on the entry moved to.
    const auto last_func = ctx.get_last_command_func();
    const auto move = [&ctx, last_func](int32_t count) {
        if (last_func == history_search_backward || last_func == history_search_forward)
            return search_history_internal(ctx, count, history_search_mode::anchored);
        if (last_func == history_substr_search_backward || last_func == history_substr_search_forward)
            return search_history_internal(ctx, count, history_search_mode::substring);
        return navigate_history_internal(ctx, count);
    };
    // If there's nowhere to move, replace the input line with an empty line
    // at the end of history, discarding the saved entry (as Readline did).
    std::unique_ptr<hist_entry> saved;
    if (move(-1) < 0 && move(1) < 0)
    {
        saved = list->take_saved_entry();
        list->navigate_to_empty_new_line();
    }

    if (!do_remove_history(index))
    {
        // Restore the entry and the saved entry.  Moving back to the entry
        // saves the (empty) new input line, which gets replaced by the
        // original saved entry.
        replace_from_history(index);
        if (saved)
        {
            list->clear_saved_entry();
            list->save_entry(std::move(saved));
        }
        goto ding;
    }

    return 0;
}

//------------------------------------------------------------------------------
int32_t beginning_of_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    history_list* list = history_list::get();
    return do_navigate_history(ctx, 0 - list->get_index());
}

//------------------------------------------------------------------------------
int32_t end_of_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    history_list* list = history_list::get();
    return do_navigate_history(ctx, list->length() - list->get_index());
}

//------------------------------------------------------------------------------
int32_t fetch_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!ctx.has_numeric_argument())
        return beginning_of_history(ctx, key, name, resolved);

    history_list* list = history_list::get();
    int32 index = ctx.get_numeric_argument();
    if (index > 0)
        --index;
    else if (index < 0)
        index = list->length() + index;

    if (index < 0 || index >= list->length())
    {
        // In vi mode, just ding if the index is out of range.
        if (is_vi_editing_mode())
        {
            tib::ding();
            return 0;
        }
        index = 0;
    }

    const auto count = index - list->get_index();
    return do_navigate_history(ctx, count);
}

//------------------------------------------------------------------------------
int32_t get_next_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_navigate_history(ctx, ctx.get_numeric_argument());
}

//------------------------------------------------------------------------------
int32_t get_previous_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_navigate_history(ctx, -ctx.get_numeric_argument());
}

//------------------------------------------------------------------------------
int32_t history_search_backward(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_search_history(ctx, -ctx.get_numeric_argument(), history_search_mode::anchored);
    return 0;
}

//------------------------------------------------------------------------------
int32_t history_search_forward(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_search_history(ctx, ctx.get_numeric_argument(), history_search_mode::anchored);
    return 0;
}

//------------------------------------------------------------------------------
int32_t history_substr_search_backward(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_search_history(ctx, -ctx.get_numeric_argument(), history_search_mode::substring);
    return 0;
}

//------------------------------------------------------------------------------
int32_t history_substr_search_forward(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_search_history(ctx, ctx.get_numeric_argument(), history_search_mode::substring);
    return 0;
}

//------------------------------------------------------------------------------
int32_t noninc_reverse_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_noninc_search_history(ctx, true);
}

//------------------------------------------------------------------------------
int32_t noninc_forward_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_noninc_search_history(ctx, false);
}

//------------------------------------------------------------------------------
int32_t noninc_reverse_search_again(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_search_history(ctx, -ctx.get_numeric_argument(), history_search_mode::noninc);
    return 0;
}

//------------------------------------------------------------------------------
int32_t noninc_forward_search_again(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_search_history(ctx, ctx.get_numeric_argument(), history_search_mode::noninc);
    return 0;
}



//------------------------------------------------------------------------------
struct inc_search_state : tib::contextual_mode
{
                        inc_search_state() { policy = tib::binding_policy::fallback; }
    // Input that falls through the search bindings accepts the search.
    void                on_fallback(tib::editor_context& ctx) override { ctx.end_mode(get_handle(), false); }
    void                on_end(tib::editor_context& ctx, bool canceled) override;

    tib::cstring        original_text;
    tib::cstring        needle;
    tib::textpos_t      original_caret = 0;
    tib::textpos_t      original_mark = 0;
    int32               original_index = 0;
    int32               original_live_index = -1;
    int32               direction = -1;
    bool                failed = false;
    bool                suggestions_paused = false;
    // Only an explicit cancel restores the original input; other endings
    // (including cascading cancellation by an outer scope) accept it.
    bool                restore = false;
};
static std::shared_ptr<inc_search_state> s_inc_search_state;
static tib::cstring s_last_inc_search_needle;

//------------------------------------------------------------------------------
static void set_inc_search_message(tib::editor_context& ctx)
{
    const auto& search = *s_inc_search_state;

    tib::cstring message;
    message.append(search.failed ? "(failed " : "(");
    message.append(search.direction < 0 ? "reverse-i-search)`" : "i-search)`");

    for (str_iter iter(search.needle.c_str()); iter.more();)
    {
        const auto ptr = iter.get_pointer();
        const auto c = iter.next();
        if (c < 0x20 || c == 0x7f)
        {
            message.append("^", 1);
            const char display = c == 0x7f ? '?' : char(c + '@');
            message.append(&display, 1);
        }
        else
        {
            message.append(ptr, iter.get_pointer() - ptr);
        }
    }

    message.append("': ");

    ctx.set_message_text(message.c_str());
}

//------------------------------------------------------------------------------
void inc_search_state::on_end(tib::editor_context& ctx, bool)
{
    if (s_inc_search_state.get() == this)
        s_inc_search_state.reset();

    pause_suggestions(suggestions_paused);

    if (restore)
    {
        // Return to the slot that was being edited, which restores its text
        // and undo history.  If that entry was removed, restore its text.
        auto* list = history_list::get();
        if (original_live_index >= 0)
        {
            list->navigate_to(original_live_index);
        }
        else
        {
            ctx.remove_text(0, -1);
            ctx.insert_text(original_text.c_str(), original_text.length());
        }
        ctx.set_caret(original_caret);
        ctx.set_mark(original_mark);
        list->set_index(original_index);
    }
    else
    {
        dbg_ignore_scope(snapshot, "s_last_inc_search_needle");
        s_last_inc_search_needle = needle;
    }

    ctx.set_mark_active(false);
    ctx.set_message_text(nullptr);
}

//------------------------------------------------------------------------------
void end_inc_search_history(bool cancel)
{
    const auto search = s_inc_search_state;
    if (!search)
        return;

    search->restore = cancel;
    const auto handle = search->get_handle();
    if (const auto target = handle.get_target())
    {
        static_cast<tib::editor_context*>(target.get())->end_mode(handle, cancel);
        assert(!s_inc_search_state);
    }
    else
    {
        // Not registered (should not happen, since unregistering ends the
        // mode), so there is no editor context to restore.
        s_inc_search_state.reset();
        pause_suggestions(search->suggestions_paused);
    }
}

//------------------------------------------------------------------------------
static void update_inc_search(tib::editor_context& ctx, bool next=false)
{
    auto& search = *s_inc_search_state;
    search.failed = !do_search_history(ctx, search.direction, history_search_mode::incremental, &search.needle, next);
    if (search.failed)
    {
        ctx.set_mark_active(false);
        tib::ding();
    }
    set_inc_search_message(ctx);
}

//------------------------------------------------------------------------------
bool is_inc_search_history_active()
{
    return s_inc_search_state && s_inc_search_state->get_handle();
}

//------------------------------------------------------------------------------
bool do_inc_search_self_insert(tib::editor_context& ctx, const char* text, size_t len)
{
    if (!is_inc_search_history_active())
        return false;

    s_inc_search_state->needle.append(text, len);
    update_inc_search(ctx);
    return true;
}

//------------------------------------------------------------------------------
static int32_t extend_inc_search(tib::editor_context& ctx, bool line)
{
    if (!is_inc_search_history_active())
    {
ding:
        tib::ding();
        return 0;
    }

    const auto& text = ctx.get_text();
    const auto begin = s_inc_search_state->needle.empty() ? ctx.get_caret() : ctx.get_mark();
    auto end = int32(text.length());
    if (!line)
    {
        end = begin;
        tib::pos_mover(text.c_str(), text.length(), end, true, 1);
    }
    if (end == begin)
        goto ding;

    s_inc_search_state->needle.append(text.c_str() + begin, end - begin);
    update_inc_search(ctx);
    return 0;
}

//------------------------------------------------------------------------------
static int32_t repeat_inc_search(tib::editor_context& ctx, int32 direction)
{
    if (!is_inc_search_history_active())
    {
        tib::ding();
        return 0;
    }

    auto& search = *s_inc_search_state;
    bool next = direction == search.direction;
    search.direction = direction;
    if (search.needle.empty())
    {
        if (!next || s_last_inc_search_needle.empty())
        {
            set_inc_search_message(ctx);
            return 0;
        }
        search.needle = s_last_inc_search_needle;
        next = false;
    }

    update_inc_search(ctx, next);
    return 0;
}

//------------------------------------------------------------------------------
static void finish_inc_search_quoted_insert(const std::weak_ptr<tib::dispatcher_target>& owner, char_reader_result result)
{
    const auto target = owner.lock();
    if (!target)
    {
ding:
        tib::ding();
        return;
    }

    auto& ctx = *static_cast<tib::editor_context*>(target.get());
    if (!is_inc_search_history_active())
        goto ding;

    if (!result.success || result.utf8.empty() || !*result.utf8.c_str())
        goto ding;

    do_inc_search_self_insert(ctx, result.utf8.c_str(), result.utf8.length());
}

//------------------------------------------------------------------------------
int32_t isearch_backward(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    return repeat_inc_search(ctx, -1);
}

//------------------------------------------------------------------------------
int32_t isearch_forward(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    return repeat_inc_search(ctx, 1);
}

//------------------------------------------------------------------------------
int32_t isearch_backspace(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    if (!is_inc_search_history_active() || s_inc_search_state->needle.empty())
    {
        tib::ding();
        return 0;
    }

    auto& needle = s_inc_search_state->needle;
    needle.set_length(tib::backward_one_grapheme(needle.c_str(), needle.length(), uint32(needle.length())));
    update_inc_search(ctx);
    return 0;
}

//------------------------------------------------------------------------------
int32_t isearch_accept(tib::editor_context&, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    if (!is_inc_search_history_active())
    {
        tib::ding();
        return 0;
    }

    end_inc_search_history();
    return 0;
}

//------------------------------------------------------------------------------
int32_t isearch_cancel(tib::editor_context&, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    if (!is_inc_search_history_active())
    {
        tib::ding();
        return 0;
    }

    end_inc_search_history(true);
    return 0;
}

//------------------------------------------------------------------------------
int32_t isearch_yank_word(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    return extend_inc_search(ctx, false/*line*/);
}

//------------------------------------------------------------------------------
int32_t isearch_yank_line(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    return extend_inc_search(ctx, true/*line*/);
}

//------------------------------------------------------------------------------
int32_t isearch_self_insert(tib::editor_context& ctx, int32_t key, const char*, const tib::resolved_binding* resolved) noexcept
{
    const char c = char(key);
    const char* keyseq = resolved ? resolved->sequence.c_str() : &c;
    const size_t len = resolved ? resolved->sequence.length() : 1;
    do_inc_search_self_insert(ctx, keyseq, len);
    return 0;
}

//------------------------------------------------------------------------------
int32_t isearch_quoted_insert(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    if (!is_inc_search_history_active())
    {
ding:
        tib::ding();
        return 0;
    }

    const auto owner = ctx.weak_from_this();
    const auto callback = [owner](char_reader_result result)
    {
        finish_inc_search_quoted_insert(owner, std::move(result));
    };

    if (!read_one_codepoint(callback, true/*literal*/))
        goto ding;
    return 0;
}

//------------------------------------------------------------------------------
struct inc_search_binding
{
    const char* command;
    const char* search_command;
    const char* special_key;
};
static constexpr inc_search_binding c_inc_search_bindings[] =
{
    //{ "bracketed-paste-begin",  "isearch-bracketed-paste-begin", nullptr },
    { "reverse-search-history", "isearch-backward",              nullptr },
    { "forward-search-history", "isearch-forward",               nullptr },
    { "backward-delete-char",   "isearch-backspace",             nullptr },
    { "abort",                  "isearch-cancel",                "\x07" },
    { "unix-word-rubout",       "isearch-yank-word",             "\x17" },
    { "yank",                   "isearch-yank-line",             "\x19" },
    { "quoted-insert",          "isearch-quoted-insert",         "\x16" },
    { "self-insert",            "isearch-self-insert",                nullptr },
};

//------------------------------------------------------------------------------
static const inc_search_binding* find_inc_search_binding(const tib::binding_target& target)
{
    for (const auto& binding : c_inc_search_bindings)
        if (target.is_func_name(binding.command))
            return &binding;
    return nullptr;
}

//------------------------------------------------------------------------------
static std::shared_ptr<tib::key_table> make_inc_search_key_table(tib::editor_context& ctx)
{
    auto table = std::make_shared<tib::key_table>();
    table->add("%s", tib::binding_target_func("isearch-self-insert"), true);

    // Add the isearch terminators.  Physical Escape has its own sequence in
    // Clink.  Keep raw ESC available as the prefix of normal terminal keys so
    // they can cross the fallback.
    const char* terminators = _rl_isearch_terminators ? _rl_isearch_terminators : "\x1b\n";
    const char* esc = get_bindable_esc();
    const auto accept = tib::binding_target_func("isearch-accept");
    for (const char* term = terminators; *term; ++term)
    {
        if (*term != '\x1b' || !esc)
            table->add(term, 1, accept);
    }
    if (esc && strchr(terminators, '\x1b'))
        table->add(esc, accept);

    // Certain keys have default isearch actions.
    for (const auto& special : c_inc_search_bindings)
    {
        if (special.special_key)
            table->add(special.special_key, tib::binding_target_func(special.search_command));
    }

    // Add aliases for certain commands that get mapped to isearch commands.
    // Only the root bindings (the bottom group) supply aliases.
    const auto& groups = ctx.get_bindings();
    if (!groups.empty())
    {
        for (const auto& bindings : *groups.front().tables)
        {
            for (const auto& binding : *bindings)
            {
                if (binding.pattern)
                    continue;

                // Only look up relevant bindings.
                const auto* command = find_inc_search_binding(binding.target);
                if (!command)
                    continue;

                // Only copy bindings effective in the root bindings.
                const auto resolved = ctx.lookup_keyseq(tib::root_bindings, binding.sequence.c_str(), binding.sequence.length());
                if (resolved.outcome != tib::dispatch_outcome::match ||
                    !(resolved.sequence == binding.sequence) ||
                    !(resolved.binding_target == binding.target))
                    continue;
                if (binding.sequence.length() == 1 &&
                    binding.target.is_func_name("self-insert") &&
                    strchr(terminators, *binding.sequence.c_str()))
                    continue;

                table->add(binding.sequence.c_str(), binding.sequence.length(), tib::binding_target_func(command->search_command));
            }
        }
    }

    return table;
}

//------------------------------------------------------------------------------
static int32_t do_inc_search_history(tib::editor_context& ctx, int32 direction) noexcept
{
    if (!direction || ctx.is_read_parameter())
    {
        tib::ding();
        return 0;
    }

    if (is_inc_search_history_active())
        return repeat_inc_search(ctx, direction < 0 ? -1 : 1);

    end_inc_search_history();
    auto bindings = make_inc_search_key_table(ctx);

    auto* list = history_list::get();
    if (history_prev_use_curr)
        list->reset_cursor();

    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(std::move(bindings));
    auto search = std::make_shared<inc_search_state>();
    search->bindings = std::move(tables);
    search->original_text = ctx.get_text();
    search->original_caret = ctx.get_caret();
    search->original_mark = ctx.get_mark();
    search->original_index = list->get_index();
    search->original_live_index = list->get_live_index();
    search->direction = direction < 0 ? -1 : 1;
    if (!ctx.add_mode(search, "inc-search"))
    {
        tib::ding();
        return 0;
    }

    search->suggestions_paused = pause_suggestions(true);
    s_inc_search_state = std::move(search);
    s_history_searcher.init(*list, "", ctx.get_caret(), history_search_mode::incremental);

    set_inc_search_message(ctx);
    ctx.set_mark_active(false);
    return 0;
}

//------------------------------------------------------------------------------
int32_t reverse_search_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_inc_search_history(ctx, -ctx.get_numeric_argument());
}

//------------------------------------------------------------------------------
int32_t forward_search_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_inc_search_history(ctx, ctx.get_numeric_argument());
}



//------------------------------------------------------------------------------
static int32 adjust_point_delta(int32& point, int32 delta, const char* buffer)
{
    if (delta <= 0)
        return 0;

    const int32 length = int32(strlen(buffer));
    if (point == length)
        return 0;

    if (point > length)
    {
        point = length;
        return 0;
    }

    int32 count = 0;
    while (delta-- && point < length)
    {
        const int32 next = tib::forward_one_grapheme(buffer, length, point);
        if (next <= point)
            break;
        point = next;
        ++count;
    }
    return count;
}

//------------------------------------------------------------------------------
static int32 adjust_point_point(int32& point, int32 target, const char* buffer)
{
    if (target <= point)
        return 0;

    const int32 length = int32(strlen(buffer));
    if (point == length)
        return 0;

    if (point > length)
    {
        point = length;
        return 0;
    }

    if (target > length)
        target = length;

    int32 count = 0;
    while (point < target)
    {
        const int32 next = tib::forward_one_grapheme(buffer, length, point);
        if (next <= point)
            break;
        point = next;
        ++count;
    }
    return count;
}

//------------------------------------------------------------------------------
static int32 adjust_point_keyseq(int32& point, const char* keyseq, const char* buffer)
{
    if (!keyseq || !*keyseq)
        return 0;

    const int32 length = int32(strlen(buffer));
    if (point == length)
        return 0;

    if (point > length)
    {
        point = length;
        return 0;
    }

    int32 count = 0;
    const int32 keyseq_len = int32(strlen(keyseq));
    while (point < length)
    {
        if (point + keyseq_len <= length &&
            memcmp(buffer + point, keyseq, keyseq_len) == 0)
            break;
        const int32 next = tib::forward_one_grapheme(buffer, length, point);
        if (next <= point)
            break;
        point = next;
        ++count;
    }
    return count;
}

//------------------------------------------------------------------------------
static const char* get_previous_command()
{
    history_list* list = history_list::get();
    if (!list || list->get_index() != list->length())
        return nullptr;

    auto item = list->length();
    if (item <= 0)
        return nullptr;

    return list->get_line(item - 1, history_text::general);
}

//------------------------------------------------------------------------------
int32_t win_f1(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const bool had_selection = ctx.has_selection();

    if (insert_suggestion(suggestion_action::insert_to_end))
        return 0;

    auto count = max(ctx.get_numeric_argument(), 1);
    if (count > 0 && had_selection && ctx.get_caret() == ctx.get_length())
        ctx.clear_selection();

    while (count && ctx.get_caret() < ctx.get_length())
    {
        ctx.move_right();
        count--;
    }

    if (!count)
        return 0;

    if (had_selection)
        return 0;

    const char* prev_buffer = get_previous_command();
    if (!prev_buffer)
    {
ding:
        tib::ding();
        return 0;
    }

    int32 old_point = 0;
    adjust_point_point(old_point, ctx.get_caret(), prev_buffer);
    if (!prev_buffer[old_point])
        goto ding;

    int32 end_point = old_point;
    adjust_point_delta(end_point, count, prev_buffer);
    if (end_point <= old_point)
        goto ding;

    str<> more;
    more.concat(prev_buffer + old_point, end_point - old_point);
    ctx.insert_text(more.c_str());

    // Prevent generating a suggestion when inserting characters from the
    // previous command, otherwise it's often only possible to insert one
    // character before suggestions take over.
    suggestions suggestions;
    set_suggestions(ctx.get_text().c_str(), 0, &suggestions);

    return 0;
}

//------------------------------------------------------------------------------
static void finish_win_f2(char_reader_result result)
{
    auto& ctx = *g_tib;
    ctx.set_message_text(nullptr);
    if (!result.success)
        return;

    const char* previous = get_previous_command();
    if (!previous)
    {
        tib::ding();
        return;
    }

    int32 old_point = 0;
    adjust_point_point(old_point, ctx.get_caret(), previous);
    if (!previous[old_point])
        return;

    int32 end_point = old_point;
    const int32 count = adjust_point_keyseq(end_point, result.utf8.c_str(), previous);
    if (end_point <= old_point)
        return;

    int32 del_point = ctx.get_caret();
    adjust_point_delta(del_point, count, ctx.get_text().c_str());

    str_moveable copy;
    copy.concat(previous + old_point, end_point - old_point);
    ctx.begin_undo_group();
    ctx.remove_text(ctx.get_caret(), del_point);
    ctx.insert_text(copy.c_str());
    ctx.end_undo_group();
}

//------------------------------------------------------------------------------
int32_t win_f2(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!read_one_codepoint(finish_win_f2))
    {
        tib::ding();
        return 0;
    }

    str<> tmp;
    tib::cstring msg;
    msg.append_color(apply_override_input_background(get_popup_colors(), tmp));
    msg.append("(enter char to copy up to: )");
    msg.append_color(ctx.get_color_table()->get_color(tib::color_element::base));
    msg.append(" ");
    ctx.set_message_text(msg.c_str());
    return 0;
}

//------------------------------------------------------------------------------
int32_t win_f3(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.set_numeric_argument(999999);
    return win_f1(ctx, 0, nullptr, nullptr);
}

//------------------------------------------------------------------------------
static void finish_win_f4(char_reader_result result)
{
    auto& ctx = *g_tib;
    ctx.set_message_text(nullptr);
    if (!result.success)
        return;

    const int32 caret = ctx.get_caret();
    int32 end_point = caret;
    adjust_point_keyseq(end_point, result.utf8.c_str(), ctx.get_text().c_str());
    if (end_point > caret)
        ctx.remove_text(caret, end_point);
}

//------------------------------------------------------------------------------
int32_t win_f4(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!read_one_codepoint(finish_win_f4))
    {
        tib::ding();
        return 0;
    }

    str<> tmp;
    tib::cstring msg;
    msg.append_color(apply_override_input_background(get_popup_colors(), tmp));
    msg.append("(enter char to delete up to: )");
    msg.append_color(ctx.get_color_table()->get_color(tib::color_element::base));
    msg.append(" ");
    ctx.set_message_text(msg.c_str());
    return 0;
}

//------------------------------------------------------------------------------
int32_t win_f6(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.insert_text("\x1a");
    return 0;
}

//------------------------------------------------------------------------------
int32_t win_f7(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    history_infos hi;
    const int32 total = hi.make();
    if (!total)
    {
ding:
        tib::ding();
        return 0;
    }

    const popup_results results = hi.activate_history_text_list(true/*win_history*/);

    switch (results.m_result)
    {
    case popup_result::cancel:
        break;
    case popup_result::error:
        goto ding;
    case popup_result::use:
    case popup_result::select:
        {
            replace_from_history(results.m_index);

            display_readline();
            if (results.m_result == popup_result::use)
                clink_accept_line(ctx, 0, nullptr, nullptr);
        }
        break;
    }

    return 0;
}

//------------------------------------------------------------------------------
static void update_win_f9_message(int32 number)
{
    str<> tmp;
    tib::cstring msg;
    msg.append_color(apply_override_input_background(get_popup_colors(), tmp));
    msg.append("(enter history number: ");
    if (number >= 0)
    {
        str<16> digits;
        digits.format("%d", number);
        msg.append(digits.c_str(), digits.length());
    }
    msg.append(")");
    msg.append_color(g_tib->get_color_table()->get_color(tib::color_element::base));
    msg.append(" ");
    g_tib->set_message_text(msg.c_str());
}

//------------------------------------------------------------------------------
static void finish_win_f9(read_number_result result)
{
    g_tib->set_message_text(nullptr);
    if (!result.success || result.number <= 0)
        return;

    history_list* list = history_list::get();
    if (!list || list->length() <= 0)
        return;

    const int32 index = min<uint32>(result.number - 1, list->length() - 1);
    const char* line = list->get_line(index, history_text::general);
    if (!line)
        return;

    g_tib->begin_undo_group();
    g_tib->remove_text(0, g_tib->get_length());
    g_tib->set_caret(0);
    g_tib->insert_text(line);
    g_tib->end_undo_group();
}

//------------------------------------------------------------------------------
int32_t win_f9(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!read_number(finish_win_f9, update_win_f9_message))
        tib::ding();
    return 0;
}



//------------------------------------------------------------------------------
static int32_t kill_worker(tib::editor_context& ctx, bool forward, uint8_t word, bool copy=false) noexcept
{
    const auto line = ctx.get_text();

    if (ctx.has_selection())
    {
        tib::add_to_kill_ring(-1, line.c_str() + ctx.get_sel_begin(), ctx.get_sel_end() - ctx.get_sel_begin());
        ctx.del();
        return 0;
    }

    const tib::textpos_t orig_caret = ctx.get_caret();

    // Readline seems to be inconsistent about when it dings, but mimic them.
    if (!forward && !word && !copy)
    {
        tib::ding();
        return 0;
    }

    ctx.set_caret(orig_caret);

    auto inverted = (word ? (forward ? tib::backward_word : tib::forward_word)
                          : (forward ? tib::begin_of_line : tib::end_of_line));

    if (copy && word)
        inverted(ctx, 0, nullptr, nullptr);

    const tib::textpos_t c1 = ctx.get_caret();

    tib::do_with_numeric_argument(ctx, 0, nullptr, nullptr, inverted, [&]() {
        if (word)
        {
            return forward ? ctx.move_right(word) : ctx.move_left(word);
        }
        else
        {
            forward ? ctx.end_of_input(word) : ctx.begin_of_input(word);
            return false;
        }
    }, tib::NO_DING);

    const tib::textpos_t c2 = ctx.get_caret();

    const tib::textpos_t start = min(c1, c2);
    const tib::textpos_t end = max(c1, c2);
    tib::add_to_kill_ring((c1 < c2), line.c_str() + start, end - start);

    if (copy)
    {
        ctx.set_caret(orig_caret);
    }
    else if (start != end)
    {
        ctx.begin_undo_group();
        ctx.remove_text(start, end);
        ctx.set_mark(start);
        ctx.end_undo_group();
    }
    return 0;
}

//------------------------------------------------------------------------------
int32_t backward_kill_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return kill_worker(ctx, false/*forward*/, true/*word*/);
}

//------------------------------------------------------------------------------
int32_t forward_kill_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return kill_worker(ctx, true/*forward*/, true/*word*/);
}

//------------------------------------------------------------------------------
int32_t backward_kill_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return kill_worker(ctx, false/*forward*/, false/*word*/);
}

//------------------------------------------------------------------------------
int32_t forward_kill_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return kill_worker(ctx, true/*forward*/, false/*word*/);
}

//------------------------------------------------------------------------------
int32_t kill_full_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto line = ctx.get_text();

    tib::add_to_kill_ring(-1, line.c_str(), line.length());

    if (!line.empty())
    {
        ctx.begin_undo_group();
        ctx.remove_text(0, ~0);
        ctx.set_mark(0);
        ctx.end_undo_group();
    }
    return 0;
}

//------------------------------------------------------------------------------
int32_t copy_backward_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return kill_worker(ctx, false/*forward*/, true/*word*/, true/*copy*/);
}

//------------------------------------------------------------------------------
int32_t copy_forward_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return kill_worker(ctx, true/*forward*/, true/*word*/, true/*copy*/);
}

//------------------------------------------------------------------------------
static int32_t kill_region_worker(tib::editor_context& ctx, bool copy) noexcept
{
    const auto line = ctx.get_text();

    const tib::textpos_t c1 = ctx.get_caret();
    const tib::textpos_t c2 = ctx.has_selection() ? ctx.get_anchor() : ctx.get_mark();

    const tib::textpos_t start = min(c1, c2);
    const tib::textpos_t end = max(c1, c2);
    tib::add_to_kill_ring(-1, line.c_str() + start, end - start);

    if (!copy && start != end)
    {
        ctx.begin_undo_group();
        ctx.remove_text(start, end);
        ctx.set_mark(start);
        ctx.end_undo_group();
    }
    return 0;
}

//------------------------------------------------------------------------------
int32_t kill_region(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return kill_region_worker(ctx, false/*copy*/);
}

//------------------------------------------------------------------------------
int32_t copy_region_to_kill(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return kill_region_worker(ctx, true/*copy*/);
}

//------------------------------------------------------------------------------
int32_t rubout_or_delete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const tib::textpos_t caret = ctx.get_caret();
    if (caret == ctx.get_length())
        return tib::del_char_left(ctx, 0, nullptr, nullptr);
    else
        return tib::del_char_right(ctx, 0, nullptr, nullptr);
}

//------------------------------------------------------------------------------
int32_t insert_close(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // Only for use with these specific characters.
    if (key != ')' && key != ']' && key != '}')
    {
        tib::ding();
        return 0;
    }

    // Insert the character.
    const char c = char(key);
    ctx.insert_text(&c, 1, ctx.get_overwrite_mode());

    // An explicit argument bypasses the matching behavior.
    if (ctx.has_numeric_argument())
        return 0;

    // Redirected input bypasses the matching behavior.
    DWORD dummy;
    HANDLE h = get_std_handle(STD_INPUT_HANDLE);
    if (!h || !GetConsoleMode(h, &dummy))
        return 0;

    // Determine the matching opening character.
    const char o = (c == ')' ? '(' :
                    c == ']' ? '[' :
                    c == '}' ? '{' : 0);
    assert(o);
    if (!o)
    {
        tib::ding();
        return 0;
    }

    // Find the matching opening character.
    int32_t pending = -1;
    tib::textpos_t paren = ctx.get_caret() - 2; // -1 is the closing character.
    for (const auto text = ctx.get_text().c_str(); paren > 0; --paren)
    {
        if (text[paren] == c)
            --pending;
        else if (text[paren] == o)
            ++pending;
        if (!pending)
            break;
    }

    // No match?
    if (pending)
        return 0;

    // Any input available?
    if (tib::term_in_available(0))
        return 0;

    // Remember the caret position.
    const auto caret = ctx.get_caret();
#if 0
    const auto top = ctx.get_top();
    const auto left = ctx.get_left();
#endif

    // Go to the matching paren and update the display.
    ctx.set_caret(paren);
    ctx.display();

    // The cursor is visible on the matching paren while waiting briefly for
    // input.
    {
        const auto was_visible = show_cursor(1);

        tib::term_in_available(500);

        if (!was_visible)
            show_cursor(0);
    }

    // Restore the caret position.
    ctx.set_caret(caret);
#if 0
    ctx.set_top(top);
    ctx.set_left(left);
#endif
    return 0;
}

//------------------------------------------------------------------------------
int32_t insert_comment(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const char* comment = _rl_comment_begin ? _rl_comment_begin : "::";
    const size_t comment_len = strlen(comment);
    ctx.begin_undo_group();
    ctx.begin_of_input();
    if (ctx.has_numeric_argument() && strnicmp(ctx.get_text().c_str(), comment, comment_len) == 0)
        ctx.remove_text(0, comment_len);
    else
        ctx.insert_text(_rl_comment_begin ? _rl_comment_begin : "::");
    ctx.end_undo_group();
    return clink_accept_line(ctx, 0, nullptr, nullptr);
}

//------------------------------------------------------------------------------
int32_t unix_filename_rubout(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const tib::textpos_t end = ctx.get_caret();
    if (end == 0)
    {
        tib::ding();
        return 0;
    }

    const char* line = ctx.get_text().c_str();
    const char* p = line + end - 1;

    auto count = max(1, ctx.get_numeric_argument());
    while (count--)
    {
        // Retreat through spaces.
        while (p >= line && *p == ' ')
            --p;

        // Retreat through path separators.
        while (p >= line && path::is_separator(*p))
            --p;

        // Retreat through anything other than spaces or path separators.
        while (p >= line && *p != ' ' && !path::is_separator(*p))
            --p;
    }

    ++p;
    assert(p >= line);

    const tib::textpos_t start = tib::textpos_t(p - line);
    tib::add_to_kill_ring(false, line + start, end - start);

    if (end != start)
    {
        ctx.begin_undo_group();
        ctx.remove_text(start, end);
        ctx.set_mark(start);
        ctx.end_undo_group();
    }
    return 0;
}

//------------------------------------------------------------------------------
int32_t unix_line_discard(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const tib::textpos_t end = ctx.get_caret();
    if (end == 0)
    {
        tib::ding();
        return 0;
    }

    tib::add_to_kill_ring(false, ctx.get_text().c_str(), end);

    if (end)
    {
        ctx.begin_undo_group();
        ctx.remove_text(0, end);
        ctx.set_mark(0);
        ctx.end_undo_group();
    }
    return 0;
}

//------------------------------------------------------------------------------
int32_t unix_word_rubout(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const tib::textpos_t end = ctx.get_caret();
    if (end == 0)
    {
        tib::ding();
        return 0;
    }

    const char* line = ctx.get_text().c_str();
    const char* p = line + end - 1;

    auto count = max(1, ctx.get_numeric_argument());
    while (count--)
    {
        // Retreat through spaces.
        while (p >= line && *p == ' ')
            --p;

        // Retreat through non-spaces.
        while (p >= line && *p != ' ')
            --p;
    }

    ++p;
    assert(p >= line);

    const tib::textpos_t start = tib::textpos_t(p - line);
    tib::add_to_kill_ring(false, line + start, end - start);

    if (end != start)
    {
        ctx.begin_undo_group();
        ctx.remove_text(start, end);
        ctx.set_mark(start);
        ctx.end_undo_group();
    }
    return 0;
}

//------------------------------------------------------------------------------
int32_t yank(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!tib::get_kill_ring_count())
    {
        tib::abort(ctx, key, name, resolved);
        return 0;
    }

    ctx.begin_undo_group();
    ctx.set_mark(ctx.get_caret());
    ctx.insert_text(tib::get_kill_ring_text(tib::get_kill_ring_index()));
    ctx.end_undo_group();
    return 0;
}

//------------------------------------------------------------------------------
static int32_t do_yank_arg(tib::editor_context& ctx, int32_t count, int32_t history_skip, const std::function<void()>* before_insert=nullptr) noexcept
{
    history_list* list = history_list::get();
    const char* line = list->get_line(list->get_index() - history_skip - 1, history_text::general);
    if (!line)
    {
        tib::ding();
        return 1;
    }

    char* arg = history_arg_extract(count, count, line);
    if (!arg || !*arg)
    {
        free(arg);
        tib::ding();
        return 1;
    }

    ctx.begin_undo_group();
    ctx.set_mark(ctx.get_caret());
    if (before_insert && *before_insert)
        (*before_insert)();
    ctx.insert_text(arg);
    ctx.end_undo_group();
    free(arg);
    return 0;
}

//------------------------------------------------------------------------------
int32 vi_do_yank_arg(tib::editor_context& ctx, int32 count, const std::function<void()>& before_insert)
{
    return do_yank_arg(ctx, count, 0, &before_insert);
}

//------------------------------------------------------------------------------
int32_t yank_last_arg(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    static int32_t history_skip = 0;
    static int32_t count = '$';
    static int32_t direction = 1;
    static bool undo_needed = false;

    if (ctx.get_last_command_func() != yank_last_arg)
    {
        history_skip = 0;
        count = ctx.has_numeric_argument() ? ctx.get_numeric_argument() : '$';
        direction = 1;
    }
    else
    {
        if (undo_needed)
            ctx.undo();
        if (ctx.get_numeric_argument() < 0)
            direction = -direction;
        history_skip = max(0, history_skip + direction);
    }

    const auto ret = do_yank_arg(ctx, count, history_skip);
    undo_needed = (ret == 0);
    return ret;
}

//------------------------------------------------------------------------------
int32_t yank_nth_arg(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_yank_arg(ctx, ctx.get_numeric_argument(), 0);
}

//------------------------------------------------------------------------------
int32_t yank_pop(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto index = tib::get_kill_ring_index();
    const auto len = tib::get_kill_ring_text_length(index);
    tib::editor_command_func_t last_command = ctx.get_last_command_func();
    if (!len || (last_command != yank && last_command != yank_pop))
    {
nope:
        tib::abort(ctx, key, name, resolved);
        return 0;
    }

    const auto text = tib::get_kill_ring_text(index);
    const auto line = ctx.get_text().c_str();
    const auto caret = ctx.get_caret();
    if (len > caret || strncmp(line + caret - len, text, len) != 0)
        goto nope;

    ctx.begin_undo_group();
    ctx.remove_text(caret - len, caret);
    tib::pop_kill_ring_index();
    auto ret = yank(ctx, 0, nullptr, nullptr);
    ctx.end_undo_group();
    return ret;
}

//------------------------------------------------------------------------------
int32_t re_read_init_file(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    extern void initialise_readline(bool no_user=false, bool preserve_editing_mode=true);
    end_prompt(true/*crlf*/);
    initialise_readline(false/*no_user*/, false/*preserve_editing_mode*/);
    rl_reset_line_state();
    return 0;
}

//------------------------------------------------------------------------------
int32_t refresh_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // Force redrawing the last line of the prompt and the input line, in case
    // something else overwrote them.  Don't use force_redisplay_readline();
    // it also prints the prompt prefix, which is only appropriate when the
    // cursor is where a new prompt should start.
    ctx.force_redisplay();
    force_suggestion_list_redisplay();
    want_redisplay_readline();
    maybe_redisplay_readline();
    ctx.clear_auto_deactivate_mark();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_tilde_expand(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto line = ctx.get_text().c_str();
    const auto end = ctx.get_length();
    auto caret = ctx.get_caret();
    auto start = caret;

    // If the caret is immediately after a tilde, then expand the rest of the
    // word.  Otherwise, retreat to find a tilde at the beginning of a word.
    if (caret && line[caret - 1] == '~')
    {
        start = caret - 1;
    }
    else
    {
        // Retreat through non-spaces and non-quotes.
        while (start && line[start - 1] != ' ' && line[start - 1] != '"')
            --start;
    }

    // No tilde?  Easy out.
    if (line[start] != '~')
        return 0;

    // Advance through non-spaces and non-quotes.
    while (caret < end && line[caret] != ' ' && line[caret] != '"')
        ++caret;

    // Get the word.
    tib::cstring word;
    word.set(line + start, caret - start);

    // Expand it.
    char* expanded = tilde_expand(word.c_str());
    ctx.begin_undo_group();
    ctx.remove_text(start, caret);
    ctx.insert_text(expanded);
    ctx.end_undo_group();
    free(expanded);
    return 0;
}

//------------------------------------------------------------------------------
int32_t clear_display(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // Cursor to top-left, clear screen, clear scrollback buffer.
    tib::term_out(CSI(H) CSI(2J) CSI(3J));

    reset_display_readline();
    rl_forced_update_display();
    ctx.clear_auto_deactivate_mark();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clear_screen(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (ctx.has_numeric_argument())
        return refresh_line(ctx, 0, nullptr, nullptr);

    // Cursor to top-left, clear screen.
    tib::term_out(CSI(H) CSI(2J));

    reset_display_readline();
    rl_forced_update_display();
    ctx.clear_auto_deactivate_mark();
    return 0;
}

//------------------------------------------------------------------------------
int32_t complete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (rl_inhibit_completion)
        return tib::self_insert(ctx, key, nullptr, nullptr);

    return do_rl_command(rl_complete, key);
}

//------------------------------------------------------------------------------
int32_t possible_completions(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_rl_command(rl_possible_completions, key);
}

//------------------------------------------------------------------------------
int32_t insert_completions(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_rl_command(rl_insert_completions, key);
}

//------------------------------------------------------------------------------
int32_t menu_complete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_rl_command(rl_menu_complete, key);
}

//------------------------------------------------------------------------------
int32_t backward_menu_complete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_rl_command(rl_backward_menu_complete, key);
}

//------------------------------------------------------------------------------
int32_t old_menu_complete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_rl_command(rl_old_menu_complete, key);
}

//------------------------------------------------------------------------------
int32_t backward_old_menu_complete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_rl_command(rl_backward_old_menu_complete, key);
}

//------------------------------------------------------------------------------
int32_t tab_insert(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.insert_text(" ", 1);
    return 0;
}

//------------------------------------------------------------------------------
int32_t dump_variables(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_rl_command(rl_dump_variables, key);
    return 0;
}

//------------------------------------------------------------------------------
int32_t delete_or_show_completions(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (g_tib->get_caret() && g_tib->get_caret() == g_tib->get_length())
        return possible_completions(ctx, key, nullptr, nullptr);
    else
        return tib::del_char_right(ctx, key, nullptr, nullptr);
}

//------------------------------------------------------------------------------
int32_t delete_horizontal_space(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto line = ctx.get_text().c_str();
    const auto end = ctx.get_text().length();
    auto caret = ctx.get_caret();
    auto count = 0;

    while (caret && line[caret - 1] == ' ')
        --caret;
    while (caret < end && line[caret] == ' ')
        ++caret, ++count;

    if (count)
        ctx.remove_text(caret - count, caret);
    return 0;
}

//------------------------------------------------------------------------------
int32_t skip_csi_sequence(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    while (true)
    {
        const auto cin = g_key_dispatcher.read_input(false/*wait*/);
        if (cin < 0)
            return 0;
        if (cin < 0x20 || cin >= 0x40)
            return 0;
    }
}

//------------------------------------------------------------------------------
int32_t print_last_kbd_macro(tib::editor_context&, int32_t, const char*, const tib::resolved_binding* resolved) noexcept
{
    const auto recorder = resolved ? resolved->get_macro_recorder() : nullptr;
    if (!recorder || !recorder->has_last_kbd_macro())
    {
        tib::ding();
        return 0;
    }

    char* text = _rl_untranslate_macro_value((char*)recorder->get_last_kbd_macro().c_str(), 1);

    end_prompt(true/*crlf*/);
    tib::term_out(text, strlen(text));
    tib::term_out("\n");
    // rl_reset_line_state();

    free(text);
    return 0;
}



//------------------------------------------------------------------------------
static bool s_globbing_wild = false;
static bool s_literal_wild = false;
bool is_globbing_wild() { return s_globbing_wild; }
bool is_literal_wild() { return s_literal_wild; }

//------------------------------------------------------------------------------
static int32 glob_completion_internal(int32 what_to_do)
{
    s_globbing_wild = true;
    if (!rl_explicit_arg)
        s_literal_wild = true;

    rl_complete_internal(what_to_do);
    return 0;
}

//------------------------------------------------------------------------------
int32_t glob_complete_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    rl_sync_with_clink sync;

    if (rl_editing_mode == emacs_mode)
        rl_explicit_arg = 1; /* force `*' append */

    glob_completion_internal(rl_completion_mode((rl_command_func_t*)glob_complete_word));
    return 0;
}

//------------------------------------------------------------------------------
int32_t glob_expand_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    rl_sync_with_clink sync;
    return glob_completion_internal('*');
}

//------------------------------------------------------------------------------
int32_t glob_list_expansions(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    rl_sync_with_clink sync;
    return glob_completion_internal('?');
}



//------------------------------------------------------------------------------
static int32_t execute_named_command_accept(tib::editor_context& ctx, int32_t key, const char*, const tib::resolved_binding*) noexcept
{
    tib::cstring command;
    if (ctx.accept_read_parameter(command))
    {
        if (const auto func = ctx.find_available_command(command.c_str()))
        {
            const auto resolved = make_named_command_binding(command.c_str());
            return func(ctx, key, command.c_str(), &resolved);
        }
    }
    tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
static int32_t execute_named_command_ding(tib::editor_context& ctx, int32_t key, const char*, const tib::resolved_binding*) noexcept
{
    tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t execute_named_command(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    static const tib::editor_command c_commands[] =
    {
        { "readstr-complete", readstr_complete },
        { "readstr-ding-cancel", readstr_ding_cancel },
        { "execute-named-command-accept", execute_named_command_accept },
        // Disallow quoted-insert, otherwise it can be used to insert a space,
        // which breaks completion.
        { "quoted-insert", execute_named_command_ding },
    };

    ctx.exclude_from_last_command();

    auto bindings = std::make_shared<tib::key_table>();
    bindings->add("\r", tib::binding_target_func("execute-named-command-accept"));
    bindings->add(" ", tib::binding_target_func("readstr-complete"));

    struct named_command_request : tib::parameter_request
    {
        typedef tib::parameter_request base;
        void on_end(tib::editor_context& ctx, bool canceled) override
        {
            base::on_end(ctx, canceled);
            override_last_command(nullptr, nullptr, true);
            s_reading_named_command = false;
            reset_generate_matches();
        }
    };

    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(std::move(bindings));
    auto request = std::make_shared<named_command_request>();
    request->prompt.set("!");
    request->bindings = std::move(tables);
    request->set_commands(c_commands);

    if (ctx.start_read_parameter(request))
    {
        s_reading_named_command = true;
        reset_generate_matches();
    }
    else
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t edit_and_execute_command(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    str<> line;
    if (ctx.has_numeric_argument())
    {
        history_list* list = history_list::get();
        const char* h = list->get_line(ctx.get_numeric_argument() - 1, history_text::general);
        if (!h)
        {
            tib::ding();
            return 0;
        }
        line = h;
    }
    else
    {
        line.concat(g_rl_buffer->get_buffer(), g_rl_buffer->get_length());
        if (!do_add_history(line.c_str(), true/*apply_dupe_mode*/))
        {
            tib::ding();
            return 0;
        }
    }

    str_moveable tmp_file;
    FILE* file = os::create_temp_file(&tmp_file);
    if (!file)
    {
LDing:
        tib::ding();
        return 0;
    }

    if (fputs(line.c_str(), file) < 0)
    {
        fclose(file);
LUnlinkFile:
        unlink(tmp_file.c_str());
        goto LDing;
    }
    fclose(file);
    file = nullptr;

    // Save and reset console state.
    HANDLE std_handles[2] = { GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE) };
    DWORD prev_mode[2];
    static_assert(_countof(std_handles) == _countof(prev_mode), "array sizes must match");
    for (size_t i = 0; i < _countof(std_handles); ++i)
        GetConsoleMode(std_handles[i], &prev_mode[i]);
    SetConsoleMode(std_handles[0], (prev_mode[0] | ENABLE_PROCESSED_INPUT) & ~(ENABLE_WINDOW_INPUT|ENABLE_MOUSE_INPUT));
    debug_show_console_mode(&prev_mode[0]);
    bool was_visible = show_cursor(true);

    {
        // Signals while the editor runs belong to the editor, not to Clink.
        ctrlevent_scope ignore(ctrlevent_mode::ignore);

        // Build editor command.
        str<> editor;
        str_moveable command;
        const char* const qs = (strpbrk(tmp_file.c_str(), rl_filename_quote_characters)) ? "\"" : "";
        if ((!os::get_env("VISUAL", editor) && !os::get_env("EDITOR", editor)) || editor.empty())
            editor = "%systemroot%\\system32\\notepad.exe";
        command.format("%s %s%s%s", editor.c_str(), qs, tmp_file.c_str(), qs);

        // Execute editor command.
        wstr_moveable wcommand(command.c_str());
        const int32 exit_code = _wsystem(wcommand.c_str());

        // Restore console state.
        show_cursor(was_visible);
        prev_mode[0] = cleanup_console_input_mode(prev_mode[0]);
        for (size_t i = 0; i < _countof(std_handles); ++i)
            SetConsoleMode(std_handles[i], prev_mode[i]);
        debug_show_console_mode();

        // Was the editor launched successfully?
        if (exit_code < 0)
            goto LUnlinkFile;
    }

    // Read command(s) from temp file.
    line.clear();
    wstr_moveable wtmp_file(tmp_file.c_str());
    file = _wfopen(wtmp_file.c_str(), L"rt");
    if (!file)
        goto LUnlinkFile;
    char buffer[4096];
    while (true)
    {
        const int32 len = fread(buffer, 1, sizeof(buffer), file);
        if (len <= 0)
            break;
        line.concat(buffer, len);
    }
    fclose(file);

    // Trim trailing newlines to avoid redundant blank commands.  Ensure a final
    // newline so all lines get executed (otherwise it will go into edit mode).
    while (line.length() && line.c_str()[line.length() - 1] == '\n')
        line.truncate(line.length() - 1);
    line.concat("\n");

    // Split into multiple lines.
    std::list<str_moveable> overflow;
    strip_crlf(line.data(), overflow, paste_crlf_crlf, nullptr);
    strip_wakeup_chars(line);

    // Replace the input line with the content from the temp file.
    g_rl_buffer->begin_undo_group();
    g_rl_buffer->remove(0, ~0);
    if (!line.empty())
        g_rl_buffer->insert(line.c_str());
    g_rl_buffer->end_undo_group();

    // Queue any additional lines.
    enqueue_lines(overflow);

    // Accept the input and execute it.
    display_readline();
    clink_accept_line(ctx, 0, nullptr, nullptr);

    return 0;
}

//------------------------------------------------------------------------------
int32_t magic_space(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    str<> in;
    str<> out;

    const auto caret = g_rl_buffer->get_cursor();
    in.concat(g_rl_buffer->get_buffer(), caret);
    if (expand_history(in.c_str(), out))
    {
        g_rl_buffer->begin_undo_group();
        g_rl_buffer->remove(0, caret);
        g_rl_buffer->set_cursor(0);
        if (!out.empty())
            g_rl_buffer->insert(out.c_str());
        g_rl_buffer->end_undo_group();
    }

    tib::self_insert(ctx, ' ', nullptr, nullptr);
    return 0;
}

//------------------------------------------------------------------------------
static int32_t search_char(tib::editor_context& ctx, int32_t count) noexcept
{
    bool r = read_one_codepoint([&ctx, count](char_reader_result result) mutable
    {
        if (!result.success)
            return;

        const auto& text = ctx.get_text();
        const auto direction = count < 0 ? -1 : 1;
        auto point = ctx.get_caret();
        while (count)
        {
            if (!tib::pos_mover(text.c_str(), text.length(), point, direction > 0, 0) ||
                point == text.length())
            {
                tib::ding();
                break;
            }

            if (point + result.utf8.length() <= text.length() &&
                memcmp(text.c_str() + point, result.utf8.c_str(), result.utf8.length()) == 0)
            {
                ctx.set_caret(point);
                count -= direction;
            }
        }
    });

    if (!r)
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t char_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return search_char(ctx, ctx.get_numeric_argument());
}

//------------------------------------------------------------------------------
int32_t backward_char_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return search_char(ctx, -ctx.get_numeric_argument());
}



//------------------------------------------------------------------------------
struct alert_char
{
    char32_t        ucs;
    char32_t        ucs2;
    const char*     text;
    uint32          len;
};

//------------------------------------------------------------------------------
static void list_ambiguous_codepoints(const char* tag, const std::vector<alert_char>& chars)
{
    static const char red[] = "\x1b[1;91;40m";
    static const char norm[] = "\x1b[m";

    str<> s;
    str<> tmp;

    s << "  " << tag << ":\n";
    tib::term_out(s.c_str(), s.length());

    for (alert_char ac : chars)
    {
        // Print formatted string.

        if (ac.ucs2)
            s.format("        Unicode: %s0x%04X 0x%04X%s, UTF8", red, ac.ucs, ac.ucs2, norm);
        else
            s.format("        Unicode: %s0x%04X%s, UTF8", red, ac.ucs, norm);
        for (uint32 i = 0; i < ac.len; ++i)
        {
            tmp.format(" %s0x%02.2X%s", red, uint8(ac.text[i]), norm);
            s.concat(tmp.c_str(), tmp.length());
        }
        tmp.format(", reported width %s%d%s", red, clink_wcswidth(ac.text, ac.len), norm);
        s << tmp << ", text \"" << red;
        s.concat(ac.text, ac.len);
        s << norm << "\"\n";
        tib::term_out(s.c_str(), s.length());

        // Log plain text string.

        ecma48_state state;
        ecma48_iter iter(s.c_str(), state);
        tmp.clear();

        while (const ecma48_code& code = iter.next())
            if (code.get_type() == ecma48_code::type_chars)
                tmp.concat(code.get_pointer(), code.get_length());

        tmp.trim();

        LOG("%s", tmp.c_str());
    }
}

//------------------------------------------------------------------------------
static void list_problem_codes(const std::vector<prompt_problem_details>& problems)
{
    static const char err[] = "\x1b[1;91;40m";
    static const char wrn[] = "\x1b[1;93;40m";
    static const char norm[] = "\x1b[m";

    str<> s;
    str<> tmp;

    for (auto const& problem : problems)
    {
        // Print formatted string.

        const char* color = (problem.type & BIT_PROMPT_PROBLEM) ? err : wrn;

        s.clear();
        s << "        " << color;
        if (problem.type & BIT_PROMPT_PROBLEM)
            s << "Problem:";
        else
            s << "Warning:";
        s << norm << " at offset ";

        tmp.format("%d", problem.offset);
        s << tmp.c_str() << ", text \"" << color;

        {
            str_iter iter(problem.code.c_str());
            const char* seq = iter.get_pointer();
            while (int32 c = iter.next())
            {
                if (c < 0x20)
                {
                    char ctrl[2] = { '^', char(c + 0x40) };
                    s.concat(ctrl, 2);
                }
                else if (c >= 0x7f && c < 0xa0)
                {
                    s.concat("^?", 2);
                }
                else
                {
                    s.concat(seq, int32(iter.get_pointer() - seq));
                }
                seq = iter.get_pointer();
            }
        }

        s << norm << "\"\n";
        tib::term_out(s.c_str(), s.length());

        // Log plain text string.

        {
            ecma48_state state;
            ecma48_iter iter(s.c_str(), state);
            tmp.clear();

            while (const ecma48_code& code = iter.next())
                if (code.get_type() == ecma48_code::type_chars)
                    tmp.concat(code.get_pointer(), code.get_length());
        }

        tmp.trim();
        LOG("%s", tmp.c_str());
    }
}

//------------------------------------------------------------------------------
static void analyze_char_widths(const char* s, std::vector<alert_char>& cjk)
{
    if (!s)
        return;

    // Escape codes can contain arbitrary text (e.g. titles or hyperlinks), but
    // only displayed text is relevant.
    ecma48_state state;
    ecma48_iter code_iter(s, state);
    while (const ecma48_code& code = code_iter.next())
    {
        if (code.get_type() != ecma48_code::type_chars)
            continue;

        str_iter iter(code.get_pointer(), code.get_length());
        while (true)
        {
            const char* const text = iter.get_pointer();
            const int32 c = iter.next();
            if (!c)
                break;

            const int32 kind = test_ambiguous_width_char(c);
            if (kind)
            {
                alert_char ac = {};
                ac.ucs = c;
                ac.text = text;
                ac.len = uint32(iter.get_pointer() - text);
                cjk.push_back(ac);
            }
        }
    }
}

//------------------------------------------------------------------------------
// Collects non-ASCII characters in s that were measured as 2 or more columns
// wide, except ones already in wide.
static void analyze_measured_widths(const char* s, std::vector<alert_char>& wide)
{
    if (!s)
        return;

    auto contains = [](const std::vector<alert_char>& chars, char32_t c)
    {
        for (const alert_char& ac : chars)
            if (ac.ucs == c)
                return true;
        return false;
    };

    // Escape codes can contain arbitrary text (e.g. titles or hyperlinks), but
    // only displayed text is relevant.
    ecma48_state state;
    ecma48_iter code_iter(s, state);
    while (const ecma48_code& code = code_iter.next())
    {
        if (code.get_type() != ecma48_code::type_chars)
            continue;

        str_iter iter(code.get_pointer(), code.get_length());
        while (true)
        {
            const char* const text = iter.get_pointer();
            const int32 c = iter.next();
            if (!c)
                break;

            if (c < 0x80)
                continue;

            int32 width;
            if (get_measured_wcwidth(c, width) && width >= 2 && !contains(wide, c))
            {
                alert_char ac = {};
                ac.ucs = c;
                ac.text = text;
                ac.len = uint32(iter.get_pointer() - text);
                wide.push_back(ac);
            }
        }
    }
}

//------------------------------------------------------------------------------
class terminal_file : public terminal_out
{
public:
                            terminal_file(const char* file, int32 rows, int32 cols, int32 top);
    virtual                 ~terminal_file();
    virtual void            open() {}
    virtual void            begin() {}
    virtual void            end() {}
    virtual void            close() {}
    virtual void            write(const char* chars, size_t length) noexcept override;
    virtual bool            get_line_text(int32 line, str_base& out) const { return false; }
    virtual int32           get_columns() const { return m_cols; }
    virtual int32           get_rows() const { return m_rows; }
    virtual int32           get_top() const { return m_top; }
    virtual bool            get_cursor_pos(int16& x, int16& y) const { assert(false); x = y = 0; return false; }
    virtual int32           is_line_default_color(int32 line) const { assert(false); return -1; }
    virtual int32           line_has_color(int32 line, const BYTE* attrs, int32 num_attrs, BYTE mask=0xff) const { assert(false); return -1; }
    virtual int32           find_line(int32 starting_line, int32 distance, const char* text, find_line_mode mode, const BYTE* attrs=nullptr, int32 num_attrs=0, BYTE mask=0xff) const { assert(false); return -1; }

private:
    FILE* const             m_file;
    const int32             m_rows;
    const int32             m_cols;
    const int32             m_top;
};

//------------------------------------------------------------------------------
terminal_file::terminal_file(const char* file, int32 rows, int32 cols, int32 top)
: m_file(fopen(file, "w"))
, m_rows(rows)
, m_cols(cols)
, m_top(top)
{
}

//------------------------------------------------------------------------------
terminal_file::~terminal_file()
{
    if (m_file)
        fclose(m_file);
}

//------------------------------------------------------------------------------
void terminal_file::write(const char* chars, size_t length) noexcept
{
    if (m_file)
        fwrite(chars, length, 1, m_file);
}

//------------------------------------------------------------------------------
extern void task_manager_diagnostics();
static void do_clink_diagnostics(bool include_settings=false)
{
    static char bold[] = "\x1b[1m";
    static char norm[] = "\x1b[m";
    static char err[] = "\x1b[1;91;40m";
    static char lf[] = "\n";

    str<> t;
    const char* p;
    const int32 spacing = 16;
    const bool has_explicit_nonzero_arg = (g_tib && g_tib->has_numeric_argument() && g_tib->get_numeric_argument());

    int32 id = 0;
    host_context context;
    host_get_app_context(id, context);

    str<> _lambda_s;
    auto print_heading = [&](const char* text)
    {
        _lambda_s.clear();
        _lambda_s << bold << text << ":" << norm << lf;
        tib::term_out(_lambda_s.c_str(), _lambda_s.length());
    };
    auto print_value = [&](const char* name, const char* value)
    {
        if (value && *value)
        {
            _lambda_s.format("  %-*s  %s\n", spacing, name, value);
            tib::term_out(_lambda_s.c_str(), _lambda_s.length());
        }
    };

    // Version and binaries dir.

    print_heading("version");

    print_value("version", CLINK_VERSION_STR_WITH_BRANCH);
#ifdef DEBUG
    print_value("flavor", "DEBUG");
#endif
    print_value("binaries", context.binaries.c_str());

    if (has_explicit_nonzero_arg)
        print_value("architecture", AS_STR(ARCHITECTURE_NAME));

    // Session info.

    print_heading("session");

    t.format("%d", id);
    print_value("session", t.c_str());
    print_value("profile", context.profile.c_str());
    print_value("log", file_logger::get_path());    // ACTUAL FILE IN USE.
    print_value("default_settings", context.default_settings.c_str());

    settings::get_settings_file(t);
    print_value("settings", t.c_str());             // ACTUAL FILE IN USE.

    history_database* history = history_database::get();
    if (history)
    {
        history->get_history_path(t);
        print_value("history", t.c_str());          // ACTUAL FILE IN USE.
    }

    print_value("scripts", context.scripts.c_str());
    print_value("default_inputrc", context.default_inputrc.c_str());
    print_value("inputrc", rl_get_last_init_file());    // ACTUAL FILE IN USE.

    // Language info.

    const DWORD cpid = GetACP();
    const DWORD chcp = GetConsoleCP();
    if (has_explicit_nonzero_arg || cpid != 1252 || chcp != 437)
    {
        print_heading("language");

        t.format("%u", cpid);
        print_value("codepage", t.c_str());

        t.format("%u", chcp);
        print_value("console codepage", t.c_str());

        const DWORD kbid = LOWORD(GetKeyboardLayout(0));
        t.format("%u", kbid);
        print_value("keyboard langid", t.c_str());

        WCHAR wide_layout_name[KL_NAMELENGTH * 2];
        if (!GetKeyboardLayoutNameW(wide_layout_name))
            wide_layout_name[0] = 0;
        t = wide_layout_name;
        print_value("keyboard layout", t.c_str());
    }

    // Terminal info.

    const char* const ansicon_problem = get_ansicon_problem();
    if (has_explicit_nonzero_arg || ansicon_problem)
    {
        print_heading("terminal");

        make_found_ansi_handler_string(t);
        print_value("terminal", t.c_str());

        if (ansicon_problem)
        {
            t.format("        %sProblem:  ANSICON detected (%s).%s\n"
                     "        %sAvoid ANSICON on Windows 10 or greater; it's unnecessary,%s\n"
                     "        %sless functional, and greatly degrades performance.%s\n",
                     err, ansicon_problem, norm,
                     err, norm,
                     err, norm);
            tib::term_out(t.c_str(), t.length());
        }
    }

    host_call_lua_rl_global_function("clink._internal._diagnostics");

    task_manager_diagnostics();

    // Check for known potential ambiguous character width issues.

    str_moveable display_prompt;
    display_prompt.concat(g_prompt_prefix.c_str());
    display_prompt.concat(g_prompt.c_str());

    {
        std::vector<alert_char> cjk;
        std::vector<alert_char> wide;
        if (is_measuring_wcwidths())
        {
            analyze_measured_widths(display_prompt.c_str(), wide);
            analyze_measured_widths(g_rprompt.c_str(), wide);
        }
        else
        {
            analyze_char_widths(display_prompt.c_str(), cjk);
            analyze_char_widths(g_rprompt.c_str(), cjk);
        }

        if (cjk.size() || wide.size() || (has_explicit_nonzero_arg && is_CJK_codepage(GetConsoleOutputCP())))
        {
            print_heading("ambiguous width characters in prompt");

            str<> measure, width;
            get_east_asian_ambiguous_diagnostics(measure, width);
            print_value("measure", measure.c_str());
            print_value("assumed width", width.c_str());

            if (cjk.size())
                list_ambiguous_codepoints("CJK ambiguous characters", cjk);
            if (wide.size())
                list_ambiguous_codepoints("characters that measured as wide", wide);
            if (cjk.size() || wide.size())
            {
                tib::term_out(
                    "    The terminal may display some characters differently than the width\n"
                    "    reported by the OS, which can garble the prompt.  You may be able to\n"
                    "    improve the width problems by running 'chcp 65001', or by using other\n"
                    "    characters.  If neither of those work, please open an issue at\n"
                    "    https://github.com/chrisant996/clink/issues\n");
            }
        }
    }

    // Check for problem escape codes and characters in prompt string.

    {
        std::vector<prompt_problem_details> problems;
        prompt_contains_problem_codes(display_prompt.c_str(), &problems);

        if (!problems.empty())
        {
            print_heading("problematic codes in prompt");
            list_problem_codes(problems);
            tib::term_out(
                "    These characters in the prompt string can cause problems.  Clink will try\n"
                "    to compensate as much as it can, but for best results you may need to fix\n"
                "    the prompt string by removing the characters.\n");
        }
    }

    // Optionally include settings.

    if (include_settings)
    {
        str<> value;
        bool printed = false;
        for (auto iter = settings::first(); auto* next = iter.next();)
        {
            str<> value;
            next->get_descriptive(value);
            t.format("%s = %s\n", next->get_name(), value.c_str());
            if (!printed)
            {
                tib::term_out("\n\n");
                print_heading("clink_settings");
                printed = true;
            }
            tib::term_out(t.c_str(), t.length());
        }
    }
}

//------------------------------------------------------------------------------
int32_t clink_diagnostics(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    end_prompt(true/*crlf*/);

    do_clink_diagnostics();

    if (!ctx.has_numeric_argument() || !ctx.get_numeric_argument())
        tib::term_out("\n(Use a numeric argument for additional diagnostics; e.g. press Alt+1 first.)\n");

    rl_forced_update_display();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_diagnostics_output(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    end_prompt(true/*crlf*/);

    int32 id = 0;
    host_context context;
    host_get_app_context(id, context);

    int32 rows = 50;
    int32 cols = 80;
    int32 top = 0;
    if (!is_test_harness())
    {
        CONSOLE_SCREEN_BUFFER_INFO csbi;
        if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi))
        {
            rows = (csbi.srWindow.Bottom - csbi.srWindow.Top) + 1;
            cols = (csbi.srWindow.Right - csbi.srWindow.Left) + 1;
            top = csbi.srWindow.Top;
        }
    }

    str_moveable file;
    path::join(context.profile.c_str(), "clink.info", file);
    terminal_file out(file.c_str(), rows, cols, top);

    {
        // Because redirecting to a file, not the console.
        suppress_implicit_write_console_logging nolog;

        g_tib->set_numeric_argument(999);
        tib::display_accumulator::flush();
        tib::term_redirect(&out);

        do_clink_diagnostics(true/*include_settings*/);

        tib::display_accumulator::flush();
        tib::term_redirect(nullptr);
        g_tib->clear_numeric_argument();
    }

    str<> s;
    s.format("Clink diagnostics output written to '%s'.\n", file.c_str());
    clink_write(s.c_str(), s.length());

    rl_forced_update_display();
    return 0;
}



//------------------------------------------------------------------------------
void reset_command_states()
{
    s_globbing_wild = false;
    s_literal_wild = false;
}
