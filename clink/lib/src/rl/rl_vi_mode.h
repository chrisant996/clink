// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <tib.h>

//------------------------------------------------------------------------------
enum class vi_keymap { insert, command, replace };

//------------------------------------------------------------------------------
// Editing mode and keymap state.
bool        is_vi_editing_mode();
vi_keymap   get_vi_keymap();
const char* get_editing_mode_string();  // Mode string for the prompt (without \1 and \2 markers), or nullptr.

//------------------------------------------------------------------------------
// Hooks called by the line editor.
void        vi_on_begin_line();
void        vi_on_end_line();
void        vi_on_accept_line(tib::editor_context& ctx);
bool        vi_on_dispatch(tib::editor_context& ctx, const char* name);
void        vi_on_dispatched(tib::editor_context& ctx, const char* name);

//------------------------------------------------------------------------------
// Commands.
int32_t     vi_editing_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     emacs_editing_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_movement_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_insertion_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_append_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_append_eol(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_insert_beg(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_replace(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_overstrike(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_overstrike_delete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;

int32_t     vi_arg_digit(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_forward_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_forward_bigword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_backward_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_backward_bigword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_end_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_end_bigword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_eword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_next_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_prev_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_first_print(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_back_to_indent(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_column(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_match(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_char_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_set_mark(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_goto_mark(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;

int32_t     vi_delete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_rubout(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_delete_to(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_change_to(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_yank_to(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_subst(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_change_case(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_change_char(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_put(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_yank_pop(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_unix_word_rubout(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_undo(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_redo(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;

int32_t     vi_complete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_tilde_expand(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_yank_arg(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_fetch_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_eof_maybe(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
int32_t     vi_search_again(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept;
