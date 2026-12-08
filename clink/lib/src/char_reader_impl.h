// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include "editor_module.h"
#include "char_reader.h"

#include <memory>

namespace tib {
class editor_context;
struct contextual_mode;
struct resolved_binding;
}

//------------------------------------------------------------------------------
class char_reader_impl : public editor_module
{
public:
                    char_reader_impl();
                    ~char_reader_impl();
    bool            activate(char_reader_callback callback, bool literal);
    bool            activate_number(read_number_callback callback,
                                    read_number_change_callback on_change, int32 max_number);
    bool            is_active() const;
    bool            is_codepoint_active() const;
    bool            is_number_active() const;

private:
    virtual void    on_begin_line(const context& context) override;
    virtual void    on_end_line() override;
    virtual void    on_need_input() override;
    virtual void    on_matches_changed(const context& context, const line_state& line, const char* needle) override;
    virtual void    on_terminal_resize(int32 columns, int32 rows, const context& context) override;
    virtual void    on_signal(int32 sig) override;

    static int32_t  cmd_codepoint_byte(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved);
    static int32_t  cmd_codepoint_escape(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved);
    static int32_t  cmd_codepoint_cancel(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved);
    static int32_t  cmd_number_digit(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved);
    static int32_t  cmd_number_backspace(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved);
    static int32_t  cmd_number_accept(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved);
    static int32_t  cmd_number_cancel(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved);

    friend class    char_reader_mode;
    bool            begin_mode(bool number, bool literal);
    void            on_codepoint_byte(uint8 byte);
    void            on_number_digit(char c);
    void            on_number_backspace();
    void            finish(bool success);
    void            clear_bytes();

    enum class mode { none, codepoint, number };
    mode            m_mode = mode::none;
    std::shared_ptr<tib::contextual_mode> m_contextual_mode;
    char_reader_callback m_callback;
    read_number_callback m_number_callback;
    read_number_change_callback m_number_change;
    bool            m_literal = false;
    int32           m_number = -1;
    int32           m_max_number = 999999;
    uint32          m_value = 0;
    uint32          m_min_value = 0;
    uint8           m_expected = 0;
    uint8           m_length = 0;
    char            m_bytes[4] = {};
};

//------------------------------------------------------------------------------
bool is_read_codepoint_active();
bool is_read_number_active();
bool is_char_reader_active();
