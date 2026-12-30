// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include "tib_base.h"
#include "tib_bindings.h"
#include "tib_terminal.h"

class test_terminal_in final : public tib::terminal_in
{
public:
                        ~test_terminal_in() override;
                        test_terminal_in(tib::pushed_input& pushed);

    int32_t             read() noexcept override;
    bool                available(uint32_t timeout=0) noexcept override;

private:
    friend class test_input_stream;

    void                set_input(const char* input, size_t len);
    void                clear() noexcept;
    bool                empty() const noexcept { return m_index >= m_input.length(); }
    bool                queue_next() noexcept;
    static test_terminal_in* get() noexcept;

    static test_terminal_in* s_instance;
    tib::pushed_input&  m_pushed;
    tib::cstring        m_input;
    size_t              m_index = 0;
};

class test_terminal_out final : public tib::terminal_out
{
public:
                        ~test_terminal_out() override;
                        test_terminal_out();

    void                write(const char* s, size_t len) noexcept override;
    void                ding() noexcept override;

private:
    friend class test_output_stream;

    static test_terminal_out* get() noexcept;
    static test_terminal_out* s_instance;
    tib::cstring*       m_output = nullptr;
    uint32_t            m_ding_count = 0;
};

class test_input_stream
{
public:
                        test_input_stream(const char* input, size_t len=tib::c_auto_length);
                        ~test_input_stream();

                        test_input_stream(const test_input_stream&) = delete;
    test_input_stream&  operator=(const test_input_stream&) = delete;

    bool                empty() const noexcept;

    // Appends live input to the queue, the way a terminal_in queues what it
    // translates from OS input.
    bool                queue_live_input(const char* input);

private:
    test_terminal_in*   m_terminal = nullptr;
};

class test_output_stream
{
public:
                        test_output_stream(tib::cstring& output);
                        ~test_output_stream();

                        test_output_stream(const test_output_stream&) = delete;
    test_output_stream& operator=(const test_output_stream&) = delete;

    uint32_t            get_ding_count() const noexcept;

private:
    test_terminal_out*  m_terminal = nullptr;
};

class test_terminal_host : public tib::terminal_host
{
public:
    typedef void (*log_read_key_func_t)(int32_t key, const char* src);

    tib::terminal_in*   new_terminal_in(tib::pushed_input& pushed) override;
    tib::terminal_out*  new_terminal_out() override;
    bool                wants_read_key_log() const noexcept override { return !!m_log_read_key; }
    void                on_read_key(int32_t key, const char* src) noexcept override;
    tib::coord          get_terminal_size() const override { return m_terminal_size; }

    // The tests don't use the real terminal's size, so that results don't
    // depend on where the tests are run.
    tib::coord          m_terminal_size = { 80, 25 };

    // Takes effect at the next outermost term_begin().
    log_read_key_func_t m_log_read_key = nullptr;
};

class test_terminal_scope
{
public:
                        test_terminal_scope();
                        ~test_terminal_scope();
};

test_terminal_host& get_test_terminal_host();

class dispatcher_tester : public tib::dispatcher_target
{
public:
                        ~dispatcher_tester() = default;
                        dispatcher_tester() = default;
    int32_t             dispatch(const tib::cstring &sequence, int32_t key, const tib::binding_target* binding, const tib::resolved_binding* respolved) noexcept { ++m_dispatch_count; return -1; }
    uint32_t            get_dispatch_count() const noexcept { return m_dispatch_count; }

private:
    uint32_t            m_dispatch_count = 0;
};

bool add_binding(tib::key_table& table, const char* sequence, const char* name);

// A minimal insertion table, without the other default editor bindings.
std::shared_ptr<tib::key_table> make_self_insert_key_table();
int32_t dispatch_self_insert(tib::editor_context& ctx, const char* sequence, int32_t key);
