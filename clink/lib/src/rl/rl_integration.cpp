// Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "rl_integration.h"
#include "rl_commands.h"
#include "editor_module.h"
#include "line_editor_integration.h"
#include "selectcomplete_impl.h"
#include "display_readline.h"
#include "history_list.h"
#include "matches.h"

#include <core/base.h>
#include <core/debugheap.h>
#include <terminal/ecma48_iter.h>
#include <terminal/scroll.h>
#include <terminal/terminal.h>
#include <terminal/terminal_helpers.h>
#include <terminal/wcwidth.h>

extern "C" {
#include <readline/readline.h>
#include <readline/rldefs.h>
#include <readline/rlprivate.h>
extern void (*rl_fwrite_function)(FILE*, const char*, int);
extern void (*rl_fflush_function)(FILE*);
extern char* _rl_untranslate_macro_value(char* seq, int use_escapes);
extern int rl_reset_line_state(void);
}

#include <tib.h>

//------------------------------------------------------------------------------
extern "C" int _rl_search_case_fold = 1;
extern "C" int _rl_history_point_at_end_of_anchored_search = 0;
extern "C" int _rl_history_point_at_end_of_substring_search = 0;
extern "C" char* _rl_isearch_terminators = nullptr;
extern "C" int _rl_optimize_typeahead = 1;
extern "C" int _rl_history_preserve_point = 0;
extern "C" int _rl_history_saved_point = -1;
extern "C" int history_prev_use_curr = 0;
extern "C" char* history_search_delimiter_chars = nullptr;
extern "C" int _rl_enable_keypad = 1;
extern "C" int _rl_enable_meta = 1;
extern "C" int _rl_meta_flag = 1;
extern "C" int _rl_convert_meta_chars_to_ascii = 0;
extern "C" int _rl_output_meta_chars = 1;
extern "C" int rl_blink_matching_paren = 0;
extern "C" int _rl_bind_stty_chars = 1;
extern "C" int _rl_revert_all_at_newline = 1;
extern "C" char* _rl_emacs_mode_str = nullptr;
extern "C" int _rl_emacs_modestr_len = 0;
extern "C" char* _rl_vi_ins_mode_str = nullptr;
extern "C" int _rl_vi_ins_modestr_len = 0;
extern "C" char* _rl_vi_cmd_mode_str = nullptr;
extern "C" int _rl_vi_cmd_modestr_len = 0;

//------------------------------------------------------------------------------
std::shared_ptr<tib::input_box> g_tib;
std::shared_ptr<textlist_impl> g_textlist;
str_moveable g_prompt_prefix;
str_moveable g_prompt;
str_moveable g_rprompt;
static bool s_force_reload_scripts = false;

//------------------------------------------------------------------------------
const char* s_pager_color = nullptr;
const char* s_sgr_hidden_color = nullptr;
const char* s_sgr_readonly_color = nullptr;
const char* s_sgr_command_color = nullptr;
const char* s_sgr_alias_color = nullptr;
const char* s_modmark_color = nullptr;
const char* s_horizscroll_color = nullptr;
const char* s_message_color = nullptr;

//------------------------------------------------------------------------------
void reset_tib()
{
    // Initializing the input line discards its undo history, which reverts
    // the live history entry, if any.
    if (history_list* list = history_list::get())
        list->end_edit();

    g_tib->initialize();

// TODO-TIB: this is glue for integrating with what little remains of Readline.
    _rl_parsing_conditionalized_out = 0;
}

//------------------------------------------------------------------------------
bool has_modmark()
{
    const history_list* list = history_list::get();
    return (_rl_mark_modified_lines && list && list->is_live_modified());
}

//------------------------------------------------------------------------------
bool is_force_reload_scripts()
{
    return s_force_reload_scripts;
}

//------------------------------------------------------------------------------
void clear_force_reload_scripts()
{
    s_force_reload_scripts = false;
}

//------------------------------------------------------------------------------
int32 force_reload_scripts()
{
    // If this is during rl_module::dispatch_key(), that ends the edit line so
    // scripts can be reloaded.
    s_force_reload_scripts = true;
    return 0;
}



//------------------------------------------------------------------------------
void update_rl_modes_from_matches(const matches* matches, const matches_iter& iter, int32 count)
{
    switch (matches->get_suppress_quoting())
    {
    case 1: rl_filename_quoting_desired = 0; break;
    case 2: rl_completion_suppress_quote = 1; break;
    }

    rl_completion_suppress_append = matches->is_suppress_append();
    if (matches->get_append_character())
        rl_completion_append_character = matches->get_append_character();

    rl_filename_completion_desired = iter.is_filename_completion_desired();
    rl_filename_display_desired = iter.is_filename_display_desired();

    rl_command_word_completion = matches->is_command_word();

    if (!rl_filename_completion_desired && !matches->get_force_quoting())
        rl_filename_quoting_desired = 0;

#ifdef DEBUG
    if (dbg_get_env_int("DEBUG_MATCHES"))
    {
        printf("count = %d\n", count);
        printf("filename completion desired = %d (%s)\n", rl_filename_completion_desired, iter.is_filename_completion_desired().is_explicit() ? "explicit" : "implicit");
        printf("filename display desired = %d (%s)\n", rl_filename_display_desired, iter.is_filename_display_desired().is_explicit() ? "explicit" : "implicit");
        printf("command word = %d\n", rl_command_word_completion);
        printf("get word break position = %d\n", matches->get_word_break_position());
        printf("is suppress append = %d\n", matches->is_suppress_append());
        printf("get append character = %u\n", uint8(matches->get_append_character()));
        printf("get suppress quoting = %d\n", matches->get_suppress_quoting());
        printf("get force quoting = %d\n", matches->get_force_quoting());
    }
#endif
}



//------------------------------------------------------------------------------
static str_moveable s_prev_inputline;
static str_moveable s_pending_luafunc;
static bool         s_has_pending_luafunc = false;
static bool         s_has_override_last_command = false;
static uint32       s_last_func_override_counter = 0;
static str_moveable s_override_last_command_name;
static tib::editor_command_func_t s_override_last_command_func = nullptr;
static str_moveable s_last_luafunc;
static bool         s_ignore_last_command_hook = false;

//------------------------------------------------------------------------------
void set_prev_inputline(const char* line)
{
    if (line)
        set_prev_inputline(line, strlen(line));
    else
        s_prev_inputline.free();
}

//------------------------------------------------------------------------------
void set_prev_inputline(const char* line, size_t length)
{
    s_prev_inputline.clear();
    s_prev_inputline.concat(line, length);
}

//------------------------------------------------------------------------------
void set_pending_luafunc(const char* macro)
{
    dbg_ignore_scope(snapshot, "s_pending_luafunc");
    s_has_pending_luafunc = true;
    s_pending_luafunc.copy(macro);
}

//------------------------------------------------------------------------------
void override_last_command(const char* name, tib::editor_command_func_t func, bool force_when_null)
{
    assertimplies(name, *name);
    assert(!name == !func);
    ++s_last_func_override_counter;
    s_has_override_last_command = true;
    s_override_last_command_name = name;
    s_override_last_command_func = func;
    if (name || force_when_null)
    {
        rollback<bool> rb_ignore(s_ignore_last_command_hook, true);
        g_tib->set_last_command(name, func);
    }
}

//------------------------------------------------------------------------------
const char* get_last_luafunc()
{
    return s_last_luafunc.c_str();
}

//------------------------------------------------------------------------------
const char* get_effective_last_command_name()
{
    if (s_has_override_last_command)
        return s_override_last_command_name.c_str();
    if (g_tib)
        return g_tib->get_last_command_name();
    return nullptr;
}

//------------------------------------------------------------------------------
void* get_effective_last_command_func()
{
    if (s_has_override_last_command)
        return s_override_last_command_func;
    if (g_tib)
        return g_tib->get_last_command_func();
    return nullptr;
}

//------------------------------------------------------------------------------
uint32 get_last_func_override_counter()
{
    return s_last_func_override_counter;
}

//------------------------------------------------------------------------------
bool is_luafunc_command(const char* name, str_base* out)
{
    const bool is_luafunc = (name && strnicmp(name, "luafunc:", 8) == 0);

    if (!is_luafunc)
        return false;

    if (out)
    {
        out->copy(name + 8);
        out->trim();
    }

    return true;
}

//------------------------------------------------------------------------------
tib::resolved_binding make_named_command_binding(const char* name)
{
    std::shared_ptr<tib::macro_recorder> recorder;
    if (const auto* bridge = tib_terminal_bridge::get())
        recorder = bridge->get_macro_recorder();

    tib::resolved_binding resolved(recorder);
    resolved.binding_target.set_func(name);
    return resolved;
}

//------------------------------------------------------------------------------
bool luafunc_hook_func(const char* name)
{
    str<> func_name;
    if (!is_luafunc_command(name, &func_name))
        return false;

    static bool s_busy = false;
    assert(!s_busy);
    if (s_busy)
        return true;
    rollback<bool> rb_busy(s_busy, true);

    // TODO: Ideally optimize this so that it only resets match generation if
    // the Lua function triggers completion.
    reset_generate_matches();

    HANDLE std_handles[2] = { GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE) };
    DWORD prev_mode[2];
    static_assert(_countof(std_handles) == _countof(prev_mode), "array sizes must match");
    for (size_t i = 0; i < _countof(std_handles); ++i)
        GetConsoleMode(std_handles[i], &prev_mode[i]);

    if (!host_call_lua_rl_global_function(func_name.c_str()))
        tib::ding();

    const DWORD raw_prev_mode = prev_mode[0];
    prev_mode[0] = cleanup_console_input_mode(prev_mode[0]);
    for (size_t i = 0; i < _countof(std_handles); ++i)
        SetConsoleMode(std_handles[i], prev_mode[i]);
    if (raw_prev_mode != prev_mode[0])
        debug_show_console_mode();

    return true;
}

//------------------------------------------------------------------------------
void last_command_hook_func(int32 dispatched)
{
    if (s_ignore_last_command_hook)
        return;
    rollback<bool> rb_ignore(s_ignore_last_command_hook, true);

    if (s_has_override_last_command)
    {
        g_tib->set_last_command(s_override_last_command_name.c_str(), s_override_last_command_func);
        s_has_override_last_command = false;
    }

    s_last_luafunc.clear();

    if (!dispatched)
        return;

    const tib::cstring input_line = g_tib->get_text();
    const tib::textpos_t end = input_line.length();
    if (s_prev_inputline.length() != end || memcmp(s_prev_inputline.c_str(), input_line.c_str(), end))
    {
        s_prev_inputline.clear();
        s_prev_inputline.concat(input_line.c_str(), end);
        host_send_oninputlinechanged_event(s_prev_inputline.c_str());
    }

    host_send_event("onaftercommand");
    maybe_redisplay_readline();
}

//------------------------------------------------------------------------------
void apply_pending_lastfunc()
{
    if (s_has_override_last_command)
    {
        assert(g_tib);
        if (g_tib)
        {
            rollback<bool> rb_ignore(s_ignore_last_command_hook, true);
            g_tib->set_last_command(s_override_last_command_name.c_str(), s_override_last_command_func);
        }
        s_has_override_last_command = false;
    }
    if (s_has_pending_luafunc)
    {
        s_last_luafunc = std::move(s_pending_luafunc);
        s_has_pending_luafunc = false;
    }
}

//------------------------------------------------------------------------------
void clear_pending_lastfunc()
{
    s_pending_luafunc.clear();
    s_has_override_last_command = false;
    s_override_last_command_name.clear();
    s_override_last_command_func = nullptr;
}



//------------------------------------------------------------------------------
extern "C" const char* rl_complete_line_buffer = 0;
extern "C" int rl_complete_end = 0;
extern "C" int rl_complete_point = 0;
void rl_sync_with_clink::sync()
{
    rl_complete_line_buffer = g_tib->get_text().c_str();
    rl_complete_end = g_tib->get_text().length();
    rl_complete_point = g_tib->get_caret();

    auto func = g_tib->get_last_command_func();
    if (func == complete)
        rl_last_func = rl_complete;
    else if (func == possible_completions)
        rl_last_func = rl_possible_completions;
    else if (func == insert_completions)
        rl_last_func = rl_insert_completions;
    else if (func == menu_complete)
        rl_last_func = rl_menu_complete;
    else if (func == backward_menu_complete)
        rl_last_func = rl_backward_menu_complete;
    else if (func == old_menu_complete)
        rl_last_func = rl_old_menu_complete;
    else if (func == backward_old_menu_complete)
        rl_last_func = rl_backward_old_menu_complete;
    else if (func == glob_complete_word)
        rl_last_func = (rl_command_func_t*)glob_complete_word;
    else if (func == glob_expand_word)
        rl_last_func = (rl_command_func_t*)glob_expand_word;
    else if (func == glob_list_expansions)
        rl_last_func = (rl_command_func_t*)glob_list_expansions;
    else
        rl_last_func = _rl_null_function;

    rl_explicit_arg = g_tib->has_numeric_argument();
    rl_numeric_arg = g_tib->get_numeric_argument();
    rl_arg_sign = g_tib->get_argument_sign();
}
void rl_sync_with_clink::verify()
{
    assert(rl_complete_line_buffer == g_tib->get_text().c_str());
    assert(rl_complete_end == g_tib->get_text().length());
    assert(rl_complete_point == g_tib->get_caret());
}



//------------------------------------------------------------------------------
resync_rl_cursor_pos::resync_rl_cursor_pos()
    : m_resync(!!g_terminal)
    , m_vpos(get_relative_cursor_row())
    , m_cpos(get_relative_cursor_column())
{
    assert(g_tib);
    assert(g_terminal);
    if (m_resync)
        m_cursor_x = g_tib->get_origin().x + m_cpos;
}

//------------------------------------------------------------------------------
resync_rl_cursor_pos::~resync_rl_cursor_pos()
{
    resync();
}

//------------------------------------------------------------------------------
void resync_rl_cursor_pos::clear()
{
    m_resync = false;
}

//------------------------------------------------------------------------------
void resync_rl_cursor_pos::resync(bool update_rl_last_pos)
{
    if (m_resync)
    {
        if (update_rl_last_pos)
            move_to_caret_position(true/*force_column*/);
        else
            clink_write(tib::term_col(m_cursor_x));

        clear();
    }
}



//------------------------------------------------------------------------------
static bool s_refilter_deferred = false;

//------------------------------------------------------------------------------
bool is_terminal_scrolled()
{
    // Temporary code to allow disabling this if it causes a problem...
    {
        str<> value;
        if (os::get_env("CLINK_NO_DEFER_REFILTER", value) && atoi(value.c_str()) != 0)
            return false;;
    }

    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
    deduce_scroll_mode(hout);
    if (!is_scroll_mode())
        return false;

    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (!GetConsoleScreenBufferInfo(hout, &csbi))
        return false;

    // Consider the terminal to be scrolled if the prompt isn't fully visible
    // or the input line isn't fully visible.
    const DWORD top_y = csbi.dwCursorPosition.Y - get_relative_cursor_row();
    const DWORD bot_y = top_y + (g_tib ? g_tib->get_extent().y : 0);
    return csbi.srWindow.Top > top_y || csbi.srWindow.Bottom < bot_y;
}

//------------------------------------------------------------------------------
bool is_refilter_deferred()
{
    return s_refilter_deferred;
}

//------------------------------------------------------------------------------
bool defer_refilter(bool defer)
{
    s_refilter_deferred = defer;
    return s_refilter_deferred;
}

//------------------------------------------------------------------------------
extern "C" int _rl_rubout_char(int, int)
{
    // REVIEW: is this correct for what complete.c needs?
    g_tib->backspace();
    return 0;
}

//------------------------------------------------------------------------------
extern "C" void rl_ding(void)
{
    tib::ding();
}

//------------------------------------------------------------------------------
// Shim used by hack_special_boolean_var in bind.c for show-mode-in-prompt.
extern "C" void _rl_reset_prompt(void)
{
    force_redisplay_readline();
}

//------------------------------------------------------------------------------
// Called by bind.c when the blink-matching-paren variable is set.
extern "C" void _rl_enable_paren_matching(int enable)
{
    const char* const target = enable ? "insert-close" : nullptr;
    for (auto binding_table : { emacs_table, vi_insertion_table })
    {
        clink_bind(")", target, binding_table);
        clink_bind("]", target, binding_table);
        clink_bind("}", target, binding_table);
    }
}
