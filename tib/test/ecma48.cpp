// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "maybe_windows.h"
#include "test.h"
#include "test_util.h"
#include "tib.h"
#include "tib_ecma48.h"
#include "tib_display.h"

//------------------------------------------------------------------------------
TEST_CASE("ECMA48 skipper")
{
    using tib::ecma48_kind;

    struct testcase
    {
        const char* str;
        uint32_t len;
        ecma48_kind kind;
    };

    // NOTE:  Hex escapes are split from following hex digits by string
    // concatenation, e.g. "\xc2\x9b" "31m".
    static const testcase c_testcases[] =
    {
        { "abc",                                0,  ecma48_kind::none },
        { "",                                   0,  ecma48_kind::none },
        { "\x1b[m",                             3,  ecma48_kind::sgr },
        { "\x1b[1;31mX",                        7,  ecma48_kind::sgr },
        { "\x1b[?25h",                          6,  ecma48_kind::other },
        { "\x1b[?1m",                           5,  ecma48_kind::other },   // Private parameters are not SGR.
        { "\x1b[1 q",                           5,  ecma48_kind::other },   // Intermediate byte.
        { "\x1b[1\x07",                         3,  ecma48_kind::other },   // Invalid byte ends the sequence before it.
        { "\x1b]0;title\x07rest",               10, ecma48_kind::other },   // OSC terminated by BEL.
        { "\x1b]8;;http://x\x1b\\rest",         15, ecma48_kind::osc8 },    // OSC terminated by ESC backslash.
        { "\x1b]0;a\x1b[m",                     5,  ecma48_kind::other },   // ESC not starting ST ends the string.
        { "\x1b]0;unterminated",                16, ecma48_kind::other },   // Unterminated string goes to the end.
        { "\x1bP" "abc\x07",                    6,  ecma48_kind::other },   // DCS.
        { "\x1bX" "a\x07" "b\x1b\\",            7,  ecma48_kind::other },   // SOS is not terminated by BEL.
        { "\xc2\x9b" "31m",                     5,  ecma48_kind::sgr },     // C1 CSI.
        { "\xc2\x9d" "0;t" "\xc2\x9c" "z",      7,  ecma48_kind::other },   // C1 OSC and C1 ST.
        { "\x1b(B",                             3,  ecma48_kind::other },   // nF sequence.
        { "\x1b=",                              2,  ecma48_kind::other },   // Fp sequence.
        { "\x1b\\",                             2,  ecma48_kind::other },   // Lone ST.
        { "\x1b",                               1,  ecma48_kind::other },   // Lone ESC.
    };

    for (const auto& t : c_testcases)
    {
        tib::ecma48_kind kind = tib::ecma48_kind::sgr;
        const uint32_t len = tib::skip_ecma48(t.str, t.str + strlen(t.str), &kind);
        if (len != t.len || kind != t.kind)
        {
            printf("str: \"%s\"\n", t.str);
            printf("len: expected %u, actual %u\n", t.len, len);
            printf("kind: expected %u, actual %u\n", uint32_t(t.kind), uint32_t(kind));
        }
        REQUIRE(len == t.len);
        REQUIRE(kind == t.kind);
    }
}

TEST_CASE("ECMA48 cell count")
{
    REQUIRE(tib::cell_count("") == 0);
    REQUIRE(tib::cell_count("abc") == 3);
    REQUIRE(tib::cell_count("\x1b[1;31m" "abc\x1b[m") == 3);
    REQUIRE(tib::cell_count("a\x1b]8;;http://x\x07link\x1b]8;;\x07" "b") == 6);
    REQUIRE(tib::cell_count("\x1b[31m\xe4\xb8\xad") == 2);
    REQUIRE(tib::cell_count("a\tb") == 2);
    REQUIRE(tib::cell_count("\xc2\x9b" "31mab") == 2);
    REQUIRE(tib::cell_count("abc\x1b[m", 3) == 3);
}

TEST_CASE("ECMA48 border widths")
{
    tib::border_definition b;
    b.left = "\x1b[31m|\x1b[m";
    b.right = "\x1b[31m||\x1b[m";
    b.top = "\x1b[1m-";
    tib::owned_border_definition owned(b);
    REQUIRE(owned.get_left_width() == 1);
    REQUIRE(owned.get_right_width() == 2);
    REQUIRE(owned.get_top_width() == 1);
    REQUIRE(owned.get_bottom_width() == 0);

    // Validation compares measured widths.
    b.left_2 = "\x1b[32m:\x1b[m";
    owned = b;
    REQUIRE(owned.is_valid());
    b.left_2 = "::";
    owned = b;
    REQUIRE(!owned.is_valid());
}
