// Copyright (c) 2012 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#if !defined(S_IFLNK)
static_assert((_S_IFMT & ~0xF000) == 0, "_S_IFMT has bits outside 0xF000");
static_assert(_S_IFMT == S_IFMT, "_S_IFMT is not equal to S_IFMT");
# define _S_IFLNK       0x0800
# define S_IFLNK        _S_IFLNK
# undef S_ISLNK
# define S_ISLNK(m)	    (((m)&S_IFLNK) == S_IFLNK)
#endif

#undef S_IRUSR
#undef S_IWUSR
#undef S_IXUSR
#define S_IRUSR         (S_IREAD)       /* read, owner */
#define S_IWUSR         (S_IWRITE)      /* write, owner */
#define S_IXUSR         (S_IEXEC)       /* execute, owner */

#undef S_IRGRP
#undef S_IWGRP
#undef S_IXGRP
#define S_IRGRP         (0)             /* read, group */
#define S_IWGRP         (0)             /* write, group */
#define S_IXGRP         (0)             /* execute, group */

#undef S_IROTH
#undef S_IWOTH
#undef S_IXOTH
#define S_IROTH         (0)             /* read, other */
#define S_IWOTH         (0)             /* write, other */
#define S_IXOTH         (0)             /* execute, other */

struct hooked_stat
{
    __int64 st_size;
    int st_mode;
    short st_uid;
    short st_gid;
    short st_nlink;                     /* Always 1 in MSVC */
};

void reset_display_readline(void);
void move_to_end_of_display(int cr);
void rl_end_prompt(int crlf);
void lock_against_suggestions(int lock);
void clear_suggestion_list_index(void);
int get_suggestion_list_selected_history_index();

// These are implemented in rl_commands.cpp.
extern const int c_clink_version;

// These are implemented in sticky_search.cpp.
extern void suppress_sticky_search_position(void);

// These are implemented in os.cpp.
extern double os_clock(void);

// These are implemented in matches_lookaside.cpp.
extern int lookup_match_type(const char* match);
extern unsigned char lookup_match_flags(const char* match);
extern const char* lookup_match_display(const char* match);
extern const char* lookup_match_description(const char* match);

// These are implemented in wcwidth_iter.cpp.
extern unsigned int clink_wcswidth(const char* str, size_t len);

// Use this in a function to prevent it from being COMDAT-folded with another
// identical function.  E.g. rl_undo_command() versus vi_undo().
extern void prevent_COMDAT_folding(const char*);
#ifndef PREVENT_COMDAT_FOLDING
#define PREVENT_COMDAT_FOLDING() prevent_COMDAT_folding(__FUNCTION__)
#endif

// Glue for complete.c
extern int _rl_rubout_char(int, int);
extern void rl_ding();

// Glue for histexpand.c
extern int get_history_base();
extern int get_history_length();
extern int get_history_offset();
extern void set_history_offset(int index);
extern const char* get_history_line(int index);
extern int search_history_for_expansion(const char* string, int anchored);
