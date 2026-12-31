// Copyright (c) 2021 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include <assert.h>
#include "textlist_impl.h"
#include "editor_module.h"
#include "line_buffer.h"
#include "display_readline.h"
#include "ellipsify.h"
#include "clink_ctrlevent.h"
#include "clink_signal.h"
#include "history_list.h"
#include "history_timeformatter.h"
#include "line_editor_integration.h"
#include "rl_integration.h"
#ifdef SHOW_VERT_SCROLLBARS
#include "scroll_car.h"
#endif

#include <core/array.h>
#include <core/base.h>
#include <core/settings.h>
#include <core/str_compare.h>
#include <core/str_iter.h>
#include <core/auto_closure.h>
#include <core/debugheap.h>
#include <rl/rl_commands.h>
#include <terminal/ecma48_iter.h>
#include <terminal/wcwidth.h>
#include <terminal/terminal.h>
#include <terminal/terminal_in.h>
#include <terminal/terminal_out.h>
#include <terminal/terminal_helpers.h>
#include <terminal/terminal_host.h>
#include <terminal/key_tester.h>
#include <terminal/key_dispatcher.h>
#include <signal.h>
#include <shellapi.h>

extern "C" {
#include <compat/config.h>
#include <readline/readline.h>
#include <readline/rlprivate.h>
#include <readline/history.h>
};

class standalone_input;



//------------------------------------------------------------------------------
enum {
    bind_id_textlist_up = 60,
    bind_id_textlist_down,
    bind_id_textlist_left,
    bind_id_textlist_right,
    bind_id_textlist_ctrlleft,
    bind_id_textlist_ctrlright,
    bind_id_textlist_pgup,
    bind_id_textlist_pgdn,
    bind_id_textlist_home,
    bind_id_textlist_end,
    bind_id_textlist_ctrlhome,
    bind_id_textlist_ctrlend,
    bind_id_textlist_findincr,
    bind_id_textlist_findnext,
    bind_id_textlist_findprev,
    bind_id_textlist_copy,
    bind_id_textlist_backspace,
    bind_id_textlist_delete,
    bind_id_textlist_escape,
    bind_id_textlist_enter,
    bind_id_textlist_insert,
    bind_id_textlist_leftclick,
    bind_id_textlist_doubleclick,
    bind_id_textlist_wheelup,
    bind_id_textlist_wheeldown,
    bind_id_textlist_drag,
    bind_id_textlist_togglefilter,
    bind_id_textlist_help,
    bind_id_textlist_selfinsert,
};

//------------------------------------------------------------------------------
static setting_enum g_popup_search_mode(
    "clink.popup_search_mode",
    "Default search mode in popup lists",
    "When this is 'find', typing in popup lists moves to the next matching item.\n"
    "When this is 'filter', typing in popup lists filters the list.",
    "find,filter",
    0);

static setting_enum g_popup_delete_direction(
    "clink.popup_delete_direction",
    "Direction for repeated deletion in popup lists",
    "When this is 'down' (the default), deleting an entry in a popup list moves\n"
    "the selection down after deletion (repeated deletions delete downwards).\n"
    "When this is 'up', deleting an entry in a popup list moves the selection up\n"
    "after deletion (repeated deletions delete upwards).",
    "down,up",
    0);

extern setting_enum g_ignore_case;
extern setting_bool g_fuzzy_accent;
extern setting_enum g_history_timestamp;
extern setting_int g_clink_scroll_offset;
extern bool host_remove_dir_history(int32 index);

//------------------------------------------------------------------------------
static textlist_impl* s_textlist = nullptr;
static bool s_standalone = false;
static standalone_input* s_standalone_input = nullptr;
static int32 s_old_default_popup_search_mode = -1;
static int32 s_default_popup_search_mode = -1;
const int32 min_screen_cols = 20;

//------------------------------------------------------------------------------
static bool any_invalid_utf8(const char* s)
{
    str_iter iter(s);
    while (iter.more())
    {
        if (!iter.next())
            return true;
    }
    return false;
}

//------------------------------------------------------------------------------
static int32 make_item(const char* in, str_base& out)
{
    out.clear();

    int32 cells = 0;
    for (wcwidth_iter iter(in); int32 c = iter.next();)
    {
        if (iter.character_wcwidth_signed() < 0)
        {
            char ctrl[2];
            ctrl[0] = '^';
            ctrl[1] = CTRL_CHAR(c) ? UNCTRL(c) : '?';
            out.concat(ctrl, 2);
            cells += 2;
        }
        else
        {
            out.concat(iter.character_pointer(), iter.character_length());
            cells += iter.character_wcwidth_signed();
        }
    }

    return cells;
}

//------------------------------------------------------------------------------
static int32 make_column(const char* in, const char* end, str_base& out)
{
    out.clear();

    int32 cells = 0;

    ecma48_state state;
    ecma48_iter iter = end ? ecma48_iter(in, state, size_t(end - in)) : ecma48_iter(in, state);
    while (const ecma48_code& code = iter.next())
        if (code.get_type() == ecma48_code::type_chars)
        {
            for (wcwidth_iter inner_iter(code.get_pointer(), code.get_length());
                 int32 c = inner_iter.next();
                 )
            {
                if (c == '\r' || c == '\n')
                {
                    out.concat(" ", 1);
                    cells++;
                }
                else if (inner_iter.character_wcwidth_signed() < 0)
                {
                    char ctrl[2];
                    ctrl[0] = '^';
                    ctrl[1] = CTRL_CHAR(c) ? UNCTRL(c) : '?';
                    out.concat(ctrl, 2);
                    cells += 2;
                }
                else
                {
                    out.concat(inner_iter.character_pointer(), inner_iter.character_length());
                    cells += inner_iter.character_wcwidth_signed();
                }
            }
        }

    return cells;
}

//------------------------------------------------------------------------------
// Truncation markers occupy 1 cell each.  If the Unicode ellipsis occupies 1
// cell then it's used for both ends; otherwise "<" marks left truncation and
// ">" marks right truncation, in marker_color (followed by restore_color).
struct truncation_markers
{
    truncation_markers(const char* marker_color, const char* restore_color)
    {
        const ellipsis_info e = get_ellipsis();
        if (e.cells == 1)
        {
            left.concat(e.text, e.len);
            right.concat(e.text, e.len);
        }
        else
        {
            left << marker_color << "<" << restore_color;
            right << marker_color << ">" << restore_color;
        }
    }

    static constexpr int32 cells = 1;
    str<32> left;
    str<32> right;
};

//------------------------------------------------------------------------------
static int32 limit_cells(const char* in, int32 limit, int32& cells, int32 horz_offset=0, str_base* out=nullptr, const char** text_ptr=nullptr,
                         const char* marker_color="", const char* restore_color="")
{
    if (out)
        out->clear();
    if (text_ptr)
        *text_ptr = nullptr;

    cells = 0;
    wcwidth_iter iter(in, strlen(in));
    const truncation_markers markers(marker_color, restore_color);

    if (horz_offset)
    {
        int32 skip = horz_offset;
        const char* const orig = in;
        while (skip > 0 && iter.next())
        {
            const int32 width = iter.character_wcwidth_onectrl();
            if (width > 0)
            {
                skip -= width;
                in += iter.character_length();
            }
        }

        if (out)
        {
            out->concat(markers.left.c_str(), markers.left.length());
            cells += markers.cells;
            for (skip = markers.cells; skip > 0 && iter.next();)
            {
                const int32 width = iter.character_wcwidth_onectrl();
                if (width > 0)
                {
                    skip -= width;
                    in += iter.character_length();
                }
            }
        }
    }

    const char* end = in;
    const char* end_truncate = nullptr;
    int32 cells_truncate = 0;
    bool limited = false;
    const int32 reserve = out ? markers.cells : 0;
    while (true)
    {
        end = iter.get_pointer();
        const int32 c = iter.next();
        if (!c)
            break;
        const int32 width = iter.character_wcwidth_onectrl();
        if (cells + width > limit - reserve)
        {
            if (!end_truncate)
            {
                end_truncate = iter.character_pointer();
                cells_truncate = cells;
            }
            if (cells + width > limit)
            {
                end = end_truncate;
                cells = cells_truncate;
                limited = true;
                break;
            }
        }
        cells += width;
    }

    if (out && (out->length() || limited))
    {
        out->concat(in, int32(end - in));
        if (limited && cells + markers.cells <= limit)
        {
            out->concat(markers.right.c_str(), markers.right.length());
            cells += markers.cells;
        }
        if (text_ptr)
            *text_ptr = out->c_str();
        return out->length();
    }

    if (text_ptr)
        *text_ptr = in;
    return int32(end - in);
}

//------------------------------------------------------------------------------
static bool strstr_compare(const str_base& needle, const char* haystack)
{
    if (haystack && *haystack)
    {
        str_iter sift(haystack);
        while (sift.more())
        {
            int32 cmp = str_compare(needle.c_str(), sift.get_pointer());
            if (cmp == -1 || cmp == needle.length())
                return true;
            sift.next();
        }
    }

    return false;
}



//------------------------------------------------------------------------------
popup_results::popup_results(popup_result result, int32 index, const char* text)
    : m_result(result)
    , m_index(index)
    , m_text(text)
{
}

//------------------------------------------------------------------------------
void popup_results::clear()
{
    m_result = popup_result::cancel;
    m_index = -1;
    m_text.free();
    m_reset_history_index = false;
}



//------------------------------------------------------------------------------
class standalone_input : public input_dispatcher, public key_tester
{
    typedef editor_module                       module;
    typedef fixed_array<editor_module*, 16>     modules;

public:
                        standalone_input();
    void                on_resize();

    // input_dispatcher
    bool                available(uint32 timeout) override;
    int32               peek() override;
    bool                dispatch() override;

    // key_tester
    bool                is_bound(const char* seq, int32 len) override;
    bool                accepts_mouse_input(mouse_input_type type) override;
    bool                translate(const char* seq, int32 len, str_base& out) override;

private:
    module::context     get_context();

    modules             m_modules;
};



//------------------------------------------------------------------------------
textlist_impl::addl_columns::addl_columns(textlist_impl::item_store& store)
    : m_store(store)
{
}

//------------------------------------------------------------------------------
const char* textlist_impl::addl_columns::get_col_text(int32 row, int32 col) const
{
    return m_rows[row].column[col];
}

//------------------------------------------------------------------------------
int32 textlist_impl::addl_columns::get_col_longest(int32 col) const
{
    return m_longest[col];
}

//------------------------------------------------------------------------------
int32 textlist_impl::addl_columns::get_col_layout_width(int32 col) const
{
    return m_layout_width[col];
}

//------------------------------------------------------------------------------
const char* textlist_impl::addl_columns::add_entry(const char* ptr)
{
    size_t len_match = strlen(ptr);
    ptr += len_match + 1;

    const char* display = ptr;
    size_t len_display = strlen(ptr);
    ptr += len_display + 1;

    add_columns(ptr);

    return display;
}

//------------------------------------------------------------------------------
void textlist_impl::addl_columns::add_columns(const char* ptr)
{
    column_text column_text = {};
    if (*ptr)
    {
        str<> tmp;
        int32 col = 0;
        bool any_tabs = false;
        while (col < sizeof_array(column_text.column))
        {
            const char* tab = strchr(ptr, '\t');
            const int32 cells = make_column(ptr, tab, tmp);
            column_text.column[col] = m_store.add(tmp.c_str());
            m_longest[col] = max<int32>(m_longest[col], cells);
            ptr = tab;
            if (!ptr)
                break;
            any_tabs = true;
            col++;
            ptr++;
        }
        m_any_tabs |= any_tabs;
    }

    m_rows.emplace_back(std::move(column_text));
}

//------------------------------------------------------------------------------
void textlist_impl::addl_columns::erase_row(int32 row)
{
    assert(row >= 0 && row < m_rows.size());
    if (row >= 0 && row < m_rows.size())
        m_rows.erase(m_rows.begin() + row);
}

//------------------------------------------------------------------------------
int32 textlist_impl::addl_columns::calc_widths(int32 available)
{
    memset(&m_layout_width, 0, sizeof(m_layout_width));

    bool pending[_countof(m_layout_width)] = {};
    for (int32 col = _countof(m_layout_width); col--;)
    {
        if (m_longest[col])
        {
            pending[col] = true;
            available -= col_padding;
        }
    }

    if (available > 0)
    {
        int32 divisor = 0;
        for (int32 col = _countof(m_layout_width); col--;)
        {
            if (pending[col])
                ++divisor;
        }

        while (divisor)
        {
            bool share = true;

            const int32 threshold = available / divisor;
            for (int32 col = _countof(m_layout_width); col--;)
            {
                if (pending[col] && m_longest[col] <= threshold)
                {
                    m_layout_width[col] = m_longest[col];
                    available -= m_longest[col];
                    --divisor;
                    pending[col] = false;
                    share = false;
                }
            }

            if (share)
            {
                if (divisor)
                {
                    for (int32 col = _countof(m_layout_width); col--;)
                    {
                        if (pending[col])
                        {
                            // Using threshold accumulates all rounding errors
                            // into column 0.  Or using available/(divisor--)
                            // each time could distribute the rounding errors
                            // across the columns.
#ifdef ADDL_COLUMNS_DISTRIBUTE_ROUNDING_ERRORS
                            const int32 col_width = available / (divisor--);
#else
                            const int32 col_width = threshold;
#endif
                            m_layout_width[col] = col_width;
                            available -= col_width;
#ifdef ADDL_COLUMNS_DISTRIBUTE_ROUNDING_ERRORS
                            if (!divisor)
                                break;
#endif
                        }
                    }
                }
                break;
            }
        }
    }

    return available;
}

//------------------------------------------------------------------------------
bool textlist_impl::addl_columns::get_any_tabs() const
{
    return m_any_tabs;
}

//------------------------------------------------------------------------------
void textlist_impl::addl_columns::clear()
{
    std::vector<column_text> zap;
    m_rows = std::move(zap);
    memset(&m_longest, 0, sizeof(m_longest));
    memset(&m_layout_width, 0, sizeof(m_longest));
    m_any_tabs = false;
}



//------------------------------------------------------------------------------
static const char c_mouse_input_command[] = "popup-list-mouse-input";

//------------------------------------------------------------------------------
static const struct
{
    const char*     name;
    uint8           id;
} c_textlist_commands[] =
{
    { "popup-list-up",              bind_id_textlist_up },
    { "popup-list-down",            bind_id_textlist_down },
    { "popup-list-left",            bind_id_textlist_left },
    { "popup-list-right",           bind_id_textlist_right },
    { "popup-list-scroll-left",     bind_id_textlist_ctrlleft },
    { "popup-list-scroll-right",    bind_id_textlist_ctrlright },
    { "popup-list-pgup",            bind_id_textlist_pgup },
    { "popup-list-pgdn",            bind_id_textlist_pgdn },
    { "popup-list-first",           bind_id_textlist_home },
    { "popup-list-last",            bind_id_textlist_end },
    { "popup-list-scroll-home",     bind_id_textlist_ctrlhome },
    { "popup-list-scroll-end",      bind_id_textlist_ctrlend },
    { "popup-list-find-next",       bind_id_textlist_findnext },
    { "popup-list-find-prev",       bind_id_textlist_findprev },
    { "popup-list-copy",            bind_id_textlist_copy },
    { "popup-list-backspace",       bind_id_textlist_backspace },
    { "popup-list-delete",          bind_id_textlist_delete },
    { "popup-list-cancel",          bind_id_textlist_escape },
    { "popup-list-accept",          bind_id_textlist_enter },
    { "popup-list-insert",          bind_id_textlist_insert },
    { "popup-list-toggle-filter",   bind_id_textlist_togglefilter },
    { "popup-list-help",            bind_id_textlist_help },
    { "popup-list-self-insert",     bind_id_textlist_selfinsert },
};

//------------------------------------------------------------------------------
static std::shared_ptr<tib::key_table> make_key_table()
{
    auto t = std::make_shared<tib::key_table>();

    const auto bind = [&t](const char* keyseq, const char* name, bool pattern=false) {
        const bool added = t->add(keyseq, tib::binding_target_func(name), pattern);
        assert(added);
        suppress_unused_var(added);
    };

    bind("%s", "popup-list-self-insert", true);

    bind("\x1b[A", "popup-list-up");                        // Up
    bind("\x1b[B", "popup-list-down");                      // Down
    bind("\x1b[D", "popup-list-left");                      // Left
    bind("\x1b[C", "popup-list-right");                     // Right
    bind("\x1b[1;5D", "popup-list-scroll-left");            // Ctrl+Left
    bind("\x1b[1;5C", "popup-list-scroll-right");           // Ctrl+Right
    bind("\x1b[5~", "popup-list-pgup");                     // PgUp
    bind("\x1b[6~", "popup-list-pgdn");                     // PgDn
    bind("\x1b[H", "popup-list-first");                     // Home
    bind("\x1b[F", "popup-list-last");                      // End
    bind("\x1b[1;5H", "popup-list-scroll-home");            // Ctrl+Home
    bind("\x1b[1;5F", "popup-list-scroll-end");             // Ctrl+End
    bind("\x1bOR", "popup-list-find-next");                 // F3
    bind("\x1b[1;2R", "popup-list-find-prev");              // Shift+F3
    bind("\x0c", "popup-list-find-next");                   // Ctrl+L
    bind("\x1b[27;6;76~", "popup-list-find-prev");          // Ctrl+Shift+L
    bind("\x03", "popup-list-copy");                        // Ctrl+C
    bind("\x08", "popup-list-backspace");                   // Backspace
    bind("\r", "popup-list-accept");                        // Enter
    bind("\x1b[27;2;13~", "popup-list-insert");             // Shift+Enter
    bind("\x1b[27;5;13~", "popup-list-insert");             // Ctrl+Enter

    bind("\x04", "popup-list-delete");                      // Ctrl+D
    bind("\x1b[3~", "popup-list-delete");                   // Del

    bind("\x07", "popup-list-cancel");                      // Ctrl+G
    if (const char* esc = get_bindable_esc())
        bind(esc, "popup-list-cancel");                     // Esc

    bind("\x1b[<%#;%#;%#M", c_mouse_input_command, true);

    bind("\x1bOS", "popup-list-toggle-filter");             // F4
    bind("\x1bOP", "popup-list-help");                      // F1

    return t;
}



//------------------------------------------------------------------------------
textlist_impl::textlist_impl(input_dispatcher& dispatcher)
    : m_dispatcher(dispatcher)
    , m_columns(m_store)
{
}

//------------------------------------------------------------------------------
int32_t textlist_impl::dispatch(const tib::cstring& sequence, int32_t key, const tib::binding_target* binding, const tib::resolved_binding* resolved) noexcept
{
    if (m_active && binding && binding->get_type() == tib::binding_type::func)
    {
        const char* const name = binding->get_text();
        if (_stricmp(c_mouse_input_command, name) == 0)
        {
            on_mouse_input(sequence, key, resolved);
            return 0;
        }

        for (const auto& command : c_textlist_commands)
        {
            if (_stricmp(command.name, name) == 0)
            {
                handle_input(command.id, sequence.c_str(), uint32(sequence.length()), resolved ? &resolved->params : nullptr);
                return 0;
            }
        }
    }

    tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
popup_results textlist_impl::activate(const char* title, const char** entries, int32 count, int32 index, bool reverse, textlist_mode mode, entry_info* infos, bool has_columns, const popup_config* config)
{
    allow_suggestion_list(0);

    if (s_standalone_input)
        s_standalone_input->on_resize();

    if (s_old_default_popup_search_mode != g_popup_search_mode.get())
    {
        s_old_default_popup_search_mode = g_popup_search_mode.get();
        s_default_popup_search_mode = s_old_default_popup_search_mode;
    }

    reset();
    m_results.clear();

    if (!s_standalone)
    {
        assert(m_buffer);
        if (!m_buffer)
            return popup_result::error;
    }

    if (!entries || count <= 0)
        return popup_result::error;

    // Attach to list of items.
    m_entries = entries;
    m_infos = infos;
    m_count = count;
    m_original_count = count;

    // Initialize the various modes.
    m_reverse = config ? config->reverse : reverse;
    m_pref_height = config ? config->height : 0;
    m_pref_width = config ? config->width : 0;
    m_mode = mode;
    m_history_mode = is_history_mode(mode);
    m_was_default_search_mode = (!config || config->search_mode < 0);
    m_filter = (m_was_default_search_mode ? s_default_popup_search_mode : config->search_mode) > 0;
    m_show_numbers = m_history_mode;
    m_win_history = (mode == textlist_mode::win_history);
    m_del_callback = config ? config->del_callback : nullptr;

    // Make sure there's room.
    update_layout();
    if (m_visible_rows <= 0)
    {
        reset();
        return popup_result::error;
    }

    // Activate key bindings.
    assert(m_in_line);
    if (!m_in_line)
    {
        reset();
        return popup_result::error;
    }
    clear_all_bindings();
    add_bindings(make_key_table(), tib::binding_policy::exclusive);
    g_key_dispatcher.push_target(weak_from_this());

    // Capture signals when standalone, so Ctrl-Break can erase the popup list.
    std::unique_ptr<ctrlevent_scope> ctrlevent;
    if (s_standalone)
        ctrlevent = std::make_unique<ctrlevent_scope>(ctrlevent_mode::consume);

    // Initialize colors.
    init_colors(config);

    // Maybe format history timestamps.
    const bool history_timestamps = (m_history_mode &&
        ((g_history_timestamp.get() == 2 && (!rl_explicit_arg || rl_numeric_arg)) ||
         (g_history_timestamp.get() == 1 && rl_explicit_arg && rl_numeric_arg)));
    history_list* histlist = history_list::get();
    assertimplies(history_timestamps, !has_columns);
    history_timeformatter timeformatter;
    if (history_timestamps)
        timeformatter.set_timeformat(nullptr, true);

#ifdef USE_MEMORY_TRACKING
    sane_alloc_config sane = dbggetsaneallocconfig();
    if (history_timestamps)
        dbgsetsanealloc(max<int32>(count * (32 + (sizeof(void*)*3)), 256*1024), 1024*1024, nullptr);
#endif

    // Gather the items.
    str<> tmp;
    str<> tmp2;
    for (int32 i = 0; i < count; i++)
    {
        const char* text;
        if (has_columns)
            text = m_columns.add_entry(m_entries[i]);
        else
        {
            text = m_entries[i];
            if (history_timestamps)
            {
                const int32 j = m_infos ? m_infos[i].index : i;
                const auto* e = histlist->get_entry(j);
                const char* timestamp = e ? e->m_timestamp.get() : nullptr;
                tmp2.clear();
                if (timestamp && *timestamp)
                {
                    const time_t tt = time_t(atoi(timestamp));
                    timeformatter.format(tt, tmp);
                    tmp2.format("%-*s\t", timeformatter.max_timelen(), tmp.c_str());
                }
                m_columns.add_columns(tmp2.c_str());
            }
        }
        m_longest = max<int32>(m_longest, make_item(text, tmp));
        m_items.push_back(m_store.add(tmp.c_str()));
    }
    m_has_columns = has_columns || history_timestamps;

    if (title && *title)
        m_default_title = title;

    // Initialize the view.
    if (index < 0 || index >= m_count)
    {
        m_index = m_count - 1;
        m_top = max<int32>(0, m_count - m_visible_rows);
    }
    else
    {
        m_index = index;
        m_top = max<int32>(0, min<int32>(m_index - (m_visible_rows / 2), m_count - m_visible_rows));
    }

    show_cursor(false);
    lock_cursor(true);

    assert(!m_active);
    m_active = true;
    m_reset_history_index = false;
    m_mouse_left_down = false;

    // The popup list receives input now, so a drag must not continue a press
    // that the editor handled before the popup list was activated.
    if (g_tib)
        tib::reset_mouse_input(*g_tib);
    update_display();

    // Dispatch input until a command or event ends the popup list.
    while (m_active)
    {
        // A deferred find must not outlive the typeahead that deferred it,
        // even when the typeahead never reaches handle_input().
        if (m_pending_find && !m_dispatcher.available(0))
            flush_pending_find();
        if (!m_dispatcher.dispatch())
            break;
    }

    // Cancel if the dispatch loop is left unexpectedly (e.g. signal).
    if (m_active)
        cancel(popup_result::cancel);

    // Deactivate key bindings.
    g_key_dispatcher.pop_target(weak_from_this());

    assert(!m_active);
    if (s_standalone)
    {
        update_display();
    }
    else
    {
        // A popup list can overlay the input line, so the input line must be
        // redisplayed even if a signal ended the popup list.  But the display
        // is disabled while signaled, so temporarily clear the signal.
        const int32 sig = clink_is_signaled();
        if (sig)
            clink_clear_signaled();
        update_display();
        refresh_input_line();
        if (sig)
            clink_set_signaled(sig);
    }

    lock_cursor(false);
    show_cursor(true);

    popup_results results;
    results.m_result = m_results.m_result;
    results.m_index = m_results.m_index;
    results.m_text = std::move(m_results.m_text);
    results.m_reset_history_index = (!s_standalone && m_reset_history_index);

    reset();
    m_results.clear();

    if (s_standalone)
    {
        ctrlevent.reset();
        // Re-raise the signal so the interpreter's signal handler can respond.
        const int32 sig = clink_is_signaled();
        if (sig)
        {
            clink_clear_signaled();
            raise(sig);
        }
    }

#ifdef USE_MEMORY_TRACKING
    if (history_timestamps)
        dbgsetsaneallocconfig(sane);
#endif

    return results;
}

//------------------------------------------------------------------------------
bool textlist_impl::is_active() const
{
    return m_active;
}

//------------------------------------------------------------------------------
bool textlist_impl::accepts_mouse_input(mouse_input_type type) const
{
    if (!m_mouse_offset_valid)
        return false;

    switch (type)
    {
    case mouse_input_type::left_click:
    case mouse_input_type::wheel:
    case mouse_input_type::drag:
        return true;
    default:
        return false;
    }
}

//------------------------------------------------------------------------------
void textlist_impl::on_begin_line(const context& context)
{
    assert(term_active());
    assert(!s_textlist);
    s_textlist = this;
    m_buffer = &context.buffer;
    m_in_line = true;

    m_scroll_helper.clear();

    m_screen_cols = term_get_columns();
    m_screen_rows = term_get_rows();
    update_layout();
}

//------------------------------------------------------------------------------
void textlist_impl::on_end_line()
{
    s_textlist = nullptr;
    m_buffer = nullptr;
    m_in_line = false;
}

//------------------------------------------------------------------------------
static void advance_index(int32& i, int32 direction, int32 max_count)
{
    i += direction;
    if (direction < 0)
    {
        if (i < 0)
            i = max_count - 1;
    }
    else
    {
        if (i >= max_count)
            i = 0;
    }
}

//------------------------------------------------------------------------------
void textlist_impl::on_need_input()
{
}

//------------------------------------------------------------------------------
static uint32 get_param(const tib::binding_params* params, size_t index)
{
    if (!params || index >= params->size())
        return 0;
    return uint32(atoi((*params)[index].c_str()));
}

//------------------------------------------------------------------------------
void textlist_impl::on_mouse_input(const tib::cstring& sequence, int32_t key, const tib::resolved_binding* resolved)
{
    const tib::binding_params* params = resolved ? &resolved->params : nullptr;

    uint8 id;
    switch (decode_mouse_action(key, get_param(params, 0)))
    {
    case mouse_action::left_click:
        id = bind_id_textlist_leftclick;
        m_mouse_left_down = true;
        if (m_clicks.on_left_click(get_param(params, 1), get_param(params, 2)))
            id = bind_id_textlist_doubleclick;
        break;
    case mouse_action::drag:
        // Ignore drags unless a left click was received since activation.
        if (!m_mouse_left_down)
            return;
        id = bind_id_textlist_drag;
        break;
    case mouse_action::wheel_up:        id = bind_id_textlist_wheelup; break;
    case mouse_action::wheel_down:      id = bind_id_textlist_wheeldown; break;
    default:                            return;
    }

    handle_input(id, sequence.c_str(), uint32(sequence.length()), params);
}

//------------------------------------------------------------------------------
void textlist_impl::handle_input(const uint8 id, const char* const keys, const uint32 keys_len, const tib::binding_params* const params)
{
    assert(m_active);

    bool set_input_clears_needle = true;
    bool from_begin = false;
    bool need_display = false;
    bool advance_before_find = false;

    // Cancel if no room.
    if (m_visible_rows <= 0)
    {
        cancel(popup_result::cancel);
        return;
    }

    m_ignore_scroll_offset = false;

    if (m_pending_find &&
        id != bind_id_textlist_backspace &&
        id != bind_id_textlist_selfinsert)
    {
        flush_pending_find();
    }

    switch (id)
    {
    case bind_id_textlist_up:
        m_index--;
        if (m_index < 0)
            m_index = _rl_menu_complete_wraparound ? m_count - 1 : 0;
navigated:
        if (m_needle_is_number)
        {
            m_needle.clear();
            m_needle_not_found = false;
            m_needle_is_number = false;
            m_input_clears_needle = false;
            m_override_title.clear();
        }
        m_index = max(0, m_index);
        update_display();
        break;
    case bind_id_textlist_down:
        m_index++;
        if (m_index >= m_count)
            m_index = _rl_menu_complete_wraparound ? 0 : m_count - 1;
        goto navigated;

    case bind_id_textlist_home:
        m_index = 0;
        goto navigated;
    case bind_id_textlist_end:
        m_index = m_count - 1;
        goto navigated;

    case bind_id_textlist_pgup:
    case bind_id_textlist_pgdn:
        {
            const int32 y = m_index;
            const int32 rows = min<int32>(m_count, m_visible_rows);
            const int32 scroll_ofs = get_scroll_offset();
            // Use rows as the page size (vs the more common rows-1) for
            // compatibility with Conhost's F7 popup list behavior.
            const int32 scroll_rows = (rows - scroll_ofs);
            if (id == bind_id_textlist_pgup)
            {
                if (y > 0)
                {
                    int32 new_y = max<int32>(0, (y <= m_top + scroll_ofs) ? y - scroll_rows : m_top + scroll_ofs);
                    m_index += (new_y - y);
                    goto navigated;
                }
            }
            else if (id == bind_id_textlist_pgdn)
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

    case bind_id_textlist_findnext:
    case bind_id_textlist_findprev:
        set_input_clears_needle = false;
        if (m_win_history)
            break;
        advance_before_find = true;
find:
        if (do_find((id == bind_id_textlist_findprev) ? -1 : 1, from_begin, advance_before_find))
            need_display = true;
        if (need_display)
            update_display();
        break;

    case bind_id_textlist_copy:
        {
            const char* text = m_entries[m_index];
            os::set_clipboard_text(text, int32(strlen(text)));
            set_input_clears_needle = false;
        }
        break;

    case bind_id_textlist_delete:
        {
            if (m_index < 0 || m_index >= m_count)
                break;

            // Remove the entry.
            const int32 original_index = get_original_index(m_index);
            const int32 external_index = m_infos ? m_infos[original_index].index : original_index;
            if (m_history_mode)
            {
                // Remove the corresponding history entry.
                if (!do_remove_history(external_index))
                {
                    tib::ding();
                    break;
                }
                m_reset_history_index = true;
            }
            else if (m_mode == textlist_mode::directories)
            {
                if (!host_remove_dir_history(external_index))
                {
                    tib::ding();
                    break;
                }
            }
            else if (m_del_callback)
            {
                if (!m_del_callback(external_index))
                {
                    tib::ding();
                    break;
                }
            }
            else
            {
                break;
            }

            // Remove the item from the popup list.
            const int32 old_rows = min<int32>(m_visible_rows, m_count);
            int32 move_count = (m_original_count - 1) - original_index;
            memmove(m_entries + original_index, m_entries + original_index + 1, move_count * sizeof(m_entries[0]));
            m_items.erase(m_items.begin() + original_index);
            if (m_has_columns)
                m_columns.erase_row(original_index);
            if (m_infos)
            {
                memmove(m_infos + original_index, m_infos + original_index + 1, move_count * sizeof(m_infos[0]));
                for (int32 i = m_original_count - 1; i-- > original_index;)
                    m_infos[i].index--;
            }
            if (!m_filtered_items.empty())
            {
                m_filtered_items.erase(m_filtered_items.begin() + m_index);
                for (int32 i = m_count - 1; i-- > m_index;)
                    m_filtered_items[i]--;
            }
            m_count--;
            m_original_count--;
            if (!m_original_count)
            {
                cancel(popup_result::cancel);
                return;
            }

            // Move index.
            if (g_popup_delete_direction.get() == 0)    // 'down'
            {
                if (m_index >= m_count)
                    m_index = m_count - 1;
            }
            else                                        // 'up'
            {
                if (m_index > 0)
                    m_index--;
            }

            // Redisplay.
            {
                const int32 new_rows = min<int32>(m_visible_rows, m_count);
                if (new_rows < old_rows)
                    m_force_clear = true;

                update_layout();

                int32 delta = m_index - m_top;
                if (delta >= m_visible_rows - 1)
                    delta = m_visible_rows - 2;
                if (delta <= 0)
                    delta = 1;
                if (delta >= m_visible_rows)
                    delta = 0;

                int32 top = max<int32>(0, m_index - delta);
                const int32 max_top = max<int32>(0, m_count - m_visible_rows);
                if (top > max_top)
                    top = max_top;
                set_top(top);

                m_prev_displayed = -1;
                update_display();
            }
        }
        break;

    case bind_id_textlist_escape:
        cancel(popup_result::cancel);
        return;

    case bind_id_textlist_enter:
        if (m_index < 0 || m_index >= m_count)
            break;
        cancel(popup_result::use);
        return;

    case bind_id_textlist_insert:
do_insert:
        if (m_index < 0 || m_index >= m_count)
            break;
        cancel(popup_result::select);
        return;

    case bind_id_textlist_leftclick:
    case bind_id_textlist_doubleclick:
    case bind_id_textlist_drag:
        {
            const uint32 now = m_scroll_helper.on_input();

            uint32 p0, p1;
            p0 = get_param(params, 1);
            p1 = get_param(params, 2);
            mouse_to_screen_buffer_pos(p0, p1);
            const uint32 rows = min<int32>(m_count, m_visible_rows);

#ifdef SHOW_VERT_SCROLLBARS
            if (m_vert_scroll_car &&
                (id == bind_id_textlist_leftclick ||
                 id == bind_id_textlist_doubleclick))
            {
                const int32 row = p1 - m_mouse_offset;
                m_scroll_bar_clicked = (p0 == m_vert_scroll_column && row >= 0 && row < rows);
            }

            if (m_scroll_bar_clicked)
            {
                const int32 row = min<int32>(max<int32>(p1 - m_mouse_offset, 0), rows - 1);
                m_index = hittest_scroll_car(row, rows, m_count);
                set_top(min<int32>(max<int32>(m_index - ((rows - 1) / 2), 0), m_count - rows));
                goto navigated;
            }
#endif

            if (id != bind_id_textlist_drag)
            {
                if (int32(p1) < m_mouse_offset - 1 || p1 >= m_mouse_offset - 1 + rows + 2/*border*/)
                {
                    cancel(popup_result::cancel);
                    return;
                }
                if (p0 < m_mouse_left || p0 >= m_mouse_left + m_mouse_width)
                    break;
            }
            p1 -= m_mouse_offset;
            if (p1 < rows)
            {
                m_index = p1 + m_top;
                m_ignore_scroll_offset = true;
                if (id == bind_id_textlist_doubleclick)
                {
                    update_display();
                    cancel(popup_result::use);
                    return;
                }
                goto navigated;
            }
            else if (id == bind_id_textlist_drag && m_scroll_helper.can_scroll())
            {
                if (int32(p1) < 0)
                {
                    if (m_top > 0)
                    {
                        set_top(max<int32>(0, m_top - m_scroll_helper.scroll_speed()), true);
                        m_index = m_top;
                        assert(m_ignore_scroll_offset);
                        goto navigated;
                    }
                }
                else
                {
                    if (m_top + rows < m_count)
                    {
                        set_top(min<int32>(m_count - rows, m_top + m_scroll_helper.scroll_speed()), true);
                        m_index = m_top + rows - 1;
                        assert(m_ignore_scroll_offset);
                        goto navigated;
                    }
                }
            }
        }
        break;

    case bind_id_textlist_wheelup:
    case bind_id_textlist_wheeldown:
        {
            const uint32 p0 = get_mouse_wheel_lines();
            if (id == bind_id_textlist_wheelup)
                m_index -= min<uint32>(m_index, p0);
            else
                m_index += min<uint32>(m_count - 1 - m_index, p0);
            m_ignore_scroll_offset = false;
            goto navigated;
        }
        break;

    case bind_id_textlist_left:
        if (m_win_history)
            goto do_insert;
        adjust_horz_offset(-1);
        break;
    case bind_id_textlist_right:
        if (m_win_history)
            goto do_insert;
        adjust_horz_offset(+1);
        break;
    case bind_id_textlist_ctrlleft:
        adjust_horz_offset(-16);
        break;
    case bind_id_textlist_ctrlright:
        adjust_horz_offset(+16);
        break;
    case bind_id_textlist_ctrlhome:
        adjust_horz_offset(-999999);
        break;
    case bind_id_textlist_ctrlend:
        adjust_horz_offset(+999999);
        break;

    case bind_id_textlist_togglefilter:
        if (!m_win_history)
        {
            if (m_filter)
                clear_filter();
            m_filter = !m_filter;
            if (m_was_default_search_mode)
                s_default_popup_search_mode = m_filter ? 1 : 0;
            need_display = true;
            goto update_needle;
        }
        break;
    case bind_id_textlist_help:
        AllowSetForegroundWindow(ASFW_ANY);
        ShellExecute(0, nullptr, "https://chrisant996.github.io/clink/clink.html#popup-windows", 0, 0, SW_NORMAL);
        break;

    case bind_id_textlist_backspace:
    case bind_id_textlist_selfinsert:
        {
            set_input_clears_needle = false;

            if (id == bind_id_textlist_backspace)
            {
                if (!m_needle.length())
                    break;
                int32 point = _rl_find_prev_mbchar(const_cast<char*>(m_needle.c_str()), m_needle.length(), MB_FIND_NONZERO);
                m_needle.truncate(point);
                m_needle_not_found = false;
                need_display = true;
                from_begin = !m_win_history;
                goto update_needle;
            }

            // Collect the input.
            {
                if (m_input_clears_needle)
                {
                    assert(!m_win_history);
                    if (!m_filter)
                    {
                        m_needle.clear();
                        m_needle_not_found = false;
                        m_needle_is_number = false;
                    }
                    m_input_clears_needle = false;
                }

                auto len = keys_len;
                for (const char* seq = keys; len-- > 0; ++seq)
                {
                    const uint8 cc = *seq;
                    if (CTRL_CHAR(cc))
                    {
                        // Discard ctrl characters (especially ESC when the
                        // terminal.raw_esc setting is enabled).
                    }
                    else if (!m_win_history)
                    {
                        m_override_title.clear();
                        m_needle.concat(seq, 1);
                        need_display = true;
                    }
                    else if (cc >= '0' && cc <= '9')
                    {
                        if (!m_needle_is_number)
                        {
                            need_display = need_display || m_has_override_title;
                            m_override_title.clear();
                            m_needle.clear();
                            m_needle_not_found = false;
                            m_needle_is_number = true;
                        }
                        if (m_needle.length() < 6)
                        {
                            m_needle.concat(seq, 1);
                        }
                    }
                    else
                    {
                        need_display = need_display || m_has_override_title;
                        m_override_title.clear();
                        m_needle.clear();
                        m_needle.concat(seq, 1);
                        m_needle_not_found = false;
                        m_needle_is_number = false;
                    }
                }
            }

            // Handle the input.
update_needle:
            if (!m_win_history)
            {
                advance_before_find = false;
                m_override_title.clear();
                if (m_needle.length())
                    m_override_title.format("%s: %-10s", m_filter ? "filter" : "find", m_needle.c_str());
                if (m_needle_not_found)
                {
                    assert(!m_filter);
                    assert(!m_win_history);
                    if (need_display)
                        update_display();
                    break;
                }
                if (tib::g_optimize_self_insert &&
                    (m_filter || any_invalid_utf8(m_needle.c_str())) &&
                    m_dispatcher.available(0))
                {
                    m_pending_find = true;
                    m_pending_find_direction = (id == bind_id_textlist_findprev) ? -1 : 1;
                    m_pending_find_from_begin = from_begin;
                    m_pending_find_advance_before = advance_before_find;
                    break;
                }
                goto find;
            }
            else if (m_needle_is_number)
            {
                if (m_needle.length())
                {
                    need_display = true;
                    m_override_title.clear();
                    m_override_title.format("enter history number: %-6s", m_needle.c_str());
                    int32 i = atoi(m_needle.c_str());
                    if (m_infos)
                    {
                        int32 lookup = 0;
                        char lookupstr[16];
                        char needlestr[16];
                        _itoa_s(i, needlestr, 10);
                        const int32 needlestr_len = int32(strlen(needlestr));
                        while (lookup < m_count)
                        {
                            _itoa_s(get_item_info(lookup).index + 1, lookupstr, 10);
                            if (strncmp(needlestr, lookupstr, needlestr_len) == 0)
                            {
                                i = lookup;
                                break;
                            }
                            lookup++;
                        }
                        // If the input history history number isn't found, i is
                        // m_count and correctly skips updating m_index.
                        i = lookup;
                    }
                    else
                    {
                        i--;
                    }
                    if (i >= 0 && i < m_count)
                    {
                        m_index = i;
                        if (m_index < m_top || m_index >= m_top + m_visible_rows)
                            m_top = max<int32>(0, min<int32>(m_index - (m_visible_rows / 2), m_count - m_visible_rows));
                        m_prev_displayed = -1;
                        need_display = true;
                    }
                }
                else if (m_override_title.length())
                {
                    need_display = true;
                    m_override_title.clear();
                }
            }
            else if (m_needle.length())
            {
                advance_before_find = true;
                goto find;
            }

            if (need_display)
                update_display();
        }
        break;
    }

    if (set_input_clears_needle && !m_win_history)
        m_input_clears_needle = true;
}

//------------------------------------------------------------------------------
void textlist_impl::on_matches_changed(const context& context, const line_state& line, const char* needle)
{
}

//------------------------------------------------------------------------------
void textlist_impl::on_terminal_resize(int32 columns, int32 rows, const context& context)
{
    m_screen_cols = columns;
    m_screen_rows = rows;

    if (m_active)
        cancel(popup_result::cancel);
}

//------------------------------------------------------------------------------
void textlist_impl::on_signal(int32 sig)
{
    if (m_active)
    {
        // This is only reachable when standalone; otherwise the popup list
        // ends before the line editor responds to the signal.
        assert(s_standalone);
        m_active = false;
        update_display();
        m_active = true;
    }
}

//------------------------------------------------------------------------------
void textlist_impl::cancel(popup_result result)
{
    assert(m_active);

    m_results.clear();
    m_results.m_result = result;
    if (result == popup_result::use || result == popup_result::select)
    {
        if (m_index >= 0 && m_index < m_count)
        {
            const int32 original_index = get_original_index(m_index);
            m_results.m_index = original_index;
            m_results.m_text = m_entries[original_index];
        }
    }

    m_active = false;
}

//------------------------------------------------------------------------------
void textlist_impl::update_layout()
{
    int32 slop_rows = 2;
    int32 border_rows = 2;
    int32 target_rows = m_pref_height;

    if (target_rows)
    {
        m_visible_rows = min<int32>(target_rows, m_screen_rows - border_rows - slop_rows);
    }
    else
    {
        target_rows = m_history_mode ? 20 : 10;
        m_visible_rows = min<int32>(target_rows, (m_screen_rows / 2) - border_rows - slop_rows);
    }

    if (m_screen_cols <= min_screen_cols)
        m_visible_rows = 0;

    m_max_num_cells = 0;
    if (m_show_numbers && m_original_count > 0)
    {
        str<> tmp;
        tmp.format("%u: ", m_infos ? m_infos[m_original_count - 1].index + 1 : m_original_count);
        m_max_num_cells = tmp.length();
    }

#ifdef SHOW_VERT_SCROLLBARS
    m_vert_scroll_car = calc_scroll_car_size(m_visible_rows, m_count);
    m_vert_scroll_column = 0;
#endif

    m_ignore_scroll_offset = false;
}

//------------------------------------------------------------------------------
void textlist_impl::update_top()
{
    const int32 y = m_index;
    if (m_top > y)
    {
        set_top(y);
    }
    else
    {
        const int32 rows = min<int32>(m_count, m_visible_rows);
        int32 top = max<int32>(0, y - max<int32>(rows - 1, 0));
        if (m_top < top)
            set_top(top);
    }

    if (!m_ignore_scroll_offset)
    {
        const int32 scroll_ofs = get_scroll_offset();
        if (scroll_ofs > 0)
        {
            const int32 visible_rows = min<int32>(m_count, m_visible_rows);
            const int32 last_row = max(0, m_count - visible_rows);
            if (m_top > max(0, m_index - scroll_ofs))
                set_top(max(0, m_index - scroll_ofs));
            else if (m_top < min(last_row, m_index + scroll_ofs - visible_rows + 1))
                set_top(max(0, min(last_row, m_index + scroll_ofs - visible_rows + 1)));
        }
    }

    assert(m_top >= 0);
    assert(m_top <= max<int32>(0, m_count - m_visible_rows));
}

//------------------------------------------------------------------------------
// Each of these must occupy exactly 1 cell.
struct box_chars
{
    const char* top_left;
    const char* top_right;
    const char* bottom_left;
    const char* bottom_right;
    const char* horz;
    const char* vert;
    const char* left_cap;       // Ends the line before a title.
    const char* right_cap;      // Starts the line after a title.
};

static const box_chars c_unicode_box_chars = {
    "\xe2\x94\x8c",                                                     // ┌
    "\xe2\x94\x90",                                                     // ┐
    "\xe2\x94\x94",                                                     // └
    "\xe2\x94\x98",                                                     // ┘
    "\xe2\x94\x80",                                                     // ─
    "\xe2\x94\x82",                                                     // │
    "\xe2\x94\xa4",                                                     // ┤
    "\xe2\x94\x9c",                                                     // ├
};

static const box_chars c_ascii_box_chars = {
    "+", "+", "+", "+", "-", "|", "|", "|",
};

//------------------------------------------------------------------------------
static const box_chars& get_box_chars()
{
    return use_ascii_box_drawing() ? c_ascii_box_chars : c_unicode_box_chars;
}

//------------------------------------------------------------------------------
static void make_horz_border(const char* message, int32 col_width, bool bars, str_base& out,
                             const char* header_color=nullptr, const char* border_color=nullptr)
{
    const box_chars& box = get_box_chars();

    out.clear();

    if (!message || !*message)
    {
        while (col_width-- > 0)
            out.concat(box.horz);
        return;
    }

    if (!header_color || !border_color || _strcmpi(header_color, border_color) == 0)
    {
        header_color = nullptr;
        border_color = nullptr;
    }

    int32 cells = 0;
    int32 len = 0;

    {
        const char* walk = message;
        int32 remaining = col_width - (2 + 2); // Bars, spaces.
        wcwidth_iter iter(message);
        while (iter.next())
        {
            const int32 width = iter.character_wcwidth_onectrl();
            if (width > remaining)
                break;
            cells += width;
            remaining -= width;
            len += iter.character_length();
        }
    }

    int32 x = (col_width - cells) / 2;
    x--;

    for (int32 i = x; i-- > 0;)
    {
        if (i == 0 && bars)
            out.concat(box.left_cap);
        else
            out.concat(box.horz);
    }

    x += 1 + cells + 1;
    if (header_color && border_color)
        out.concat(header_color);
    out.concat(" ", 1);
    out.concat(message, len);
    out.concat(" ", 1);
    if (header_color && border_color)
        out.concat(border_color);

    bool cap = bars;
    for (int32 i = col_width - x; i-- > 0;)
    {
        if (cap)
        {
            cap = false;
            out.concat(box.right_cap);
        }
        else
        {
            out.concat(box.horz);
        }
    }
}

//------------------------------------------------------------------------------
void textlist_impl::update_display()
{
    const bool is_filter_active = (m_original_count && !m_filter_string.empty());
    if (m_visible_rows > 0 || is_filter_active)
    {
        // Remember the cursor position so it can be restored later to stay
        // consistent with Readline's view of the world.
        resync_rl_cursor_pos resync;
        int32 up = 0;

        tib::display_accumulator coalesce;

        // Move cursor to next line.  I.e. the list goes immediately below the
        // cursor line and may overlay some lines of input.
        if (!s_standalone || resync.get_cursor_x() > 0)
        {
            clink_write("\n", 1);
            up++;
        }

        // Display list.
        const int32 count = m_count;
        str<> line;
        if (m_active && (count > 0 || is_filter_active))
        {
            update_top();

            const bool draw_border = (m_prev_displayed < 0) || m_override_title.length() || m_has_override_title;
            m_has_override_title = !m_override_title.empty();

            const bool show_del = (m_history_mode || m_mode == textlist_mode::directories || m_del_callback);
            str<> footer;
            if (show_del)
                footer.concat("Del=Delete");
            if (m_history_mode)
            {
                if (!footer.empty())
                    footer.concat("  ");
                footer.concat("Enter=Execute");
            }
            if (!m_needle.empty() && !m_win_history)
            {
                if (!footer.empty())
                    footer.concat("  ");
                footer.concat("F4=Mode");
            }
            if (!get_bindable_esc())
            {
                if (!footer.empty())
                    footer.concat("  ");
                footer.concat("^G=Cancel");
            }

            int32 longest;
            if (m_pref_width)
            {
                longest = m_pref_width;
                longest = max<int32>(longest, 10); // Too narrow doesn't draw well.
            }
            else
            {
                longest = m_longest + m_max_num_cells;
                if (m_has_columns)
                {
                    for (int32 i = 0; i < max_columns; i++)
                    {
                        const int32 x = m_columns.get_col_longest(i);
                        if (x)
                            longest += 2 + x;
                    }
                }
                longest = max<int32>(longest, max<int32>(40, cell_count(footer.c_str())));
            }

            longest = max<int32>(longest, cell_count(m_default_title.c_str()) + 4);

            // The popup fits between area_left and area_right.  With a border
            // around the input line, the area is the inner input area, unless
            // that is too narrow.
            int32 area_left = 0;
            int32 area_cols = 0;
            int32 area_right = 0;
            if (!s_standalone && g_tib && g_tib->get_border())
            {
                get_inner_input_columns(area_left, area_cols);
                area_right = area_left + area_cols;
            }
            if (area_cols <= min_screen_cols)
            {
                area_cols = (m_screen_cols < 40) ? m_screen_cols : max<int32>(40, m_screen_cols - 4);
                area_left = (m_screen_cols - area_cols) / 2;
                area_right = m_screen_cols - area_left;
            }

            const int32 effective_screen_cols = area_cols;
            const int32 popup_width = min<int32>(longest + 2, effective_screen_cols); // +2 for borders.
            const int32 content_width = popup_width - 2;

            const bool clear_eol = (content_width < m_prev_content_width);
            if (content_width != m_prev_content_width)
                m_prev_displayed = -1;
            m_prev_content_width = content_width;

            str<> noescape;
            str<> left;
            str<> horzline;
            str<> tmp;
            const box_chars& box = get_box_chars();

            {
                int32 x = resync.get_cursor_x() - ((popup_width + 1) / 2);
                if (x + popup_width > area_right)
                    x = area_right - popup_width;
                if (x < area_left)
                    x = area_left;
                if (x > 0)
                    left.format("\x1b[%uG", x + 1);
                m_mouse_left = x + 1;
                m_mouse_width = content_width;
            }

            if (m_prev_displayed < 0)
            {
                m_horz_scroll_range = 0;
                m_horz_item_enabled = 0;
                memset(m_horz_column_enabled, 0, sizeof(m_horz_column_enabled));
                m_item_cells = max<int32>(0, min<int32>(m_longest, (m_mouse_width / (m_has_columns ? 2 : 1)) - m_max_num_cells));

                if (m_item_cells > 0)
                {
                    // Add columns to total width.
                    if (m_has_columns)
                        m_item_cells += m_columns.calc_widths(m_mouse_width - (m_max_num_cells + m_item_cells));

                    // Identify which columns need horizontal scrolling.
                    m_horz_item_enabled = (m_item_cells < m_longest);
                    if (m_has_columns)
                    {
                        for (int32 col = max_columns; col--;)
                            m_horz_column_enabled[col] = (m_columns.get_col_layout_width(col) < m_columns.get_col_longest(col));
                    }

                    // Init the range for horizontal scrolling.
                    uint32 longest_visible = 0;
                    const int32 rows = min<int32>(m_count, m_visible_rows);
                    for (int32 row = 0; row < rows; ++row)
                    {
                        // Expand control characters to "^A" etc.
                        longest_visible = max<int32>(longest_visible, make_item(get_item_text(m_top + row), tmp));
                    }
                    m_horz_scroll_range = max<int32>(m_horz_scroll_range, longest_visible - m_item_cells);
                    if (m_has_columns)
                    {
                        for (int32 col = max_columns; col--;)
                        {
                            longest_visible = 0;
                            for (int32 row = 0; row < rows; ++row)
                            {
                                const char* col_text = get_col_text(m_top + row, col);
                                if (col_text)
                                {
                                    // Expand control characters to "^A" etc.
                                    longest_visible = max<int32>(longest_visible, make_item(col_text, tmp));
                                }
                            }
                            m_horz_scroll_range = max<int32>(m_horz_scroll_range, longest_visible - m_columns.get_col_layout_width(col));
                        }
                    }
                }
            }

            // Display border.
            if (draw_border)
            {
                make_horz_border(m_has_override_title ? m_override_title.c_str() : m_default_title.c_str(), content_width, m_has_override_title, horzline,
                                 m_color.header.c_str(), m_color.border.c_str());
                line.clear();
                line << left << m_color.border << box.top_left;
                line << horzline;
                line << box.top_right << "\x1b[m";
                if (clear_eol)
                    line << tib::term_erase_to_eol();
                clink_write(line.c_str(), line.length());
            }

#ifdef SHOW_VERT_SCROLLBARS
            const int32 car_top = calc_scroll_car_offset(m_top, m_visible_rows, count, m_vert_scroll_car);
            m_vert_scroll_column = m_mouse_left + m_mouse_width;
#endif

            // Display items.
            for (int32 row = 0; row < m_visible_rows; row++)
            {
                const int32 i = m_top + row;
                if (i >= count)
                    break;

                clink_write("\r\n", 2);
                up++;

                if (m_prev_displayed < 0 ||
                    i == m_index ||
                    i == m_prev_displayed)
                {
                    line.clear();
                    line << left << m_color.border << box.vert;

                    const str_base& maincolor = (i == m_index) ? m_color.select : m_color.items;
                    line << maincolor;

                    int32 spaces = content_width;
                    int32 item_spaces = m_item_cells ? m_item_cells : spaces;

                    if (m_show_numbers)
                    {
                        const int32 history_index = m_infos ? get_item_info(i).index : get_original_index(i);
                        const char ismark = (m_infos && get_item_info(i).marked);
                        const char mark = ismark ? '*' : ' ';
                        const char* color = !ismark ? "" : (i == m_index) ? m_color.selectdesc.c_str() : m_color.desc.c_str();
                        const char* uncolor = !ismark ? "" : (i == m_index) ? m_color.select.c_str() : m_color.items.c_str();
                        tmp.clear();
                        tmp.format("%*u:%s%c%s", max<>(0, m_max_num_cells - 2), history_index + 1, color, mark, uncolor);
                        line << tmp;                                    // history number
                        const uint32 number_cells = cell_count(tmp.c_str());
                        if (spaces > number_cells)
                            spaces -= number_cells;
                        else
                            spaces = 0;
                        // NOTE: item_spaces already accounts for m_max_num_cells.
                    }

                    int32 cell_len;
                    const char* item_text;
                    const int32 char_len = limit_cells(get_item_text(i), item_spaces, cell_len, m_horz_offset * m_horz_item_enabled, &tmp, &item_text,
                                                       ((i == m_index) ? m_color.selectdesc : m_color.desc).c_str(), maincolor.c_str());
                    line.concat(item_text, char_len);                   // main text
                    spaces -= cell_len;

                    if (m_has_columns)
                    {
                        const str_base& desc_color = (i == m_index) ? m_color.selectdesc : m_color.desc;

                        if (m_columns.get_any_tabs())
                        {
                            const uint32 pad_to = (m_item_cells ? m_item_cells : m_longest) - cell_len;
                            make_spaces(min<int32>(spaces, pad_to), tmp);
                            line << tmp;                                // spaces
                            spaces -= tmp.length();
                        }

                        bool first_col = true;
                        for (int32 col = 0; col < max_columns && spaces > 0; col++)
                        {
                            const int32 col_width = m_columns.get_col_layout_width(col);
                            if (col_width <= 0)
                                continue;

                            static_assert(col_padding <= 2, "col_padding is wider than the static spaces string");
                            line.concat("  ", min<int32>(col_padding, spaces));
                            spaces -= min<int32>(col_padding, spaces);

                            const char* col_text = get_col_text(i, col);
                            const int32 col_len = limit_cells(col_text ? col_text : "", spaces, cell_len, m_horz_offset * m_horz_column_enabled[col], &tmp, &col_text,
                                                           desc_color.c_str(), desc_color.c_str());

                            if (first_col)
                            {
                                first_col = false;
                                if (!desc_color.empty())
                                    line << desc_color;
                            }
                            line.concat(col_text, col_len);             // column text
                            spaces -= cell_len;

                            int32 pad = min<int32>(spaces, col_width - cell_len);
                            if (pad > 0)
                            {
                                make_spaces(pad, tmp);
                                line << tmp;                            // spaces
                                spaces -= tmp.length();
                            }
                        }
                    }

                    make_spaces(spaces, tmp);
                    line << tmp;                                        // spaces

                    line << "\x1b[m" << m_color.border;
#ifdef SHOW_VERT_SCROLLBARS
                    const char* car = get_scroll_car_char(row, car_top, m_vert_scroll_car, false/*floating*/);
                    if (car)
                        line << car;
                    else
#endif
                        line << box.vert;
                    line << "\x1b[m";
                    if (clear_eol)
                        line << tib::term_erase_to_eol();
                    clink_write(line.c_str(), line.length());
                }
            }

            // Display border.
            if (draw_border)
            {
                clink_write("\r\n", 2);
                up++;
                make_horz_border(footer.empty() ? nullptr : footer.c_str(), content_width, true/*bars*/, horzline, m_color.footer.c_str(), m_color.border.c_str());
                line.clear();
                line << left << m_color.border << box.bottom_left;
                line << horzline;
                line << box.bottom_right << "\x1b[m";
                if (clear_eol)
                    line << tib::term_erase_to_eol();
                clink_write(line.c_str(), line.length());
            }

            if (m_force_clear)
                clink_write("\x1b[m\x1b[J", 6);

            m_prev_displayed = m_index;
        }
        else
        {
            // Clear to end of screen.
            clink_write("\x1b[m\x1b[J", 6);

            // Clearing can erase part of the input line and border, so the
            // next display must redraw them.
            if (g_tib)
            {
                g_tib->force_redisplay();
                g_tib->invalidate_border();
            }

            m_prev_displayed = -1;
        }

        m_force_clear = false;

        // Restore cursor position.
        str<16> s;
        if (up > 0)
        {
            s.format("\x1b[%dA", up);
            clink_write(s.c_str(), s.length());
        }
        coalesce.end();
        COORD cursor;
        m_mouse_offset_valid = term_get_cursor_pos(cursor.X, cursor.Y);
        if (m_mouse_offset_valid)
        {
            m_mouse_offset = cursor.Y + 1/*to top item*/;
            if (!s_standalone)
                m_mouse_offset += 1/*to border*/;
        }
        resync.resync(false/*update_rl_last_pos*/);
    }
}

//------------------------------------------------------------------------------
bool textlist_impl::do_find(int32 direction, const bool from_begin, const bool advance_before_find)
{
    if (m_needle_not_found)
        return false;

    bool need_display = false;

    if (m_filter && !m_win_history)
    {
        if (filter_items())
        {
            m_prev_displayed = -1;
            m_force_clear = true;
            need_display = true;
        }
    }
    else
    {
        if (m_reverse)
            direction = 0 - direction;

        int32 mode = g_ignore_case.get();
        if (mode < 0 || mode >= str_compare_scope::num_scope_values)
            mode = str_compare_scope::exact;
        str_compare_scope _(mode, g_fuzzy_accent.get());

        int32 i = m_index;
        if (from_begin)
            i = m_reverse ? m_count - 1 : 0;

        if (advance_before_find)
            advance_index(i, direction, m_count);

        int32 original = i;
        while (true)
        {
            if (clink_is_signaled())
                break;

            bool match;
            if (m_win_history)
            {
                match = str_compare(m_needle.c_str(), get_item_text(i));
            }
            else
            {
                match = strstr_compare(m_needle, get_item_text(i));
                if (m_has_columns)
                {
                    for (int32 col = 0; !match && col < max_columns; col++)
                        match = strstr_compare(m_needle, m_columns.get_col_text(i, col));
                }
            }

            if (match)
            {
                m_index = i;
                if (m_index < m_top || m_index >= m_top + m_visible_rows)
                    m_top = max<int32>(0, min<int32>(m_index - (m_visible_rows / 2), m_count - m_visible_rows));
                m_prev_displayed = -1;
                need_display = true;
                break;
            }

            advance_index(i, direction, m_count);
            if (i == original)
            {
                if (!m_filter && !m_win_history)
                    m_needle_not_found = true;
                break;
            }
        }
    }

    return need_display;
}

//------------------------------------------------------------------------------
void textlist_impl::flush_pending_find()
{
    assert(m_pending_find);
    m_pending_find = false;
    do_find(m_pending_find_direction, m_pending_find_from_begin, m_pending_find_advance_before);
    update_display();
}

//------------------------------------------------------------------------------
int32 textlist_impl::get_scroll_offset() const
{
    const int32 ofs = g_clink_scroll_offset.get();
    if (ofs <= 0)
        return 0;
    return min(ofs, max(0, (m_visible_rows - 1) / 2));
}

//------------------------------------------------------------------------------
void textlist_impl::set_top(int32 top, bool ignore_scroll_offset)
{
    assert(top >= 0);
    assert(top <= max<int32>(0, m_count - m_visible_rows));
    if (top != m_top)
    {
        m_top = top;
        m_prev_displayed = -1;
        m_ignore_scroll_offset = ignore_scroll_offset;
    }
}

//------------------------------------------------------------------------------
void textlist_impl::adjust_horz_offset(int32 delta)
{
    const int32 was = m_horz_offset;

    m_horz_offset += delta;
    m_horz_offset = min<int32>(m_horz_offset, m_horz_scroll_range);
    m_horz_offset = max<int32>(m_horz_offset, 0);

    if (was != m_horz_offset)
    {
        m_prev_displayed = -1;
        update_display();
    }
}

//------------------------------------------------------------------------------
static void init_color(const str_base* first, const char* second, str_base& out)
{
    if (first && first->length())
        out = first->c_str();
    else
        out = second;
}

//------------------------------------------------------------------------------
static void wrap_color(str_base& color)
{
    str<64> tmp;
    tmp = color.c_str();
    color.format("\x1b[%sm", tmp.c_str());
}

//------------------------------------------------------------------------------
void textlist_impl::init_colors(const popup_config* config)
{
    init_color(config ? &config->colors.items : nullptr, get_popup_colors(), m_color.items);
    init_color(config ? &config->colors.desc : nullptr, get_popup_desc_colors(), m_color.desc);
    init_color(config ? &config->colors.border : nullptr, get_popup_border_colors(config && !config->colors.items.empty() ? m_color.items.c_str() : nullptr), m_color.border);
    init_color(config ? &config->colors.header : nullptr, get_popup_header_colors(config && (!config->colors.items.empty() || !config->colors.border.empty()) ? m_color.border.c_str() : nullptr), m_color.header);
    init_color(config ? &config->colors.footer : nullptr, get_popup_footer_colors(config && (!config->colors.items.empty() || !config->colors.border.empty()) ? m_color.border.c_str() : nullptr), m_color.footer);
    init_color(config ? &config->colors.select : nullptr, get_popup_select_colors(config && !config->colors.items.empty() ? m_color.items.c_str() : nullptr), m_color.select);
    init_color(config ? &config->colors.selectdesc : nullptr, get_popup_selectdesc_colors(config && (!config->colors.items.empty() || !config->colors.select.empty()) ? m_color.select.c_str() : nullptr), m_color.selectdesc);

    wrap_color(m_color.items);
    wrap_color(m_color.desc);
    wrap_color(m_color.border);
    wrap_color(m_color.header);
    wrap_color(m_color.footer);
    wrap_color(m_color.select);
    wrap_color(m_color.selectdesc);
}

//------------------------------------------------------------------------------
void textlist_impl::reset()
{
    // Don't reset screen row and cols; they stay in sync with the terminal.

    m_reset_history_index = false;

    m_visible_rows = 0;
    m_max_num_cells = 0;
    m_item_cells = 0;
    m_longest_visible = 0;
    m_horz_offset = 0;
    m_horz_item_enabled = 0;
    memset(m_horz_column_enabled, 0, sizeof(m_horz_column_enabled));
    m_horz_scroll_range = 0;
    m_default_title.clear();
    m_override_title.clear();
    m_has_override_title = false;
    m_force_clear = false;

    m_count = 0;
    m_entries = nullptr;    // Don't free; is only borrowed.
    m_infos = nullptr;      // Don't free; is only borrowed.
    m_items = std::move(std::vector<const char*>());
    m_longest = 0;
    m_columns.clear();

    m_filter_string.clear();
    m_filter_saved_index = -1;
    m_filter_saved_top = -1;
    m_original_count = 0;
    m_filtered_items = std::move(std::vector<int32>());

    m_mode = textlist_mode::general;
    m_pref_height = 0;
    m_pref_width = 0;
    m_history_mode = false;
    m_show_numbers = false;
    m_win_history = false;
    m_has_columns = false;
    m_del_callback = nullptr;

    m_prev_content_width = 0;

    m_top = 0;
    m_index = 0;
    m_prev_displayed = -1;

    m_needle.clear();
    m_needle_not_found = false;
    m_needle_is_number = false;
    m_input_clears_needle = false;
    m_ignore_scroll_offset = false;
    m_pending_find = false;

    m_store.clear();
}

//------------------------------------------------------------------------------
int32 textlist_impl::get_original_index(int32 index) const
{
    if (!m_filter_string.empty())
        index = m_filtered_items[index];
    return index;
}

//------------------------------------------------------------------------------
const char* textlist_impl::get_item_text(int32 index) const
{
    if (!m_filter_string.empty())
        index = m_filtered_items[index];
    return m_items[index];
}

//------------------------------------------------------------------------------
const char* textlist_impl::get_col_text(int32 index, int32 col) const
{
    if (!m_filter_string.empty())
        index = m_filtered_items[index];
    return m_columns.get_col_text(index, col);
}

//------------------------------------------------------------------------------
const entry_info& textlist_impl::get_item_info(int32 index) const
{
    assert(m_infos);
    if (!m_filter_string.empty())
        index = m_filtered_items[index];
    return m_infos[index];
}

//------------------------------------------------------------------------------
void textlist_impl::clear_filter()
{
    if (!m_filter_string.empty())
    {
        m_count = m_original_count;
        m_filter_string.clear();
        m_filtered_items.clear();
        m_index = m_filter_saved_index;
        m_ignore_scroll_offset = false;
        set_top(m_filter_saved_top);
#ifdef SHOW_VERT_SCROLLBARS
        m_vert_scroll_car = calc_scroll_car_size(m_visible_rows, m_count);
#endif
    }
}

//------------------------------------------------------------------------------
bool textlist_impl::filter_items()
{
    assert(!m_needle_is_number);

    if (m_filter_string.equals(m_needle.c_str()))
        return false;

    if (m_needle.empty())
    {
        clear_filter();
        return true;
    }

    int32 mode = g_ignore_case.get();
    if (mode < 0 || mode >= str_compare_scope::num_scope_values)
        mode = str_compare_scope::exact;
    str_compare_scope _(mode, g_fuzzy_accent.get());

    int32 defer_test = 0;
    int32 tested = 0;
    auto test_input = [&](){
        ++tested;
        defer_test = 128;
        if (!m_dispatcher.available(0))
            return false;
        const int32 c = m_dispatcher.peek();
        if (c < 0)
            return false;
        if (c != 0x08 && (c < ' ' || !tib::is_input_byte(c)))
        {
            defer_test = 999999;
            return false;
        }
        return true;
    };

    // Build new filtered list.
    std::vector<int32> filtered_items;
    if (!m_filter_string.empty() && strncmp(m_needle.c_str(), m_filter_string.c_str(), m_filter_string.length()) == 0)
    {
        // Further filter the filtered list.
        for (size_t i = 0; i < m_filtered_items.size(); ++i)
        {
            // Interrupt if signaled or if more input is available.
            if (clink_is_signaled())
                return false;
            if (!defer_test-- && test_input())
                return false;

            const int32 original_index = m_filtered_items[i];

            bool match = m_needle.empty() || strstr_compare(m_needle, m_items[original_index]);
            if (m_has_columns)
            {
                for (int32 col = 0; !match && col < max_columns; col++)
                    match = strstr_compare(m_needle, m_columns.get_col_text(original_index, col));
            }

            if (match)
                filtered_items.push_back(original_index);
        }
    }
    else
    {
        for (size_t i = 0; i < m_items.size(); ++i)
        {
            // Interrupt if signaled or if more input is available.
            if (clink_is_signaled())
                return false;
            if (!defer_test-- && test_input())
                return false;

            bool match = m_needle.empty() || strstr_compare(m_needle, m_items[i]);
            if (m_has_columns)
            {
                for (int32 col = 0; !match && col < max_columns; col++)
                    match = strstr_compare(m_needle, m_columns.get_col_text(i, col));
            }

            if (match)
                filtered_items.push_back(int32(i));
        }
    }

    // Swap new filtered list into place.
    m_filtered_items = std::move(filtered_items);
    m_count = int32(m_filtered_items.size());

    // Save selected item if no filtered applied yet.
    if (m_filter_string.empty())
    {
        m_filter_saved_index = m_index;
        m_filter_saved_top = m_top;
    }

    // Remember the filter string.
    m_filter_string = m_needle.c_str();

    // Reset the selected item.
    if (m_reverse)
        m_index = max(0, m_count - 1);
    else
        m_index = 0;
    set_top(0);
    assert(!m_ignore_scroll_offset);
    update_top();

#ifdef SHOW_VERT_SCROLLBARS
    // Update the size of the scroll bar, since m_count may have changed.
    m_vert_scroll_car = calc_scroll_car_size(m_visible_rows, m_count);
#endif

    return true;
}



//------------------------------------------------------------------------------
textlist_impl::item_store::~item_store()
{
    clear();
}

//------------------------------------------------------------------------------
const char* textlist_impl::item_store::add(const char* item)
{
    unsigned len = unsigned(strlen(item) + 1);

    if (len > m_back - m_front)
    {
        page* p = (page*)VirtualAlloc(nullptr, pagesize, MEM_COMMIT, PAGE_READWRITE);
        p->next = m_page;
        m_page = p;
        m_front = &p->data - (const char*)p;
        m_back = 65536;
    }

    char* p = reinterpret_cast<char*>(m_page) + m_front;
    memcpy(p, item, len);
    m_front += len;
    return p;
}

//------------------------------------------------------------------------------
void textlist_impl::item_store::clear()
{
    while (m_page)
    {
        page* p = m_page;
        m_page = p->next;
        VirtualFree(p, 0, MEM_RELEASE);
    }

    m_front = m_back = 0;
}



//------------------------------------------------------------------------------
popup_results activate_text_list(const char* title, const char** entries, int32 count, int32 current, bool has_columns, const popup_config* config)
{
    if (!s_textlist)
        return popup_result::error;

    return s_textlist->activate(title, entries, count, current, false/*reverse*/, textlist_mode::general, nullptr, has_columns, config);
}

//------------------------------------------------------------------------------
popup_results activate_directories_text_list(const char** dirs, int32 count)
{
    if (!s_textlist)
        return popup_result::error;

    return s_textlist->activate("Directories", dirs, count, count - 1, true/*reverse*/, textlist_mode::directories, nullptr, false);
}

//------------------------------------------------------------------------------
popup_results activate_history_text_list(const char** history, int32 count, int32 current, entry_info* infos, bool win_history)
{
    if (!s_textlist)
        return popup_result::error;

    assert(current >= 0);
    assert(current < count);
    textlist_mode mode = win_history ? textlist_mode::win_history : textlist_mode::history;
    return s_textlist->activate("History", history, count, current, true/*reverse*/, mode, infos, false);
}



//------------------------------------------------------------------------------
standalone_input::standalone_input()
{
    assert(term_active());

    assert(!g_textlist);
    g_textlist = std::make_shared<textlist_impl>(*this);

    *m_modules.push_back() = g_textlist.get();

    module::context context = get_context();
    for (auto* module : m_modules)
        module->on_begin_line(context);
}

//------------------------------------------------------------------------------
void standalone_input::on_resize()
{
    auto cols = term_get_columns();
    auto rows = term_get_rows();

    module::context context = get_context();
    for (auto* module : m_modules)
        module->on_terminal_resize(cols, rows, context);
}

//------------------------------------------------------------------------------
bool standalone_input::available(uint32 timeout)
{
    return tib::term_in_available(timeout);
}

//------------------------------------------------------------------------------
int32 standalone_input::peek()
{
    const int32 c = tib::term_in_peek();
    return (c < 0) ? terminal_in::input_none : c;
}

//------------------------------------------------------------------------------
bool standalone_input::dispatch()
{
    key_tester* const old_key_tester = term_set_key_tester(this);
    auto_closure restore_key_tester([old_key_tester](){
        term_set_key_tester(old_key_tester);
    });

    g_key_dispatcher.select();

    // There is no outer input loop when standalone, so respond here.
    if (const int32 sig = clink_is_signaled())
    {
        for (auto* module : m_modules)
            module->on_signal(sig);
        return false;
    }

    if (g_key_dispatcher.timeout_pending())
    {
        g_key_dispatcher.dispatch_timeout();
        return true;
    }

    const int32 key = tib::term_in();

    switch (key)
    {
    case terminal_in::input_none:
        return true;
    case terminal_in::input_terminal_resize:
        on_resize();
        return true;
    }

    if (!terminal_in::is_input_byte(key))
        return false;

    g_key_dispatcher.dispatch(uint8(key));
    return true;
}

//------------------------------------------------------------------------------
editor_module::context standalone_input::get_context()
{
    assert(term_active());
    module::context context = { nullptr, nullptr, *(line_buffer*)nullptr, *(matches*)nullptr, *(word_classifications*)nullptr, *(input_hint*)nullptr };
    return context;
}

//------------------------------------------------------------------------------
bool standalone_input::is_bound(const char* seq, int32 len)
{
    return g_key_dispatcher.is_bound(seq, len);
}

//------------------------------------------------------------------------------
bool standalone_input::accepts_mouse_input(mouse_input_type type)
{
    // Keyboard macro recording should be impossible in the standalone Lua
    // interpreter, but in case that changes someday, block it explicitly.
    assert(!g_key_dispatcher.is_recording_kbd_macro());
    if (g_key_dispatcher.is_recording_kbd_macro())
        return false;

    if (g_textlist && g_textlist->is_active())
        return g_textlist->accepts_mouse_input(type);
    return false;
}

//------------------------------------------------------------------------------
bool standalone_input::translate(const char* seq, int32 len, str_base& out)
{
    return false;
}

//------------------------------------------------------------------------------
void init_standalone_textlist()
{
    assert(term_active());
    assert(!s_standalone_input);

    // This initializes s_textlist.
    s_standalone = true;
    s_standalone_input = new standalone_input();

    // Since there is no inputrc file in standalone mode, set some defaults.
    _rl_menu_complete_wraparound = false;   // Affects textlist_impl.
}
