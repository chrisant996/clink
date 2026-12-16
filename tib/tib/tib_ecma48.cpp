// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#include "pch.h"
#include "tib_ecma48.h"
#include <string.h>

namespace tib {

static bool in_range(uint8_t c, uint8_t lo, uint8_t hi)
{
    return c >= lo && c <= hi;
}

// If p begins a C1 control (either the 7-bit ESC Fe form or the UTF-8
// encoding of U+0080 through U+009F), returns the length of the introducer
// and sets code to the equivalent 7-bit Fe byte.  Otherwise returns 0.
static uint32_t get_c1(const uint8_t* p, const uint8_t* end, uint8_t& code)
{
    if (end - p < 2)
        return 0;
    if (p[0] == 0x1b && in_range(p[1], 0x40, 0x5f))
    {
        code = p[1];
        return 2;
    }
    if (p[0] == 0xc2 && in_range(p[1], 0x80, 0x9f))
    {
        code = p[1] - 0x40;
        return 2;
    }
    return 0;
}

// Returns the length of the string terminator at p, or 0.
static uint32_t get_st(const uint8_t* p, const uint8_t* end, bool allow_bel)
{
    if (p >= end)
        return 0;
    if (allow_bel && p[0] == 0x07)
        return 1;
    if (end - p >= 2 && ((p[0] == 0x1b && p[1] == 0x5c) || (p[0] == 0xc2 && p[1] == 0x9c)))
        return 2;
    return 0;
}

uint32_t skip_ecma48(const char* s, const char* end, ecma48_kind* kind)
{
    const uint8_t* const start = reinterpret_cast<const uint8_t*>(s);
    const uint8_t* const e = reinterpret_cast<const uint8_t*>(end);
    const uint8_t* p = start;
    ecma48_kind k = ecma48_kind::none;

    uint8_t code;
    if (p >= e)
    {
    }
    else if (const uint32_t intro = get_c1(p, e, code))
    {
        p += intro;
        k = ecma48_kind::other;
        switch (code)
        {
        case 0x5b: // CSI
            {
                const uint8_t* const params = p;
                while (p < e && in_range(*p, 0x30, 0x3f))
                    ++p;
                const uint8_t* const intermediates = p;
                while (p < e && in_range(*p, 0x20, 0x2f))
                    ++p;
                // A byte that is not a final byte ends the sequence before
                // that byte.
                if (p < e && in_range(*p, 0x40, 0x7e))
                {
                    if (*p == 'm' && intermediates == p &&
                        (params == intermediates || !in_range(*params, 0x3c, 0x3f)))
                        k = ecma48_kind::sgr;
                    ++p;
                }
            }
            break;

        case 0x50: // DCS
        case 0x58: // SOS
        case 0x5d: // OSC
        case 0x5e: // PM
        case 0x5f: // APC
            {
                if (code == 0x5d && e - p >= 2 && p[0] == '8' && p[1] == ';')
                    k = ecma48_kind::osc8;
                const bool allow_bel = (code != 0x58);
                while (p < e)
                {
                    if (const uint32_t st = get_st(p, e, allow_bel))
                    {
                        p += st;
                        break;
                    }
                    // An ESC that does not begin ST ends the string.
                    if (*p == 0x1b)
                        break;
                    ++p;
                }
            }
            break;
        }
    }
    else if (*p == 0x1b)
    {
        ++p;
        k = ecma48_kind::other;
        if (p < e)
        {
            if (in_range(*p, 0x20, 0x2f))
            {
                while (p < e && in_range(*p, 0x20, 0x2f))
                    ++p;
                if (p < e && in_range(*p, 0x30, 0x7e))
                    ++p;
            }
            else if (in_range(*p, 0x30, 0x7e))
            {
                ++p;
            }
        }
    }

    if (kind)
        *kind = k;
    return uint32_t(p - start);
}

ecma48_cell_iter::ecma48_cell_iter(const char* s, size_t len)
: m_next(s ? s : "")
, m_end(m_next + ((len == c_auto_length) ? strlen(m_next) : len))
{
}

bool ecma48_cell_iter::next()
{
    m_ptr = m_next;
    m_len = 0;
    m_width = 0;
    m_kind = ecma48_kind::none;

    if (m_next >= m_end)
        return false;

    ecma48_kind kind;
    if (const uint32_t len = skip_ecma48(m_next, m_end, &kind))
    {
        m_len = len;
        m_kind = kind;
    }
    else if (uint8_t(*m_next) < 0x20 || uint8_t(*m_next) == 0x7f)
    {
        m_len = 1;
        m_kind = ecma48_kind::other;
    }
    else
    {
        // Limit the grapheme to the run of text before the next control
        // character or escape sequence.
        const char* run_end = m_next;
        while (run_end < m_end)
        {
            const uint8_t c = uint8_t(*run_end);
            if (c < 0x20 || c == 0x7f)
                break;
            if (c == 0xc2 && run_end + 1 < m_end && in_range(uint8_t(run_end[1]), 0x80, 0x9f))
                break;
            ++run_end;
        }

        wcwidth_iter iter(m_next, size_t(run_end - m_next));
        iter.next();
        m_len = iter.character_length();
        m_width = iter.character_wcwidth_zeroctrl();
        if (!m_len)
            m_len = 1;
    }

    m_next += m_len;
    return true;
}

uint32_t cell_count(const char* s, size_t len)
{
    uint32_t count = 0;
    ecma48_cell_iter iter(s, len);
    while (iter.next())
        count += iter.width();
    return count;
}

void ecma48_carry::update(const char* p, uint32_t len, ecma48_kind kind)
{
    switch (kind)
    {
    case ecma48_kind::sgr:
        {
            // Skip the 2 byte introducer (ESC [ or U+009B) and the final byte.
            assert(len >= 3);
            const char* params = p + 2;
            const char* const params_end = p + len - 1;

            // An empty or zero first parameter resets all attributes.
            const char* q = params;
            while (q < params_end && *q == '0')
                ++q;
            if (q == params_end)
            {
                m_sgr.clear();
                break;
            }
            if (*q == ';')
                m_sgr.clear();
            m_sgr.append(p, len);
        }
        break;

    case ecma48_kind::osc8:
        {
            // OSC 8 ; params ; uri ST.  An empty uri closes the hyperlink.
            const char* const end = p + len;
            const char* q = p + 4;      // Skip the introducer and "8;".
            while (q < end && *q != ';')
                ++q;
            if (q < end)
                ++q;
            const bool empty_uri = (q >= end || *q == 0x07 || *q == 0x1b ||
                                    (uint8_t(*q) == 0xc2 && q + 1 < end && uint8_t(q[1]) == 0x9c));
            if (empty_uri)
                m_osc8.clear();
            else
                m_osc8.set(p, len);
        }
        break;

    default:
        break;
    }
}

void ecma48_carry::append_prefix(cstring& out) const
{
    out.append(m_sgr.c_str(), m_sgr.length());
    out.append(m_osc8.c_str(), m_osc8.length());
}

void ecma48_carry::append_suffix(cstring& out) const
{
    if (!m_osc8.empty())
        out.append("\x1b]8;;\x1b\\");
}

} // namespace tib
