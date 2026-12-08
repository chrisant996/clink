// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "key_sequence_parser.h"

//------------------------------------------------------------------------------
// Strategy:  a grammar of the key sequences that Clink's Windows console input
// driver (win_terminal_in) produces.
//
//  - A character:  one byte, or the bytes of one UTF-8 encoded codepoint.
//  - ESC followed by a character (Alt+character).
//  - A CSI sequence, per ECMA-48:  ESC [, then parameter bytes in 0x30-0x3F,
//    then intermediate bytes in 0x20-0x2F, then a final byte in 0x40-0x7E.
//    E.g. Clink's mouse input sequences use '$' as an intermediate byte.
//  - An SS3 sequence:  ESC O, then bytes in 0x30-0x3F, then a final byte in
//    0x40-0x7E.
//  - ESC followed by a CSI or SS3 sequence (Alt+key, e.g. Alt+F4 is
//    ESC ESC O S).
//  - ESC by itself, or ESC ESC, when input runs out or the next byte cannot
//    continue the sequence.
enum class key_sequence_parser::state : uint8
{
    start,
    esc,            // After ESC.
    meta_esc,       // After ESC ESC.
    csi,            // After ESC [ or ESC ESC [, and any parameter bytes.
    csi_inter,      // After a CSI sequence's first intermediate byte.
    ss3,            // After ESC O or ESC ESC O.
    utf8,           // Inside a UTF-8 encoded codepoint.
};

//------------------------------------------------------------------------------
static uint8 utf8_trail_count(uint8 c)
{
    if (c >= 0xc2 && c <= 0xdf)
        return 1;
    if (c >= 0xe0 && c <= 0xef)
        return 2;
    if (c >= 0xf0 && c <= 0xf4)
        return 3;
    return 0;
}

//------------------------------------------------------------------------------
void key_sequence_parser::reset()
{
    m_state = state::start;
    m_utf8_remaining = 0;
}

//------------------------------------------------------------------------------
key_sequence_parser::result key_sequence_parser::next(uint8 c)
{
    result ret = result::invalid;

    switch (m_state)
    {
    case state::start:
        if (c == 0x1b)
        {
            m_state = state::esc;
            return result::more;
        }
        if ((m_utf8_remaining = utf8_trail_count(c)) != 0)
        {
            m_state = state::utf8;
            return result::more;
        }
        ret = result::done;
        break;

    case state::esc:
        if (c == '[')
        {
            m_state = state::csi;
            return result::more;
        }
        if (c == 'O')
        {
            m_state = state::ss3;
            return result::more;
        }
        if (c == 0x1b)
        {
            m_state = state::meta_esc;
            return result::more;
        }
        if ((m_utf8_remaining = utf8_trail_count(c)) != 0)
        {
            m_state = state::utf8;
            return result::more;
        }
        if (c < 0x80)
            ret = result::done;
        break;

    case state::meta_esc:
        if (c == '[')
        {
            m_state = state::csi;
            return result::more;
        }
        if (c == 'O')
        {
            m_state = state::ss3;
            return result::more;
        }
        break;

    case state::csi:
        if (c >= 0x30 && c <= 0x3f)
            return result::more;
        // fall thru
    case state::csi_inter:
        if (c >= 0x20 && c <= 0x2f)
        {
            m_state = state::csi_inter;
            return result::more;
        }
        if (c >= 0x40 && c <= 0x7e)
            ret = result::done;
        break;

    case state::ss3:
        if (c >= 0x30 && c <= 0x3f)
            return result::more;
        if (c >= 0x40 && c <= 0x7e)
            ret = result::done;
        break;

    case state::utf8:
        if (c >= 0x80 && c <= 0xbf)
        {
            if (--m_utf8_remaining)
                return result::more;
            ret = result::done;
        }
        break;
    }

    reset();
    return ret;
}
