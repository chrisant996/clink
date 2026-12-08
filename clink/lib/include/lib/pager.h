// Copyright (c) 2020 Christopher Antos, Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>

//------------------------------------------------------------------------------
// Tracks lines printed and shows a "-- More --" prompt each time a page fills.
// Construct one on the stack for each block of output to be paged.
class pager
{
public:
                    pager();
    // Call before printing lines.  Returns true if the lines should be
    // printed, or false if the user stopped the pager.
    bool            on_print_lines(int32 lines);

private:
    enum pager_amount { line, half_page, page, first_page };
    void            set_limit(pager_amount amount);
    int32           m_max = 0;          // 0 is unlimited; -1 is stopped.
};

//------------------------------------------------------------------------------
void print_pager_prompt(bool help=false);
