#pragma once

#include "matches.h"

enum indicator_no
{
    C_LEFT,
    C_RIGHT,
    C_END,
    C_RESET,
    C_NORM,
    C_FILE,
    C_DIR,
    C_LINK,
    C_PREFIX,           // Repurposes "so" aka C_SOCK, as in Readline.
    C_MISSING,
    C_ORPHAN,
    C_EXEC,
    C_CLR_TO_EOL,

    C_NUM_LS_INDICATORS,
    C_DUMMY_CONTINUE_SEQUENCE = C_NUM_LS_INDICATORS - 1,

    C_READONLY,
    C_HIDDEN,

    C_NUM_ALL_INDICATORS,
};

static_assert(C_READONLY == C_NUM_LS_INDICATORS);

#if defined(__MINGW32__) || defined(__MINGW64__)
#define enum_indicator_no int32
#else
#define enum_indicator_no enum indicator_no
#endif

void parse_match_colors();
bool using_match_colors();
bool get_match_color(const char* filename, match_type type, str_base& out);
const char* get_indicator_color(enum_indicator_no colored_filetype);
const char* get_completion_prefix_color();
bool is_colored(enum_indicator_no colored_filetype);
void make_color(const char* seq, str_base& out);
void _rl_print_pager_color();
