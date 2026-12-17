// Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include <core\base.h>
#include <core\os.h>
#include <match_colors.h>

extern "C" int _rl_colored_stats;
extern "C" int _rl_colored_completion_prefix;
extern "C" void (*rl_fwrite_function)(FILE*, const char*, int);

//------------------------------------------------------------------------------
static str_moveable s_captured_output;
static void capture_fwrite(FILE*, const char* data, int len)
{
    s_captured_output.concat(data, len);
}

//------------------------------------------------------------------------------
static bool test_color(const str_base& s, const char* test)
{
    const char* color = s.c_str();
    if (!color)
        return false;

    if (*(color++) != '\x1b')
        return false;
    if (*(color++) != '[')
        return false;

    const size_t len = strlen(test);
    if (strncmp(color, test, len) != 0)
        return false;
    color += len;

    if (strcmp(color, "m") != 0)
        return false;

    return true;
}

//------------------------------------------------------------------------------
TEST_CASE("Match colors")
{
    str<> s;

    os::set_env("CLINK_MATCH_COLORS", "fi=1;34:di=93:ro=32:ro ex=1;32:ex=1:hi=1;31:aa*zz=41:*qq=42:z*.md=43");

    parse_match_colors();

    SECTION("basic")
    {
        s.clear();
        REQUIRE(!get_match_color("foo", match_type::none, s));

        s.clear();
        REQUIRE(get_match_color("foo", match_type::file, s));
        REQUIRE(test_color(s, "1;34"));
    }

    SECTION("directory")
    {
        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir, s));
        REQUIRE(test_color(s, "93"));

        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir|match_type::readonly, s));
        REQUIRE(test_color(s, "93"));

        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir|match_type::hidden, s));
        REQUIRE(test_color(s, "1;31"));
    }

    SECTION("executable")
    {
        s.clear();
        REQUIRE(get_match_color("foo.exe", match_type::file, s));
        REQUIRE(test_color(s, "1"));

        s.clear();
        REQUIRE(get_match_color("foo.exe", match_type::file|match_type::readonly, s));
        REQUIRE(test_color(s, "1;32"));

        s.clear();
        REQUIRE(get_match_color("foo.exe", match_type::file|match_type::hidden, s));
        REQUIRE(test_color(s, "1;31"));
    }

    SECTION("pattern")
    {
        s.clear();
        REQUIRE(get_match_color("a a   z z", match_type::file, s));
        REQUIRE(test_color(s, "1;34"));

        s.clear();
        REQUIRE(get_match_color("aa   zz", match_type::file, s));
        REQUIRE(test_color(s, "41"));

        s.clear();
        REQUIRE(get_match_color("qqaaa", match_type::file, s));
        REQUIRE(test_color(s, "1;34"));

        s.clear();
        REQUIRE(get_match_color("aaaqq", match_type::file, s));
        REQUIRE(test_color(s, "42"));

        s.clear();
        REQUIRE(get_match_color("aaaz.md", match_type::file, s));
        REQUIRE(test_color(s, "1;34"));

        s.clear();
        REQUIRE(get_match_color("zaaa.md", match_type::file, s));
        REQUIRE(test_color(s, "43"));
    }
}

//------------------------------------------------------------------------------
TEST_CASE("Match colors : carets")
{
    str<> s;

    rollback<int> rb_stats(_rl_colored_stats, 1);
    rollback<int> rb_prefix(_rl_colored_completion_prefix, 1);
    os::set_env("CLINK_MATCH_COLORS", "fi=1;34:b[^a]*=44:c[!a]*=45:*^1*=46:q*=^[1");
    parse_match_colors();

    SECTION("negated bracket in pattern")
    {
        s.clear();
        REQUIRE(get_match_color("bx", match_type::file, s));
        REQUIRE(test_color(s, "44"));

        s.clear();
        REQUIRE(get_match_color("ba", match_type::file, s));
        REQUIRE(test_color(s, "1;34"));

        s.clear();
        REQUIRE(get_match_color("cx", match_type::file, s));
        REQUIRE(test_color(s, "45"));

        s.clear();
        REQUIRE(get_match_color("ca", match_type::file, s));
        REQUIRE(test_color(s, "1;34"));
    }

    SECTION("literal caret in pattern")
    {
        REQUIRE(_rl_colored_stats);
        REQUIRE(_rl_colored_completion_prefix);

        s.clear();
        REQUIRE(get_match_color("x^1y", match_type::file, s));
        REQUIRE(test_color(s, "46"));
    }

    SECTION("caret escape in value")
    {
        s.clear();
        REQUIRE(get_match_color("qq", match_type::file, s));
        REQUIRE(test_color(s, "\x1b" "1"));
    }

    os::set_env("CLINK_MATCH_COLORS", nullptr);
    parse_match_colors();
}

//------------------------------------------------------------------------------
TEST_CASE("Match colors : LS_COLORS")
{
    str<> s;

    rollback<int> rb_stats(_rl_colored_stats, 1);
    rollback<int> rb_prefix(_rl_colored_completion_prefix, 1);
    rollback<decltype(rl_fwrite_function)> rb_fwrite(rl_fwrite_function, capture_fwrite);
    s_captured_output.clear();
    os::set_env("CLINK_MATCH_COLORS", nullptr);

    SECTION("defaults")
    {
        os::set_env("LS_COLORS", nullptr);
        parse_match_colors();

        s.clear();
        REQUIRE(!get_match_color("foo", match_type::file, s));

        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir, s));
        REQUIRE(test_color(s, "01;33"));

        s.clear();
        REQUIRE(get_match_color("foo.exe", match_type::file, s));
        REQUIRE(test_color(s, "01;32"));

        REQUIRE(strcmp(get_completion_prefix_color(), "01;35") == 0);
    }

    SECTION("indicators")
    {
        os::set_env("LS_COLORS", "di=93:fi=97:ex=92");
        parse_match_colors();

        s.clear();
        REQUIRE(get_match_color("foo", match_type::file, s));
        REQUIRE(test_color(s, "97"));

        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir, s));
        REQUIRE(test_color(s, "93"));

        s.clear();
        REQUIRE(get_match_color("foo.exe", match_type::file, s));
        REQUIRE(test_color(s, "92"));
    }

    SECTION("extensions")
    {
        os::set_env("LS_COLORS", "fi=97:*.md=4:*.MD=5:*.txt=6");
        parse_match_colors();

        s.clear();
        REQUIRE(get_match_color("foo.md", match_type::file, s));
        REQUIRE(test_color(s, "5"));

        s.clear();
        REQUIRE(get_match_color("foo.Txt", match_type::file, s));
        REQUIRE(test_color(s, "6"));

        s.clear();
        REQUIRE(get_match_color("foo.doc", match_type::file, s));
        REQUIRE(test_color(s, "97"));

        s.clear();
        REQUIRE(get_match_color("foo.md", match_type::dir, s));
        REQUIRE(test_color(s, "01;33"));
    }

    SECTION("escapes")
    {
        os::set_env("LS_COLORS", "fi=\\e[1:di=^[2:ex=\\101\\x42\\:");
        parse_match_colors();

        s.clear();
        REQUIRE(get_match_color("foo", match_type::file, s));
        REQUIRE(test_color(s, "\x1b[1"));

        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir, s));
        REQUIRE(test_color(s, "\x1b" "2"));

        s.clear();
        REQUIRE(get_match_color("foo.exe", match_type::file, s));
        REQUIRE(test_color(s, "AB:"));
    }

    SECTION("literal quotes and empty entries")
    {
        os::set_env("LS_COLORS", "::fi=97::*\"q=\"4\"::");
        parse_match_colors();

        REQUIRE(_rl_colored_stats);

        s.clear();
        REQUIRE(get_match_color("x\"q", match_type::file, s));
        REQUIRE(test_color(s, "\"4\""));

        s.clear();
        REQUIRE(get_match_color("xq", match_type::file, s));
        REQUIRE(test_color(s, "97"));
    }

    SECTION("ignored indicators")
    {
        os::set_env("LS_COLORS", "pi=33:bd=40;33:su=37;41:di=93");
        parse_match_colors();

        REQUIRE(_rl_colored_stats);

        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir, s));
        REQUIRE(test_color(s, "93"));

        s.clear();
        REQUIRE(!get_match_color("foo.su", match_type::file, s));
    }

    SECTION("unrecognized prefix")
    {
        os::set_env("LS_COLORS", "zz=1:di=93");
        parse_match_colors();

        REQUIRE(s_captured_output.equals("clink parse colors: LS_COLORS: unrecognized prefix: zz\n"));
        REQUIRE(_rl_colored_stats);

        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir, s));
        REQUIRE(test_color(s, "93"));
    }

    SECTION("syntax error")
    {
        os::set_env("LS_COLORS", "di=93:*.md");
        parse_match_colors();

        REQUIRE(s_captured_output.equals(
            "clink parse colors: LS_COLORS: missing = sign: *.md\n"
            "clink parse colors: unparsable value for LS_COLORS environment variable\n"));
        REQUIRE(!_rl_colored_stats);
        REQUIRE(!_rl_colored_completion_prefix);

        s.clear();
        REQUIRE(!get_match_color("foo", match_type::dir, s));
    }

    SECTION("common prefix")
    {
        os::set_env("LS_COLORS", "so=90");
        parse_match_colors();
        REQUIRE(strcmp(get_completion_prefix_color(), "90") == 0);

        os::set_env("LS_COLORS", "so=90:*readline-colored-completion-prefix=91");
        parse_match_colors();
        REQUIRE(strcmp(get_completion_prefix_color(), "91") == 0);

        os::set_env("LS_COLORS", "*readline-colored-completion-prefix=91:so=90");
        parse_match_colors();
        REQUIRE(strcmp(get_completion_prefix_color(), "91") == 0);
    }

    SECTION("CLINK_MATCH_COLORS takes precedence")
    {
        os::set_env("LS_COLORS", "di=93:*.md=4");
        os::set_env("CLINK_MATCH_COLORS", "fi=1");
        parse_match_colors();

        s.clear();
        REQUIRE(get_match_color("foo", match_type::dir, s));
        REQUIRE(test_color(s, "01;33"));

        s.clear();
        REQUIRE(get_match_color("foo.md", match_type::file, s));
        REQUIRE(test_color(s, "1"));
    }

    os::set_env("LS_COLORS", nullptr);
    os::set_env("CLINK_MATCH_COLORS", nullptr);
    parse_match_colors();
}
