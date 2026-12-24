// Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>

#include <tib.h>

class matches;
class matches_iter;
typedef int rl_command_func_t (int, int);
class printer;
class input_idle;

//------------------------------------------------------------------------------
// Readline is based around global variables and global functions, which
// doesn't mesh well with object oriented design.  The following global
// functions help bridge that gap.

//------------------------------------------------------------------------------
// This is a temporary shim until Readline is excised from Clink.
struct rl_sync_with_clink
{
    rl_sync_with_clink() { sync(); }
    ~rl_sync_with_clink() { verify(); }
    static void sync();
    static void verify();
};

//------------------------------------------------------------------------------
class textlist_impl;
extern std::shared_ptr<tib::input_box> g_tib;
extern std::shared_ptr<textlist_impl> g_textlist;
extern str_moveable g_prompt_prefix;
extern str_moveable g_prompt;
extern str_moveable g_rprompt;

//------------------------------------------------------------------------------
extern const char* s_pager_color;
extern const char* s_sgr_hidden_color;
extern const char* s_sgr_readonly_color;
extern const char* s_sgr_command_color;
extern const char* s_sgr_alias_color;
extern const char* s_modmark_color;
extern const char* s_horizscroll_color;
extern const char* s_message_color;

//------------------------------------------------------------------------------
#define clink_write tib::term_out

//------------------------------------------------------------------------------
void    reset_tib();

//------------------------------------------------------------------------------
bool    is_force_reload_scripts();
void    clear_force_reload_scripts();
int32   force_reload_scripts();

//------------------------------------------------------------------------------
void    update_rl_modes_from_matches(const matches* matches, const matches_iter& iter, int32 count);

//------------------------------------------------------------------------------
const char* get_last_prompt();
void init_prompt(const str_base& prompt, const str_base& rprompt);
void refresh_prompt_modmark();
void refresh_prompt_mode_string();

//------------------------------------------------------------------------------
void    set_prev_inputline(const char* line);
void    set_prev_inputline(const char* line, size_t length);
void    set_pending_luafunc(const char* macro);
void    override_last_command(const char* name, tib::editor_command_func_t func, bool force_when_null=false);
const char* get_last_luafunc();
const char* get_effective_last_command_name();
void*   get_effective_last_command_func();
uint32  get_last_func_override_counter();
bool    is_luafunc_command(const char* name, str_base* out=nullptr);
bool    luafunc_hook_func(const char* name);
void    last_command_hook_func(int32 dispatched);
void    apply_pending_lastfunc();
void    clear_pending_lastfunc();

//------------------------------------------------------------------------------
// Makes a resolved_binding for invoking a command by name (rather than via a
// key binding), so that commands which use the macro recorder can work.
tib::resolved_binding make_named_command_binding(const char* name);

//------------------------------------------------------------------------------
void    add_macro_description(const char* macro, const char* desc);
void    clear_macro_descriptions();
bool    translate_keyseq(const char* keyseq, size_t len, char** key_name, bool friendly, int32& sort);

//------------------------------------------------------------------------------
bool    has_saved_history();

//------------------------------------------------------------------------------
bool    is_terminal_scrolled();
bool    is_refilter_deferred();
bool    defer_refilter(bool defer);

//------------------------------------------------------------------------------
void    signal_terminal_resized();
void    set_refilter_after_resize(bool refilter);

//------------------------------------------------------------------------------
class resync_rl_cursor_pos
{
public:
                resync_rl_cursor_pos();
                ~resync_rl_cursor_pos();
    void        clear();
    void        resync(bool update_rl_last_pos=true);
    int16       get_cursor_x() const { return m_cursor_x; }
private:
    bool        m_resync;
    int16       m_cursor_x;
    const int32 m_vpos;
    const int32 m_cpos;
};

//------------------------------------------------------------------------------
#undef RUBOUT
constexpr uint8 RUBOUT = 0x7f;

//------------------------------------------------------------------------------
enum binding_table
{
    emacs_table,
    vi_insertion_table,
    vi_movement_table,
};
extern "C" void clink_bind(const char* keyseq, const char* target, int table);
extern "C" void clink_bind_macro(const char* keyseq, const char* target, int table);
extern "C" void clink_bind_translated(int is_macro, const char* keys, int keys_len, const char* target, int table);
typedef const char* two_strings[2];
extern "C" void clink_bind_list(const two_strings* list, int table);
extern void set_key_table(binding_table table);
extern "C" int get_key_table(void);
void select_editing_key_table(bool force=false);
int32 keymap_name_to_table(const char* name);
tib::resolved_binding lookup_keyseq_in_table(binding_table table, const char* keyseq, size_t len);

//------------------------------------------------------------------------------
// extern uint32 g_ambiguous_keyseq_timeout;
#define g_ambiguous_keyseq_timeout _rl_keyseq_timeout
extern "C" int g_ambiguous_keyseq_timeout;
extern "C" int _rl_enable_keypad;
extern "C" int _rl_enable_meta;
extern "C" int _rl_meta_flag;
extern "C" int _rl_output_meta_chars;
extern "C" int rl_blink_matching_paren;
extern "C" int _rl_history_preserve_point;
extern "C" int _rl_history_saved_point;
extern "C" char *_rl_emacs_mode_str;
extern "C" int _rl_emacs_modestr_len;
extern "C" char *_rl_vi_ins_mode_str;
extern "C" int _rl_vi_ins_modestr_len;
extern "C" char *_rl_vi_cmd_mode_str;
extern "C" int _rl_vi_cmd_modestr_len;

//------------------------------------------------------------------------------
extern "C" char *rl_variable_value (const char *);
extern "C" int rl_variable_bind (const char *, const char *);
extern "C" void _rl_enable_paren_matching (int on_or_off);
