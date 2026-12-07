// Copyright (c) 2016 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include "editor_module.h"
#include "matches_impl.h"

#include <core/str.h>
#include <core/singleton.h>

#include <tib.h>

class terminal_in;
class tib_terminal_bridge;
class line_buffer;
enum class mouse_input_type : uint8;
typedef void (__cdecl sig_func_t)(int32);

namespace tib {
class input_box;
}

extern line_buffer& buffer;

//------------------------------------------------------------------------------
class rl_module
    : public editor_module
    , public singleton<rl_module>
{
public:
                    rl_module();
                    ~rl_module();

    bool            is_bound(const char* seq, int32 len);
    bool            accepts_mouse_input(mouse_input_type type);
    bool            translate(const char* seq, int32 len, str_base& out);
    void            set_prompt(const char* prompt, const char* rprompt, bool redisplay, bool transient=false);
    void            provide_faces(const tib::input_buffer& buffer, tib::cstring& faces);
    const char*     get_face_def(char face);
    const char*     get_face_hyperlink(char face);

    bool            next_line(str_base& out);
    bool            is_quoted_insert_pending() const;
    bool            pending_input() const;
    void            accept_line();
    void            dispatch_key(uint8 key, result& result, const context& context);

    // Commands bound in the root bindings.
    static int32_t  cmd_mouse_left_click(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_mouse_double_click(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_mouse_drag(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;

#ifdef DEBUG
    bool            is_done() const { return m_done; }
#endif

    static bool     is_showing_argmatchers();

private:
    virtual void    bind_input(binder& binder) override;
    virtual void    on_begin_line(const context& context) override;
    virtual void    on_end_line() override;
    virtual void    on_need_input(int32& bind_group) override;
    virtual void    on_input(const input& input, result& result, const context& context) override;
    virtual void    on_matches_changed(const context& context, const line_state& line, const char* needle) override;
    virtual void    on_terminal_resize(int32 columns, int32 rows, const context& context) override;
    virtual void    on_signal(int32 sig) override;
    void            done(const char* line);
    tib_terminal_bridge* m_terminal = nullptr;
    int32           m_previous_group = -1;
    bool            m_active = false;
    bool            m_done;
    bool            m_eof;
    bool            m_has_pending_line;
    str_moveable    m_pending_line;
    str_moveable    m_rl_prompt;
    str_moveable    m_rl_rprompt;
    str<16>         m_input_color;
    str<16>         m_selection_color;
    str<16>         m_argmatcher_color;
    str<16>         m_executable_color;
    str<16>         m_command_color;
    str<16>         m_alias_color;
    str<16>         m_arg_color;
    str<16>         m_flag_color;
    str<16>         m_unrecognized_color;
    str<16>         m_none_color;
    str<16>         m_suggestion_color;
    str<16>         m_histexpand_color;
    str<16>         m_modmark_color;
    str<16>         m_horizscroll_color;
    str<16>         m_message_color;
    str<16>         m_sgr_pager_color;
    str<16>         m_sgr_hidden_color;
    str<16>         m_sgr_readonly_color;
    str<16>         m_sgr_command_color;
    str<16>         m_sgr_alias_color;
    str<16>         m_description_color;
    str<16>         m_filtered_color;
    str<16>         m_arginfo_color;
    str<16>         m_sgr_selected_color;
    sig_func_t*     m_old_int;
    sig_func_t*     m_old_break;
};
