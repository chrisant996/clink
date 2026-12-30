// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "test_terminals.h"
#include <core/os.h>
#include <core/str.h>
#include <lib/display_readline.h>
#include <assert.h>

class input_idle;
class key_tester;

//------------------------------------------------------------------------------
int32 test_terminal_in::begin(bool /*can_hide_cursor*/)
{
    ++m_began;
    return m_began;
}

//------------------------------------------------------------------------------
int32 test_terminal_in::end(bool /*can_show_cursor*/)
{
    assert(m_began > 0);
    --m_began;
    return m_began;
}

//------------------------------------------------------------------------------
bool test_terminal_in::available(uint32 timeout) noexcept
{
    return !m_pushed.empty() || m_head < m_queue.size();
}

//------------------------------------------------------------------------------
void test_terminal_in::select(input_idle* /*callback*/, uint32 /*timeout*/)
{
    // The test_terminal_in never waits for user input, so there's nothing for
    // this function to do.
}

//------------------------------------------------------------------------------
// Like win_terminal_in, this queues the next mocked input and returns the
// result of reading the queue.
int32 test_terminal_in::read() noexcept
{
    int32 c = terminal_in::input_none;
    if (!m_pushed.empty() || m_head < m_queue.size())
    {
        if (m_pushed.empty())
            m_pushed.push(int16(m_queue[m_head++]));
        c = m_pushed.read();
    }
    if (g_debug_log_terminal.get())
        log_read_key(c, "direct");
    return c;
}

//------------------------------------------------------------------------------
int32 test_terminal_in::peek() noexcept
{
    if (!m_pushed.empty())
        return m_pushed.peek();
    if (m_head >= m_queue.size())
        return terminal_in::input_none;
    return m_queue[m_head];
}

//------------------------------------------------------------------------------
bool test_terminal_in::send_terminal_request(const char* request, const char* prefix, const char* final, str_base& out, uint32 timeout1, uint32 timeout2)
{
    out.clear();
    return false;
}

//------------------------------------------------------------------------------
key_tester* test_terminal_in::set_key_tester(key_tester* keys)
{
    key_tester* ret = m_keys;
    m_keys = keys;
    return ret;
}

//------------------------------------------------------------------------------
void test_terminal_in::set_input(const char* input)
{
    set_input(input, str_len(input));
}

//------------------------------------------------------------------------------
void test_terminal_in::set_input(const char* input, size_t length)
{
    m_queue.clear();
    m_head = 0;
    push_input(input, length);
}

//------------------------------------------------------------------------------
void test_terminal_in::push_input(const char* input)
{
    push_input(input, str_len(input));
}

//------------------------------------------------------------------------------
void test_terminal_in::push_input(const char* input, size_t length)
{
    if (length > 0)
    {
        const size_t pos = m_queue.size();
        m_queue.resize(m_queue.size() + length);
        memcpy(&m_queue.front() + pos, input, length);
    }
}



//------------------------------------------------------------------------------
const test_terminal_out* test_terminal_out::s_cursor_source = nullptr;
int32 test_terminal_out::s_columns = c_default_columns;
int32 test_terminal_out::s_rows = c_default_rows;

//------------------------------------------------------------------------------
bool test_terminal_out::get_cursor_pos(int16& x, int16& y) const
{
    if (s_cursor_source && s_cursor_source != this)
        return s_cursor_source->get_cursor_pos(x, y);
    x = 0;
    y = 0;
    return false;
}

//------------------------------------------------------------------------------
void test_terminal_out::write(const char* chars, size_t length) noexcept
{
    if (m_capture_command_output && !is_display_readline_displayed())
        m_output.concat(chars, length);
}

//------------------------------------------------------------------------------
bool test_terminal_out::get_line_text(int32 line, str_base& out) const
{
    if (line < 0 || line >= get_rows())
        return false;

    out.clear();
    if (size_t(line) < m_lines.size())
        out = m_lines[line].c_str();
    return true;
}

//------------------------------------------------------------------------------
void test_terminal_out::set_line_text(int32 line, const char* text)
{
    assert(line >= 0);
    if (line < 0)
        return;

    while (size_t(line) >= m_lines.size())
        m_lines.emplace_back();

    m_lines[line] = text;
}

//------------------------------------------------------------------------------
void test_terminal_out::capture_command_output(bool capture)
{
    if (capture)
        m_output.clear();
    m_capture_command_output = capture;
}

//------------------------------------------------------------------------------
const char* test_terminal_out::get_command_output() const
{
    return m_output.c_str();
}



//------------------------------------------------------------------------------
tib::terminal_in* test_terminal_host::new_terminal_in(tib::pushed_input& pushed)
{
    tib::terminal_in* const in = make_terminal_in<test_terminal_in>(pushed);
    m_in = test_terminal_in::get();
    return in;
}

//------------------------------------------------------------------------------
tib::terminal_out* test_terminal_host::new_terminal_out()
{
    tib::terminal_out* const out = make_terminal_out<test_terminal_out>();
    m_out = static_cast<test_terminal_out*>(get_active_terminal_out());

    // Update the COLUMNS and LINES environment variables per test terminal.
    str<16> value;
    value.format("%d", m_out->get_columns());
    os::set_env("COLUMNS", value.c_str());
    value.format("%d", m_out->get_rows());
    os::set_env("LINES", value.c_str());

    return out;
}

//------------------------------------------------------------------------------
void test_terminal_host::on_terminal_end() noexcept
{
    clink_terminal_host::on_terminal_end();
    m_in = nullptr;
    m_out = nullptr;
}
