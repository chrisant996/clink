// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "fs_fixture.h"
#include "line_editor_tester.h"

#include <core/base.h>
#include <core/str.h>
#include <lib/clink_ctrlevent.h>
#include <lib/history_list.h>
#include <lib/rl_integration.h>
#include <lua/lua_match_generator.h>
#include <lua/lua_state.h>

#include <signal.h>

extern bool is_select_complete_active();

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

    SECTION("Signal")
    {
        std::unique_ptr<history_list> owned_history;
        if (!history_list::get())
            owned_history = std::make_unique<history_list>();

        REQUIRE(tester.get_editor()->update());
        auto tab_table = std::make_shared<tib::key_table>();
        REQUIRE(tab_table->add("\t", tib::binding_target_func("clink-select-complete")));
        auto tab_handle = g_tib->add_bindings(tab_table, tib::binding_policy::overlay);
        REQUIRE(tab_handle);
        MAKE_CLEANUP([&]() { tab_handle.remove(); });

        tester.feed_input("ab" DO_COMPLETE);
        REQUIRE(is_select_complete_active());
        clink_set_signaled(SIGINT);
        REQUIRE(!tester.get_editor()->update());
        REQUIRE(!is_select_complete_active());
        REQUIRE(!clink_is_signaled());
    }
}
