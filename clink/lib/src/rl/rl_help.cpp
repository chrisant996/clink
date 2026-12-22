// Copyright (c) 2013 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"

#include <core/base.h>
#include <core/settings.h>
#include <core/str.h>
#include <core/str_unordered_set.h>
#include <core/debugheap.h>
#include <core/linear_allocator.h>
#include <terminal/wcwidth.h>
#include <terminal/terminal.h>
#include <terminal/terminal_in.h>
#include <terminal/terminal_helpers.h>
#include <terminal/terminal_host.h>
#include <terminal/ecma48_wrapper.h>
#include <terminal/key_sequence_parser.h>
#include "rl_commands.h"
#include "rl_vi_mode.h"
#include "rl_integration.h"
#include "display_readline.h"
#include "editor_module.h"
#include "pager.h"
#include "ellipsify.h"
#include "clink_ctrlevent.h"
#include "selectcomplete_impl.h"
#include "rl_module.h"

extern "C" {
#include <compat/hooks.h>
// TODO-TIB: rl_integration
extern int __complete_get_screenwidth(void);
extern int rl_translate_keyseq(const char* seq, char* array, int* len);
extern char* _rl_untranslate_macro_value(char* seq, int use_escapes);
extern int rl_reset_line_state(void);
extern int _rl_screenwidth;
extern int _rl_print_completions_horizontally;
}

#include <tib.h>

#include <vector>
#include <string>
#include <unordered_set>
#include <algorithm>
#include <assert.h>

//------------------------------------------------------------------------------
extern setting_bool g_terminal_raw_esc;
extern std::shared_ptr<const tib::key_table> get_emacs_standard_bindings();


//------------------------------------------------------------------------------
enum keycat
{
    keycat_none,
    keycat_basic,
    keycat_cursor,
    keycat_completion,
    keycat_history,
    keycat_killyank,
    keycat_select,
    keycat_scroll,
    keycat_misc,
    keycat_macros,
    keycat_MAX,

    keycat_selectcomplete,
    keycat_isearch,
    keycat_mouse,
};

//------------------------------------------------------------------------------
static linear_allocator s_macro_name_store(4096);
static str_unordered_map<str_moveable> s_macro_descriptions;

//------------------------------------------------------------------------------
void clear_macro_descriptions()
{
    s_macro_descriptions.clear();
    s_macro_name_store.reset();
}

//------------------------------------------------------------------------------
void add_macro_description(const char* macro, const char* desc)
{
    dbg_ignore_scope(snapshot, "macro descriptions");

    const auto iter = s_macro_descriptions.find(macro);
    if (iter == s_macro_descriptions.end())
    {
        macro = s_macro_name_store.store(macro);
        if (!macro)
            return;
    }
    else
    {
        macro = iter->first;
    }

    s_macro_descriptions.emplace(macro, desc);
}

//------------------------------------------------------------------------------
const char* lookup_macro_description(const char* macro)
{
    const auto iter = s_macro_descriptions.find(macro);
    if (iter == s_macro_descriptions.end())
        return nullptr;
    return iter->second.c_str();
}

//------------------------------------------------------------------------------
struct Keyentry
{
    keycat cat;
    int32 sort;
    char* key_name;
    char* macro_text;
    const char* func_name;
    const char* func_desc;
    bool warning;
};

//------------------------------------------------------------------------------
struct Keydesc
{
    Keydesc(const char* name, tib::editor_command_func_t func, keycat cat, const char* desc)
        : name(name), desc(desc), func(func), cat(cat) {}

    const char* name;                   // command name
    const char* desc;                   // command description
    tib::editor_command_func_t func;    // command function address
    keycat cat;                         // command category
};

//------------------------------------------------------------------------------
struct stricmp_less
{
    using is_transparent = void;
    bool operator()(const char* lhs, const char* rhs) const { return stricmp(lhs, rhs) < 0; }
};

//------------------------------------------------------------------------------
typedef std::map<const char*, struct Keydesc, stricmp_less> keydesc_map;
static keydesc_map* s_pmap_keydesc = nullptr;

//------------------------------------------------------------------------------
static const char* const c_headings[] =
{
    "Uncategorized",
    "Basic",
    "Cursor Movement",
    "Completion",
    "History",
    "Kill and Yank",
    "Selection",
    "Scrolling",
    "Miscellaneous",
    "Macros",
};
static_assert(sizeof_array(c_headings) == keycat_MAX, "c_headings must have the same number of entries as the keycat enum");

//------------------------------------------------------------------------------
struct func_desc
{
    const char* name;
    tib::editor_command_func_t func;
    keycat cat;
    const char* desc;
};

//------------------------------------------------------------------------------
static const func_desc c_func_descriptions[] =
{
    // Readline command names.

    { "abort", tib::abort, keycat_basic, "Abort the current editing command and ring the terminal's bell (subject to the setting of 'bell-style')" },
    { "accept-line", clink_accept_line, keycat_basic, "Accept the input line.  The line may be added to the history list for future recall" },
#if 0
    { "arrow-key-prefix", rl_arrow_keys, keycat_cursor, "" },
#endif
#if 0
    { "backward-byte", rl_backward_byte, keycat_cursor, "Move back a single byte" },
#endif
    { "backward-char", tib::backward_char, keycat_cursor, "Move back a character" },
    { "backward-delete-char", tib::del_char_left, keycat_basic, "Delete the character behind the cursor point.  A numeric argument means to kill the characters instead of deleting them" },
    { "backward-kill-line", backward_kill_line, keycat_killyank, "Kill backward from the cursor point to the beginning of the current line.  With a negative numeric argument, kills forward from the cursor to the end of the current line" },
    { "backward-kill-word", backward_kill_word, keycat_basic, "Kill the word behind the cursor point.  Word boundaries are the same as 'backward-word'" },
    { "backward-word", tib::backward_word, keycat_cursor, "Move back to the start of the current or previous word" },
    { "beginning-of-history", beginning_of_history, keycat_history, "Move to the first line in the history" },
    { "beginning-of-line", tib::begin_of_line, keycat_basic, "Move to the start of the current line" },
    // { "bracketed-paste-begin", rl_bracketed_paste_begin, keycat_misc, "" },
    { "call-last-kbd-macro", tib::call_last_kbd_macro, keycat_misc, "Re-execute the last keyboard macro defined, by making the characters in the macro appear as if typed at the keyboard" },
    { "capitalize-word", tib::capitalize, keycat_misc, "Capitalize the current (or following) word.  With a negative argument, capitalizes the previous word, but does not move the cursor point" },
    { "character-search", char_search, keycat_basic, "A character is read and the cursor point is moved to the next occurrence of that character.  A negative count searches for previous occurrences" },
    { "character-search-backward", backward_char_search, keycat_basic, "A character is read and the cursor point is moved to the previous occurrence of that character.  A negative count searches for subsequent occurrences" },
    { "clear-display", clear_display, keycat_misc, "Clear the terminal screen and the scrollback buffer (if possible), then redraw the current line, leaving the current line at the top of the screen" },
    { "clear-screen", clear_screen, keycat_misc, "Clear the terminal screen, then redraw the current line, leaving the current line at the top of the screen" },
    { "complete", complete, keycat_completion, "Perform completion on the text before the cursor point" },
    { "copy-backward-word", copy_backward_word, keycat_killyank, "Copy the word before the cursor point to the kill buffer.  The word boundaries are the same as 'backward-word'" },
    { "copy-forward-word", copy_forward_word, keycat_killyank, "Copy the word following the cursor point to the kill buffer.  The word boundaries are the same as 'forward-word'" },
    { "copy-region-as-kill", copy_region_to_kill, keycat_killyank, "Copy the text in the marked region to the kill buffer, so it can be yanked right away" },
    { "delete-char", tib::del_char_right, keycat_basic, "Delete the character at the cursor point" },
    { "delete-char-or-list", delete_or_show_completions, keycat_basic, "Deletes the character at the cursor, or lists completions if at the end of the line" },
    { "delete-horizontal-space", delete_horizontal_space, keycat_basic, "Delete all spaces and tabs around the cursor point" },
    { "digit-argument", tib::digit_argument, keycat_misc, "Start or accumulate a numeric argument to a command.  Alt+- starts a negative argument" },
    { "do-lowercase-version", tib::do_lowercase_version, keycat_misc, "If the metafied character X is upper case, run the command that is bound to the corresponding metafied lower case character.  The behavior is undefined if X is already lower case" },
    { "downcase-word", tib::lower_case, keycat_misc, "Lowercase the current (or following) word.  With a negative argument, lowercases the previous word, but does not move the cursor point" },
    { "dump-functions", dump_functions, keycat_misc, "Print all of the functions and their key bindings to the output stream.  If a numeric argument is supplied, formats the output so that it can be made part of an INPUTRC file" },
    { "dump-macros", dump_macros, keycat_misc, "Print all of the key sequences bound to macros and the strings they output.  If a numeric argument is supplied, formats the output so that it can be made part of an INPUTRC file" },
    { "dump-variables", dump_variables, keycat_misc, "Print all of the Readline variables and their values to the output stream.  If a numeric argument is supplied, formats the output so that it can be made part of an INPUTRC file" },
    { "emacs-editing-mode", emacs_editing_mode, keycat_misc, "When in 'vi' command mode, this causes a switch to 'emacs' editing mode" },
    { "end-kbd-macro", tib::end_kbd_macro, keycat_misc, "Stop saving the characters typed into the current keyboard macro and save the definition" },
    { "end-of-history", end_of_history, keycat_history, "Move to the end of the input history, i.e. the line currently being entered" },
    { "end-of-line", clink_end_of_line, keycat_basic, "Move to the end of the line, or insert suggestion" },
    { "exchange-point-and-mark", tib::exchange_caret_and_mark, keycat_misc, "Swap the cursor point with the mark.  Sets the current cursor position to the saved position, and saves the old cursor position as the mark" },
    { "execute-named-command", execute_named_command, keycat_misc, "Execute the named bindable command supplied by the user" },
    { "fetch-history", fetch_history, keycat_history, "With a numeric argument, fetch that entry from the history list and make it the current line.  Without an argument, move back to the first entry in the history list" },
    { "forward-backward-delete-char", rubout_or_delete, keycat_basic, "Delete the character at the cursor point, unless the cursor is at the end of the line, in which case the character behind the cursor is deleted" },
#if 0
    { "forward-byte", clink_forward_byte, keycat_cursor, "Move forward a single byte, or insert suggestion" },
#endif
    { "forward-search-history", forward_search_history, keycat_history, "Incremental search forward starting at the current line and moving 'down' through the history as necessary.  Sets the marked region to the matched text" },
    { "forward-char", clink_forward_char, keycat_cursor, "Move forward a character, or insert suggestion" },
    { "forward-word", clink_forward_word, keycat_cursor, "Move forward to the end of the next word, or insert next suggested word" },
    { "history-search-backward", history_search_backward, keycat_history, "Search backward through the history for the string of characters between the start of the current line and the cursor point.  The search string must match at the beginning of a history line.  This is a non-incremental search" },
    { "history-search-forward", history_search_forward, keycat_history, "Search forward through the history for the string of characters between the start of the current line and the cursor point.  The search string must match at the beginning of a history line.  This is a non-incremental search" },
    { "history-substring-search-backward", history_substr_search_backward, keycat_history, "Search backward through the history for the string of characters between the start of the current line and the cursor point.  The search string may match anywhere in a history line.  This is a non-incremental search" },
    { "history-substring-search-forward", history_substr_search_forward, keycat_history, "Search forward through the history for the string of characters between the start of the current line and the cursor point.  The search string may match anywhere in a history line.  This is a non-incremental search" },
    { "insert-close", insert_close, keycat_misc, "Insert the typed closing character and briefly move the cursor to the matching opening character" },
    { "insert-comment", insert_comment, keycat_misc, "Insert '::' at the beginning of the input line and accept the line" },
    { "insert-completions", insert_completions, keycat_misc, "Insert all the completions that 'possible-completions' would list" },
    { "kill-whole-line", kill_full_line, keycat_killyank, "Kill all characters on the current line, no matter where the cursor point is" },
    { "kill-line", forward_kill_line, keycat_killyank, "Kill the text from the cursor point to the end of the line.  With a negative numeric argument, kills backward from the cursor to the beginning of the current line" },
    { "kill-region", kill_region, keycat_killyank, "Kill the text in the current marked region" },
    { "kill-word", forward_kill_word, keycat_basic, "Kill from the cursor point to the end of the current word, or if between words, to the end of the next word.  Word boundaries are the same as 'forward-word'" },
    { "menu-complete", menu_complete, keycat_completion, "Replace the completion word with the common prefix.  Repeated execution steps through the possible completions" },
    { "menu-complete-backward", backward_menu_complete, keycat_completion, "Like 'menu-complete' but in reverse" },
    { "next-history", get_next_history, keycat_history, "Move 'forward' through the history list, fetching the next command" },
    { "next-screen-line", tib::screen_line_down, keycat_cursor, "Attempt to move the cursor point to the same screen column on the next screen line" },
    { "non-incremental-forward-search-history", noninc_forward_search, keycat_history, "Search forward starting at the current line and moving 'down' through the history as necessary using a non-incremental search for a string supplied by the user.  The search string may match anywhere in a history line" },
    { "non-incremental-reverse-search-history", noninc_reverse_search, keycat_history, "Search backward starting at the current line and moving 'up' through the history as necessary using a non-incremental search for a string supplied by the user.  The search string may match anywhere in a history line" },
    { "non-incremental-forward-search-history-again", noninc_forward_search_again, keycat_history, "Repeat the previous history search forward without prompting for a search string" },
    { "non-incremental-reverse-search-history-again", noninc_reverse_search_again, keycat_history, "Repeat the previous history search backward without prompting for a search string" },
    { "old-menu-complete", old_menu_complete, keycat_completion, "Replace the completion word with the next match.  Repeated execution steps through the possible completions" },
    { "operate-and-get-next", operate_and_get_next, keycat_history, "Accept the current line, and fetch the next line relative to the current line from the history for editing.  A numeric argument, if supplied, specifies the history entry to use instead of the current line" },
    { "overwrite-mode", tib::toggle_overwrite_mode, keycat_basic, "Toggle overwrite mode.  This commands affects only 'emacs' mode.  Each input line always starts in insert mode" },
    { "paste-from-clipboard", clink_paste, keycat_basic, "Paste text from the clipboard at the cursor point" },
    { "possible-completions", possible_completions, keycat_completion, "List the possible completions of the text before the cursor point" },
    { "previous-history", get_previous_history, keycat_history, "Move 'back' through the history list, fetching the previous command" },
    { "previous-screen-line", tib::screen_line_up, keycat_cursor, "Attempt to move the cursor point to the same screen column on the previous screen line" },
    { "print-last-kbd-macro", print_last_kbd_macro, keycat_misc, "Print the last keyboard macro defined in a format suitable for the INPUTRC file" },
    { "quoted-insert", tib::quoted_insert, keycat_basic, "Add the next character typed to the line verbatim" },
    { "re-read-init-file", re_read_init_file, keycat_misc, "Read in the contents of the INPUTRC file, and incorporate any bindings or variable assignments found there" },
    { "redraw-current-line", refresh_line, keycat_misc, "Refresh the current line" },
    { "reverse-search-history", reverse_search_history, keycat_history, "Incremental search backward starting at the current line and moving 'up' through the history as necessary.  Sets the marked region to the matched text" },
    { "revert-line", tib::undo_all, keycat_basic, "Undo all changes made to this line.  This is like executing the 'undo' command enough times to get back to the beginning" },
    { "self-insert", tib::self_insert },
    { "set-mark", tib::set_mark, keycat_misc, "Set the mark to the cursor point.  If a numeric argument is supplied, sets the mark to that position" },
    { "skip-csi-sequence", skip_csi_sequence, keycat_misc, "" },
    { "start-kbd-macro", tib::start_kbd_macro, keycat_misc, "Begin saving the characters typed into the current keyboard macro" },
    { "tab-insert", tab_insert, keycat_basic, "Insert a tab character" },
    { "tilde-expand", clink_tilde_expand, keycat_completion, "Perform tilde expansion on the current word" },
    { "transpose-chars", tib::transpose_chars, keycat_basic, "Drag the character before the cursor point forward over the character at the cursor, moving the cursor forward as well.  If the cursor point is at the end of the line, then this transposes the last two characters of the line" },
    { "transpose-words", tib::transpose_words, keycat_basic, "Drag the word before the cursor point past the word after the cursor, moving the cursor past that word as well.  If the cursor point is at the end of the line, this transposes the last two words on the line" },
    { "undo", tib::undo, keycat_basic, "Incremental undo, separately remembered for each line" },
    { "universal-argument", tib::universal_argument, keycat_misc, "Multiply numeric argument by 4 and enter argument input mode" },
    { "unix-filename-rubout", unix_filename_rubout, keycat_killyank, "Kill the word behind the cursor point, using white space and the path separator as the word boundaries.  The killed text is saved on the kill-ring" },
    { "unix-line-discard", unix_line_discard, keycat_killyank, "Kill backward from the cursor point to the beginning of the current line" },
    { "unix-word-rubout", unix_word_rubout, keycat_killyank, "Kill the word behind the cursor point, using white space as a word boundary.  The killed text is saved on the kill-ring" },
    { "upcase-word", tib::upper_case, keycat_misc, "Uppercase the current (or following) word.  With a negative argument, uppercases the previous word, but does not move the cursor point" },
    { "yank", yank, keycat_killyank, "Yank the top of the kill ring into the buffer at the cursor point" },
    { "yank-last-arg", yank_last_arg, keycat_history, "Insert last argument from the previous history entry.  With a numeric argument, behaves exactly like 'yank-nth-arg'.  Repeated execution moves back through the history list, inserting the last word (or nth word) of each line in turn" },
    { "yank-nth-arg", yank_nth_arg, keycat_history, "Insert the first argument from the previous history entry (e.g. second word on the line).  With an argument N, inserts the Nth word from the previous history entry (0 refers to the first word).  A negative argument inserts the Nth word from the end of the history entry.  The argument is extracted as if the '!N' history expansion had been specified" },
    { "yank-pop", yank_pop, keycat_killyank, "Rotate the kill-ring and yank the new top; but only if the prior command is 'yank' or 'yank-pop'" },

    // Vi mode command names.

    { "vi-append-eol", vi_append_eol, keycat_misc, "Append after end of line" },
    { "vi-append-mode", vi_append_mode, keycat_misc, "Append after the cursor point" },
    { "vi-arg-digit", vi_arg_digit, keycat_misc, "Start or accumulate a numeric argument to a command, or 0 by itself moves to beginning of line" },
    { "vi-back-to-indent", vi_back_to_indent, keycat_cursor, "Move to first non-space character in the current line" },
    { "vi-backward-bigword", vi_backward_bigword, keycat_cursor, "Move back to the start of the current or previous space delimited word" },
    { "vi-backward-word", vi_backward_word, keycat_cursor, "Move back to the start of the current or previous word" },
    { "vi-change-case", vi_change_case, keycat_misc, "Change the case of the character at the cursor point and move forward to the next character" },
    { "vi-change-char", vi_change_char, keycat_misc, "Replace the character at the cursor point with the next character typed" },
    { "vi-change-to", vi_change_to, keycat_misc, "Delete from the cursor point to the next movement command, and enter insert mode" },
    { "vi-char-search", vi_char_search, keycat_misc, "A character is read and the cursor point is moved to (f/F) or next to (t/T) the next occurrence of that character, or repeat the last search (; and ,)" },
    { "vi-column", vi_column, keycat_cursor, "Move to the column specified by the numeric argument" },
    { "vi-complete", vi_complete, keycat_completion, "Perform completion (\\), list completions (=), or insert all completions (*), depending on the key it is bound to" },
    { "vi-delete", vi_delete, keycat_basic, "Delete the character at the cursor point" },
    { "vi-delete-to", vi_delete_to, keycat_misc, "Delete from the cursor point to the next movement command" },
    { "vi-editing-mode", vi_editing_mode, keycat_misc, "When in 'emacs' editing mode, this causes a switch to 'vi' editing mode" },
    { "vi-end-bigword", vi_end_bigword, keycat_cursor, "Move forward to the end of the next space delimited word" },
    { "vi-end-word", vi_end_word, keycat_cursor, "Move forward to the end of the next word, or next space delimited word if bound to an uppercase key" },
    { "vi-eof-maybe", vi_eof_maybe, keycat_misc, "Accept the input line" },
    { "vi-eword", vi_eword, keycat_cursor, "Move forward to the end of the next word" },
    { "vi-fetch-history", vi_fetch_history, keycat_history, "Move to the history entry matching the numeric argument, or to the beginning of the history" },
    { "vi-first-print", vi_first_print, keycat_cursor, "Move to first non-space character in the current line" },
    { "vi-forward-bigword", vi_forward_bigword, keycat_cursor, "Move forward to the beginning of the next space delimited word" },
    { "vi-forward-word", vi_forward_word, keycat_cursor, "Move forward to the beginning of the next word" },
    { "vi-goto-mark", vi_goto_mark, keycat_misc, "A character is read and the cursor point is moved to the mark with that name" },
    { "vi-insert-beg", vi_insert_beg, keycat_basic, "Move to the beginning of the line, and enter insert mode" },
    { "vi-insertion-mode", vi_insertion_mode, keycat_basic, "Enter insert mode" },
    { "vi-match", vi_match, keycat_misc, "Match brackets" },
    { "vi-movement-mode", vi_movement_mode, keycat_basic, "Enter command mode (movement mode)" },
    { "vi-next-word", vi_next_word, keycat_cursor, "Move forward to the beginning of the next word, or next space delimited word if bound to an uppercase key" },
    { "vi-overstrike", vi_overstrike, keycat_misc, "Overwrites the character at the cursor point with the character this is bound to" },
    { "vi-overstrike-delete", vi_overstrike_delete, keycat_misc, "In replace mode, restore the character that was replaced before the cursor point" },
    { "vi-prev-word", vi_prev_word, keycat_cursor, "Move back to the start of the current or previous word, or space delimited word if bound to an uppercase key" },
    { "vi-put", vi_put, keycat_killyank, "Yank the top of the kill ring after the cursor point (p) or before the cursor point (P)" },
    { "vi-redo", vi_redo, keycat_misc, "Repeat the last command that modified the input line" },
    { "vi-replace", vi_replace, keycat_misc, "Enter replace mode, and ESC to enter command (movement) mode" },
    { "vi-rubout", vi_rubout, keycat_misc, "Delete the character behind the cursor point" },
    { "vi-search", vi_search, keycat_misc, "Perform a vi style search, if bound to '/' or '?'" },
    { "vi-search-again", vi_search_again, keycat_misc, "Search again for the last thing searched for, if bound to 'n' or 'N'" },
    { "vi-set-mark", vi_set_mark, keycat_misc, "A character is read and the cursor point is saved as the mark with that name" },
    { "vi-subst", vi_subst, keycat_misc, "Substitute the character at the cursor point (s) or the whole line (S), and enter insert mode" },
    { "vi-tilde-expand", vi_tilde_expand, keycat_completion, "Perform tilde expansion on the current word, and enter insert mode" },
    { "vi-undo", vi_undo, keycat_basic, "Incremental undo, separately remembered for each line" },
    { "vi-unix-word-rubout", vi_unix_word_rubout, keycat_killyank, "Kill the word behind the cursor point, using white space and punctuation as the word boundaries" },
    { "vi-yank-arg", vi_yank_arg, keycat_history, "Insert the last argument from the previous history entry.  With an argument N, inserts the Nth word from the previous history entry (1 refers to the first word).  A negative argument inserts the Nth word from the end of the history entry." },
    { "vi-yank-pop", vi_yank_pop, keycat_killyank, "Rotate the kill-ring and put the new top; but only if the prior command is 'vi-put' or 'vi-yank-pop'" },
    { "vi-yank-to", vi_yank_to, keycat_killyank, "Copy the text from the cursor point to the next movement command into the kill ring" },

    // Clink commands names.

    { "add-history", add_history, keycat_history, "Add the current line to the history without executing it, and clear the input line" },
    { "old-menu-complete-backward", backward_old_menu_complete, keycat_completion, "Like 'old-menu-complete' but in reverse" },
    { "remove-history", remove_history, keycat_history, "While searching history, removes the current line from the history" },
    { "clink-accept-suggested-line", clink_accept_suggested_line, keycat_misc, "If there is a suggestion, insert the suggested line and accept the input line" },
    { "clink-backward-bigword", tib::backward_bigword, keycat_cursor, "Move back to the start of the current or previous space delimited word" },
    { "clink-cancel-suggestion-list", clink_cancel_suggestion_list, keycat_misc, "Turn off suggestion list mode" },
    { "clink-complete-numbers", clink_complete_numbers, keycat_completion, "Perform completion using numbers from the current screen" },
    { "clink-copy-cwd", clink_copy_cwd, keycat_misc, "Copies the current working directory to the clipboard" },
    { "clink-copy-line", clink_copy_line, keycat_misc, "Copies the input line to the clipboard" },
    { "clink-copy-word", clink_copy_word, keycat_misc, "Copies the word at the cursor point to the clipboard, or copies the Nth word if a numeric argument is provided" },
    { "clink-ctrl-c", clink_ctrl_c, keycat_basic, "Copies any selected text to the clipboard, otherwise cancels the input line and starts a new one" },
    { "clink-dump-functions", clink_dump_functions, keycat_misc, "Print all of the functions and their key bindings.  If a numeric argument is supplied, formats the output so that it can be made part of an INPUTRC file" },
    { "clink-dump-macros", clink_dump_macros, keycat_misc, "Print all of the key names bound to macros and the strings they output.  If a numeric argument is supplied, formats the output so that it can be made part of an INPUTRC file" },
    { "clink-exit", clink_exit, keycat_misc, "Replaces the input line with 'exit' and executes it (exits the CMD instance)" },
    { "clink-expand-doskey-alias", clink_expand_doskey_alias, keycat_misc, "Expands doskey aliases in the input line" },
    { "clink-expand-env-var", clink_expand_env_var, keycat_misc, "Expands environment variables in the word at the cursor point" },
    { "clink-expand-history", clink_expand_history, keycat_misc, "Performs history expansion in the input line" },
    { "clink-expand-history-and-alias", clink_expand_history_and_alias, keycat_misc, "Performs history and doskey alias expansion in the input line" },
    { "clink-expand-line", clink_expand_line, keycat_misc, "Performs history, doskey alias, and environment variable expansion in the input line" },
    { "clink-find-conhost", clink_find_conhost, keycat_misc, "Invokes the 'Find...' command in a standalone CMD window" },
    { "clink-forward-bigword", clink_forward_bigword, keycat_cursor, "Move forward to the beginning of the next space delimited word, or insert the next full suggested word up to a space" },
    { "clink-insert-dot-dot", clink_insert_dot_dot, keycat_misc, "Inserts '..\\' at the cursor point" },
    { "clink-insert-suggested-full-word", clink_insert_suggested_full_word, keycat_misc, "If there is a suggestion, insert the next full word from the suggested line" },
    { "clink-insert-suggested-line", clink_insert_suggested_line, keycat_misc, "If there is a suggestion, insert the suggested line" },
    { "clink-insert-suggested-word", clink_insert_suggested_word, keycat_misc, "If there is a suggestion, insert the next word from the suggested line" },
    { "clink-magic-suggest-space", clink_magic_suggest_space, keycat_misc, "Insert the next full suggested word (if any) up to a space, and insert a space" },
    { "clink-mark-conhost", clink_mark_conhost, keycat_misc, "Invokes the 'Mark' command in a standalone CMD window" },
    { "clink-menu-complete-numbers", clink_menu_complete_numbers, keycat_completion, "Like 'menu-complete' using numbers from the current screen" },
    { "clink-menu-complete-numbers-backward", clink_menu_complete_numbers_backward, keycat_completion, "Like 'menu-complete-backward' using numbers from the current screen" },
    { "clink-old-menu-complete-numbers", clink_old_menu_complete_numbers, keycat_completion, "Like 'old-menu-complete' using numbers from the current screen" },
    { "clink-old-menu-complete-numbers-backward", clink_old_menu_complete_numbers_backward, keycat_completion, "Like 'old-menu-complete-backward' using numbers from the current screen" },
    { "clink-paste", clink_paste, keycat_basic, "Paste text from the clipboard at the cursor point" },
    { "clink-popup-complete-numbers", clink_popup_complete_numbers, keycat_completion, "Perform interactive completion from a list of numbers from the current screen" },
    { "clink-popup-directories", clink_popup_directories, keycat_misc, "Show recent directories in a popup list.  In the popup, use Enter to 'cd /d' to the selected directory" },
    { "clink-popup-history", clink_popup_history, keycat_history, "Show history entries in a popup list.  Filters using any text before the cursor point.  In the popup, use Enter to execute the selected history entry" },
    { "clink-popup-show-help", clink_popup_show_help, keycat_misc, "Show all key bindings in a searchable popup list.  In the popup, use Enter to invoke the selected key binding.  If a numeric argument of 4 is supplied, includes unbound commands" },
    { "clink-reload", clink_reload, keycat_misc, "Reload Lua scripts and the .inputrc file" },
    { "clink-reset-line", clink_reset_line, keycat_basic, "Clear the input line.  Can be undone, unlike 'revert-line'" },
    { "clink-scroll-bottom", clink_scroll_bottom, keycat_scroll, "Scroll to the bottom of the terminal's scrollback buffer" },
    { "clink-scroll-line-down", clink_scroll_line_down, keycat_scroll, "Scroll down one line" },
    { "clink-scroll-line-up", clink_scroll_line_up, keycat_scroll, "Scroll up one line" },
    { "clink-scroll-page-down", clink_scroll_page_down, keycat_scroll, "Scroll down one page" },
    { "clink-scroll-page-up", clink_scroll_page_up, keycat_scroll, "Scroll up one page" },
    { "clink-scroll-top", clink_scroll_top, keycat_scroll, "Scroll to the top of the terminal's scrollback buffer" },
    { "clink-select-complete", clink_select_complete, keycat_completion, "Perform completion by selecting from an interactive list of possible completions; if there is only one match, insert it" },
    { "clink-selectall-conhost", clink_selectall_conhost, keycat_misc, "Invokes the 'Select All' command in a standalone CMD window" },
    { "clink-shift-space", clink_shift_space, keycat_misc, "Invoke the normal Space key binding, so that Shift-Space behaves the same as Space" },
    { "clink-show-help", show_rl_help, keycat_misc, "Show all key bindings.  A numeric argument affects showing categories and descriptions:  0=neither, 1=categories, 2=descriptions, 3=both (default).  Add 4 to include unbound commands" },
    { "clink-show-help-raw", show_rl_help_raw, keycat_misc, "Show raw key sequence strings for all key bindings" },
    { "clink-show-suggestion-list", clink_show_suggestion_list, keycat_misc, "Turn on suggestion list mode" },
    { "clink-toggle-slashes", clink_toggle_slashes, keycat_misc, "Toggle between forward and backslashes in the word at the cursor point, or in the Nth word if a numeric argument is provided" },
    { "clink-toggle-suggestion-list", clink_toggle_suggestion_list, keycat_misc, "Toggle suggestion list mode on or off" },
    { "clink-up-directory", clink_up_directory, keycat_misc, "Execute 'cd ..' to move up one directory" },
    { "clink-what-is", clink_what_is, keycat_misc, "Show the key binding for the next key sequence input.  If a numeric argument is supplied, the raw key sequence string is shown instead of the friendly key name" },
    { "cua-backward-bigword", tib::cua_backward_bigword, keycat_select, "Extend the selection backward one space delimited word" },
    { "cua-backward-char", tib::cua_backward_char, keycat_select, "Extend the selection backward one character" },
    { "cua-backward-word", tib::cua_backward_word, keycat_select, "Extend the selection backward one word" },
    { "cua-beg-of-line", tib::cua_begin_of_line, keycat_select, "Extend selection to the beginning of the line" },
    { "cua-copy", tib::copy, keycat_select, "Copy the selected text to the clipboard" },
    { "cua-cut", tib::cut, keycat_select, "Cut the selected text to the clipboard" },
    { "cua-end-of-line", tib::cua_end_of_line, keycat_select, "Extend the selection to the end of the line" },
    { "cua-forward-bigword", tib::cua_forward_bigword, keycat_select, "Extend the selection forward one space delimited word" },
    { "cua-forward-char", cua_forward_char, keycat_select, "Extend the selection forward one character, or insert the next full suggested word up to a space" },
    { "cua-forward-word", tib::cua_forward_word, keycat_select, "Extend the selection forward one word" },
    { "cua-next-screen-line", tib::cua_screen_line_down, keycat_select, "Extend the selection down one screen line" },
    { "cua-previous-screen-line", tib::cua_screen_line_up, keycat_select, "Extend the selection up one screen line" },
    { "cua-select-all", tib::select_all, keycat_select, "Extend the selection to the entire input line" },
    { "cua-select-bigword", tib::select_bigword, keycat_select, "Select the space delimited word at the cursor point" },
    { "cua-select-word", tib::select_word, keycat_select, "Select the word at the cursor point" },
    { "win-copy-history-number", win_f9, keycat_history, "Enter a history number and replace the input line with the history entry" },
    { "win-copy-up-to-char", win_f2, keycat_history, "Enter a character and copy up to it from the previous command" },
    { "win-copy-up-to-end", win_f3, keycat_history, "Copy the rest of the previous command" },
    { "win-cursor-forward", win_f1, keycat_history, "Move cursor forward, or at end of line copy character from previous command, or insert suggestion" },
    { "win-delete-up-to-char", win_f4, keycat_misc, "Enter a character and delete up to it in the input line" },
    { "win-history-list", win_f7, keycat_history, "Executes a history entry from a list" },
    { "win-insert-eof", win_f6, keycat_misc, "Insert ^Z" },
    { "edit-and-execute-command", edit_and_execute_command, keycat_misc, "Invoke an editor on the current input line, and execute the result as commands.  This attempts to invoke '%VISUAL%', '%EDITOR%', or 'notepad.exe' as the editor, in that order" },
    { "glob-complete-word", glob_complete_word, keycat_completion, "Perform wildcard completion on the text before the cursor point, with a '*' implicitly appended" },
    { "glob-expand-word", glob_expand_word, keycat_completion, "Insert all the wildcard completions that 'glob-list-expansions' would list.  If a numeric argument is supplied, a '*' is implicitly appended before completion" },
    { "glob-list-expansions", glob_list_expansions, keycat_completion, "List the possible wildcard completions of the text before the cursor point.  If a numeric argument is supplied, a '*' is implicitly appended before completion" },
    { "magic-space", magic_space, keycat_history, "Perform history expansion on the text before the cursor position and insert a space" },
    { "redo", tib::redo, keycat_basic, "Incremental redo, separately remembered for each line" },
    { "clink-diagnostics", clink_diagnostics, keycat_misc, "Show internal diagnostic information" },
    { "clink-diagnostics-output", clink_diagnostics_output, keycat_misc, "Write internal diagnostic information to a file" },
    { "lorem-ipsum", tib::lorem_ipsum, keycat_misc, "Inserts lorem ipsum text" },

    // Alias some Clink commands.
    { "clink-popup-complete", clink_select_complete },

    // Alias some command names for convenient compatibility with bash .inputrc configuration entries.
    { "alias-expand-line", clink_expand_doskey_alias },
    { "history-and-alias-expand-line", clink_expand_history_and_alias },
    { "history-expand-line", clink_expand_history },
    { "insert-last-argument", yank_last_arg },
    { "shell-expand-line", clink_expand_line },

    // CONTEXTUAL COMMANDS -- These only work in certain modes.

    // Incremental history search commands.
    { "isearch-backward", isearch_backward, keycat_isearch },
    { "isearch-forward", isearch_forward, keycat_isearch },
    { "isearch-backspace", isearch_backspace, keycat_isearch },
    { "isearch-accept", isearch_accept, keycat_isearch },
    { "isearch-cancel", isearch_cancel, keycat_isearch },
    { "isearch-yank-word", isearch_yank_word, keycat_isearch },
    { "isearch-yank-line", isearch_yank_line, keycat_isearch },
    { "isearch-self-insert", isearch_self_insert, keycat_isearch },
    { "isearch-quoted-insert", isearch_quoted_insert, keycat_isearch },

    // clink-select-complete commands.
    { "select-complete-self-insert", selectcomplete_impl::cmd_self_insert, keycat_selectcomplete },
    { "select-complete-next", selectcomplete_impl::cmd_next, keycat_selectcomplete },
    { "select-complete-prev", selectcomplete_impl::cmd_prev, keycat_selectcomplete },
    { "select-complete-up", selectcomplete_impl::cmd_up, keycat_selectcomplete },
    { "select-complete-down", selectcomplete_impl::cmd_down, keycat_selectcomplete },
    { "select-complete-left", selectcomplete_impl::cmd_left, keycat_selectcomplete },
    { "select-complete-right", selectcomplete_impl::cmd_right, keycat_selectcomplete },
    { "select-complete-pgup", selectcomplete_impl::cmd_pgup, keycat_selectcomplete },
    { "select-complete-pgdn", selectcomplete_impl::cmd_pgdn, keycat_selectcomplete },
    { "select-complete-first", selectcomplete_impl::cmd_first, keycat_selectcomplete },
    { "select-complete-last", selectcomplete_impl::cmd_last, keycat_selectcomplete },
    { "select-complete-backspace", selectcomplete_impl::cmd_backspace, keycat_selectcomplete },
    { "select-complete-delete", selectcomplete_impl::cmd_delete, keycat_selectcomplete },
    { "select-complete-space", selectcomplete_impl::cmd_space, keycat_selectcomplete },
    { "select-complete-enter", selectcomplete_impl::cmd_enter, keycat_selectcomplete },
    { "select-complete-slash", selectcomplete_impl::cmd_slash, keycat_selectcomplete },
    { "select-complete-backslash", selectcomplete_impl::cmd_backslash, keycat_selectcomplete },
    { "select-complete-quote", selectcomplete_impl::cmd_quote, keycat_selectcomplete },
    { "select-complete-f1", selectcomplete_impl::cmd_f1, keycat_selectcomplete },
    { "select-complete-escape", selectcomplete_impl::cmd_escape, keycat_selectcomplete },

    // Mouse input commands.
    { "mouse-input", tib::mouse_input, keycat_mouse },
};

//------------------------------------------------------------------------------
static bool maybe_exclude_function(const char* name)
{
    static const char* const c_exclude[] = {
        "self-insert",
        "do-lowercase-version",
        "bracketed-paste-begin",
    };

    for (const auto& walk : c_exclude)
    {
        if (stricmp(walk, name) == 0)
            return true;
    }

    return false;
}

//------------------------------------------------------------------------------
void init_editor_commands()
{
    assert(tib::editor_context::get_registered_commands().empty() || tib::is_test_harness());
    tib::editor_context::clear_all_commands();

    keydesc_map* map = nullptr;
    if (!s_pmap_keydesc)
    {
        s_pmap_keydesc = new keydesc_map;
        map = s_pmap_keydesc;
    }

    for (const auto& d : c_func_descriptions)
    {
        assert(d.name);
        assert(d.func);

        tib::editor_context::register_command(d.name, d.func);

        if (map)
        {
            auto cat = d.cat;
            auto desc = d.desc;
            if (!desc && cat < keycat_MAX && !maybe_exclude_function(d.name))
            {
                for (const auto find : *map)
                {
                    if (find.second.func == d.func)
                    {
                        cat = keycat_misc; // Put all the aliases in "Miscellaneous".
                        desc = find.second.desc;
                        break;
                    }
                }
                assert(desc && "missing description and not an alias");
            }

            auto const& iter = map->lower_bound(d.name);
            if (iter == s_pmap_keydesc->end() || stricmp(iter->first, d.name) != 0)
            {
                // Not in map yet.
                s_pmap_keydesc->emplace_hint(iter, d.name, std::move(Keydesc(d.name, d.func, cat, desc)));
            }
            else
            {
                // A command's name and category should not change, but its
                // description and function address can change.
                assert(!iter->second.name || !strcmp(iter->second.name, d.name));
                assert(!iter->second.cat || iter->second.cat == cat);
                iter->second.name = d.name;
                iter->second.func = d.func;
                iter->second.cat = cat;
                iter->second.desc = desc;
            }
        }
    }
}

//------------------------------------------------------------------------------
static const char* get_function_info(const char* name, const char** desc, keycat* cat, tib::editor_command_func_t* func=nullptr)
{
    if (!name)
        return nullptr;

    auto const& iter = s_pmap_keydesc->find(name);
    if (iter != s_pmap_keydesc->end())
    {
        if (desc) *desc = iter->second.desc;
        if (cat) *cat = iter->second.cat;
        if (func) *func = iter->second.func;
        return iter->second.name;
    }

    return nullptr;
}

//------------------------------------------------------------------------------
static void concat_key_string(int32 i, str<32>& keyseq)
{
    assert(i >= 0);
    assert(i < 256);

    char c = uint8(i);
    keyseq.concat_no_truncate(&c, 1);
}

//------------------------------------------------------------------------------
bool translate_keyseq(const char* keyseq, size_t len, char** key_name, bool friendly, int32& sort)
{
    static const char ctrl_map[] = "@abcdefghijklmnopqrstuvwxyz[\\]^_";

    str<> tmp;
    int32 order = 0;
    sort = 0;

    const bool raw_esc = g_terminal_raw_esc.get();

    // TODO: Produce identical sort order for both friend names and raw names?

    bool first_key = true;
    if (!friendly)
    {
        tmp << "\"";

        uint32 comma_threshold = 0;
        for (size_t i = 0; i < len; i++)
        {
            if (!i && len == 2 && keyseq[0] == 0x1b && keyseq[1] != 0x1b)
            {
                comma_threshold++;
                tmp << "\\M-";
                if (first_key)
                    sort |= 4;
                continue;
            }

            char key = keyseq[i];

            if (key == 0x1b)
            {
                tmp << "\\e";
                if (first_key)
                    sort |= 4;
                continue;
            }

            if (key >= 0 && keyseq[i] < ' ')
            {
                tmp << "\\C-";
                tmp.concat(&ctrl_map[key], 1);
                if (first_key)
                    sort |= 2;
                first_key = false;
                continue;
            }

            if (key == RUBOUT)
            {
                tmp << "\\C-?";
                if (first_key)
                    sort |= 2;
                first_key = false;
                continue;
            }

            if (key == '\\' || key == '"')
                tmp << "\\";
            tmp.concat(&key, 1);
            first_key = false;
        }

        tmp << "\"";

        sort <<= 16;
    }
    else
    {
        int32 need_comma = 0;
        const char* keyseq_end = keyseq + len;
        while (keyseq < keyseq_end)
        {
            int32 keyseq_len;
            int32 eqclass = 0;
            const char* keyname = find_key_name(keyseq, keyseq_len, eqclass, order);
            if (keyname)
            {
                if (need_comma > 0)
                    tmp.concat(",", 1);
                tmp.concat(keyname);
                need_comma = 1;
                keyseq += keyseq_len;
            }
            else
            {
                if (*keyseq == '\x1b' && keyseq_end - keyseq >= 2)
                {
                    if (need_comma > 0)
                        tmp.concat(",", 1);
                    need_comma = 0;
                    if (!raw_esc || keyseq[1] != '\x1b')
                    {
                        tmp.concat("A-");
                        eqclass |= 4;
                        keyseq++;
                        if (*keyseq >= 'A' && *keyseq <= 'Z')
                        {
                            tmp.concat("S-");
                            eqclass |= 1;
                        }
                    }
                }
                if (*keyseq >= 0 && *keyseq < ' ')
                {
                    if (need_comma > 0)
                        tmp.concat(",", 1);
                    tmp.concat("C-", 2);
                    tmp.concat(&ctrl_map[uint8(*keyseq)], 1);
                    eqclass |= 2;
                    need_comma = 1;
                    keyseq++;
                }
                else
                {
                    if (need_comma > 0)
                        tmp.concat(",", 1);
                    need_comma = 0;

                    if (uint8(*keyseq) == 0x7f)
                    {
                        tmp.concat("C-Bkspc");
                        eqclass |= 2;
                    }
                    else
                    {
                        tmp.concat(keyseq, 1);
                    }
                    keyseq++;
                }
            }

            if (first_key)
            {
                sort = (eqclass << 16) + (order & 0xffff);
                first_key = false;
            }
        }
    }

    if (!tmp.length())
    {
        *key_name = nullptr;
        return false;
    }

    *key_name = (char*)malloc(tmp.length() + 1);
    if (!*key_name)
        return false;

    memcpy(*key_name, tmp.c_str(), tmp.length() + 1);
    return true;
}

//------------------------------------------------------------------------------
// Tracks key sequences already visited while walking a key_table_list.  Key
// sequences can contain NUL bytes (e.g. C-@), so they're stored with their
// lengths rather than as C strings.
class keyseq_seen_set
{
public:
    // Returns true the first time a sequence is seen, false thereafter.
    bool first_time(const tib::cstring& sequence)
    {
        return m_seen.emplace(sequence.c_str(), sequence.length()).second;
    }

private:
    std::unordered_set<std::string> m_seen;
};

//------------------------------------------------------------------------------
static Keyentry* collect_keymap(
    std::shared_ptr<const tib::key_table_list> bindings,
    Keyentry* collector,
    int32* offset,
    int32* max,
    bool friendly,
    bool categories,
    std::vector<str_moveable>* warnings)
{
    keyseq_seen_set seen_keyseq;

    for (size_t i = bindings->size(); i--;)
    {
        for (const auto& b : *bindings->at(i))
        {
            // Ignore patterns.
            if (b.pattern)
                continue;

            // Later tables override earlier tables.
            if (!seen_keyseq.first_time(b.sequence))
                continue;

            // Exclude certain functions.
            if (b.target.get_type() == tib::binding_type::func)
            {
                if (maybe_exclude_function(b.target.get_text()))
                    continue;
            }

            // Add entry for a function or macro.
            keycat cat = keycat_macros;
            const char *name = nullptr;
            const char *desc = nullptr;
            char *macro = nullptr;

            if (b.target.get_type() == tib::binding_type::func)
            {
                if (is_luafunc_command(b.target.get_text()))
                {
                    name = b.target.get_text();
                    desc = lookup_macro_description(name);
                }
                else
                {
                    name = get_function_info(b.target.get_text(), &desc, &cat);
                    // Omit contextual commands.
                    if (cat >= keycat_MAX)
                        continue;
                }
                assert(name);
                if (!name || cat >= keycat_MAX)
                    continue;
            }

            if (*offset >= *max)
            {
                int32 need = *max * 2;
                Keyentry* p = (Keyentry *)realloc(collector, sizeof(collector[0]) * need);
                if (!p)
                    break;
                *max = need;
                collector = p;
            }

            int32 sort;
            if (translate_keyseq(b.sequence.c_str(), uint32(b.sequence.length()), &collector[*offset].key_name, friendly, sort))
            {
                Keyentry& out = collector[*offset];
                out.sort = sort;
                if (b.target.get_type() == tib::binding_type::macro)
                {
                    out.macro_text = _rl_untranslate_macro_value((char *)b.target.get_text(), 0);
                    desc = lookup_macro_description(out.macro_text);
                }
                else
                    out.macro_text = nullptr;
                out.warning = false;

                if (friendly && warnings && b.sequence.length() > 2)
                {
                    const char* k = b.sequence.c_str();
                    if ((k[0] == 'A' || k[0] == 'M' || k[0] == 'C') && (k[1] == '-'))
                    {
                        str_moveable s;
                        bool second = (k[2] == 'A' || k[2] == 'M' || k[2] == 'C') && (k[3] == '-');
                        char actual1[4] = { k[0], k[1] };
                        char actual2[4] = { k[2], k[3] };
                        char intent1[4] = { '\\', k[0] == 'A' ? 'M' : k[0], k[1] };
                        char intent2[4] = { '\\', k[2] == 'A' ? 'M' : k[2], k[3] };
                        s << "\x1b[1mwarning:\x1b[m key \x1b[7m" << out.key_name << "\x1b[m looks like a typo; did you mean \"" << intent1;
                        if (second)
                            s << intent2;
                        s << "\" instead of \"" << actual1;
                        if (second)
                            s << actual2;
                        s << "\"?";
                        warnings->push_back(std::move(s));
                        out.warning = true;
                    }
                }

                out.func_name = name;
                out.func_desc = desc;
                out.cat = categories ? cat : keycat_none;
                ++(*offset);
            }
        }
    }

    return collector;
}

//------------------------------------------------------------------------------
// Matches key bindings against either a command or a macro.
class command_binding_filter
{
public:
    void            set_command(tib::editor_command_func_t command);
    void            set_macro(const char* macro);
    bool            matches(const tib::binding_target& target) const;

private:
    bool            matches_macro(const char* text, size_t len) const;

    std::vector<const char*> m_names;   // All names (incl. aliases) for the command.
    std::string     m_macro;            // Translated macro bytes.
    bool            m_has_macro = false;
};

//------------------------------------------------------------------------------
// Match by function address (like Readline keymaps did) so that aliases match.
// Bindings refer to commands by name, so resolve the command to the set of
// names for it once up front.
void command_binding_filter::set_command(tib::editor_command_func_t command)
{
    m_names.clear();
    if (!command)
        return;

    for (const auto& entry : *s_pmap_keydesc)
    {
        if (entry.second.func == command)
            m_names.push_back(entry.second.name);
    }
}

//------------------------------------------------------------------------------
// The macro is in INPUTRC syntax.  It's translated to raw bytes up front so
// that different spellings of the same bytes compare equal (e.g. \e vs \033).
void command_binding_filter::set_macro(const char* macro)
{
    m_macro.clear();
    m_has_macro = false;
    if (!macro)
        return;

    int len = 0;
    std::vector<char> buffer(2 * strlen(macro) + 1);
    if (rl_translate_keyseq(macro, buffer.data(), &len))
        return;

    m_macro.assign(buffer.data(), len);
    m_has_macro = true;
}

//------------------------------------------------------------------------------
bool command_binding_filter::matches(const tib::binding_target& target) const
{
    switch (target.get_type())
    {
    case tib::binding_type::func:
        {
            const char* name = target.get_text();
            // Readline stored luafunc: bindings as macros, so callers still
            // query them as quoted macro strings.
            if (is_luafunc_command(name))
                return matches_macro(name, strlen(name));
            for (const char* n : m_names)
            {
                if (target.is_func_name(n))
                    return true;
            }
            return false;
        }

    case tib::binding_type::macro:
        return matches_macro(target.get_text(), target.get_length());

    default:
        return false;
    }
}

//------------------------------------------------------------------------------
bool command_binding_filter::matches_macro(const char* text, size_t len) const
{
    return (m_has_macro &&
            len == m_macro.length() &&
            memcmp(text, m_macro.c_str(), len) == 0);
}

//------------------------------------------------------------------------------
struct command_binding { str_moveable key; int32 sort; };
static void collect_command_bindings(
    std::shared_ptr<const tib::key_table_list> bindings,
    const command_binding_filter& filter,
    bool friendly,
    std::vector<command_binding>& out)
{
    keyseq_seen_set seen_keyseq;

    for (size_t i = bindings->size(); i--;)
    {
        for (const auto& b : *bindings->at(i))
        {
            // Ignore patterns.
            if (b.pattern)
                continue;

            // Later tables override earlier tables.
            if (!seen_keyseq.first_time(b.sequence))
                continue;

            if (!filter.matches(b.target))
                continue;

            int32 sort;
            char* key_name = nullptr;
            if (translate_keyseq(b.sequence.c_str(), b.sequence.length(), &key_name, friendly, sort))
            {
                command_binding binding;
                binding.key = key_name;
                binding.sort = sort;
                out.emplace_back(std::move(binding));
            }
            free(key_name);
        }
    }
}

//------------------------------------------------------------------------------
static Keyentry* collect_functions(
    Keyentry* collector,
    int32* offset,
    int32* max,
    bool categories)
{
    auto commands = tib::editor_context::get_registered_commands();
    if (commands.empty())
        return collector;

    str_unordered_set seen_name;
    for (int32 i = 1; i < *offset; i++)
    {
        const Keyentry& e = collector[i];
        const char* name = e.func_name;
        if (name)
            seen_name.emplace(name);
        if (is_luafunc_command(e.func_name))
            seen_name.emplace(e.func_name);
    }

    const bool is_vi_mode = is_vi_editing_mode();

    for (const auto& walk : commands)
    {
        if (maybe_exclude_function(walk.first))
            continue;

        const char* name = walk.first;

        // Only add each name once.
        if (seen_name.find(name) != seen_name.end())
            continue;

        seen_name.emplace(name);

        // Only list vi commands in vi mode, since the commands are not designed
        // to be generally usable outside of vi mode or when bound to arbitrary
        // custom keys.
        if (!is_vi_mode &&
            (name[0] == 'v' && name[1] == 'i' && name[2] == '-') &&
            strcmp(name, "vi-editing-mode") != 0 &&
            strcmp(name, "vi-movement-mode") != 0)
        {
            continue;
        }

        const char* desc;
        keycat cat = keycat_misc;
        get_function_info(name, &desc, &cat);

        // Omit contextual commands.
        if (cat >= keycat_MAX)
            continue;

        if (*offset >= *max)
        {
            int32 need = *max * 2;
            Keyentry* p = (Keyentry *)realloc(collector, sizeof(collector[0]) * need);
            if (!p)
                break;
            *max = need;
            collector = p;
        }

        Keyentry& out = collector[*offset];
        memset(&out, 0, sizeof(out));
        out.sort = MAKELONG(999, 999);
        out.key_name = (char*)calloc(1, 1);
        out.func_name = name;
        out.func_desc = desc;
        out.cat = categories ? cat : keycat_none;

        ++(*offset);
    }

    for (auto& macro_desc : s_macro_descriptions)
    {
        // Only add macro functions.
        if (!is_luafunc_command(macro_desc.first))
            continue;

        // Only add a macro function if it hasn't been seen yet.
        if (seen_name.find(macro_desc.first) != seen_name.end())
            continue;

        if (*offset >= *max)
        {
            int32 need = *max * 2;
            Keyentry* p = (Keyentry *)realloc(collector, sizeof(collector[0]) * need);
            if (!p)
                break;
            *max = need;
            collector = p;
        }

        Keyentry& out = collector[*offset];
        memset(&out, 0, sizeof(out));
        out.sort = MAKELONG(999, 999);
        out.key_name = (char*)calloc(1, 1);
        out.func_name = macro_desc.first;
        out.func_desc = macro_desc.second.c_str();
        out.cat = categories ? keycat_macros : keycat_none;

        ++(*offset);
    }

    return collector;
}

//------------------------------------------------------------------------------
static void free_collector(Keyentry* collector, int32 offset)
{
    // Tidy up (N.B. the first match is a placeholder and shouldn't be freed).
    while (--offset > 0)
    {
        free(collector[offset].key_name);
        free(collector[offset].macro_text);
    }
    free(collector);
}

//------------------------------------------------------------------------------
static int32 __cdecl cmp_sort_collector(const void* pv1, const void* pv2)
{
    const Keyentry* p1 = (const Keyentry*)pv1;
    const Keyentry* p2 = (const Keyentry*)pv2;
    int32 cmp;

    // Sort first by modifier keys.
    cmp = (p1->sort >> 16) - (p2->sort >> 16);
    if (cmp)
        return cmp;

    // Next by named key order.
    cmp = (int16)p1->sort - (int16)p2->sort;
    if (cmp)
        return cmp;

    // Next sort by key name (folding case).
    cmp = strcmpi(p1->key_name, p2->key_name);
    if (cmp)
        return cmp;
    cmp = strcmp(p1->key_name, p2->key_name);
    if (cmp)
        return cmp;

    // Next sort by whether there's a function name.
    cmp = !p1->func_name - !p2->func_name;
    if (cmp)
        return cmp;

    // Finally sort by function name or macro text (folding case).
    const char* text1 = p1->func_name ? p1->func_name : p1->macro_text;
    const char* text2 = p2->func_name ? p2->func_name : p2->macro_text;
    cmp = strcmpi(text2, text2);
    if (cmp)
        return cmp;
    return strcmp(text2, text2);
}

//------------------------------------------------------------------------------
static int32 __cdecl cmp_sort_collector_cat(const void* pv1, const void* pv2)
{
    const Keyentry* p1 = (const Keyentry*)pv1;
    const Keyentry* p2 = (const Keyentry*)pv2;
    int32 cmp;

    // Sort first by category.
    cmp = (p1->cat) - (p2->cat);
    if (cmp)
        return cmp;

    return cmp_sort_collector(pv1, pv2);
}

//------------------------------------------------------------------------------
static int32 __cdecl cmp_sort_collector_func(const void* pv1, const void* pv2)
{
    const Keyentry* p1 = (const Keyentry*)pv1;
    const Keyentry* p2 = (const Keyentry*)pv2;
    int32 cmp;

    // Sort functions, then luafunc: macros, then macros.
    const char* func1 = p1->func_name;
    const char* func2 = p2->func_name;
    assertimplies(func1, *func1);
    assertimplies(func2, *func2);
    const bool lf1 = (func1 && is_luafunc_command(func1));
    const bool lf2 = (func2 && is_luafunc_command(func2));
    const int32 o1 = (lf1 ? 1 : (func1 ? 0 : 2));
    const int32 o2 = (lf2 ? 1 : (func2 ? 0 : 2));
    cmp = o1 - o2;
    if (cmp)
        return cmp;

    // Sort by function name (folding case).
    assert(!!func1 == !!func2);
    if (func1)
    {
        cmp = strcmpi(func1, func2);
        if (cmp)
            return cmp;
        cmp = strcmp(func1, func2);
        if (cmp)
            return cmp;
    }

    // Sort by modifier keys.
    cmp = (p1->sort >> 16) - (p2->sort >> 16);
    if (cmp)
        return cmp;

    // Sort by named key order.
    cmp = (int16)p1->sort - (int16)p2->sort;
    if (cmp)
        return cmp;

    // Sort by key name (folding case).
    cmp = strcmpi(p1->key_name, p2->key_name);
    if (cmp)
        return cmp;
    cmp = strcmp(p1->key_name, p2->key_name);
    if (cmp)
        return cmp;

    return 0;
}

//------------------------------------------------------------------------------
static void pad_with_spaces(str_base& str, uint32 pad_to)
{
    const uint32 len = cell_count(str.c_str());
    if (len < pad_to)
        concat_spaces(str, pad_to - len);
}

//------------------------------------------------------------------------------
static void append_key_macro(str_base& s, const char* macro, const int32 limit)
{
    const ellipsis_info e = get_ellipsis();
    const int32 limit_ellipsis = limit - e.cells;
    size_t truncate_len = 0;
    int32 count = 0;

    wcwidth_iter iter(macro);
    while (int32 c = iter.next())
    {
        const int32 w = iter.character_wcwidth_onectrl();
        if (count <= limit_ellipsis)
            truncate_len = s.length();
        if (count > limit)
            break;
        s.concat(iter.character_pointer(), iter.character_length());
        count += w;
    }

    if (count > limit)
    {
        s.truncate(truncate_len);
        s << e.text;
    }
}

//------------------------------------------------------------------------------
static bool is_keyentry_equivalent(const Keyentry* map, int32 a, int32 b)
{
    const Keyentry& ka = map[a];
    const Keyentry& kb = map[b];
    // Empty names are not equivalent (necessary to report unbound commands).
    if ((!ka.key_name || !*ka.key_name) || (!kb.key_name || !*kb.key_name))
        return false;
    // Different names are not equivalent.
    if (!ka.key_name != !kb.key_name || strcmp(ka.key_name, kb.key_name) != 0)
        return false;
    assert(ka.sort == kb.sort);
    assert(!ka.macro_text == !kb.macro_text && (!ka.macro_text || strcmp(ka.macro_text, kb.macro_text) == 0));
    assert(!ka.func_name == !kb.func_name && (!ka.func_name || strcmp(ka.func_name, kb.func_name) == 0));
    assert(!ka.func_desc == !kb.func_desc && (!ka.func_desc || strcmp(ka.func_desc, kb.func_desc) == 0));
    return true;
}

//------------------------------------------------------------------------------
static bool print_warnings(const std::vector<str_moveable>& warnings, int32 max_width, pager* pager)
{
    assert(term_active());

    if (warnings.size() > 0)
    {
        bool stop = false;

        if (pager && !pager->on_print_lines(1))
            stop = true;
        else
            tib::term_out("\n");

        int32 num_warnings = stop ? 0 : int32(warnings.size());
        for (int32 i = 0; i < num_warnings; ++i)
        {
            const str_moveable& s = warnings[i];

            // Ask the pager what to do.
            if (pager)
            {
                const int32 lines = ((cell_count(s.c_str()) + max_width - 1) / max_width);
                if (!pager->on_print_lines(lines))
                {
                    stop = true;
                    break;
                }
            }

            // Print the warning.
            tib::term_out(s.c_str(), s.length());
            tib::term_out("\n");
        }

        if (pager)
        {
            if (stop || !pager->on_print_lines(1))
                return false;
        }

        tib::term_out("\n");
    }

    return true;
}

//------------------------------------------------------------------------------
static std::shared_ptr<const tib::key_table_list> get_current_bindings()
{
    // Clink always puts the primary key binding group at the beginning.
    // Transient editing modes made add more binding groups, but they should
    // not participate in being exposed to the user via Help or etc.
    return g_tib->get_bindings().front().tables;
}

//------------------------------------------------------------------------------
struct key_binding_info { str_moveable name; str_moveable binding; const char* desc; const char* cat; };
void show_key_bindings(bool friendly, int32 mode, std::vector<key_binding_info>* out=nullptr)
{
    bool show_categories = out || !!(mode & 1);
    bool show_descriptions = out || !!(mode & 2);

    struct show_line
    {
        show_line(const char* heading, const Keyentry* entries, int32 count, int32 step)
            : m_heading(heading), m_entries(entries), m_count(count), m_step(step) {}

        const char* const m_heading;
        const Keyentry* const m_entries;
        const int32 m_count;
        const int32 m_step;
    };

// TODO: must not get the entire key_table_list; that includes overlays!
    std::shared_ptr<const tib::key_table_list> bindings = get_current_bindings();
    int32 offset = 1;
    int32 max_collect = 64;
    Keyentry* collector = (Keyentry*)malloc(sizeof(Keyentry) * max_collect);
    if (!collector)
        return;
    memset(&collector[0], 0, sizeof(collector[0]));

    // Collect the functions in the active keymap.
    std::vector<str_moveable> warnings;
    collector = collect_keymap(bindings, collector, &offset, &max_collect, friendly, show_categories, (get_key_table() == emacs_table) ? &warnings : nullptr);

    // Maybe include unbound commands.
    if (mode & 4)
        collector = collect_functions(collector, &offset, &max_collect, show_categories);

    if (offset <= 1)
    {
        free_collector(collector, offset);
        return;
    }

    // Sort the collected keymap.
    qsort(collector + 1, offset - 1, sizeof(*collector), out ? cmp_sort_collector : cmp_sort_collector_cat);

    // Remove duplicates; these can happen due to ANYOTHERKEY.
    {
        Keyentry* tortoise = collector + 1;
        Keyentry* hare = collector + 1;
        int32 num = 1;
        for (int32 i = 1; i < offset; ++i)
        {
            if (is_keyentry_equivalent(collector, i, i - 1))
            {
                free(tortoise->key_name);
                free(tortoise->macro_text);
            }
            else
            {
                tortoise++;
                num++;
            }
            hare++;
            if (tortoise != hare)
                memcpy(tortoise, hare, sizeof(*hare));
        }
        offset = num;
    }

    // Find the longest key name and function name.
    uint32 longest_key[keycat_MAX] = {};
    uint32 longest_func[keycat_MAX] = {};
    uint32 desc_pad = show_descriptions ? 1 : 0;
    const uint32 macro_limit = out ? 64 : (_rl_screenwidth * 4 / 10);
    for (int32 i = 1; i < offset; ++i)
    {
        const Keyentry& entry = collector[i];
        int32 cat = show_categories ? entry.cat : 0;

        // Omit contextual commands.
        if (cat >= keycat_MAX)
            continue;

        uint32 k = (uint32)strlen(entry.key_name);
        uint32 f = 0;
        if (entry.func_name)
            f = (uint32)strlen(entry.func_name);
        else if (entry.macro_text)
            f = 1 + min(cell_count(entry.macro_text), macro_limit) + 1;
        f += desc_pad;
        if (cat)
        {
            if (longest_key[cat] < k)
                longest_key[cat] = k;
            if (longest_func[cat] < f)
                longest_func[cat] = f;
        }
        if (longest_key[0] < k)
            longest_key[0] = k;
        if (longest_func[0] < f)
            longest_func[0] = f;
    }

    // Calculate columns.
    auto longest = [&longest_key, &longest_func, desc_pad](int32 cat) { return longest_key[cat] + 3 + longest_func[cat] + 2 + desc_pad; };
    const int32 max_width = out ? 0 : __complete_get_screenwidth();
    const int32 columns_that_fit = show_descriptions ? 0 : max_width / longest(0);
    const int32 columns = max(1, columns_that_fit);

    // Calculate rows.
    std::vector<show_line> lines;
    {
        const bool vertical = out ? true : !_rl_print_completions_horizontally;

        int32 cat = -1;
        int32 sub_begin = 1;
        for (int32 k = 1; true; ++k)
        {
            const bool last = (k >= offset);
            const int32 this_cat = (last ? -2 :
                                  !show_categories ? -1 :
                                  collector[k].cat);

            if (this_cat != cat)
            {
                int32 sub_count = k - sub_begin;
                if (sub_count)
                {
                    const int32 rows = (sub_count + (columns - 1)) / columns;
                    const int32 index_step = vertical ? rows : 1;

                    if (show_categories)
                    {
                        const char* const heading = c_headings[cat];
                        if (lines.size())
                            lines.emplace_back(nullptr, nullptr, 0, 0); // Blank line.
                        lines.emplace_back(heading, nullptr, 0, 0);
                    }

                    for (int32 i = 0; i < rows; ++i)
                    {
                        int32 index = (vertical ? i : (i * columns));
                        const Keyentry* entries = collector + index + sub_begin;
                        const int32 count = min<int32>(sub_count, columns);
                        lines.emplace_back(nullptr, entries, count, index_step);
                        sub_count -= count;
                    }
                }

                assert(sub_count == 0);

                sub_begin = k;
                cat = this_cat;
            }

            if (last)
                break;
        }
    }

    // Move cursor past the input line.
    if (!out)
        end_prompt(true/*crlf*/);

    // Display any warnings.
    pager pager;
    if (!out)
    {
        if (!print_warnings(warnings, max_width, &pager))
            lines.clear();
    }

    // Display the matches.
    str<> tmp;
    str<> str;
    key_binding_info info;
    int32 cat = - 1;
    for (auto const& line : lines)
    {
        const int32 cat = !out && show_categories && show_descriptions && line.m_entries ? line.m_entries->cat : 0;

        // Ask the pager what to do.
        if (!out)
        {
            int32 lines = 1;
            if (!columns_that_fit && line.m_entries)
            {
                const Keyentry& entry = *line.m_entries;
                int32 len = longest(cat);
                if (show_descriptions && len + 1 >= max_width)
                {
                    len = longest_key[cat] + 3;
                    if (entry.func_name)
                        len += int32(strlen(entry.func_name));
                    else
                        len += 1 + min(cell_count(entry.macro_text), macro_limit) + 1;
                }
                lines += len / term_get_columns();
            }
            if (!pager.on_print_lines(lines))
                break;
        }

        // Print the row.
        if (line.m_entries)
        {
            int32 index = 0;
            for (int32 j = line.m_count; j-- > 0;)
            {
                // Key name.
                const Keyentry& entry = line.m_entries[index];
                str.clear();
                if (!out && entry.warning)
                    str << "\x1b[7m";
                str << entry.key_name;
                if (!out && entry.warning)
                    str << "\x1b[m";
                pad_with_spaces(str, longest_key[cat]);
                if (out)
                {
                    info.name = str.c_str();
                    str.clear();
                }

                // Separator.
                if (!out)
                    str << " : ";

                // Key binding.
                if (entry.func_name)
                {
                    const char* quote = is_luafunc_command(entry.func_name) ? "\"" : "";
                    str << quote << entry.func_name << quote;
                }
                else if (entry.macro_text)
                {
                    str << "\"";
                    append_key_macro(str, entry.macro_text, macro_limit);
                    str << "\"";
                }
                const int32 len_name_binding = longest(cat);
                bool show_desc = (show_descriptions && entry.func_desc && len_name_binding + 1 < max_width);
                if (j || show_desc)
                    pad_with_spaces(str, len_name_binding);
                if (out)
                {
                    info.binding = str.c_str();
                    str.clear();
                }

                // Command description.
                if (!out)
                {
                    if (show_desc)
                    {
                        ellipsify(entry.func_desc, max_width - 1 - len_name_binding, tmp, false/*expand_ctrl*/);
                        str << tmp.c_str();
                    }
                }
                else
                {
                    info.desc = entry.func_desc;
                    info.cat = c_headings[entry.cat];
                }

                // Print the key binding.
                if (!out)
                    tib::term_out(str.c_str(), str.length());
                else
                    out->emplace_back(std::move(info));

                index += line.m_step;
            }
        }
        else if (line.m_heading)
        {
            if (!out)
            {
                str.clear();
                str << "\x1b[7m" << line.m_heading << "\x1b[m";
                tib::term_out(str.c_str(), str.length());
            }
        }

        if (!out)
            tib::term_out("\n");
    }

    if (!out)
    {
        // Reset (not redraw!) so that transient prompt draws properly.
        rl_reset_line_state();
    }

    free_collector(collector, offset);
}

//------------------------------------------------------------------------------
static bool cmp_sort_command_bindings(const command_binding& a, const command_binding& b)
{
    int32 cmp;

    // Sort first by modifier keys.
    cmp = (a.sort >> 16) - (b.sort >> 16);
    if (cmp)
        return cmp < 0;

    // Next by named key order.
    cmp = (int16)a.sort - (int16)b.sort;
    if (cmp)
        return cmp < 0;

    // Finally sort by key name (folding case).
    cmp = strcmpi(a.key.c_str(), b.key.c_str());
    if (cmp)
        return cmp < 0;
    return strcmp(a.key.c_str(), b.key.c_str());
}

//------------------------------------------------------------------------------
bool get_command_bindings(const char* command, bool friendly, str_base& _desc, str_base& _category, std::vector<str_moveable>& keys)
{
    const char* desc = nullptr;
    keycat cat = keycat_none;
    tib::editor_command_func_t func = nullptr;
    const char* real_name = get_function_info(command, &desc, &cat, &func);
    bool lookup_macro = false;
    str<> macro;

    assert(!real_name == !func);
    if (!real_name)
    {
        if (command[0] == '"' && command[1])
        {
            const auto len = str_len(command);
            if (command[len - 1] == '"')
            {
                lookup_macro = true;
                macro.concat(command + 1, len - 2);
                desc = lookup_macro_description(macro.c_str());
                cat = keycat_macros;
            }
        }
        else
            return false;
    }

    _desc = desc;
    _category = c_headings[cat];

    command_binding_filter filter;
    filter.set_command(func);
    filter.set_macro(lookup_macro ? macro.c_str() : nullptr);

    std::vector<command_binding> bindings;
    collect_command_bindings(get_current_bindings(), filter, friendly, bindings);

    std::sort(bindings.begin(), bindings.end(), cmp_sort_command_bindings);

    for (const auto& binding : bindings)
        keys.emplace_back(binding.key.c_str());

    return true;
}

//------------------------------------------------------------------------------
int32_t show_rl_help(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    int32 mode = ctx.has_numeric_argument() ? ctx.get_numeric_argument() : 3;
    show_key_bindings(true/*friendly*/, mode);
    return 0;
}

//------------------------------------------------------------------------------
int32_t show_rl_help_raw(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    int32 mode = ctx.has_numeric_argument() ? ctx.get_numeric_argument() : 3;
    show_key_bindings(false/*friendly*/, mode);
    return 0;
}

//------------------------------------------------------------------------------
static bool is_macro_entry(const Keyentry* entry)
{
    return (!entry->func_name && entry->macro_text);
}

//------------------------------------------------------------------------------
static bool funcmac_dumper_internal(tib::editor_context& ctx, bool macros, bool friendly=true)
{
    static const char c_norm[] = "\x1b[m";
    static const char c_bold[] = "\x1b[1m";
    // Can't use Faint because Windows Terminal always blends with Black
    // instead of blending with the background color.
    static const char c_dim[] = "";//"\x1b[2m";

    const char* norm = friendly ? c_norm : "";
    const char* bold = friendly ? c_bold : "";
    const char* dim = friendly ? c_dim : "";

    int32 offset = 1;
    int32 max_collect = 64;
    Keyentry* collector = (Keyentry*)malloc(sizeof(Keyentry) * max_collect);
    if (!collector)
        return false;
    memset(&collector[0], 0, sizeof(collector[0]));

    // Collect the functions or macros in the active keymap.
    auto bindings = get_current_bindings();
    std::vector<str_moveable> warnings;
    const bool explicit_arg = ctx.has_numeric_argument();
    collector = collect_keymap(bindings, collector, &offset, &max_collect, friendly && !explicit_arg, true, (get_key_table() == emacs_table) ? &warnings : nullptr);
    if (!macros)
        collector = collect_functions(collector, &offset, &max_collect, false);

    if (offset > 1)
    {
        qsort(collector + 1, offset - 1, sizeof(*collector), cmp_sort_collector_func);

        end_prompt(true/*crlf*/);

        print_warnings(warnings, 0, nullptr/*pager*/);

        int32 i = 1;
        str<> line;
        str<> keyseq;
        str<> keys;
        while (i < offset)
        {
            const Keyentry* entry = collector + i;
            const bool is_macro = is_macro_entry(entry);
            if (is_macro != macros)
            {
                ++i;
                continue;
            }

            const char* name = entry->func_name ? entry->func_name : entry->macro_text;
            const char* quote = (!entry->func_name || is_luafunc_command(entry->func_name)) ? "\"" : "";
            if (!explicit_arg && macros)
            {
                line.format("%s outputs %s\n", entry->key_name, entry->macro_text ? entry->macro_text : "");
                ++i;
            }
            else if (!explicit_arg)
            {
                // Count bindings.
                int32 j = i + 1;
                while (j < offset &&
                        is_macro == is_macro_entry(collector + j) &&
                        strcmp(name, collector[j].func_name ? collector[j].func_name : collector[j].macro_text) == 0)
                    ++j;
                const int num = j - i;

                assert(num > 0);
                if (!entry->key_name || !*entry->key_name)
                {
                    assert(num == 1);
                    line.format("%s%s%s%s is not bound to any keys.%s\n", dim, quote, name, quote, norm);
                }
                else
                {
                    // One line with the first 5 key bindings.
                    line.format("%s%s%s can be found on ", quote, name, quote);
                    for (int32 k = 0; k < num; ++k)
                    {
                        if (k)
                            line << ", ";
                        if (k >= 5)
                        {
                            line << "..";
                            break;
                        }
                        line << bold << collector[i + k].key_name << norm;
                    }
                    line << ".\n";
                }

                i = j;
            }
            else
            {
                // One line per key binding.
                if (!entry->key_name || !*entry->key_name)
                {
                    line.format("%s#", dim);
                    pad_with_spaces(line, 16);
                    line << quote << name << quote;
                    line << " (not bound)" << norm << "\n";
                }
                else
                {
                    char* friendly = nullptr;

                    if (explicit_arg)
                    {
                        const char* start = entry->key_name;
                        size_t len = str_len(start);
                        if (*start == '"' && len > 2 && start[len - 1] == '"')
                        {
                            ++start;
                            len -= 2;
                        }

                        keyseq.clear();
                        keyseq.concat(start, len);

                        int32 keys_len;
                        keys.reserve(2 * keyseq.length());
                        if (!rl_translate_keyseq(keyseq.c_str(), keys.data(), &keys_len))
                        {
                            int32 sort_dummy;
                            translate_keyseq(keys.c_str(), keys_len, &friendly, true/*friendly*/, sort_dummy);
                        }
                    }

                    line = entry->key_name;
                    line << ":";
                    pad_with_spaces(line, 15);
                    line << " " << quote << name << quote;
                    if (friendly)
                    {
                        pad_with_spaces(line, 54);
                        line << "  # " << friendly;
                    }
                    line << "\n";

                    free(friendly);
                }

                ++i;
            }

            tib::term_out(line.c_str(), line.length());
        }

        rl_reset_line_state();
    }

    free_collector(collector, offset);
    return (offset > 1);
}

//------------------------------------------------------------------------------
int32_t clink_dump_functions(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!funcmac_dumper_internal(ctx, false/*macros*/))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_dump_macros(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!funcmac_dumper_internal(ctx, true/*macros*/))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t dump_functions(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!funcmac_dumper_internal(ctx, false/*macros*/, false/*friendly*/))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t dump_macros(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!funcmac_dumper_internal(ctx, true/*macros*/, false/*friendly*/))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t clink_what_is(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // Move cursor past the input line.
    //
    // NOTE:  Ending the prompt hides the suggestion list, which suspends its
    // key bindings (see suggestionlist_impl::allow()).  So for a key such as
    // PgUp, what-is reports the root binding even when the suggestion list
    // would have handled the key had what-is not been invoked.
    end_prompt(true/*crlf*/);

    str<32> keyseq;
    tib::resolved_binding lookup;

    tib::binding_prober prober;
    prober.add_target(ctx.weak_from_this());
    const bool friendly = !ctx.has_numeric_argument() || !ctx.get_numeric_argument();

    // Typed input arrives one key sequence at a time, but macro playback has
    // no key sequence boundaries.  During playback, the parser finds the key
    // sequence boundaries.  Where typed input would end the loop by running
    // out of input, playback ends the loop at a key sequence boundary.
    key_sequence_parser parser;
    bool boundary = false;

    str<> s;
    while (true)
    {
        int32 sort = 0;
        char* key_name = nullptr;
        int32 key;

        key = read_key_direct(false/*wait*/);
        if (key < 0 || terminal_in::is_input_event(key))
        {
            tib::term_out("\r\x1b[Kwhat-is: ");
            if (keyseq.length())
                translate_keyseq(keyseq.c_str(), keyseq.length(), &key_name, friendly, sort);
            if (key_name)
            {
                s.clear();
                s << "\x1b[0;1m" << key_name << "\x1b[m,";
                tib::term_out(s.c_str(), s.length());
                free(key_name);
                key_name = nullptr;
            }

            key = read_key_direct(true/*wait*/);
        }

        if (key == terminal_in::input_none ||
            key == terminal_in::input_terminal_resize)
            continue;

        if (key < 0 || terminal_in::is_input_event(key))
            break;

        concat_key_string(key, keyseq);
        auto parsed = parser.next(uint8(key));
        if (parsed == key_sequence_parser::result::invalid)
            parsed = parser.next(uint8(key)); // The key begins a new key sequence.
        boundary = (parsed == key_sequence_parser::result::done);

        // The prober only determines where the key sequence ends.  Its
        // result can be a fallback binding with input left to replay, or a
        // retry that discarded the start of the input, so the lookup below
        // determines what the whole key sequence is bound to.
        auto resolved = prober.step(key);
        if (resolved.ambiguous())
        {
            // An ambiguous key sequence ends when typed input runs out, or at
            // a key sequence boundary or the end of the macro text during
            // playback.
            if (tib::term_at_end_of_playback() ||
                (tib::term_has_macro_input() ? boundary : !tib::term_in_available(g_ambiguous_keyseq_timeout)))
                resolved = prober.resolve_pending();
        }
        if (resolved.more())
            continue;

        lookup = ctx.lookup_keyseq(tib::live_bindings, keyseq.c_str(), keyseq.length());
        if (lookup.outcome != tib::dispatch_outcome::match)
        {
            // Read the rest of the key sequence:  until typed input runs out,
            // or until a key sequence boundary or the end of the macro text
            // during playback.
            while (true)
            {
                if (tib::term_at_end_of_playback())
                    break;
                if (tib::term_has_macro_input())
                {
                    if (boundary)
                        break;
                    const int32 peeked = tib::term_in_peek();
                    if (!terminal_in::is_input_byte(peeked))
                        break;
                    parsed = parser.next(uint8(peeked));
                    if (parsed == key_sequence_parser::result::invalid)
                        break;
                    boundary = (parsed == key_sequence_parser::result::done);
                }

                key = read_key_direct(false/*wait*/);
                if (key < 0 || terminal_in::is_input_event(key))
                    break;
                concat_key_string(key, keyseq);
            }
        }
        break;
    }

    if (clink_is_signaled())
        return 0;

    tib::term_out("\r\x1b[J");

    if (keyseq.length() > 0)
    {
        int32 sort = 0;
        char* key_name = nullptr;
        if (keyseq.length())
            translate_keyseq(keyseq.c_str(), keyseq.length(), &key_name, friendly, sort);
        if (key_name)
        {
            s.clear();
            s << "\x1b[0;1m" << key_name << "\x1b[m" << " : ";
            free(key_name);

            // A miss leaves binding_target empty, so it reaches "not bound".
            const auto& target = lookup.binding_target;
            if (lookup.is_input_unit() && lookup.is_func_name("self-insert"))
            {
                s << "\x1b[0;1m" << "key inserts itself" << "\x1b[m";
            }
            else if (target.get_type() == tib::binding_type::func)
            {
                const char* desc = nullptr;
                name = target.get_text();
                const bool is_luafunc = is_luafunc_command(name);
                if (is_luafunc)
                {
                    desc = lookup_macro_description(name);
                }
                else
                {
                    const char* real_name = get_function_info(name, &desc, nullptr);
                    if (real_name)
                        name = real_name;
                    if (!real_name || !desc || !*desc)
                        desc = nullptr;
                }
                if (is_luafunc)
                    s << "\"" << name << "\"";
                else if (name)
                    s << "\x1b[0;1m" << name << "\x1b[m";
                else
                    s << "unknown command";
                if (desc)
                    s << " -- " << desc;
            }
            else if (target.get_type() == tib::binding_type::macro)
            {
                char* macro = _rl_untranslate_macro_value((char*)target.get_text(), 0);
                if (macro)
                    s << "\"" << macro << "\"";
                else
                    s << "unknown macro";
                free(macro);
            }
            else
            {
                s << "key is not bound";
            }

            str<> tmp;
            ecma48_wrapper wrapper(s.c_str(), _rl_screenwidth - 2);
            while (wrapper.next(tmp))
                tib::term_out(tmp.c_str(), tmp.length());
        }
    }

    // Reset (not redraw!) so that transient prompt draws properly.
    rl_reset_line_state();

    return 0;
}
