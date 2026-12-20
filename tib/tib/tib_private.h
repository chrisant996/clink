// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#pragma once

#include "tib_base.h"

namespace tib {

constexpr int32_t c_max_playback_depth  = 16;

void term_clear_playback();
// Pushes macro text at the front of queued input.  Returns -1 when the
// maximum macro nesting depth is exceeded.
int32_t term_push_macro(const char* text, size_t len=c_auto_length);
// Pushes back values that were just read, so they are read again next.
int32_t term_unread(const char* text, size_t len=c_auto_length);

// Callers must check g_term_log_read_key before computing arguments and
// calling term_log_read_key().
extern bool g_term_log_read_key;
void term_log_read_key(int32_t key, const char* src);

// Callers must check term_input_trace_enabled() before computing arguments
// and calling term_input_trace().
extern bool g_term_input_trace;
inline bool term_input_trace_enabled() { return g_term_input_trace; }
void term_input_trace(const char* event, int32_t value, size_t count);

// The rules for whether typed input joins the undo entry of the preceding
// typed input (the caller has already verified that the preceding typed input
// is the most recent edit and ends at the caret).
//  - elapsed:  Seconds since the preceding typed input.
//  - units:    Number of characters (codepoints) joined so far.
//  - was_space:  Whether the character before the caret is a space or tab.
//  - is_space:   Whether the new input is a single space or tab.
bool can_join_typed_undo(double elapsed, uint32_t units, bool was_space, bool is_space);

}
