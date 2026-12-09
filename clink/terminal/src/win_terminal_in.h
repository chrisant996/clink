// Copyright (c) 2018 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include "terminal_in.h"
#include <assert.h>
#include <vector>

class input_idle;
class key_tester;

//------------------------------------------------------------------------------
class win_terminal_in
    : public terminal_in
{
public:
                    win_terminal_in(bool cursor_visibility=true);
                    ~win_terminal_in() = default;
    virtual int32   begin(bool can_hide_cursor=true) override;
    virtual int32   end(bool can_show_cursor=true) override;
    virtual void    override_handle() override;
    virtual bool    available(uint32 timeout) override;
    virtual void    select(input_idle* callback=nullptr, uint32 timeout=INFINITE) override;
    virtual int32   read() override;
    virtual int32   peek() override;
    virtual bool    send_terminal_request(const char* request, const char* response_prefix, const char* response_final, str_base& out, uint32 timeout1, uint32 timeout2) override;
    virtual key_tester* set_key_tester(key_tester* keys) override;

private:
    uint32          get_dimensions();
    void            fix_console_input_mode();
    void            read_console(input_idle* callback=nullptr, DWORD timeout=INFINITE, bool peek=false);
    bool            peek_record(INPUT_RECORD& record, int32* peeked=nullptr);
    bool            process_record(const INPUT_RECORD& record);
    void            process_input(const KEY_EVENT_RECORD& key_event, bool peek);
    void            process_input(const MOUSE_EVENT_RECORD& mouse_event, bool peek);
    void            filter_unbound_input(uint32 buffer_count);
    void            push_event(int32 event);
    void            push(uint32 value);
    void            push(const char* seq);
    int32           pop();
    int32           m_began = 0;
    key_tester*     m_keys = nullptr;
    void*           m_stdin = nullptr;
    void*           m_stdout = nullptr;
    uint32          m_dimensions = 0;
    unsigned long   m_prev_mode = 0;
    DWORD           m_prev_mouse_button_state = 0;
    uint8           m_buffer_head = 0;
    uint8           m_buffer_count = 0;
    wchar_t         m_lead_surrogate = 0;
    int16           m_buffer[128]; // must be power of two; see process_input(MOUSE_EVENT_RECORD).
    std::vector<INPUT_RECORD> m_pending_records;
    std::vector<INPUT_RECORD> m_processed_records;
    const bool      m_cursor_visibility = true;
};
