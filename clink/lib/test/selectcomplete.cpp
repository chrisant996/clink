// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "fs_fixture.h"
#include "line_editor_tester.h"

#include <core/base.h>
#include <core/str.h>
#include <lua/lua_match_generator.h>
#include <lua/lua_state.h>

//------------------------------------------------------------------------------
static const char script[] =
"local g = clink.generator(10)\n"
"function g:generate(line_state, match_builder)\n"
"    if line_state:getwordcount() == 1 then\n"
"        match_builder:addmatches({ 'abc', 'abd', 'abe', 'xyz' }, 'word')\n"
"        return true\n"
"    end\n"
"end\n"
;

//------------------------------------------------------------------------------
TEST_CASE("Select complete")
{
    TEST_SCOPED(fs_fixture, fs);
    fs.make_current();

    lua_state lua;
    lua_match_generator lua_generator(lua);
    lua.do_string(script, int32(strlen(script)));

    line_editor_tester tester;
    tester.get_editor()->set_generator(lua_generator);
    tester.set_tab_binding("clink-select-complete");

    SECTION("Single match")
    {
        tester.set_input("x" DO_COMPLETE);
        tester.set_expected_output("xyz ");
        tester.run();
    }

    SECTION("No matches")
    {
        tester.set_input("kjahsdf" DO_COMPLETE);
        tester.set_expected_output("kjahsdf");
        tester.run();
    }

    SECTION("No matches after previous completion")
    {
        tester.set_input("x" DO_COMPLETE "kjahsdf" DO_COMPLETE);
        tester.set_expected_output("xyz kjahsdf");
        tester.run();
    }

    SECTION("Accept first")
    {
        tester.set_input("ab" DO_COMPLETE "\r");
        tester.set_expected_output("abc ");
        tester.run();
    }

    SECTION("Down arrow")
    {
        tester.set_input("ab" DO_COMPLETE "\x1b[B\x1b[B\r");
        tester.set_expected_output("abe ");
        tester.run();
    }

    SECTION("Cancel with Ctrl-G")
    {
        tester.set_input("ab" DO_COMPLETE "\x1b[B\x07");
        tester.set_expected_output("ab");
        tester.run();
    }

    SECTION("Cancel with Esc")
    {
        const char* esc = get_bindable_esc();
        REQUIRE(esc);
        str<> input;
        input << "ab" DO_COMPLETE "\x1b[B" << esc;
        tester.set_input(input.c_str());
        tester.set_expected_output("ab");
        tester.run();
    }
}
