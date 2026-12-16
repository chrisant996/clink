// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#pragma once

#include "tib_base.h"
#include "wcwidth.h"

namespace tib {

// A lightweight ECMA-48 sequence skipper.  It only finds where an escape
// sequence ends; it does not parse sequences into their component pieces.
// Text is UTF-8, so C1 controls are recognized as U+0080 through U+009F.

enum class ecma48_kind : uint8_t
{
    none,       // Not an escape sequence.
    sgr,        // CSI ... m (Select Graphic Rendition).
    osc8,       // OSC 8 ; params ; uri ST (hyperlink).
    other,      // Any other escape sequence, or a C0 control character.
};

// If s begins an escape sequence, returns its length in bytes and optionally
// its kind.  Otherwise returns 0.
uint32_t skip_ecma48(const char* s, const char* end, ecma48_kind* kind=nullptr);

// Iterates over a string, yielding either one escape sequence (or C0 control
// character) or one grapheme per call to next().  Escape sequences and C0
// control characters have zero width.
class ecma48_cell_iter
{
public:
    explicit            ecma48_cell_iter(const char* s, size_t len=c_auto_length);
    bool                next();
    const char*         pointer() const { return m_ptr; }
    uint32_t            length() const { return m_len; }
    uint16_t            width() const { return m_width; }
    ecma48_kind         kind() const { return m_kind; }
    bool                more() const { return m_next < m_end; }

private:
    const char*         m_next;
    const char*         m_end;
    const char*         m_ptr = nullptr;
    uint32_t            m_len = 0;
    uint16_t            m_width = 0;
    ecma48_kind         m_kind = ecma48_kind::none;
};

// Returns the number of terminal cells needed to display s, skipping escape
// sequences and C0 control characters.
uint32_t cell_count(const char* s, size_t len=c_auto_length);

// Tracks the SGR and OSC 8 state accumulated by escape sequences in a string,
// so that a piece cut from the middle of the string can be displayed with the
// same colors and hyperlink.
class ecma48_carry
{
public:
    void                update(const char* p, uint32_t len, ecma48_kind kind);
    void                append_prefix(cstring& out) const;
    void                append_suffix(cstring& out) const;
    bool                empty() const { return m_sgr.empty() && m_osc8.empty(); }

private:
    cstring             m_sgr;      // SGR sequences since the last SGR reset.
    cstring             m_osc8;     // The open OSC 8 sequence, if any.
};

} // namespace tib
