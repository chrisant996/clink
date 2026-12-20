// Copyright (c) 2016 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include "attributes.h"

#include <tib_terminal.h>

class str_base;

//------------------------------------------------------------------------------
enum find_line_mode : int32;

//------------------------------------------------------------------------------
// Clink's terminal_out is also tib's terminal_out:  write() and ding() are the
// tib::terminal_out overrides.
class terminal_out : public tib::terminal_out
{
public:
    virtual void            begin() = 0;
    virtual void            end() = 0;
    virtual void            override_handle() {}
    virtual void            write(const char* chars, size_t length) noexcept override = 0;
    template <int32 S> void write(const char (&chars)[S]);
    virtual void            ding() noexcept override;
    virtual bool            get_line_text(int32 line, str_base& out) const = 0;
    virtual int32           get_columns() const = 0;
    virtual int32           get_rows() const = 0;
    virtual int32           get_top() const = 0;
    virtual bool            get_cursor_pos(int16& x, int16& y) const = 0;
    virtual int32           is_line_default_color(int32 line) const = 0;
    virtual int32           line_has_color(int32 line, const BYTE* attrs, int32 num_attrs, BYTE mask=0xff) const = 0;
    virtual int32           find_line(int32 starting_line, int32 distance, const char* text, find_line_mode mode, const BYTE* attrs=nullptr, int32 num_attrs=0, BYTE mask=0xff) const = 0;
};

//------------------------------------------------------------------------------
template <int32 S> void terminal_out::write(const char (&chars)[S])
{
    write(chars, S - 1);
}
