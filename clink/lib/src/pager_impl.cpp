// Copyright (c) 2020 Christopher Antos, Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include <assert.h>
#include "pager_impl.h"
#include "editor_module.h"
#include "line_buffer.h"
#include "line_state.h"
#include "clink_ctrlevent.h"

#include <core/base.h>
#include <core/settings.h>
#include <core/str_iter.h>
#include <core/auto_closure.h>
#include <terminal/terminal.h>

setting_color g_color_interact(
    "color.interact",
    "For user-interaction prompts",
    "Used when Clink displays text or prompts such as a pager's 'More?'.",
    "bold");



//------------------------------------------------------------------------------
enum {
    bind_id_pager_page      = 30,
    bind_id_pager_halfpage,
    bind_id_pager_line,
    bind_id_pager_help,
    bind_id_pager_stop,
    bind_id_pager_ignore,
};



//------------------------------------------------------------------------------
static const struct
{
    const char*     name;
    uint8           id;
} c_pager_commands[] =
{
    { "pager-help",                 bind_id_pager_help },
    { "pager-page",                 bind_id_pager_page },
    { "pager-half-page",            bind_id_pager_halfpage },
    { "pager-line",                 bind_id_pager_line },
    { "pager-stop",                 bind_id_pager_stop },
    { "pager-ignore",               bind_id_pager_ignore },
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

    bind("%s", "pager-ignore", true);

    bind("?", "pager-help");
    bind(" ", "pager-page");
    bind("\t", "pager-page");
    bind("y", "pager-page");
    bind("Y", "pager-page");
    bind("d", "pager-half-page");
    bind("D", "pager-half-page");
    bind("\r", "pager-line");
    bind("n", "pager-stop");
    bind("N", "pager-stop");
    bind("q", "pager-stop");
    bind("Q", "pager-stop");
    bind("\x03", "pager-stop");                             // Ctrl+C
    bind("\x04", "pager-stop");                             // Ctrl+D
    bind("\x1b", "pager-stop");                             // Esc

    return t;
}



//------------------------------------------------------------------------------
pager_impl::pager_impl(input_dispatcher& dispatcher)
    : m_dispatcher(dispatcher)
{
}

//------------------------------------------------------------------------------
int32_t pager_impl::dispatch(const tib::cstring& sequence, int32_t key, const tib::binding_target* binding, const tib::resolved_binding* resolved) noexcept
{
    if (m_active && binding && binding->get_type() == tib::binding_type::func)
    {
        const char* const name = binding->get_text();
        for (const auto& command : c_pager_commands)
        {
            if (_stricmp(command.name, name) == 0)
            {
                handle_input(command.id);
                return 0;
            }
        }
    }

    tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
void pager_impl::bind_input(binder& binder)
{
}

//------------------------------------------------------------------------------
void pager_impl::on_begin_line(const context& context)
{
}

//------------------------------------------------------------------------------
void pager_impl::on_end_line()
{
}

//------------------------------------------------------------------------------
void pager_impl::on_need_input(int32& bind_group)
{
}

//------------------------------------------------------------------------------
void pager_impl::on_input(const input& input, result& result, const context& context)
{
    assert(false);
}

//------------------------------------------------------------------------------
void pager_impl::handle_input(const uint8 id)
{
    assert(g_terminal);
    assert(m_active);

    switch (id)
    {
    case bind_id_pager_help:        g_terminal->write("\r\x1b[K"); print_pager_prompt(true/*help*/); return;
    case bind_id_pager_page:        set_limit(page); break;
    case bind_id_pager_halfpage:    set_limit(half_page); break;
    case bind_id_pager_line:        set_limit(line); break;
    case bind_id_pager_stop:        m_max = -1; break;
    case bind_id_pager_ignore:      return;
    default:                        assert(false); return;
    }

    // Stop prompting.
    m_active = false;
}

//------------------------------------------------------------------------------
void pager_impl::on_matches_changed(const context& context, const line_state& line, const char* needle)
{
}

//------------------------------------------------------------------------------
void pager_impl::on_terminal_resize(int32 columns, int32 rows, const context& context)
{
}

//------------------------------------------------------------------------------
void pager_impl::on_signal(int32 sig)
{
}

//------------------------------------------------------------------------------
void pager_impl::start_pager()
{
    set_limit(first_page);
}

//------------------------------------------------------------------------------
bool pager_impl::on_print_lines(int32 lines)
{
    assert(g_terminal);

    if (m_max < 0)
    {
        m_max = 0;
        return false;
    }

    if (m_max == 0)
        return true;

    m_max -= lines;
    if (m_max > 0)
        return true;
    m_max = 0;

    // Activate key bindings.
    clear_all_bindings();
    add_bindings(make_key_table(), tib::binding_policy::exclusive);
    g_terminal->push_target(weak_from_this());

    print_pager_prompt();

    // Dispatch input until a command or event ends the prompt.
    assert(!m_active);
    m_active = true;
    while (m_active)
    {
        if (!m_dispatcher.dispatch_input())
            break;
    }

    // Stop if the dispatch loop is left unexpectedly (e.g. signal).
    if (m_active)
    {
        m_max = -1;
        m_active = false;
    }

    // Deactivate key bindings.
    g_terminal->pop_target(weak_from_this());

    if (clink_is_signaled())
    {
        m_max = -1;
        return false;
    }

    g_terminal->write("\x1b[1K\r");
    return m_max >= 0;
}

//------------------------------------------------------------------------------
void pager_impl::set_limit(pager_amount amount)
{
    assert(g_terminal);

    const int32 rows = (g_terminal ? g_terminal->get_rows() : 25);
    switch (amount)
    {
    case unlimited:     m_max = 0; break;
    case line:          m_max = 1; break;
    case half_page:     m_max = max<int32>(rows / 2, 0); break;
    case page:          m_max = max<int32>(rows - 2, 0); break;
    case first_page:    m_max = max<int32>(rows - 1, 0); break;
    }
}
