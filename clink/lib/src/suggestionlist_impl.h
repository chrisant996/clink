// Copyright (c) 2025 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include "editor_module.h"
#include "input_dispatcher.h"
#include "match_adapter.h"
#include "scroll_helper.h"
#include "suggestions.h"
#include "line_buffer.h"

#include <core/str.h>
#include <tib.h>

#include <memory>
#include <vector>

class tib_terminal_bridge;
enum class mouse_input_type : uint8;

//------------------------------------------------------------------------------
class suggestionlist_impl
    : public editor_module
{
public:
                    suggestionlist_impl(input_dispatcher& dispatcher);
                    ~suggestionlist_impl();

    void            allow(bool allow);
    bool            toggle(int8 mode=-1);
    bool            point_within(int32 in) const;
    uint32          get_height() const;
    void            clear_index(bool force=false);
    void            notify_cleared();
    int32           get_selected_history_index() const;
    bool            remove_history_index(int32 history_index);
    bool            is_active() const;
    bool            is_active_even_if_hidden() const;
    bool            test_frozen();
    void            refresh_display(bool clear=false);
    bool            accepts_mouse_input(mouse_input_type type) const;
    void            hide_suggestion_list();

    // Command functions.
    static int32_t  cmd_up(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_down(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_pgup(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_pgdn(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_left_click(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_wheel_up(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_wheel_down(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_drag(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
    static int32_t  cmd_escape(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;

private:
    // editor_module.
    virtual void    bind_input(binder& binder) override;
    virtual void    on_begin_line(const context& context) override;
    virtual void    on_end_line() override;
    virtual void    on_need_input(int32& bind_group) override;
    virtual void    on_input(const input& input, result& result, const context& context) override;
    virtual void    on_matches_changed(const context& context, const line_state& line, const char* needle) override;
    virtual void    on_terminal_resize(int32 columns, int32 rows, const context& context) override;
    virtual void    on_signal(int32 sig) override;

    // Internal methods.
    static int32_t  handle_command(tib::editor_context& ctx, uint8 id, const tib::resolved_binding* resolved) noexcept;
    bool            on_input(uint8 id, const tib::binding_params* params);
    void            cancel();
    bool            enable();
    void            init_suggestions();
    void            update_layout(bool refreshing_display=false);
    void            update_top();
    void            update_display();
#ifdef SHOW_VERT_SCROLLBARS
    void            draw_scrollbar_char(int32 row, int32 car_top);
#endif
    void            make_sources_header(str_base& out, uint32 max_width);
    void            make_suggestion_list_string(int32 index, str_base& out, uint32 width);
    void            apply_suggestion(int32 index);
    int32           get_scroll_offset() const;
    void            set_top(int32 top);
    void            reset_top();

    // Initialization state.
    input_dispatcher& m_dispatcher;
    line_buffer*    m_buffer = nullptr;
    suggestions     m_suggestions;
    int32           m_count = 0;
    tib_terminal_bridge* m_terminal = nullptr;
    const std::shared_ptr<tib::contextual_mode> m_mode;
    bool            m_enabled = false;
    bool            m_first_input = true;
    bool            m_hide = false;
    bool            m_disabled = true;

    // Configuration.
    str<16>         m_list_color;
    str<16>         m_markup_color;
    str<16>         m_header_markup_color;
    str<16>         m_dim_color;
    str<16>         m_highlight_color;
    str<16>         m_selected_color;
    str<16>         m_tooltip_color;

    // Layout.
    int32           m_screen_cols = 0;
    int32           m_screen_rows = 0;
    int32           m_mouse_offset = 0;
    bool            m_mouse_offset_valid = false;
    int32           m_max_width = 0;
    int32           m_max_rows = 0;         // Max for m_visible_rows until next init_suggestions().
    int32           m_visible_rows = 0;
    int32           m_displayed_rows = 0;
#ifdef SHOW_VERT_SCROLLBARS
    int32           m_vert_scroll_car = 0;
    int32           m_vert_scroll_column = 0;
#endif
    bool            m_input_hints = false;
    bool            m_force_display = false;
    bool            m_clear_display = false;
    std::vector<int32> m_any_displayed;
    int32           m_tooltip_displayed = -1;

    // Applying suggestions.
    bool            m_applied = false;

    // Current suggestion index.
    int32           m_top = 0;
    int32           m_index = -1;
    int32           m_prev_displayed = -1;

    // Current input.
    bool            m_ignore_scroll_offset = false;
    scroll_helper   m_scroll_helper;
#ifdef SHOW_VERT_SCROLLBARS
    bool            m_scroll_bar_clicked = false;
#endif

    // Debugging.
#ifdef DEBUG
#endif
};

//------------------------------------------------------------------------------
bool is_suggestion_list_enabled();
void update_suggestion_list_display(bool clear=false);
void notify_suggestion_list_cleared();
void hide_suggestion_list();
