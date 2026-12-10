// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "line_editor_tester.h"
#include "rl_integration.h"

#include <core/str.h>

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

//------------------------------------------------------------------------------
extern bool get_command_bindings(const char* command, bool friendly, str_base& desc, str_base& category, std::vector<str_moveable>& keys);

//------------------------------------------------------------------------------
typedef std::vector<std::string> key_list;

//------------------------------------------------------------------------------
// Returns the raw (not friendly) key names bound to command, sorted.
static key_list get_keys(const char* command)
{
    str<> desc;
    str<> category;
    std::vector<str_moveable> keys;
    REQUIRE(get_command_bindings(command, false/*friendly*/, desc, category, keys));

    key_list out;
    for (const auto& key : keys)
        out.emplace_back(key.c_str());
    std::sort(out.begin(), out.end());
    return out;
}

//------------------------------------------------------------------------------
// Returns the keys in after that are not in before.  This keeps the tests
// independent of whatever default bindings exist for a command.
static key_list added_keys(const key_list& before, const key_list& after)
{
    key_list out;
    std::set_difference(after.begin(), after.end(), before.begin(), before.end(), std::back_inserter(out));
    return out;
}

//------------------------------------------------------------------------------
TEST_CASE("Command bindings: commands and aliases")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    const key_list before = get_keys("clink-expand-history");
    const key_list before_word = get_keys("cua-backward-word");
    const key_list before_bigword = get_keys("cua-backward-bigword");

    MAKE_CLEANUP([](){
        clink_bind("\\eZ", nullptr, emacs_table);
        clink_bind("\\eY", nullptr, emacs_table);
        clink_bind("\\eX", nullptr, emacs_table);
        clink_bind("\\eW", nullptr, emacs_table);
    });
    clink_bind("\\eZ", "history-expand-line", emacs_table);     // Alias.
    clink_bind("\\eY", "clink-expand-history", emacs_table);
    clink_bind("\\eX", "clink-expand-line", emacs_table);       // Different command.
    clink_bind("\\eW", "cua-backward-bigword", emacs_table);

    // Aliases share a function, so each lists the other's keys.
    const key_list expected = { "\"\\M-Y\"", "\"\\M-Z\"" };
    REQUIRE(added_keys(before, get_keys("clink-expand-history")) == expected);
    REQUIRE(get_keys("history-expand-line") == get_keys("clink-expand-history"));

    // Command names are not case sensitive.
    REQUIRE(get_keys("CLINK-EXPAND-HISTORY") == get_keys("clink-expand-history"));

    // Distinct functions do not cross-list.
    REQUIRE(added_keys(before_word, get_keys("cua-backward-word")).empty());
    REQUIRE(added_keys(before_bigword, get_keys("cua-backward-bigword")) == key_list({ "\"\\M-W\"" }));
}

//------------------------------------------------------------------------------
TEST_CASE("Command bindings: macros")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    const key_list before = get_keys("\"\\e[99~\"");

    MAKE_CLEANUP([](){
        clink_bind_macro("\\eZ", nullptr, emacs_table);
        clink_bind_macro("\\eY", nullptr, emacs_table);
    });
    clink_bind_macro("\\eZ", "\\e[99~", emacs_table);
    clink_bind_macro("\\eY", "\\e[98~", emacs_table);

    // Different spellings of the same bytes match.
    const key_list expected = { "\"\\M-Z\"" };
    REQUIRE(added_keys(before, get_keys("\"\\e[99~\"")) == expected);
    REQUIRE(added_keys(before, get_keys("\"\\033[99~\"")) == expected);
    REQUIRE(added_keys(before, get_keys("\"\\x1b[99~\"")) == expected);

    // Different bytes do not match.
    REQUIRE(added_keys(before, get_keys("\"\\e[97~\"")).empty());

    // A macro filter does not match commands, and vice versa.
    REQUIRE(get_keys("\"clink-expand-history\"").empty());
}

//------------------------------------------------------------------------------
TEST_CASE("Command bindings: luafunc")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    MAKE_CLEANUP([](){ clink_bind_macro("\\eZ", nullptr, emacs_table); });
    clink_bind_macro("\\eZ", "luafunc:cmd_bindings_test", emacs_table);

    // luafunc: bindings are queried as quoted macro strings, and Lua function
    // names are case sensitive.
    REQUIRE(get_keys("\"luafunc:cmd_bindings_test\"") == key_list({ "\"\\M-Z\"" }));
    REQUIRE(get_keys("\"luafunc:CMD_BINDINGS_TEST\"").empty());
}

//------------------------------------------------------------------------------
TEST_CASE("Command bindings: embedded NUL")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    const key_list before = get_keys("clink-expand-line");

    MAKE_CLEANUP([](){
        clink_bind("\\C-@a", nullptr, emacs_table);
        clink_bind("\\C-@b", nullptr, emacs_table);
    });
    clink_bind("\\C-@a", "clink-expand-line", emacs_table);
    clink_bind("\\C-@b", "clink-expand-line", emacs_table);

    // Sequences that differ only after a NUL byte are distinct.
    const key_list expected = { "\"\\C-@a\"", "\"\\C-@b\"" };
    REQUIRE(added_keys(before, get_keys("clink-expand-line")) == expected);
}
