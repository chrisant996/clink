// Copyright (c) 2016 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>

class printer;
class pager;
class line_buffer;
class line_state;
class matches;
class word_classifications;
class input_hint;
class tib_terminal_bridge;

//------------------------------------------------------------------------------
class editor_module
{
public:
    struct context
    {
        const char*         prompt;
        const char*         rprompt;
        pager&              pager;
        line_buffer&        buffer;
        const matches&      matches;
        const word_classifications& classifications;
        const input_hint&   input_hint;
    };

    virtual                 ~editor_module() = default;
    virtual void            on_begin_line(const context& context) = 0;
    virtual void            on_end_line() = 0;
    virtual void            on_need_input() = 0;
    virtual void            on_matches_changed(const context& context, const line_state& line, const char* needle) = 0;
    virtual void            on_terminal_resize(int32 columns, int32 rows, const context& context) = 0;
    virtual void            on_signal(int32 sig) = 0;
};
