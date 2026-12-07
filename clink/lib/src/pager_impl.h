// Copyright (c) 2020 Christopher Antos, Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include "editor_module.h"
#include "input_dispatcher.h"
#include "pager.h"

#include <tib.h>

//------------------------------------------------------------------------------
// While prompting, a pager_impl is the dispatcher_target on top of the
// terminal bridge's target stack, so it receives all tib input.
class pager_impl
    : public editor_module
    , public pager
    , public tib::dispatcher_target
{
public:
    enum pager_amount { unlimited, line, half_page, page, first_page };
                    pager_impl(input_dispatcher& dispatcher);
    virtual void    start_pager() override;
    virtual bool    on_print_lines(int32 lines) override;
    bool            is_active() const { return m_active; }

    // tib::dispatcher_target.
    int32_t         dispatch(const tib::cstring& sequence, int32_t key, const tib::binding_target* binding, const tib::resolved_binding* resolved) noexcept override;

private:
    virtual void    bind_input(binder& binder) override;
    virtual void    on_begin_line(const context& context) override;
    virtual void    on_end_line() override;
    virtual void    on_need_input(int32& bind_group) override;
    virtual void    on_input(const input& input, result& result, const context& context) override;
    virtual void    on_matches_changed(const context& context, const line_state& line, const char* needle) override;
    virtual void    on_terminal_resize(int32 columns, int32 rows, const context& context) override;
    virtual void    on_signal(int32 sig) override;
    void            handle_input(uint8 id);
    void            set_limit(pager_amount amount);
    int32           m_max = 0;
    bool            m_active = false;
    input_dispatcher& m_dispatcher;
};
