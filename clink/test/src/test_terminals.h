// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>
#include <core/str.h>
#include <core/singleton.h>
#include <terminal/terminal.h>
#include <terminal/terminal_in.h>
#include <terminal/terminal_out.h>
#include <terminal/terminal_host.h>
#include <vector>

//------------------------------------------------------------------------------
class test_terminal_in
    : public terminal_in, public singleton<test_terminal_in>
{
public:
                    test_terminal_in(tib::pushed_input& pushed) : m_pushed(pushed) {}
                    ~test_terminal_in() = default;
    virtual int32   begin(bool can_hide_cursor=true) override;
    virtual int32   end(bool can_show_cursor=true) override;
    virtual void    override_handle() override {}
    virtual bool    available(uint32 timeout) noexcept override;
    virtual void    select(input_idle* callback=nullptr, uint32 timeout=INFINITE) override;
    virtual int32   read() noexcept override;
    virtual int32   peek() noexcept override;
    virtual bool    send_terminal_request(const char* request, const char* prefix, const char* final, str_base& out, uint32 timeout1, uint32 timeout2) override;
    virtual key_tester* set_key_tester(key_tester* keys) override;

    void            set_input(const char* input);
    void            set_input(const char* input, size_t length);
    void            push_input(const char* input);
    void            push_input(const char* input, size_t length);

private:
    tib::pushed_input& m_pushed;
    int32           m_began = 0;
    key_tester*     m_keys = nullptr;   // NOTE:  Neither called or respected.
    std::vector<uint8> m_queue;         // Mocked input, not yet read.
    size_t          m_head = 0;
};

//------------------------------------------------------------------------------
class test_terminal_out
    : public terminal_out
{
public:
    virtual void    begin() override {}
    virtual void    end() override {}
    virtual void    write(const char* chars, size_t length) noexcept override;
    virtual int32   get_columns() const override { return s_columns; }
    virtual int32   get_rows() const override { return max<int32>(s_rows, uint32(m_lines.size())); }
    virtual int32   get_top() const override { return 0; }
    virtual bool    get_cursor_pos(int16& x, int16& y) const override;
    virtual bool    get_line_text(int32 line, str_base& out) const;
    virtual int32   is_line_default_color(int32 line) const { return true; }
    virtual int32   line_has_color(int32 line, const BYTE* attrs, int32 num_attrs, BYTE mask=0xff) const { return false; }
    virtual int32   find_line(int32 starting_line, int32 distance, const char* text, find_line_mode mode, const BYTE* attrs=nullptr, int32 num_attrs=0, BYTE mask=0xff) const { return 0; }
    virtual void    set_attributes(const attributes attr) {}

    // The size applies to all test terminals, so that it can be set before a
    // terminal session begins.
    static void     set_size(int32 columns=c_default_columns, int32 rows=c_default_rows) { s_columns = columns; s_rows = rows; }

    void            set_line_text(int32 line, const char* text);
    void            capture_command_output(bool capture);
    const char*     get_command_output() const;

    // Cursor queries go to the active terminal, even while output is redirected
    // by tib::term_redirect().  This lets the redirected terminal answer them.
    static void     set_cursor_source(const test_terminal_out* source) { s_cursor_source = source; }

private:
    static const int32 c_default_columns = 80;
    static const int32 c_default_rows = 25;
    static int32    s_columns;
    static int32    s_rows;
    static const test_terminal_out* s_cursor_source;
    std::vector<str_moveable> m_lines;
    str_moveable    m_output;
    bool            m_capture_command_output = false;
};

//------------------------------------------------------------------------------
// Creates test terminal objects for each terminal session, and keeps typed
// pointers to them for the duration of the session.
class test_terminal_host
    : public clink_terminal_host
{
public:
    tib::terminal_in*   new_terminal_in(tib::pushed_input& pushed) override;
    tib::terminal_out*  new_terminal_out() override;
    void                on_terminal_end() noexcept override;

    test_terminal_in*   get_in() const { return m_in; }
    test_terminal_out*  get_out() const { return m_out; }

private:
    test_terminal_in*   m_in = nullptr;
    test_terminal_out*  m_out = nullptr;
};
