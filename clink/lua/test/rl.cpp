// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "line_editor_tester.h"

#include <lua/lua_script_loader.h>
#include <lua/lua_state.h>
#include <lua/prompt.h>
#include <lib/display_readline.h>
#include <lib/rl_integration.h>

extern "C" {
#include <lua.h>
}

//------------------------------------------------------------------------------
TEST_CASE("Lua rl.getpromptinfo")
{
    lua_state lua;

    // This provides an active terminal.
    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    reset_display_readline();

    class cursor_terminal_out : public test_terminal_out
    {
    public:
        bool get_cursor_pos(int16& x, int16& y) const override { x = 0; y = 17; return true; }
    } out;
    test_terminal_out::set_cursor_source(&out);

    MAKE_CLEANUP([](){
        reset_display_readline();
        g_prompt_prefix.clear();
        g_prompt.clear();
        g_rprompt.clear();
        test_terminal_out::set_cursor_source(nullptr);
    });

    // The cursor is always at row 17 (0-based) in this test.

    SECTION("Not displayed")
    {
        // Strings left over from an earlier prompt don't matter.
        g_prompt_prefix = "one\ntwo\n";
        g_prompt = ">";
        g_rprompt = "right";
        REQUIRE(!g_tib->is_displayed());

        const char* script = "\
            clink.onbeginedit(function () \
                local info = rl.getpromptinfo() \
                assert(info.promptprefix == '') \
                assert(info.promptprefixlinecount == 0) \
                assert(info.prompt == '') \
                assert(info.rprompt == nil) \
                assert(info.promptline == 18) \
                assert(info.inputline == 18) \
                assert(info.inputlinecount == 1) \
            end) \
        ";
        REQUIRE_LUA_DO_STRING(lua, script);
        REQUIRE(lua.send_event("onbeginedit"));
    }

    SECTION("Prompt ended")
    {
        MAKE_CLEANUP([](){
            clink_set_border(nullptr);
            init_display_readline();
        });

        tib::border_definition border;
        border.top = "=";
        border.bottom = "-";

        tester.feed_input("abc");

        for (const bool use_border : { false, true })
        {
            clink_set_border(use_border ? &border : nullptr);
            init_display_readline();
            reset_display_readline();
            tester.get_editor()->set_prompt("one\ntwo\n>", "right", false/*redisplay*/);
            force_redisplay_readline();
            display_readline();
            REQUIRE(g_tib->is_displayed());
            end_prompt(-1);

            // These are 1 greater than the actual lines, because the cursor
            // has moved past the end of the input area.
            str<> script;
            const int32 input_line = use_border ? 17 : 18;
            script.format("local info = rl.getpromptinfo() \
                assert(info.promptprefix:find('one\\ntwo\\n', 1, true)) \
                assert(info.promptprefixlinecount == 2) \
                assert(info.prompt:find('>', 1, true)) \
                assert(info.rprompt:find('right', 1, true)) \
                assert(info.promptline == %d) \
                assert(info.inputline == %d) \
                assert(info.inputlinecount == %d)",
                input_line - use_border - 2, input_line, 1 + use_border);
            REQUIRE_LUA_DO_STRING(lua, script.c_str());
        }
    }

    SECTION("Prompt filtering")
    {
        lua_load_script(lua, app, prompt);

        const char* script = "\
            local pf = clink.promptfilter(1) \
            local function query() _ok, _info = pcall(rl.getpromptinfo) _calls = (_calls or 0) + 1 end \
            function pf:filter() query() end \
            function pf:transientfilter() query() return '>' end \
        ";
        REQUIRE_LUA_DO_STRING(lua, script);

        prompt_filter filter(lua);
        str<> prompt;
        str<> rprompt;

        tester.feed_input("abc");
        tester.get_editor()->set_prompt("one\ntwo\n>", nullptr, false/*redisplay*/);
        force_redisplay_readline();
        display_readline();
        REQUIRE(g_tib->is_displayed());

        // It's an error during normal filtering.
        filter.filter("$ ", "", prompt, rprompt);
        REQUIRE_LUA_DO_STRING(lua, "assert(_calls == 1 and not _ok)");

        // Transient filtering reports the prompt that's about to be replaced.
        filter.filter("$ ", "", prompt, rprompt, true/*transient*/);
        REQUIRE_LUA_DO_STRING(lua, "assert(_calls == 2 and _ok and _info.promptprefixlinecount == 2)");
    }
}
