// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>

//------------------------------------------------------------------------------
// Finds where one key sequence ends in a stream of terminal input bytes, for
// code that must split input into keys without consulting key bindings.  Feed
// bytes one at a time to next() until it returns something other than more.
// After returning done or invalid, it's ready for the next key sequence.
//
// The first byte always belongs to the key sequence.  If input runs out while
// next() is returning more, the bytes so far are the whole key sequence.
//
// The recognition strategy is private to the implementation, so it can be
// changed without affecting callers.
class key_sequence_parser
{
public:
    enum class result
    {
        more,       // The byte belongs to the key sequence; it is incomplete.
        done,       // The byte belongs to the key sequence; it is complete.
        invalid,    // The byte does not belong to the key sequence; the key
                    // sequence ends before it, and the byte is left unread.
    };

                    key_sequence_parser() = default;
    void            reset();
    result          next(uint8 c);

private:
    enum class state : uint8;
    state           m_state = state(0);
    uint8           m_utf8_remaining = 0;
};
