// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "fs_fixture.h"
#include "line_editor_tester.h"

#include <core/os.h>
#include <core/settings.h>
#include <lua/lua_match_generator.h>
#include <lua/lua_script_loader.h>
#include <lua/lua_state.h>
#include <lib/cmd_tokenisers.h>
#include <lib/display_matches.h>
#include <lib/host_callbacks.h>

extern "C" {
#include <lua.h>
}

#include <fcntl.h>
#include <io.h>
#include <functional>

#define CTRL_A "\x01"           // beginning-of-line
#define CTRL_B "\x02"           // backward-char
#define CTRL_E "\x05"           // end-of-line
#define CTRL_F "\x06"           // forward-char
#define META_B "\033b"          // backward-word
#define META_F "\033f"          // forward-word

//------------------------------------------------------------------------------
namespace {

class test_host : public host_callbacks
{
public:
                    test_host(lua_state& lua, lua_match_generator& generator) : m_lua(lua), m_generator(generator) {}

    void            filter_prompt() { assert(false); }
    void            filter_transient_prompt(bool final) {}
    bool            can_suggest(const line_state& line) { return false; }
    bool            suggest(const line_states& lines, matches* matches, int32 generation_id) { assert(false); return false; }
    bool            filter_matches(char** matches) { return m_generator.filter_matches(matches, rl_completion_type, rl_filename_completion_desired); }
    bool            call_lua_rl_global_function(const char* func_name, const line_state* line) { return m_lua.call_lua_rl_global_function(func_name, line); }
    const char**    copy_dir_history(int32* total) { assert(false); return nullptr; }
    void            send_event(const char* event_name) {}
    void            send_oncommand_event(line_state& line, const char* command, bool quoted, recognition recog, const char* file) {}
    void            send_oninputlinechanged_event(const char* line) {}
    bool            has_event_handler(const char* event_name) { return false; }
    bool            get_command_word(line_state& line, str_base& command_word, bool& quoted, recognition& recog, str_base& file) { return false; }

private:
    lua_state&      m_lua;
    lua_match_generator& m_generator;
};

}

//------------------------------------------------------------------------------
TEST_CASE("Lua events")
{
    fs_fixture fs;

    lua_state lua;
    lua_match_generator lua_generator(lua);
    test_host test_host(lua, lua_generator);

    lua_load_script(lua, app, exec);

    cmd_command_tokeniser command_tokeniser;
    cmd_word_tokeniser word_tokeniser;

    line_editor::desc desc(&test_host);
    desc.command_tokeniser = &command_tokeniser;
    desc.word_tokeniser = &word_tokeniser;
    line_editor_tester tester(desc, nullptr, nullptr);
    tester.get_editor()->set_generator(lua_generator);

    SECTION("onfiltermatches")
    {
        const char* script = "\
            local function onfilter(matches)\
                for i = #matches, 1, -1 do\
                    if matches[i].match == 'bbb' then\
                        table.remove(matches, i)\
                    end\
                end\
                return matches\
            end\
            local function init()\
                clink.onfiltermatches(onfilter)\
                return {}\
            end\
            clink.argmatcher('xyz'):addarg({\
                'aaa',\
                'bbb',\
                'ccc',\
                init,\
            })\
        ";

        REQUIRE_LUA_DO_STRING(lua, script);

        tester.set_input("xyz a" DO_COMPLETE);
        tester.set_expected_output("xyz aaa ");
        tester.run();

        tester.set_input("xyz b" DO_COMPLETE);
        tester.set_expected_output("xyz b");
        tester.run();

        tester.set_input("xyz c" DO_COMPLETE);
        tester.set_expected_output("xyz ccc ");
        tester.run();
    }

    // TODO: ondisplaymatches
}

//------------------------------------------------------------------------------
// Failures are deliberately reported to stdout.  Capturing it keeps expected
// errors from looking like problems in the test output, and lets the tests
// verify what's reported.  Don't use REQUIRE while capturing, otherwise a
// failure message can get captured.
class capture_stdout
{
public:
    capture_stdout(str_base& out) : m_out(out)
    {
        m_out.clear();
        fflush(stdout);
        if (_pipe(m_pipe, 65536, _O_BINARY|_O_NOINHERIT) == 0)
        {
            m_saved = _dup(_fileno(stdout));
            _dup2(m_pipe[1], _fileno(stdout));
            _close(m_pipe[1]);
        }
    }

    ~capture_stdout()
    {
        if (m_saved < 0)
            return;
        fflush(stdout);
        // This closes the last write handle, so that _read() reaches the end.
        _dup2(m_saved, _fileno(stdout));
        _close(m_saved);
        char buffer[1024];
        int32 len;
        while ((len = _read(m_pipe[0], buffer, sizeof(buffer))) > 0)
            m_out.concat(buffer, len);
        _close(m_pipe[0]);
    }

private:
    str_base&       m_out;
    int             m_pipe[2] = { -1, -1 };
    int             m_saved = -1;
};

//------------------------------------------------------------------------------
TEST_CASE("Lua errors don't leak on the stack")
{
    lua_state lua;
    lua_State* state = lua.get_state();
    const int32 top = lua_gettop(state);
    str<> output;

    SECTION("pcall")
    {
        const char* script = "\
            function test_error() error('test message') end \
            function test_nonstring_error() error({}) end \
            function test_success() return 1, 2 end \
        ";
        REQUIRE_LUA_DO_STRING(lua, script);

        // The normal _error_handler prints the message and returns nothing.
        // Replace it, to be able to test both ways.
        for (int32 i = 0; i < 4; ++i)
        {
            const bool silent = !!(i & 1);
            const bool has_message = !!(i & 2);
            REQUIRE_LUA_DO_STRING(lua, has_message ?
                "_error_handler = function (message) return message end" :
                "_error_handler = function () end");

            auto call = [&](const char* name, int32 nargs, int32 nresults, str_base* error)
            {
                REQUIRE(lua_state::push_named_function(state, name));
                for (int32 arg = 0; arg < nargs; ++arg)
                    lua_pushinteger(state, arg);
                capture_stdout capture(output);
                return silent ? lua.pcall_silent(nargs, nresults, error) : lua.pcall(nargs, nresults, error);
            };

            // On error nothing is left, no matter how many results were
            // expected.
            for (int32 nresults = 0; nresults <= 3; ++nresults)
            {
                str<> error("stale");
                REQUIRE(call("test_error", 2, nresults, &error) != LUA_OK);
                REQUIRE(!!strstr(error.c_str(), "test message") == has_message);
                REQUIRE(error.empty() == !has_message);
                REQUIRE(output.empty());
                REQUIRE(lua_gettop(state) == top);

                REQUIRE(call("test_error", 2, nresults, nullptr) != LUA_OK);
                REQUIRE(output.empty() == (silent || !has_message));
                REQUIRE(!!strstr(output.c_str(), "test message") == (has_message && !silent));
                REQUIRE(lua_gettop(state) == top);

                error = "stale";
                REQUIRE(call("test_nonstring_error", 0, nresults, &error) != LUA_OK);
                REQUIRE(error.empty());
                REQUIRE(lua_gettop(state) == top);
            }

            // On success the results are left.
            REQUIRE(call("test_success", 1, 2, nullptr) == LUA_OK);
            REQUIRE(output.empty());
            REQUIRE(lua_gettop(state) == top + 2);
            REQUIRE(lua_tointeger(state, -2) == 1);
            REQUIRE(lua_tointeger(state, -1) == 2);
            lua_pop(state, 2);
        }
    }

    SECTION("Events")
    {
        const char* script = "\
            _error_handler = function (message) return message end \
            _fail = true \
            _calls = 0 \
            local function handler(result) \
                return function() \
                    _calls = _calls + 1 \
                    if _fail then error('test message') end \
                    return result \
                end \
            end \
            clink.onbeginedit(handler(false)) \
            clink.onendedit(handler()) \
            clink.onprovideline(handler('provided')) \
            clink.onfilterinput(handler('filtered')) \
            clink.onhistory(handler('override')) \
        ";
        REQUIRE_LUA_DO_STRING(lua, script);

        auto send = [&](const std::function<bool()>& func)
        {
            capture_stdout capture(output);
            return func();
        };

        for (const bool fail : {true, false})
        {
            lua_pushboolean(state, fail);
            lua_setglobal(state, "_fail");

            // No arguments, no return value.
            REQUIRE(send([&] { return lua.send_event("onbeginedit"); }) == !fail);
            REQUIRE(output.empty() == !fail);
            REQUIRE(lua_gettop(state) == top);

            // One argument, no return value.
            lua_pushliteral(state, "line");
            REQUIRE(send([&] { return lua.send_event("onendedit", 1); }) == !fail);
            REQUIRE(output.empty() == !fail);
            REQUIRE(lua_gettop(state) == top);

            // No arguments, one return value.
            str<> out("unchanged");
            REQUIRE(send([&] { return lua.send_event_string_out("onprovideline", out); }) == !fail);
            REQUIRE(output.empty() == !fail);
            REQUIRE(out.equals(fail ? "unchanged" : "provided"));
            REQUIRE(lua_gettop(state) == top);

            REQUIRE(send([&] { return lua.send_event_cancelable("onbeginedit"); }) == !fail);
            REQUIRE(output.empty() == !fail);
            REQUIRE(lua_gettop(state) == top);

            // One argument, one return value.
            out = "unchanged";
            REQUIRE(send([&] { return lua.send_event_cancelable_string_inout("onfilterinput", "line", out); }) == !fail);
            REQUIRE(output.empty() == !fail);
            REQUIRE(out.equals(fail ? "unchanged" : "filtered"));
            REQUIRE(lua_gettop(state) == top);

            out = "unchanged";
            REQUIRE(!send([&] { return lua.send_onhistory_event("line", out); }));
            REQUIRE(output.empty() == !fail);
            REQUIRE(out.equals(fail ? "unchanged" : "override"));
            REQUIRE(lua_gettop(state) == top);
        }

        // Make sure every handler really ran.
        REQUIRE_LUA_DO_STRING(lua, "assert(_calls == 12)");
    }
}
