// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#pragma once

#include "tib_base.h"

namespace tib {

constexpr int32_t c_max_playback_depth  = 16;

void term_clear_playback();
int32_t term_push_playback(bool is_macro, const char* text, size_t len=c_auto_length);

// The rules for whether typed input joins the undo entry of the preceding
// typed input (the caller has already verified that the preceding typed input
// is the most recent edit and ends at the caret).
//  - elapsed:  Seconds since the preceding typed input.
//  - units:    Number of characters (codepoints) joined so far.
//  - was_space:  Whether the character before the caret is a space or tab.
//  - is_space:   Whether the new input is a single space or tab.
bool can_join_typed_undo(double elapsed, uint32_t units, bool was_space, bool is_space);

}
