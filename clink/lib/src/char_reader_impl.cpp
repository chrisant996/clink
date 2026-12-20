// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "char_reader_impl.h"
#include "rl_integration.h"

#include <terminal/terminal.h>
#include <terminal/key_dispatcher.h>

#include <tib.h>
#include <assert.h>

//------------------------------------------------------------------------------
static char_reader_impl* s_char_reader = nullptr;

//------------------------------------------------------------------------------
class char_reader_mode : public tib::contextual_mode
{
public:
    void on_end(tib::editor_context& ctx, bool canceled) override
    {
        // The reader ends its mode itself before finishing.  A canceled mode
        // was ended by something else, so finish the read unsuccessfully.
        if (canceled && s_char_reader)
            s_char_reader->finish(false);
    }
};

//------------------------------------------------------------------------------
static std::shared_ptr<tib::key_table> make_codepoint_key_table(bool literal)
{
    auto t = std::make_shared<tib::key_table>();
    const char* esc = get_bindable_esc();
    if (literal)
    {
        if (esc)
            t->add(esc, tib::binding_target_func("char-reader-escape"));
    }
    else
    {
        t->add("\x07", tib::binding_target_func("char-reader-cancel"));
        t->add("\x1b", tib::binding_target_func("char-reader-cancel"));
        if (esc)
            t->add(esc, tib::binding_target_func("char-reader-cancel"));
    }
    t->add("%b", tib::binding_target_func("char-reader-byte"), true/*pattern*/);
    return t;
}

//------------------------------------------------------------------------------
static std::shared_ptr<tib::key_table> make_number_key_table()
{
    auto t = std::make_shared<tib::key_table>();
    t->add("\r", tib::binding_target_func("read-number-accept"));
    t->add("\n", tib::binding_target_func("read-number-accept"));
    t->add("\x08", tib::binding_target_func("read-number-backspace"));
    t->add("\x7f", tib::binding_target_func("read-number-backspace"));
    t->add("\x07", tib::binding_target_func("read-number-cancel"));
    t->add("\x1b", tib::binding_target_func("read-number-cancel"));
    if (const char* esc = get_bindable_esc())
        t->add(esc, tib::binding_target_func("read-number-cancel"));
    t->add("%b", tib::binding_target_func("read-number-digit"), true/*pattern*/);
    return t;
}

//------------------------------------------------------------------------------
char_reader_impl::char_reader_impl()
: m_contextual_mode(std::make_shared<char_reader_mode>())
{
    static const tib::editor_command c_char_reader_commands[] =
    {
        { "char-reader-byte",           cmd_codepoint_byte },
        { "char-reader-escape",         cmd_codepoint_escape },
        { "char-reader-cancel",         cmd_codepoint_cancel },
        { "read-number-digit",          cmd_number_digit },
        { "read-number-backspace",      cmd_number_backspace },
        { "read-number-accept",         cmd_number_accept },
        { "read-number-cancel",         cmd_number_cancel },
    };

    m_contextual_mode->policy = tib::binding_policy::exclusive;
    m_contextual_mode->set_commands(c_char_reader_commands);
}

//------------------------------------------------------------------------------
char_reader_impl::~char_reader_impl()
{
    // The editor context may outlive this.
    auto handle = m_contextual_mode->get_handle();
    handle.remove();
}

//------------------------------------------------------------------------------
bool char_reader_impl::begin_mode(bool number, bool literal)
{
    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(number ? make_number_key_table() : make_codepoint_key_table(literal));
    m_contextual_mode->bindings = std::move(tables);

    const char* name = number ? "read-number" : literal ? "literal-char-reader" : "char-reader";
    if (!g_tib->add_mode(m_contextual_mode, name))
        return false;

    g_key_dispatcher.only_simple_input(true);
    return true;
}

//------------------------------------------------------------------------------
bool char_reader_impl::activate(char_reader_callback callback, bool literal)
{
    if (s_char_reader != this || is_active() || !callback)
        return false;

    if (!begin_mode(false, literal))
        return false;

    clear_bytes();
    m_mode = mode::codepoint;
    m_callback = std::move(callback);
    m_literal = literal;
    return true;
}

//------------------------------------------------------------------------------
bool char_reader_impl::activate_number(read_number_callback callback,
                                       read_number_change_callback on_change, int32 max_number)
{
    if (s_char_reader != this || is_active() || !callback || max_number < 0)
        return false;

    if (!begin_mode(true, false))
        return false;

    m_mode = mode::number;
    m_number = -1;
    m_max_number = max_number;
    m_number_callback = std::move(callback);
    m_number_change = std::move(on_change);
    if (m_number_change)
        m_number_change(m_number);
    return true;
}

//------------------------------------------------------------------------------
void char_reader_impl::on_begin_line(const context& context)
{
    assert(!s_char_reader);
    s_char_reader = this;
}

//------------------------------------------------------------------------------
void char_reader_impl::on_end_line()
{
    finish(false);
    s_char_reader = nullptr;
}

//------------------------------------------------------------------------------
void char_reader_impl::on_need_input()
{
}

//------------------------------------------------------------------------------
void char_reader_impl::on_matches_changed(const context& context, const line_state& line, const char* needle)
{
}

//------------------------------------------------------------------------------
void char_reader_impl::on_terminal_resize(int32 columns, int32 rows, const context& context)
{
}

//------------------------------------------------------------------------------
void char_reader_impl::on_signal(int32 sig)
{
    finish(false);
}

//------------------------------------------------------------------------------
int32_t char_reader_impl::cmd_codepoint_byte(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved)
{
    ctx.exclude_from_last_command();
    if (s_char_reader && s_char_reader->is_codepoint_active() &&
        resolved && resolved->sequence.length() == 1)
        s_char_reader->on_codepoint_byte(uint8(resolved->sequence.c_str()[0]));
    return 0;
}

//------------------------------------------------------------------------------
int32_t char_reader_impl::cmd_codepoint_escape(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved)
{
    ctx.exclude_from_last_command();
    if (s_char_reader && s_char_reader->is_codepoint_active())
        s_char_reader->on_codepoint_byte(0x1b);
    return 0;
}

//------------------------------------------------------------------------------
int32_t char_reader_impl::cmd_codepoint_cancel(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved)
{
    ctx.exclude_from_last_command();
    if (s_char_reader && s_char_reader->is_codepoint_active())
        s_char_reader->finish(false);
    return 0;
}

//------------------------------------------------------------------------------
int32_t char_reader_impl::cmd_number_digit(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved)
{
    ctx.exclude_from_last_command();
    if (s_char_reader && s_char_reader->is_number_active() &&
        resolved && resolved->sequence.length() == 1)
        s_char_reader->on_number_digit(resolved->sequence.c_str()[0]);
    return 0;
}

//------------------------------------------------------------------------------
int32_t char_reader_impl::cmd_number_backspace(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved)
{
    ctx.exclude_from_last_command();
    if (s_char_reader && s_char_reader->is_number_active())
        s_char_reader->on_number_backspace();
    return 0;
}

//------------------------------------------------------------------------------
int32_t char_reader_impl::cmd_number_accept(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved)
{
    ctx.exclude_from_last_command();
    if (s_char_reader && s_char_reader->is_number_active())
        s_char_reader->finish(true);
    return 0;
}

//------------------------------------------------------------------------------
int32_t char_reader_impl::cmd_number_cancel(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved)
{
    ctx.exclude_from_last_command();
    if (s_char_reader && s_char_reader->is_number_active())
        s_char_reader->finish(false);
    return 0;
}

//------------------------------------------------------------------------------
void char_reader_impl::on_codepoint_byte(uint8 byte)
{
    if (!m_expected)
    {
        if (byte < 0x80)
        {
            m_bytes[0] = char(byte);
            m_length = 1;
        }
        else if (byte >= 0xc2 && byte <= 0xdf)
        {
            m_value = byte & 0x1f;
            m_min_value = 0x80;
            m_expected = 1;
        }
        else if (byte >= 0xe0 && byte <= 0xef)
        {
            m_value = byte & 0x0f;
            m_min_value = 0x800;
            m_expected = 2;
        }
        else if (byte >= 0xf0 && byte <= 0xf4)
        {
            m_value = byte & 0x07;
            m_min_value = 0x10000;
            m_expected = 3;
        }
        else
        {
            finish(false);
            return;
        }

        if (m_expected)
        {
            m_bytes[0] = char(byte);
            m_length = 1;
            return;
        }
    }
    else
    {
        if ((byte & 0xc0) != 0x80)
        {
            finish(false);
            return;
        }
        m_bytes[m_length++] = char(byte);
        m_value = (m_value << 6) | (byte & 0x3f);
        --m_expected;
        if (m_expected)
            return;
        if (m_value < m_min_value || m_value > 0x10ffff ||
            (m_value >= 0xd800 && m_value <= 0xdfff))
        {
            finish(false);
            return;
        }
    }

    finish(true);
}

//------------------------------------------------------------------------------
void char_reader_impl::on_number_digit(char c)
{
    if (c < '0' || c > '9')
    {
        tib::ding();
        return;
    }

    const int32 digit = c - '0';
    const int32 number = m_number < 0 ? 0 : m_number;
    if (digit <= m_max_number && number <= (m_max_number - digit) / 10)
        m_number = number * 10 + digit;

    if (m_number_change)
        m_number_change(m_number);
}

//------------------------------------------------------------------------------
void char_reader_impl::on_number_backspace()
{
    m_number /= 10;
    if (m_number == 0)
        m_number = -1;

    if (m_number_change)
        m_number_change(m_number);
}

//------------------------------------------------------------------------------
void char_reader_impl::finish(bool success)
{
    // When the mode was canceled by something else, its handle is already
    // detached.
    if (m_contextual_mode->get_handle())
        g_tib->end_mode(m_contextual_mode->get_handle(), false);

    g_key_dispatcher.only_simple_input(false);

    switch (m_mode)
    {
    case mode::number:
        {
            if (!m_number_callback)
                return;

            read_number_result result;
            result.success = success;
            result.number = m_number;

            auto callback = std::move(m_number_callback);

            m_number_callback = nullptr;
            m_number_change = nullptr;
            m_mode = mode::none;

            callback(result);
        }
        break;
    case mode::codepoint:
        {
            if (!m_callback)
                return;

            char_reader_result result;
            result.success = success;
            if (success)
                result.utf8.concat_no_truncate(m_bytes, m_length);

            auto callback = std::move(m_callback);

            clear_bytes();
            m_literal = false;
            m_callback = nullptr;
            m_mode = mode::none;

            callback(std::move(result));
        }
        break;
    }
}

//------------------------------------------------------------------------------
void char_reader_impl::clear_bytes()
{
    m_value = 0;
    m_min_value = 0;
    m_expected = 0;
    m_length = 0;
}

//------------------------------------------------------------------------------
bool char_reader_impl::is_active() const
{
    return m_mode != mode::none;
}

//------------------------------------------------------------------------------
bool char_reader_impl::is_codepoint_active() const
{
    return m_mode == mode::codepoint;
}

//------------------------------------------------------------------------------
bool char_reader_impl::is_number_active() const
{
    return m_mode == mode::number;
}

//------------------------------------------------------------------------------
bool is_read_codepoint_active()
{
    return s_char_reader && s_char_reader->is_codepoint_active();
}

//------------------------------------------------------------------------------
bool is_read_number_active()
{
    return s_char_reader && s_char_reader->is_number_active();
}

//------------------------------------------------------------------------------
bool is_char_reader_active()
{
    return s_char_reader && s_char_reader->is_active();
}

//------------------------------------------------------------------------------
bool read_one_codepoint(char_reader_callback callback, bool literal)
{
    return s_char_reader && s_char_reader->activate(std::move(callback), literal);
}

//------------------------------------------------------------------------------
bool read_number(read_number_callback callback, read_number_change_callback on_change, int32 max_number)
{
    return s_char_reader && s_char_reader->activate_number(
        std::move(callback), std::move(on_change), max_number);
}
