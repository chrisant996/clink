// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include <core/base.h>
#include <terminal/key_sequence_parser.h>

#include <string>
#include <vector>

//------------------------------------------------------------------------------
// Splits input into key sequences the same way console.readinput() does:  a
// key sequence ends when it is complete, when the next byte cannot continue
// it (that byte starts the next key sequence), or when input runs out.
static std::vector<std::string> split(const char* input, size_t len=size_t(-1))
{
    if (len == size_t(-1))
        len = strlen(input);

    std::vector<std::string> keys;
    key_sequence_parser parser;
    size_t i = 0;
    while (i < len)
    {
        std::string key;
        while (i < len)
        {
            const auto result = parser.next(uint8(input[i]));
            if (result == key_sequence_parser::result::invalid)
                break;
            key.push_back(input[i++]);
            if (result == key_sequence_parser::result::done)
                break;
        }
        REQUIRE(!key.empty());
        keys.push_back(std::move(key));
        parser.reset();
    }
    return keys;
}

//------------------------------------------------------------------------------
static bool equals(const std::vector<std::string>& keys, std::initializer_list<const char*> expected)
{
    if (keys.size() != expected.size())
        return false;
    size_t i = 0;
    for (const char* e : expected)
    {
        if (keys[i++] != e)
            return false;
    }
    return true;
}

//------------------------------------------------------------------------------
TEST_CASE("key_sequence_parser : characters")
{
    REQUIRE(equals(split("ab"), { "a", "b" }));
    REQUIRE(equals(split("\x01\t\r\x7f"), { "\x01", "\t", "\r", "\x7f" }));
    REQUIRE(equals(split("\xc3\xa9x"), { "\xc3\xa9", "x" }));
    REQUIRE(equals(split("\xe2\x82\xac\xf0\x9f\x98\x80"), { "\xe2\x82\xac", "\xf0\x9f\x98\x80" }));

    // A NUL byte is Ctrl+@.
    const auto keys = split("\0a", 2);
    REQUIRE(keys.size() == 2);
    REQUIRE(keys[0] == std::string("\0", 1));
    REQUIRE(keys[1] == "a");
}

//------------------------------------------------------------------------------
TEST_CASE("key_sequence_parser : invalid utf8")
{
    // A broken codepoint ends before the byte that can't continue it.
    REQUIRE(equals(split("\xc3x"), { "\xc3", "x" }));
    REQUIRE(equals(split("\xe2\x82x"), { "\xe2\x82", "x" }));

    // A stray trail byte or invalid lead byte is a key by itself.
    REQUIRE(equals(split("\x80x"), { "\x80", "x" }));
    REQUIRE(equals(split("\xffx"), { "\xff", "x" }));

    // Input that runs out mid-codepoint is the whole key.
    REQUIRE(equals(split("\xe2\x82"), { "\xe2\x82" }));
}

//------------------------------------------------------------------------------
TEST_CASE("key_sequence_parser : csi and ss3")
{
    REQUIRE(equals(split("\x1b[Ax"), { "\x1b[A", "x" }));
    REQUIRE(equals(split("\x1b[1;5Ax"), { "\x1b[1;5A", "x" }));
    REQUIRE(equals(split("\x1b[3~\x1b[5;2~"), { "\x1b[3~", "\x1b[5;2~" }));
    REQUIRE(equals(split("\x1b[27;27~"), { "\x1b[27;27~" }));
    REQUIRE(equals(split("\x1b[27;5;188~"), { "\x1b[27;5;188~" }));
    REQUIRE(equals(split("\x1b[Z"), { "\x1b[Z" }));
    REQUIRE(equals(split("\x1bOPx"), { "\x1bOP", "x" }));

    // SGR mouse input.
    REQUIRE(equals(split("\x1b[<0;12;34Mx"), { "\x1b[<0;12;34M", "x" }));
    REQUIRE(equals(split("\x1b[<0;12;34m\x1b[<64;1;2M"), { "\x1b[<0;12;34m", "\x1b[<64;1;2M" }));

    // An intermediate byte, then the final byte.
    REQUIRE(equals(split("\x1b[1$px"), { "\x1b[1$p", "x" }));

    // A parameter byte cannot follow an intermediate byte.
    REQUIRE(equals(split("\x1b[$12;34A"), { "\x1b[$", "1", "2", ";", "3", "4", "A" }));

    // A byte that can't continue a sequence starts the next key.
    REQUIRE(equals(split("\x1b[1\x01"), { "\x1b[1", "\x01" }));
    REQUIRE(equals(split("\x1bO\x01"), { "\x1bO", "\x01" }));
}

//------------------------------------------------------------------------------
TEST_CASE("key_sequence_parser : alt")
{
    // Alt+character.
    REQUIRE(equals(split("\x1b" "ab"), { "\x1b" "a", "b" }));
    REQUIRE(equals(split("\x1b\x08\x1b\x7f"), { "\x1b\x08", "\x1b\x7f" }));
    REQUIRE(equals(split("\x1b\xc3\xa9x"), { "\x1b\xc3\xa9", "x" }));

    // Alt+key with a CSI or SS3 sequence, e.g. Alt+F4.
    REQUIRE(equals(split("\x1b\x1bOSx"), { "\x1b\x1bOS", "x" }));
    REQUIRE(equals(split("\x1b\x1b[15~x"), { "\x1b\x1b[15~", "x" }));

    // ESC by itself, or ESC ESC, when input runs out.
    REQUIRE(equals(split("\x1b"), { "\x1b" }));
    REQUIRE(equals(split("\x1b\x1b"), { "\x1b\x1b" }));

    // ESC ESC followed by something other than CSI or SS3.
    REQUIRE(equals(split("\x1b\x1bx"), { "\x1b\x1b", "x" }));

    // ESC followed by a stray trail byte.
    REQUIRE(equals(split("\x1b\x80"), { "\x1b", "\x80" }));
}
