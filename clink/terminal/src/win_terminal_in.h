// Copyright (c) 2018 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include "terminal_in.h"
#include <assert.h>
#include <vector>

class input_idle;
class key_tester;
namespace tib { class pushed_input; }

//------------------------------------------------------------------------------
class win_terminal_in
    : public terminal_in
{
    typedef terminal_in base;

    struct cursor_scope
    {
        cursor_scope(win_terminal_in* in) : m_in(in) { if (m_in) m_in->show_cursor(true); }
        ~cursor_scope() { if (m_in) m_in->show_cursor(false); }
    private:
        win_terminal_in* const m_in;
    };

    friend struct cursor_scope;

public:
                    // When queue is nullptr, input is queued in a queue owned by
                    // win_terminal_in (for use without a tib terminal session).
                    win_terminal_in(bool cursor_visibility=true, tib::pushed_input* queue=nullptr);
                    ~win_terminal_in() = default;
    virtual int32   begin(bool can_hide_cursor=true) override;
    virtual int32   end(bool can_show_cursor=true) override;
    virtual void    override_handle() override;
    virtual bool    available(uint32 timeout) noexcept override;
    virtual void    select(input_idle* callback=nullptr, uint32 timeout=INFINITE) override;
    virtual int32   read() noexcept override;
    virtual int32   peek() noexcept override;
    virtual bool    send_terminal_request(const char* request, const char* response_prefix, const char* response_final, str_base& out, uint32 timeout1, uint32 timeout2) override;
    virtual key_tester* set_key_tester(key_tester* keys) override;

private:
    int32           read_input();
    uint32          get_dimensions();
    void            fix_console_input_mode();
    void            read_console(input_idle* callback=nullptr, DWORD timeout=INFINITE, bool peek=false);
    bool            peek_record(INPUT_RECORD& record, int32* peeked=nullptr);
    bool            process_record(const INPUT_RECORD& record);
    void            process_input(const KEY_EVENT_RECORD& key_event, bool peek);
    void            process_input(const MOUSE_EVENT_RECORD& mouse_event, bool peek);
    void            filter_unbound_input(uint32 buffer_count);
    void            replace_with_event(int32 event);
    void            push_event(int32 event);
    void            push(uint32 value);
    void            push(const char* seq);
    int32           pop();
    tib::pushed_input* const m_queue;
    int32           m_began = 0;
    key_tester*     m_keys = nullptr;
    void*           m_stdin = nullptr;
    void*           m_stdout = nullptr;
    uint32          m_dimensions = 0;
    unsigned long   m_prev_mode = 0;
    DWORD           m_prev_mouse_button_state = 0;
    bool            m_hid_cursor = false;
    const bool      m_cursor_visibility = true;
};
