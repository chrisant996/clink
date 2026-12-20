// Copyright (c) 2020 Christopher Antos, Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include <assert.h>
#include "pager.h"
#include "display_matches.h"
#include "clink_ctrlevent.h"

#include <core/base.h>
#include <core/settings.h>
#include <terminal/terminal.h>
#include <terminal/terminal_host.h>

setting_color g_color_interact(
    "color.interact",
    "For user-interaction prompts",
    "Used when Clink displays text or prompts such as a pager's 'More?'.",
    "bold");



//------------------------------------------------------------------------------
pager::pager()
{
    set_limit(first_page);
}

//------------------------------------------------------------------------------
bool pager::on_print_lines(int32 lines)
{
    assert(term_active());

    if (m_max < 0)
        return false;

    if (m_max == 0)
        return true;

    m_max -= lines;
    if (m_max > 0)
        return true;
    m_max = 0;

    bool help = false;
    while (true)
    {
        print_pager_prompt(help);

        const y_or_n_result answer = clink_get_y_or_n(true/*for_pager*/);

        if (clink_is_signaled())
        {
            m_max = -1;
            return false;
        }

        switch (answer)
        {
        case y_or_n_result::help:
            help = true;
            tib::term_out("\r\x1b[K");
            continue;
        case y_or_n_result::yes:        set_limit(page); break;
        case y_or_n_result::half_page:  set_limit(half_page); break;
        case y_or_n_result::line:       set_limit(line); break;
        default:                        m_max = -1; break;
        }
        break;
    }

    tib::term_out("\x1b[1K\r");
    return m_max >= 0;
}

//------------------------------------------------------------------------------
void pager::set_limit(pager_amount amount)
{
    const int32 rows = term_get_rows();
    switch (amount)
    {
    case line:          m_max = 1; break;
    case half_page:     m_max = max<int32>(rows / 2, 0); break;
    case page:          m_max = max<int32>(rows - 2, 0); break;
    case first_page:    m_max = max<int32>(rows - 1, 0); break;
    }
}
