// Copyright (c) 2025 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include <assert.h>
#include "suggestionlist_impl.h"
#include "selectcomplete_impl.h" // For is_select_complete_active().
#include "char_reader_impl.h" // For is_char_reader_active().
#include "editor_module.h"
#include "line_buffer.h"
#include "line_state.h"
#include "display_readline.h"
#include "display_matches.h"
#include "match_colors.h"
#include "ellipsify.h"
#include "line_editor_integration.h"
#include "rl_integration.h"
#include "suggestions.h"
#include "clink_ctrlevent.h"
#ifdef SHOW_VERT_SCROLLBARS
#include "scroll_car.h"
#endif

#include <core/base.h>
#include <core/settings.h>
#include <core/str_compare.h>
#include <core/str_iter.h>
#include <core/auto_closure.h>
#include <rl/rl_commands.h>
#include <terminal/ecma48_iter.h>
#include <terminal/key_tester.h>
#include <terminal/mouse_input.h>
#include <terminal/terminal_helpers.h>
#include <terminal/terminal_host.h>
#include <terminal/wcwidth.h>

extern "C" {
#include <compat/config.h>
#include <readline/readline.h>
#include <readline/rlprivate.h>
#include <readline/rldefs.h>
};


//------------------------------------------------------------------------------
static setting_bool s_suggestionlist_default(
    "suggestionlist.default",
    "Start with the suggestion list enabled",
    "When this is true, a Clink session starts with the suggestion list enabled.\n"
    "The suggestion list can be toggled on/off with F2 or whatever key is bound\n"
    "to the clink-toggle-suggestion-list command.",
    false);

static setting_bool s_suggestionlist_autooff(
    "suggestionlist.autooff",
    "Automatically disable suggestion list after use",
    "When this is true, the suggestion list is automatically disabled after every\n"
    "use (ending with ESC or ENTER).  The suggestion list can be toggled on/off\n"
    "with F2 or whatever key is bound to the clink-toggle-suggestion-list command.",
    false);

static setting_color s_color_suggestionlist(
    "color.suggestionlist",
    "Color for suggestions in the suggestion list",
    "For the selected suggestion, this is added to color.suggestionlist_selected.\n"
    "Typically what works well is having this specify a foreground color.",
    "");

static setting_color s_color_suggestionlist_markup(
    "color.suggestionlist_markup",
    "Color for markup in the suggestion list",
    "For the selected suggestion, this is added to color.suggestionlist_selected.\n"
    "Typically what works well is having this specify a foreground color.",
    "yellow");

static setting_color s_color_suggestionlist_dim(
    "color.suggestionlist_dim",
    "Color for dim text in the suggestion list header",
    "bright black");

static setting_color s_color_suggestionlist_highlight(
    "color.suggestionlist_highlight",
    "Color for highlight in the suggestion list",
    "For the selected suggestion, this is added to color.suggestionlist_selected.\n"
    "Typically what works well is having this specify a foreground color and/or\n"
    "styles such as bold or underline.",
    "bright cyan");

static setting_color s_color_suggestionlist_selected(
    "color.suggestionlist_selected",
    "Color for the current selected suggestion",
    "This is combined with other suggestion list colors.  Typically what works\n"
    "well is having this specify a background color, and having the other\n"
    "suggestion list colors specify a foreground color.",
    "default on bright black");

setting_bool g_suggestionlist_hide_hints(
    "suggestionlist.hide_hints",
    "Hide input hints in the suggestion list",
    "When this is true, the input hints controlled by the comment_row.show_hints\n"
    "setting are suppressed while using the suggestion list.",
    true);

constexpr int32 c_max_width_lower_bound = 72;
constexpr int32 c_default_max_width = 100;
static setting_int g_suggestionlist_max_width(
    "suggestionlist.max_width",
    "Max width for the suggestion list",
    "The maximum width in columns for the suggestion list.\n"
    "When this is 0 or negative, the only limit is the terminal width.\n"
    "When this is 72 or greater, the suggestion list uses up to this value\n"
    "or the terminal width, whichever is smaller.\n"
    "Otherwise, it uses up to 72 or the terminal width, whichever is smaller.",
    c_default_max_width);

extern setting_bool g_autosuggest_enable;
extern setting_int g_clink_scroll_offset;
extern setting_color g_color_description;
extern setting_bool g_comment_row_show_hints;



//------------------------------------------------------------------------------
enum {
    bind_id_suggestionlist_up = 60,
    bind_id_suggestionlist_down,
    bind_id_suggestionlist_pgup,
    bind_id_suggestionlist_pgdn,
    bind_id_suggestionlist_leftclick,
    bind_id_suggestionlist_wheelup,
    bind_id_suggestionlist_wheeldown,
    bind_id_suggestionlist_drag,
    bind_id_suggestionlist_escape,
};

const int32 c_max_suggestion_rows = 10;
const char norm[] = "\x1b[m";
const char ital[] = "\x1b[3m";



//------------------------------------------------------------------------------
static bool s_suggestion_list_allowed = false;
static bool s_suggestion_list_default = false;
static bool s_suggestion_list_enabled = false;
static suggestionlist_impl* s_suggestionlist = nullptr;

//------------------------------------------------------------------------------
// Dispatches the key sequence using the root bindings, as though the
// suggestion list's bindings weren't present.
static void forward_to_root_bindings(tib::editor_context& ctx, const tib::resolved_binding* resolved)
{
    // Let the forwarded command be the last command, instead of the
    // suggestion list command.
    ctx.exclude_from_last_command();

    if (resolved)
    {
        auto root = ctx.lookup_keyseq(tib::root_bindings, resolved->sequence.c_str(), resolved->sequence.length());
        if (root.outcome == tib::dispatch_outcome::match)
        {
            if (root.binding_target.get_type() == tib::binding_type::macro)
                ctx.push_macro_text(root.binding_target.get_text(), root.binding_target.get_length());
            else
                ctx.dispatch(root.sequence, root.key, &root.binding_target, &root);
            return;
        }
    }

    tib::ding();
}

//------------------------------------------------------------------------------
int32_t suggestionlist_impl::handle_command(tib::editor_context& ctx, uint8 id, const tib::resolved_binding* resolved) noexcept
{
    if (!s_suggestionlist || !s_suggestionlist->on_input(id, resolved ? &resolved->params : nullptr))
        forward_to_root_bindings(ctx, resolved);
    return 0;
}

//------------------------------------------------------------------------------
int32_t suggestionlist_impl::cmd_up(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return handle_command(ctx, bind_id_suggestionlist_up, resolved);
}
int32_t suggestionlist_impl::cmd_down(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return handle_command(ctx, bind_id_suggestionlist_down, resolved);
}
int32_t suggestionlist_impl::cmd_pgup(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return handle_command(ctx, bind_id_suggestionlist_pgup, resolved);
}
int32_t suggestionlist_impl::cmd_pgdn(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return handle_command(ctx, bind_id_suggestionlist_pgdn, resolved);
}
int32_t suggestionlist_impl::cmd_escape(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return handle_command(ctx, bind_id_suggestionlist_escape, resolved);
}

//------------------------------------------------------------------------------
static uint32 get_param(const tib::binding_params* params, size_t index)
{
    if (!params || index >= params->size())
        return 0;
    return uint32(atoi((*params)[index].c_str()));
}

//------------------------------------------------------------------------------
int32_t suggestionlist_impl::cmd_mouse_input(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    suggestionlist_impl* const self = s_suggestionlist;
    const tib::binding_params* const params = resolved ? &resolved->params : nullptr;

    // The list handles drags only if it handled the most recent left click
    // since it was enabled.
    uint8 id;
    switch (decode_mouse_action(key, get_param(params, 0)))
    {
    case mouse_action::left_click:
        if (self)
            self->m_mouse_left_down = self->on_input(bind_id_suggestionlist_leftclick, params);
        if (!self || !self->m_mouse_left_down)
            forward_to_root_bindings(ctx, resolved);
        return 0;
    case mouse_action::drag:
        if (!self || !self->m_mouse_left_down)
            goto forward;
        id = bind_id_suggestionlist_drag;
        break;
    case mouse_action::wheel_up:        id = bind_id_suggestionlist_wheelup; break;
    case mouse_action::wheel_down:      id = bind_id_suggestionlist_wheeldown; break;
    default:
forward:
        forward_to_root_bindings(ctx, resolved);
        return 0;
    }

    return handle_command(ctx, id, resolved);
}

//------------------------------------------------------------------------------
static const tib::editor_command c_suggestionlist_commands[] =
{
    { "suggestion-list-up",             suggestionlist_impl::cmd_up },
    { "suggestion-list-down",           suggestionlist_impl::cmd_down },
    { "suggestion-list-pgup",           suggestionlist_impl::cmd_pgup },
    { "suggestion-list-pgdn",           suggestionlist_impl::cmd_pgdn },
    { "suggestion-list-mouse-input",    suggestionlist_impl::cmd_mouse_input },
    { "suggestion-list-escape",         suggestionlist_impl::cmd_escape },
};

//------------------------------------------------------------------------------
static std::shared_ptr<tib::key_table> make_key_table()
{
    auto t = std::make_shared<tib::key_table>();

    const char* esc = get_bindable_esc();

    t->add("\x1b[A", tib::binding_target_func("suggestion-list-up"));
    t->add("\x1b[B", tib::binding_target_func("suggestion-list-down"));
    t->add("\x1b[5~", tib::binding_target_func("suggestion-list-pgup"));
    t->add("\x1b[6~", tib::binding_target_func("suggestion-list-pgdn"));
    t->add("\x1b[<%#;%#;%#M", tib::binding_target_func("suggestion-list-mouse-input"), true);

    auto resolved = g_tib->lookup_keyseq(tib::root_bindings, "\x07", 1);
    if (resolved.is_func_name("abort"))
        t->add("\x07", tib::binding_target_func("suggestion-list-escape"));
    if (esc)
        t->add(esc, tib::binding_target_func("suggestion-list-escape"));

    return t;
}



//------------------------------------------------------------------------------
suggestionlist_impl::suggestionlist_impl(input_dispatcher& dispatcher)
    : m_dispatcher(dispatcher)
    , m_mode(std::make_shared<tib::contextual_mode>())
{
    m_mode->policy = tib::binding_policy::overlay;
    m_mode->set_commands(c_suggestionlist_commands);

    m_disabled = !g_autosuggest_enable.get();

    if (s_suggestion_list_default != s_suggestionlist_default.get())
    {
        // If the setting's value changed since last we saw it, then update
        // the enabled status so the setting change takes effect immediately.
        s_suggestion_list_default = s_suggestionlist_default.get();
        s_suggestion_list_enabled = s_suggestion_list_default;
    }
}

//------------------------------------------------------------------------------
suggestionlist_impl::~suggestionlist_impl()
{
    // The editor context may outlive this.
    auto handle = m_mode->get_handle();
    handle.remove();
}

//------------------------------------------------------------------------------
void suggestionlist_impl::allow(bool allow)
{
    assert(!m_disabled);
    if (m_disabled)
        return;

    const bool was_active = is_active();

    m_hide = !allow;

    // Suspend the key bindings while hidden, so they don't appear in lookups
    // such as clink-what-is.
    m_mode->get_handle().set_suspended(m_hide);

    if (was_active != is_active())
    {
        if (allow)
            update_layout();
        else
            update_display();
    }
}

//------------------------------------------------------------------------------
bool suggestionlist_impl::enable()
{
    assert(!m_disabled);
    if (m_disabled)
        return false;

    const bool was_enabled = s_suggestion_list_enabled;
    s_suggestion_list_enabled = true; // Also disables the comment row.

    clear_suggestion(); // Trigger rerunning suggesters with limit > 1.
    init_suggestions();

    assert(m_any_displayed.empty());
    assert(m_tooltip_displayed < 0);
    assert(!m_clear_display);
    m_any_displayed.clear();
    m_tooltip_displayed = -1;
    m_force_display = true;
    m_clear_display = false;

    // Make sure there's room.
    update_layout();

    // Activate key bindings.
    assert(!m_enabled);
    assert(!m_mode->get_handle());
    if (!m_mode->get_handle())
    {
        auto tables = std::make_shared<tib::key_table_list>();
        tables->push_back(make_key_table());
        m_mode->bindings = std::move(tables);
        if (!g_tib->add_mode(m_mode, "suggestion-list"))
        {
            // Too many nested modes, or the editor is done.
            s_suggestion_list_enabled = was_enabled;
            return false;
        }
        m_mode->get_handle().set_suspended(m_hide);
    }
    m_enabled = true;
    m_mouse_left_down = false;

    // Update the display.
    reset_top();
    update_display();
    return true;
}

//------------------------------------------------------------------------------
bool suggestionlist_impl::toggle(int8 mode)
{
    assert(m_buffer);
    if (m_disabled || !m_buffer)
        return false;

    if (is_active_even_if_hidden())
    {
        if (mode == 1)
            return false;
        cancel();
    }
    else
    {
        if (mode == 0)
            return false;
        lock_against_suggestions(false);
        if (!enable())
            return false;
    }
    return true;
}

//------------------------------------------------------------------------------
bool suggestionlist_impl::point_within(int32 in) const
{
    return false;
}

//------------------------------------------------------------------------------
uint32 suggestionlist_impl::get_height() const
{
    return m_any_displayed.empty() ? 0 : 1 + m_any_displayed.size();
}

//------------------------------------------------------------------------------
static void make_color_sequence(const setting_color& color, str_base& out, int32 reset=0, const char* prefix=nullptr)
{
    str<16> tmp;
    color.get(tmp);

    out.clear();

    const char* keep = tmp.c_str();
    if (reset < 0)
    {
        if (keep[0] == '0')
        {
            if (!keep[1])
                ++keep;
            else if (keep[1] == ';')
                keep += 2;
            else if (keep[1] == '0')
            {
                if (!keep[2])
                    keep += 2;
                else if (keep[2] == ';')
                    keep += 3;
            }
        }
    }

    if (keep[0] || reset > 0)
    {
        out << "\x1b[";
        if (prefix)
            out << prefix << ";";
        else if (reset > 0 && (keep[0] != '0' || keep[1] != ';'))
            out << "0;";
        out << keep;
        out << "m";
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::on_begin_line(const context& context)
{
    assert(term_active());
    assert(!s_suggestionlist);
    s_suggestionlist = this;
    m_buffer = &context.buffer;
    m_in_line = true;
    m_force_display = false;
    m_clear_display = false;
    m_applied = false;
    m_scroll_helper.clear();

    str<16> prefix;
    s_color_suggestionlist.get(prefix);

    make_color_sequence(s_color_suggestionlist, m_list_color, 1);
    make_color_sequence(s_color_suggestionlist_markup, m_markup_color, -1, prefix.c_str());
    make_color_sequence(s_color_suggestionlist_markup, m_header_markup_color, 1);
    make_color_sequence(s_color_suggestionlist_dim, m_dim_color, 1);
    make_color_sequence(s_color_suggestionlist_highlight, m_highlight_color, -1, prefix.c_str());
    make_color_sequence(s_color_suggestionlist_selected, m_selected_color, -1);
    make_color_sequence(g_color_description, m_tooltip_color);

    m_screen_cols = term_get_columns();
    m_screen_rows = term_get_rows();
    update_layout();
}

//------------------------------------------------------------------------------
void suggestionlist_impl::on_end_line()
{
    s_suggestionlist = nullptr;
    m_buffer = nullptr;
    m_in_line = false;
    m_force_display = false;
    m_clear_display = false;
    m_applied = false;
    m_ignore_scroll_offset = false;
}

//------------------------------------------------------------------------------
void suggestionlist_impl::on_need_input()
{
    if (m_disabled ||
        is_select_complete_active() ||
        is_char_reader_active())
        return;

    if (m_index >= 0 && !is_locked_against_suggestions())
        clear_index();

    allow_suggestion_list(1);

    if (m_first_input)
    {
        // At the beginning of a new input line, maybe automatically enable or
        // disable the suggestion list.
        m_first_input = false;
        assert(m_buffer);
        assert(m_in_line);
        if (s_suggestionlist_autooff.get())
        {
            s_suggestion_list_enabled = false;
        }
        else if (s_suggestion_list_enabled && !m_enabled &&
                 !has_saved_history())
        {
            enable();
        }
    }
}

//------------------------------------------------------------------------------
// Returns false if the input should be forwarded to the root bindings.
bool suggestionlist_impl::on_input(uint8 id, const tib::binding_params* params)
{
    assert(!m_disabled);

    if (!is_active() || m_visible_rows <= 0)
        return false;

    bool wrap = !!_rl_menu_complete_wraparound;

    m_ignore_scroll_offset = false;

    switch (id)
    {
    case bind_id_suggestionlist_up:
        if (wrap)
        {
            m_index--;
            if (m_index < -1)
                m_index = m_count - 1;
        }
        else if (m_index >= 0)
        {
            m_index--;
        }
navigated:
        apply_suggestion(m_index);
        update_display();
        break;
    case bind_id_suggestionlist_down:
        m_index++;
        if (m_index >= m_count)
            m_index = wrap ? -1 : m_count - 1;
        goto navigated;

    case bind_id_suggestionlist_pgup:
    case bind_id_suggestionlist_pgdn:
        if (m_index < 0)
        {
            return false;
        }
        else
        {
            const int32 y = m_index;
            const int32 rows = min<int32>(m_count, m_visible_rows);
            const int32 scroll_ofs = get_scroll_offset();
            // Use rows as the page size (vs the more common rows-1) for
            // compatibility with Conhost's F7 popup list behavior.
            const int32 scroll_rows = (rows - scroll_ofs);
            if (id == bind_id_suggestionlist_pgup)
            {
                if (y > 0)
                {
                    int32 new_y = max<int32>(0, (y <= m_top + scroll_ofs) ? y - scroll_rows : m_top + scroll_ofs);
                    m_index += (new_y - y);
                    goto navigated;
                }
            }
            else if (id == bind_id_suggestionlist_pgdn)
            {
                if (y < m_count - 1)
                {
                    int32 bottom_y = m_top + scroll_rows - 1;
                    int32 new_y = min<int32>(m_count - 1, (y == bottom_y) ? y + scroll_rows : bottom_y);
                    m_index += (new_y - y);
                    if (m_index > m_count - 1)
                    {
                        set_top(max<int32>(0, m_count - m_visible_rows));
                        m_index = m_count - 1;
                    }
                    goto navigated;
                }
            }
        }
        break;

    case bind_id_suggestionlist_leftclick:
    case bind_id_suggestionlist_drag:
        {
            const uint32 now = m_scroll_helper.on_input();

            uint32 p0, p1;
            p0 = get_param(params, 1);
            p1 = get_param(params, 2);
            mouse_to_screen_buffer_pos(p0, p1);
            p1 -= m_mouse_offset;
            const uint32 rows = m_displayed_rows;

#ifdef SHOW_VERT_SCROLLBARS
            if (m_vert_scroll_car && id == bind_id_suggestionlist_leftclick)
                m_scroll_bar_clicked = (p0 == m_vert_scroll_column && p1 >= 0 && p1 < rows);

            if (m_scroll_bar_clicked)
            {
                const int32 row = min<int32>(max<int32>(p1, 0), rows - 1);
                m_index = hittest_scroll_car(row, rows, m_count);
                set_top(min<int32>(max<int32>(m_index - (rows / 2), 0), m_count - rows));
                apply_suggestion(m_index);
                update_display();
                break;
            }
#endif

            bool scrolling = false;
            int32 row = p1 + m_top;
            const int32 revert_top = m_top;
            if (p1 < rows)
            {
do_mouse_position:
                int32 index = row;
                const uint32 x1 = m_left;
                const uint32 col_width = m_max_width;
                if (p0 >= x1 && p0 < x1 + col_width)
                {
                    m_index = index;
                    m_ignore_scroll_offset = true;
                    if (scrolling)
                        m_scroll_helper.on_scroll(now);
                    if (m_index >= m_count)
                    {
                        set_top(max<int32>(revert_top, m_count - (rows - 1)));
                        m_index = m_count - 1;
                    }
                    apply_suggestion(m_index);
                    update_display();
                    scrolling = false; // Don't revert top.
                    break;
                }
            }
            else if (int32(p1) < 0)
            {
                if (id == bind_id_suggestionlist_drag)
                {
                    if (m_scroll_helper.can_scroll() && m_top > 0)
                    {
                        set_top(max<int32>(0, m_top - m_scroll_helper.scroll_speed()));
                        row = m_top;
                        scrolling = true;
                        goto do_mouse_position;
                    }
                }
                else
                {
                    // Let something else process the click.
                    return false;
                }
            }
            else if (id == bind_id_suggestionlist_drag)
            {
                if (m_scroll_helper.can_scroll() && m_top + rows < m_count)
                {
                    row = m_top + rows;
                    set_top(min<int32>(m_count - rows, m_top + m_scroll_helper.scroll_speed()));
                    scrolling = true;
                    goto do_mouse_position;
                }
            }
        }
        break;

    case bind_id_suggestionlist_wheelup:
    case bind_id_suggestionlist_wheeldown:
        {
            const uint32 p0 = get_mouse_wheel_lines();
            const int32 y = m_index;
            const int32 prev_index = m_index;
            const int32 prev_top = m_top;
            if (id == bind_id_suggestionlist_wheelup)
                m_index -= min<uint32>(y, p0);
            else
                m_index += min<uint32>(m_count - 1 - y, p0);

            const int32 count = m_count;
            if (m_index >= count)
            {
                m_index = count - 1;
                const int32 rows = min<int32>(count, m_visible_rows);
                if (m_top + rows - 1 == m_index)
                {
                    const int32 max_top = max<int32>(0, m_count - rows);
                    set_top(min<int32>(max_top, m_top + 1));
                }
            }
            assert(!m_ignore_scroll_offset);

            if (m_index != prev_index || m_top != prev_top)
                apply_suggestion(m_index);

            if (m_index != prev_index || m_top != prev_top)
                update_display();
        }
        break;

    case bind_id_suggestionlist_escape:
        if (s_suggestionlist_autooff.get())
        {
            // Turn off the suggestion list until manually turned on again.
            apply_suggestion(-1);
            cancel();
        }
        else
        {
            // Hide suggestion list until the input line is changed by something
            // other than the suggestion list.
            apply_suggestion(-1);
            hide_suggestion_list();
            update_display();
        }
        break;
    }

    return true;
}

//------------------------------------------------------------------------------
void suggestionlist_impl::on_matches_changed(const context& context, const line_state& line, const char* needle)
{
}

//------------------------------------------------------------------------------
void suggestionlist_impl::on_terminal_resize(int32 columns, int32 rows, const context& context)
{
    m_screen_cols = columns;
    m_screen_rows = rows;

    if (is_active())
    {
        m_prev_displayed = -1;
        update_layout();
        update_display();
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::on_signal(int32 sig)
{
    if (is_active())
    {
        // Restore the suggestion list enabled state after cleaning up the
        // suggestion list.
        rollback<bool> rb(s_suggestion_list_enabled);

        // Gracefully clean up the suggestion list.
        cancel();
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::cancel()
{
    assert(!m_disabled);
    assert(is_active_even_if_hidden());

    if (m_applied && is_locked_against_suggestions())
        m_buffer->undo();
    m_applied = false;
    lock_against_suggestions(false);

    // Deactivate key bindings.
    m_enabled = false;
    if (m_mode->get_handle())
        g_tib->end_mode(m_mode->get_handle(), true);
    assert(!m_mode->get_handle());

    update_display();

    s_suggestion_list_enabled = false;
}

//------------------------------------------------------------------------------
void suggestionlist_impl::init_suggestions()
{
    // Don't update suggestions if a suggestion is selected or if the cursor
    // isn't at the end of the line.  Otherwise the suggestions would either
    // change or disappear, neither of which are intended behavior for the
    // suggestion list.
    if (m_disabled ||
        m_index >= 0 ||
        m_buffer->get_cursor() < m_buffer->get_length())
        return;

    const auto& id = m_suggestions.get_generation_id();

    get_suggestions(m_suggestions);

    if (id != m_suggestions.get_generation_id())
    {
        m_index = -1;
        m_prev_displayed = -1;
        m_count = m_suggestions.size();
        m_force_display = true;
        m_clear_display = !m_any_displayed.empty();
        m_ignore_scroll_offset = false;
        m_max_rows = 0;
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::update_layout(bool refreshing_display)
{
    if (m_disabled)
        return;

    m_input_hints = (!g_display_manager_no_comment_row &&
                     !g_suggestionlist_hide_hints.get() &&
                     g_comment_row_show_hints.get());

    const int32 input_height = get_input_height();
    const int32 header_row = 1;
    const int32 tooltip_row = 1;
    int32 available_rows = m_screen_rows - input_height - header_row - tooltip_row;
    available_rows = min<>(available_rows, m_screen_rows / 2);
    m_visible_rows = min<>(c_max_suggestion_rows, m_count);

    // At least 3 rows must fit.
    if (m_visible_rows > available_rows && available_rows < 3)
        m_visible_rows = 0;
    m_visible_rows = min<>(m_visible_rows, available_rows);

    if (!refreshing_display)
    {
        m_ignore_scroll_offset = false;

#ifdef SHOW_VERT_SCROLLBARS
        m_vert_scroll_car = 0;
        m_vert_scroll_column = 0;
#endif
    }

    // If the number of visible rows shrinks, then make that the new max
    // number of visible rows.  This happens when applying the selected
    // suggestion makes the input line so large that it reduces how much room
    // is left over below it for the suggestion list.
    if (m_max_rows)
        m_visible_rows = min<>(m_visible_rows, m_max_rows);
    m_max_rows = m_visible_rows;
}

//------------------------------------------------------------------------------
// Aligns the list with the inner input area.  Returns true if the columns
// changed.
//
// The list starts at the left edge of the inner input area, so it's indented
// only when the input text isn't flush left.  The list lines may extend
// to the right edge of the inner input area, limited by the max width
// setting.  The scroll bar follows the list lines after a space, and may
// extend into the right border's columns, but it must stay at least 1 column
// away from the right edge of the terminal.
bool suggestionlist_impl::update_columns()
{
    input_area_columns area;
    get_input_area_columns(area);

    const int32 left = area.left;

#ifdef SHOW_VERT_SCROLLBARS
    const int32 screen_limit = area.screen_cols - 3; // Space, scroll bar, gap.
#else
    const int32 screen_limit = area.screen_cols - 1; // Last column is reserved.
#endif
    const int32 right = min<int32>(area.left + area.width, screen_limit);

    int32 max_width = max<int32>(right - left, 0);
    const int32 setting_max_width = g_suggestionlist_max_width.get();
    if (setting_max_width > 0)
        max_width = min<>(max_width, max<>(setting_max_width, c_max_width_lower_bound));

    const bool changed = (left != m_left || max_width != m_max_width);
    m_left = left;
    m_max_width = max_width;
    return changed;
}

//------------------------------------------------------------------------------
void suggestionlist_impl::update_top()
{
    assert(!m_disabled);

    int32 y = m_index;
    if (m_top > y)
    {
        set_top(max<>(0, y));
    }
    else
    {
        const int32 rows = min<int32>(m_count, m_visible_rows);
        int32 top = max<int32>(0, y - (rows - 1));
        if (m_top < top)
            set_top(top);
    }

    if (!m_ignore_scroll_offset)
    {
        const int32 scroll_ofs = get_scroll_offset();
        if (scroll_ofs > 0)
        {
            y = m_index;
            const int32 last_row = max<int32>(0, m_count - m_visible_rows);
            if (m_top > max(0, y - scroll_ofs))
                set_top(max(0, y - scroll_ofs));
            else if (m_top < min(last_row, y + scroll_ofs - m_displayed_rows + 1))
                set_top(min(last_row, y + scroll_ofs - m_displayed_rows + 1));
        }
    }

    assert(m_top >= 0);
    assert(m_top <= max<int32>(0, m_count - m_visible_rows));
}

//------------------------------------------------------------------------------
void suggestionlist_impl::update_display()
{
    // The display is disabled while signaled.  Responding to the signal
    // erases the list and calls notify_cleared().
    if (clink_is_signaled())
        return;

    // No-op if there are no visible rows and nothing needs to be erased.
    if (m_disabled || (m_visible_rows <= 0 && m_any_displayed.empty()))
    {
        m_force_display = false;
        m_clear_display = false;
        return;
    }

    // If the columns changed, then everything must be redrawn.
    const bool columns_changed = update_columns();
    if (columns_changed)
        m_prev_displayed = -1;

    // Check if an update is needed.
    const bool update_needed =
        m_force_display ||              // Forcing?
        (columns_changed && !m_any_displayed.empty()) || // Columns changed?
        m_clear_display ||              // Clearing?
        m_prev_displayed != m_index ||  // Selected item changed?
        (is_active() ? (m_count > 0 && m_any_displayed.empty()) // Active and items and none displayed?
                     : (!m_any_displayed.empty()));             // Not active and anything displayed?

    // No-op and return if an update isn't needed.
    if (!update_needed)
    {
#ifdef DEBUG
        str<> value;
        if (!os::get_env("DEBUG_NO_SUGGESTIONLIST_DISPLAY_OPTIMIZATION", value) || !atoi(value.c_str()))
#endif
            return;
    }

    m_force_display = false;

#ifdef SHOW_VERT_SCROLLBARS
    m_vert_scroll_car = 0;
    m_vert_scroll_column = 0;
#endif

    // Hide cursor.
    const bool nested_coalesce = tib::display_accumulator::active();
    const bool was_visible = !nested_coalesce && show_cursor(false);

    // Remember the cursor position so it can be restored later to stay
    // consistent with Readline's view of the world.
    resync_rl_cursor_pos resync;

    tib::display_accumulator coalesce;

    // Move cursor to bottom of the input line area.
    int32 up = 0;
    g_tib->move_to_end_of_display(true);

    // Display suggestions.
    if (is_active() && m_count > 0)
    {
        str_moveable tmp;
        const int32 rows = min<>(m_visible_rows, m_count);
        m_displayed_rows = rows;

        str<16> indent;
        concat_spaces(indent, m_left);

        clink_write("\r\n", 2);
        up++;
        clink_write(indent.c_str(), indent.length());

        const bool clear_display = m_clear_display;
        if (m_clear_display)
        {
            m_prev_displayed = -1;
            m_tooltip_displayed = -1;
            m_clear_display = false;
        }

        // Build the header row.
        str<64> left;
        str<64> right;
        str<16> num;
        if (m_index < 0)
            num = "-";
        else
            num.format("%u", m_index + 1);
        left.format("%s%s<%s/%u>%s", m_header_markup_color.c_str(), ital, num.c_str(), m_count, norm);
        const int32 left_header_cells = cell_count(left.c_str());
        if (m_max_width > left_header_cells + 2) // At least 2 spaces after.
            make_sources_header(right, m_max_width - (left_header_cells + 2));

        // Show the header row.
        {
            const int32 right_header_cells = cell_count(right.c_str());
            if (m_max_width > (left_header_cells + right_header_cells))
            {
                const int32 spaces = m_max_width - (left_header_cells + right_header_cells);
                concat_spaces(tmp, spaces);
            }
        }
        clink_write(left.c_str(), left.length());
        clink_write(tmp.c_str(), tmp.length());
        clink_write(right.c_str(), right.length());
        clink_write("\x1b[m\x1b[K", 6);

        // Can't update top until after m_displayed_rows is known, so that the
        // scroll offset can be accounted for accurately in all cases.
        update_top();

#ifdef SHOW_VERT_SCROLLBARS
        m_vert_scroll_car = (use_vert_scrollbars() && m_screen_cols >= 8) ? calc_scroll_car_size(rows, m_count) : 0;
        if (m_vert_scroll_car)
            m_vert_scroll_column = m_left + m_max_width + 2 - 1;
        const int32 car_top = calc_scroll_car_offset(m_top, rows, m_count, m_vert_scroll_car);
#endif

        int32 shown = 0;
        int32 tooltip = -1;
        const int32 was_tooltip = m_tooltip_displayed;
        int32 screen_row = 0;
        for (int32 row = 0; row < rows; ++row, ++screen_row)
        {
            const int32 i = (m_top + row);
            if (i >= m_count)
                break;

            clink_write("\r\n", 2);
            ++up;

            // Print entry.
            const auto& s = m_suggestions[i];
            if (m_prev_displayed < 0 ||
                i == m_index ||
                i == m_prev_displayed ||
                screen_row >= m_any_displayed.size() ||
                m_any_displayed[screen_row] != i)
            {
                const bool selected = (i == m_index);
                const char* const selected_color = selected ? m_selected_color.c_str() : "";

                if (screen_row >= m_any_displayed.size())
                    m_any_displayed.emplace_back(i);
                else
                    m_any_displayed[screen_row] = i;
                assert(m_any_displayed.size() >= screen_row);

                left.format("%s%s>%s%s ", m_markup_color.c_str(), selected_color, m_list_color.c_str(), selected_color);
                right.format("[%s%s%s%s%s]", m_markup_color.c_str(), selected_color, s.m_source.c_str(), m_list_color.c_str(), selected_color);
                const uint32 used_width = cell_count(left.c_str()) + cell_count(right.c_str());
                if (used_width < m_max_width)
                    make_suggestion_list_string(i, tmp, m_max_width - used_width);
                else
                    tmp.clear();
                clink_write(indent.c_str(), indent.length());
                clink_write(left.c_str(), left.length());
                clink_write(tmp.c_str(), tmp.length());
                clink_write(right.c_str(), right.length());

#ifdef SHOW_VERT_SCROLLBARS
                draw_scrollbar_char(screen_row, car_top);
#endif // SHOW_VERT_SCROLLBARS

                // Clear to end of line.
                clink_write("\x1b[m\x1b[K", 6);

                // Draw or remove tooltip if needed.
                if (selected)
                {
                    if (!s.m_tooltip.empty())
                    {
                        // When inserting a tooltip, must redraw subsequent rows.
                        if (was_tooltip < 0)
                            m_prev_displayed = -1;

                        ++screen_row;
                        if (screen_row >= m_any_displayed.size())
                            m_any_displayed.emplace_back(-1);
                        else
                            m_any_displayed[screen_row] = -1;
                        assert(m_any_displayed.size() >= screen_row);

                        tooltip = m_index;
                        clink_write("\r\n", 2);
                        ++up;
                        const int32 indent_width = 4;
                        tmp.copy(indent.c_str());
                        concat_spaces(tmp, indent_width);
                        tmp << m_tooltip_color;
                        clink_write(tmp.c_str(), tmp.length());
                        const int32 tooltip_width = ellipsify(s.m_tooltip.c_str(), m_max_width - indent_width, tmp, false);
                        tmp << norm;
                        const int32 spaces = m_max_width - (indent_width + tooltip_width);
                        if (spaces > 0)
                            concat_spaces(tmp, spaces);
                        clink_write(tmp.c_str(), tmp.length());
#ifdef SHOW_VERT_SCROLLBARS
                        draw_scrollbar_char(screen_row, car_top);
#endif // SHOW_VERT_SCROLLBARS
                        clink_write("\x1b[m\x1b[K", 6);
                    }
                    else
                    {
                        // When removing a tooltip, must redraw subsequent rows.
                        if (was_tooltip >= 0)
                            m_prev_displayed = -1;
                    }
                }
            }
        }

        if (clear_display || (was_tooltip >= 0 && tooltip < 0))
            clink_write("\x1b[m\x1b[J", 6);

        assert(!m_clear_display);
        m_prev_displayed = m_index;
        assert(m_any_displayed.size() >= screen_row);
        if (m_any_displayed.size() > screen_row)
            m_any_displayed.resize(screen_row);
        m_tooltip_displayed = tooltip;
    }
    else
    {
        if (!m_any_displayed.empty())
        {
            // Move cursor to next line, then clear to end of screen.
            clink_write("\r\n", 2);
            up++;
            clink_write("\x1b[m\x1b[J", 6);
        }
        notify_cleared();
    }

    // Restore cursor position.
    str<16> s;
    if (up > 0)
    {
        s.format("\x1b[%dA", up);
        clink_write(s.c_str(), s.length());
    }
    resync.resync();

    coalesce.flush();   // Must flush otherwise get_cursor_pos() is wrong.
    coalesce.end();     // Must end before show_cursor().

    COORD cursor;
    m_mouse_offset_valid = term_get_cursor_pos(cursor.X, cursor.Y);
    if (m_mouse_offset_valid)
        m_mouse_offset = cursor.Y + !!m_input_hints + 2/*to top item*/;

    // Restore cursor.
    if (!nested_coalesce)
        show_cursor(was_visible);
}

//------------------------------------------------------------------------------
#ifdef SHOW_VERT_SCROLLBARS
void suggestionlist_impl::draw_scrollbar_char(int32 row, int32 car_top)
{
    assert(!m_disabled);

    if (m_vert_scroll_car)
    {
#ifdef USE_FULL_SCROLLBAR
        constexpr bool floating = false;
#else
        constexpr bool floating = true;
#endif
        str<16> tmp;
        const char* car = get_scroll_car_char(row, car_top, m_vert_scroll_car, floating);
        if (car)
        {
            // Space was reserved by update_layout().
            tmp.format("%s \x1b[0;90m%s", norm, car);
            clink_write(tmp.c_str(), tmp.length());
        }
#ifdef USE_FULL_SCROLLBAR
        else
        {
            // Space was reserved by update_layout().
            tmp.format("%s \x1b[0;90m%s", norm, get_scroll_track_char());
            clink_write(tmp.c_str(), tmp.length());
        }
#endif
    }
}
#endif // SHOW_VERT_SCROLLBARS

//------------------------------------------------------------------------------
void suggestionlist_impl::make_sources_header(str_base& out, uint32 max_width)
{
    assert(!m_disabled);

    // Ensure room for the "<" and ">" ends.
    if (max_width <= 2)
        return;
    max_width -= 2;

    struct source_group
    {
        const char* m_source;
        str<32> m_caption;
        uint32 m_count = 0;
        uint32 m_width = 0;
        bool m_gray = true;
    };

    const char* source = nullptr;
    std::vector<source_group> groups;
    for (size_t index = 0; index < m_suggestions.size(); ++index)
    {
        auto& s = m_suggestions[index].m_source;
        if (!source || !s.equals(source))
        {
            groups.emplace_back();
            auto& back = groups.back();
            back.m_source = s.c_str();
            source = s.c_str();
        }
        auto& back = groups.back();
        ++back.m_count;
    }

    str<128> tmp;
    int32 num = 0;
    uint32 total_width = 0;
    const uint32 max_width_for_one = max_width * 2 / 3;
    for (auto& group : groups)
    {
        if (num <= m_index && m_index < num + group.m_count)
            tmp.format("%s(%u/%u)", group.m_source, m_index - num + 1, group.m_count);
        else
            tmp.format("%s(%u)", group.m_source, group.m_count);
        group.m_width = ellipsify_ex(tmp.c_str(), max_width_for_one, ellipsify_mode::LEFT, group.m_caption, nullptr, true/*expand_ctrl*/);
        total_width += !!num + group.m_width;
        group.m_gray = !(num <= m_index && m_index < num + group.m_count);
        num += group.m_count;
    }

    bool gray = false;
    uint32 pre_width = 0;   // Width before current group.
    uint32 curr_width = 0;  // Width of current group.
    tmp.clear();
    for (auto& group : groups)
    {
        const bool was_empty = tmp.empty();

        if (!gray && group.m_gray)
        {
            gray = true;
            tmp << m_dim_color;
            tmp << ital;
        }

        if (!was_empty)
            tmp << " ";

        if (!group.m_gray)
        {
            pre_width = cell_count(tmp.c_str());
            gray = false;
            tmp << m_header_markup_color;
            tmp << ital;
        }

        tmp << group.m_caption;

        if (!group.m_gray)
            curr_width = group.m_width;
    }

    if (total_width > max_width)
    {
        const uint32 min_width_pre = (max_width - curr_width) / 2;
        const uint32 min_width_post = (max_width - curr_width) - min_width_pre;
        uint32 post_width = total_width - curr_width - pre_width;
        uint32 keep_width = max_width - curr_width;
        uint32 pre_keep = min<>(pre_width, min_width_pre);
        uint32 post_keep = min<>(post_width, min_width_post);
        if (pre_keep < min_width_pre)
            post_keep += (min_width_pre - pre_keep);
        if (post_keep < min_width_post)
            pre_keep += (min_width_post - post_keep);
        assert(pre_keep + curr_width + post_keep == max_width);

        str_moveable tmp2;
        ellipsify_ex(tmp.c_str(), total_width - (pre_width - pre_keep), ellipsify_mode::LEFT, tmp2);
        ellipsify_ex(tmp2.c_str(), total_width - (pre_width - pre_keep) - (post_width - post_keep), ellipsify_mode::RIGHT, tmp);
    }

    out.format("%s%s<%s%s%s>", m_dim_color.c_str(), ital, tmp.c_str(), m_dim_color.c_str(), ital);
}

//------------------------------------------------------------------------------
static void concat_expandctrl_adjust_highlight(str_base& out, const char* text, int32 len, int32& hs, int32& he)
{
    for (const char* walk = text; len && *walk; ++walk, --len)
    {
        if (CTRL_CHAR(*walk))
        {
            char ctrl[3] = { '^', char(UNCTRL(*walk)), 0 };
            if (hs > out.length())
                ++hs;
            if (he > out.length())
                ++he;
            out.concat(ctrl, 2);
        }
        else
        {
            out.concat(walk, 1);
        }
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::make_suggestion_list_string(int32 index, str_base& out, uint32 width)
{
    assert(!m_disabled);

    const auto& s = m_suggestions[index];
    const bool selected = (index == m_index);
    const char* const selected_color = selected ? m_selected_color.c_str() : nullptr;
    int32 match_offset = max<int32>(0, min<int32>(s.m_suggestion_offset, m_suggestions.get_line().length()));
    int32 suggestion_len = s.m_suggestion.length();

    str<128> whole;
    str<128> tmp2;

    int32 hs = s.m_highlight_offset;
    int32 he = s.m_highlight_offset + s.m_highlight_length;

    // Build the whole line.
    concat_expandctrl_adjust_highlight(whole, m_suggestions.get_line().c_str(), match_offset, hs, he);
    match_offset = whole.length();
    const uint32 pre_cells = clink_wcswidth(whole.c_str(), match_offset);
    concat_expandctrl_adjust_highlight(whole, s.m_suggestion.c_str(), s.m_suggestion.length(), hs, he);
    const uint32 suggestion_cells = clink_wcswidth(whole.c_str() + match_offset, whole.length() - match_offset);
    hs = min<int32>(hs, whole.length());
    he = min<int32>(he, whole.length());

    // Find the highlight inside it.
    uint32 pre_highlight = hs >= 0 ? clink_wcswidth_expandctrl(whole.c_str(), hs) : 0;
    uint32 post_highlight = hs >= 0 ? clink_wcswidth_expandctrl(whole.c_str() + hs, whole.length() - hs) : 0;

    // Add highlight colors.
    const char* after_highlight = whole.c_str();
    if (hs >= 0 && he > hs)
    {
        int32 adjust_match_offset = 0;
        int32 adjust_suggestion_len = 0;
        tmp2.concat(whole.c_str(), hs);
        {
            const str_base& color = m_highlight_color;
            const uint32 color_len = m_highlight_color.length() + (selected_color ? str_len(selected_color) : 0);
            tmp2.concat(color.c_str());
            if (selected_color)
                tmp2.concat(selected_color);
            if (hs < match_offset)
                adjust_match_offset += color_len;
            else
                adjust_suggestion_len += color_len;
        }
        tmp2.concat(whole.c_str() + hs, he - hs);
        {
            const str_base& color = m_list_color;
            const uint32 color_len = m_list_color.length() + (selected_color ? str_len(selected_color) : 0);
            tmp2.concat(color.c_str());
            if (selected_color)
                tmp2.concat(selected_color);
            if (he <= match_offset)
                adjust_match_offset += color_len;
            else
                adjust_suggestion_len += color_len;
        }
        tmp2.concat(whole.c_str() + he);
        after_highlight = tmp2.c_str();
        match_offset += adjust_match_offset;
        suggestion_len += adjust_suggestion_len;
    }

    // Show as much of the suggestion as possible, with at least 1/8 of the
    // available width as chars of context to the left of the start of the
    // suggestion.  This relies on ellipsify_ex both for truncation and also
    // for expanding control characters.
    str<128> tmp3;
    str<128> tmp4;
    const char* result = after_highlight;
    int32 cells = pre_cells + suggestion_cells;
    if (cells >= width && hs >= 0)
    {
        if (int32(width) - int32(post_highlight + 1) > int32(width) / 8)
            pre_highlight = min<>(pre_highlight, width - (post_highlight + 1));
        else
            pre_highlight = min<>(pre_highlight, width / 8);
        const int32 width_after_trim1 = ellipsify_ex(after_highlight, pre_highlight + post_highlight, ellipsify_mode::LEFT, tmp3, nullptr, true/*expand_ctrl*/);
        const int32 len_of_trim1 = tmp3.length() - (str_len(after_highlight) - hs);
        assert(cell_count(tmp3.c_str(), len_of_trim1) == width_after_trim1 - post_highlight);
        cells = ellipsify_ex(tmp3.c_str(), width - 1, ellipsify_mode::RIGHT, tmp4, nullptr, true/*expand_ctrl*/);
        assert(cells <= width);
        assert(cells == cell_count(tmp4.c_str()));
        result = tmp4.c_str();
    }

    // Copy into out buffer.
    out = result;

    // Pad with spaces to the specified width.
    if (cells < width)
    {
        out.concat(m_list_color.c_str());
        if (selected_color)
            out.concat(selected_color);
        concat_spaces(out, width - cells);
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::apply_suggestion(int32 index)
{
    assert(!m_disabled);
    assert(is_active());

    if (m_applied && is_locked_against_suggestions())
    {
        m_buffer->undo();
        m_applied = false;
        assert(!is_locked_against_suggestions());
    }

    if (index >= 0 && index < m_suggestions.size())
    {
        const suggestion& suggestion = m_suggestions[index];
        m_buffer->begin_undo_group();
        m_buffer->remove(suggestion.m_suggestion_offset, m_buffer->get_length());
        m_buffer->set_cursor(suggestion.m_suggestion_offset);
        m_buffer->insert(suggestion.m_suggestion.c_str());
        m_buffer->end_undo_group();

        m_applied = true;
        lock_against_suggestions(true);
    }

    m_buffer->draw();

    // NOTE:  The display_readline() call inside the draw() call automatically
    // clears and/or redraws the suggestion list as needed.
}

//------------------------------------------------------------------------------
int32 suggestionlist_impl::get_scroll_offset() const
{
    const int32 ofs = g_clink_scroll_offset.get();
    if (ofs <= 0)
        return 0;
    return min(ofs, max(0, (m_visible_rows - 1) / 2));
}

//------------------------------------------------------------------------------
void suggestionlist_impl::set_top(int32 top)
{
    assert(top >= 0);
    assert(top <= max<int32>(0, m_count - m_visible_rows));
    if (top != m_top)
    {
        m_top = top;
        m_prev_displayed = -1;
        // IMPORTANT:  Do not clear m_tooltip_displayed here; update_display()
        // still needs to know whether it was set so it knows whether to clear
        // the display at the end to erase lingering rows.
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::reset_top()
{
    m_top = -1;
    set_top(0);
    m_ignore_scroll_offset = false;
}

//------------------------------------------------------------------------------
void suggestionlist_impl::clear_index(bool force)
{
    assert(!m_disabled);

    if (force || is_locked_against_suggestions())
    {
        m_index = -1;
        m_applied = false;
        lock_against_suggestions(false);
        update_layout();
        update_display();
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::notify_cleared()
{
    m_prev_displayed = -1;
    m_any_displayed.clear();
    m_tooltip_displayed = -1;
    m_clear_display = false;
}

//------------------------------------------------------------------------------
int32 suggestionlist_impl::get_selected_history_index() const
{
    assert(!m_disabled);

    if (!is_active() || m_index < 0)
        return -1;

    return m_suggestions[m_index].m_history_index;
}

//------------------------------------------------------------------------------
bool suggestionlist_impl::remove_history_index(int32 history_index)
{
    assert(!m_disabled);

    if (!is_active() || m_index < 0)
        return false;

    if (m_suggestions[m_index].m_history_index != history_index)
        return false;

    m_suggestions.remove_if_history_index(history_index);
    m_count = m_suggestions.size();
    if (m_index >= m_count)
        m_index = m_count - 1;

    // Set m_clear_display before calling apply_suggestion so it can do the
    // clear if necessary.  That lets the subsequent update_display call turn
    // into a no-op in that case.
    m_clear_display = true;

    apply_suggestion(m_index);

    update_layout();
    update_display();
    return true;
}

//------------------------------------------------------------------------------
bool suggestionlist_impl::is_active() const
{
    return !m_disabled && m_enabled && m_buffer && m_in_line && !m_hide;
}

//------------------------------------------------------------------------------
bool suggestionlist_impl::is_active_even_if_hidden() const
{
    return !m_disabled && m_enabled && m_buffer && m_in_line;
}

//------------------------------------------------------------------------------
bool suggestionlist_impl::test_frozen()
{
    if (m_disabled)
        return true;
    if (m_index < 0 || !m_buffer)
        return false;
    if (is_locked_against_suggestions())
        return true;
    clear_index(true/*force*/);
    return false;
}

//------------------------------------------------------------------------------
void suggestionlist_impl::refresh_display(bool clear)
{
    assert(!m_disabled);
    if (!is_active())
        return;

    if (clear)
        m_clear_display = true;

    // This sounds like it would be too expensive to happen every time the
    // input line is displayed.  But it's optimized to be a no-op if the
    // suggestions haven't changed.  So it ends up nicely encapsulating the
    // details so callers don't have to know anything.
    init_suggestions();

    update_layout(true/*refreshing_display*/);
    update_display();
}

//------------------------------------------------------------------------------
void suggestionlist_impl::force_redisplay()
{
    if (is_active() && !m_any_displayed.empty())
        m_clear_display = true;
}

//------------------------------------------------------------------------------
bool suggestionlist_impl::accepts_mouse_input(mouse_input_type type) const
{
    if (!m_mouse_offset_valid)
        return false;

    switch (type)
    {
    case mouse_input_type::left_click:
    case mouse_input_type::wheel:
    case mouse_input_type::drag:
        return is_active() && m_count > 0;
    default:
        return false;
    }
}

//------------------------------------------------------------------------------
void suggestionlist_impl::hide_suggestion_list()
{
    if (m_disabled)
        return;

    allow_suggestion_list(0);
    suppress_suggestions();
    m_suggestions.clear();
    m_count = 0;
    m_index = -1;
    assert(!is_active());
    update_layout();
}



//------------------------------------------------------------------------------
// The mode values are:
//  -1  = toggle on/off
//  0   = turn off
//  1   = turn on
bool toggle_suggestion_list(int8 mode=-1)
{
    if (!s_suggestionlist)
        return false;

    return s_suggestionlist->toggle(mode);
}

//------------------------------------------------------------------------------
extern "C" void allow_suggestion_list(int allow)
{
    if (s_suggestion_list_allowed == !!allow)
        return;

    s_suggestion_list_allowed = !!allow;

    if (s_suggestionlist && !!allow != s_suggestionlist->is_active())
        s_suggestionlist->allow(allow);
}

//------------------------------------------------------------------------------
extern "C" void clear_suggestion_list_index(void)
{
    if (!s_suggestionlist)
        return;

    s_suggestionlist->clear_index();
}

//------------------------------------------------------------------------------
void notify_suggestion_list_cleared()
{
    if (!s_suggestionlist)
        return;

    s_suggestionlist->notify_cleared();
}

//------------------------------------------------------------------------------
int32 get_suggestion_list_selected_history_index()
{
    if (!s_suggestionlist)
        return -1;

    return s_suggestionlist->get_selected_history_index();
}

//------------------------------------------------------------------------------
bool remove_suggestion_list_history_index(int32 rl_history_index)
{
    if (!s_suggestionlist)
        return false;

    return s_suggestionlist->remove_history_index(rl_history_index);
}

//------------------------------------------------------------------------------
bool is_suggestion_list_enabled()
{
    return s_suggestion_list_enabled && g_autosuggest_enable.get();
}

//------------------------------------------------------------------------------
bool is_suggestion_list_active(bool even_if_hidden)
{
    if (!s_suggestionlist)
        return false;

    return even_if_hidden ?
        s_suggestionlist->is_active_even_if_hidden() :
        s_suggestionlist->is_active();
}

//------------------------------------------------------------------------------
// Whether the suggestion list's contextual mode is registered with tib.
bool has_suggestion_list_mode()
{
    return s_suggestionlist && s_suggestionlist->has_mode();
}

//------------------------------------------------------------------------------
uint32 get_suggestion_list_height()
{
    if (!s_suggestionlist)
        return 0;

    return s_suggestionlist->get_height();
}

//------------------------------------------------------------------------------
void update_suggestion_list_display(bool clear)
{
    if (!s_suggestionlist)
        return;

    s_suggestionlist->refresh_display(clear);
}

//------------------------------------------------------------------------------
// Makes the next display redraw the whole suggestion list, if it's visible.
void force_suggestion_list_redisplay()
{
    if (!s_suggestionlist)
        return;

    s_suggestionlist->force_redisplay();
}

//------------------------------------------------------------------------------
void hide_suggestion_list()
{
    if (!s_suggestionlist)
        return;

    s_suggestionlist->hide_suggestion_list();
}
