// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "maybe_windows.h"
#include "tib_base.h"
#include "tib_bindings.h"
#include "tib_context.h"
#include "tib_terminal.h"
#include "test_util.h"
#include "tib_private.h"
#include <assert.h>

static test_terminal_host s_test_terminal_host;

// BUGBUG: there's no reason for this to be a global function; move it into
// test_terminal_scope if absolutely required, but also I'm skeptical about
// whether tests truly need this.
test_terminal_host& get_test_terminal_host()
{
    return s_test_terminal_host;
}

test_terminal_scope::test_terminal_scope()
{
    tib::set_terminal_host(&s_test_terminal_host);
    tib::term_begin();
}

test_terminal_scope::~test_terminal_scope()
{
    tib::term_end();
    tib::set_terminal_host(nullptr);
}

tib::terminal_in* test_terminal_host::new_terminal_in(tib::pushed_input& pushed)
{
    return new test_terminal_in(pushed);
}

tib::terminal_out* test_terminal_host::new_terminal_out()
{
    return new test_terminal_out;
}

void test_terminal_host::on_read_key(int32_t key, const char* src) noexcept
{
    if (m_log_read_key)
        m_log_read_key(key, src);
}

test_terminal_in* test_terminal_in::s_instance = nullptr;
test_terminal_out* test_terminal_out::s_instance = nullptr;

test_terminal_in::test_terminal_in(tib::pushed_input& pushed)
: m_pushed(pushed)
{
    assert(!s_instance);
    s_instance = this;
}

test_terminal_in::~test_terminal_in()
{
    assert(s_instance == this);
    s_instance = nullptr;
}

// Moves the next mocked input byte into the queue, the way basic_terminal_in
// queues what it reads from the input handle.
bool test_terminal_in::queue_next() noexcept
{
    if (empty())
        return false;
    return m_pushed.push(int16_t(uint8_t(m_input.c_str()[m_index++])));
}

int32_t test_terminal_in::read() noexcept
{
    const int32_t c = queue_next() ? m_pushed.read() : -1;
    if (tib::g_term_log_read_key)
        tib::term_log_read_key(c, "direct");
    return c;
}

bool test_terminal_in::available(uint32_t timeout) noexcept
{
    return queue_next();
}

void test_terminal_in::set_input(const char* input, size_t len)
{
    assert(empty());
    m_input.set(input, len);
    m_index = 0;
}

void test_terminal_in::clear() noexcept
{
    m_input.clear();
    m_index = 0;
}

test_terminal_in* test_terminal_in::get() noexcept
{
    return s_instance;
}

test_input_stream::test_input_stream(const char* input, size_t len)
{
    m_terminal = test_terminal_in::get();
    assert(m_terminal);
    m_terminal->set_input(input, len);
}

test_input_stream::~test_input_stream()
{
    assert(m_terminal == test_terminal_in::get());
    m_terminal->clear();
}

bool test_input_stream::queue_live_input(const char* input)
{
    assert(m_terminal->m_pushed.empty());
    return m_terminal->m_pushed.push(input);
}

bool test_input_stream::empty() const noexcept
{
    // available() can move mocked input into the queue before it is read.
    return m_terminal->empty() && m_terminal->m_pushed.empty();
}

test_terminal_out::test_terminal_out()
{
    assert(!s_instance);
    s_instance = this;
}

test_terminal_out::~test_terminal_out()
{
    assert(s_instance == this);
    s_instance = nullptr;
}

void test_terminal_out::write(const char* s, size_t len) noexcept
{
    if (m_output)
        m_output->append(s, len);
}

void test_terminal_out::ding() noexcept
{
    ++m_ding_count;
}

test_terminal_out* test_terminal_out::get() noexcept
{
    return s_instance;
}

test_output_stream::test_output_stream(tib::cstring& output)
{
    m_terminal = test_terminal_out::get();
    assert(m_terminal);
    assert(!m_terminal->m_output);
    m_terminal->m_output = &output;
    m_terminal->m_ding_count = 0;
}

test_output_stream::~test_output_stream()
{
    assert(m_terminal == test_terminal_out::get());
    assert(m_terminal->m_output);
    m_terminal->m_output = nullptr;
}

uint32_t test_output_stream::get_ding_count() const noexcept
{
    return m_terminal->m_ding_count;
}

bool add_binding(tib::key_table& table, const char* sequence, const char* name)
{
    return table.add(sequence, tib::binding_target_func(name));
}

std::shared_ptr<tib::key_table> make_self_insert_key_table()
{
    auto table = std::make_shared<tib::key_table>();
    table->add("%s", tib::binding_target_func("self-insert"), true);
    return table;
}

int32_t dispatch_self_insert(tib::editor_context& ctx, const char* sequence, int32_t key)
{
    const auto target = tib::binding_target_func("self-insert");
    return ctx.dispatch(sequence, key, &target, nullptr);
}
