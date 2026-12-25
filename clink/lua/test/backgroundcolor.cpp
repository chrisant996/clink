// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "line_editor_tester.h"

#include <core/settings.h>
#include <lib/display_readline.h>
#include <lib/rl_integration.h>
#include <lua/lua_word_classifier.h>
#include <lua/lua_script_loader.h>
#include <lua/lua_state.h>
#include <terminal/terminal.h>

extern "C" {
#include <lua.h>
};

//------------------------------------------------------------------------------
TEST_CASE("SGR background color")
{
    str<> out;

    SECTION("normalize")
    {
        static const struct { const char* in; const char* expected; } c_tests[] =
        {
            { nullptr,                  "" },
            { "",                       "" },
            { "0",                      "" },
            { "49",                     "" },
            { "44;49",                  "" },
            { "44;0",                   "" },
            { "44;",                    "" },
            { "97",                     "" },
            { "garbage",                "" },
            { "44",                     "44" },
            { "104",                    "104" },
            { "0;44",                   "44" },
            { "0;1;97;44",              "44" },
            { "41;44",                  "44" },
            { "\x1b[44m",               "44" },
            { "\x1b[0;97;44m",          "44" },
            { "48;5;17",                "48;5;17" },
            { "0;38;5;44;48;2;0;0;49;1", "48;2;0;0;49" },
            { "38;5;44",                "" },
            { "48;5",                   "" },
            { "48;2;1;2",               "" },
            { "48;5;256",               "" },
        };

        for (const auto& t : c_tests)
        {
            const bool ok = normalize_sgr_background(t.in, out);
            REQUIRE(out.equals(t.expected), [&]() { printf("in: %s\nout: %s\n", t.in ? t.in : "(null)", out.c_str()); });
            REQUIRE(ok == !!*t.expected);
        }
    }

    SECTION("color definition")
    {
        static const struct { const char* in; const char* expected; } c_tests[] =
        {
            { "",                       "0;44" },
            { "0",                      "0;44" },
            { "00",                     "0;44" },
            { "49",                     "44;44" },
            { "0;32",                   "0;44;32" },
            { ";32",                    "0;44;32" },
            { "32",                     "44;32" },
            { "32;;1",                  "44;32;0;44;1" },
            { "0;97;45",                "0;44;97;45" },
            { "0;7",                    "0;44;7" },
            { "0;32;49",                "0;44;32;44" },
            { "0;38;5;0",               "0;44;38;5;0" },
            { "0;48;2;0;0;49",          "0;44;48;2;0;0;49" },
            { "0;38;5",                 "0;44;38;5" },
            { "\x1b[m",                 "\x1b[0;44m" },
            { "\x1b[0;32m",             "\x1b[0;44;32m" },
            { "\x1b[7m",                "\x1b[44;7m" },
            { "\x1b[0;32m\x1b[7m",      "\x1b[0;44;32m\x1b[7m" },
        };

        for (const auto& t : c_tests)
        {
            override_sgr_background(t.in, "44", out);
            REQUIRE(out.equals(t.expected), [&]() { printf("in: %s\nout: %s\n", t.in, out.c_str()); });
        }
    }

    SECTION("text")
    {
        static const struct { const char* in; const char* expected; } c_tests[] =
        {
            { "abc",                    "\x1b[0;44mabc" },
            { "\x1b[32mabc\x1b[mdef",   "\x1b[0;44m\x1b[32mabc\x1b[0;44mdef" },
            { "\x1b[41ma\x1b[49mb",     "\x1b[0;44m\x1b[41ma\x1b[44mb" },
            // Other escape codes and Unicode text are not altered.
            { "\x1b]8;;http://x/0;49m\x1b\\\xe2\x9c\x94\x1b]8;;\a\x1b[K\x1b[>4;0m",
              "\x1b[0;44m\x1b]8;;http://x/0;49m\x1b\\\xe2\x9c\x94\x1b]8;;\a\x1b[K\x1b[>4;0m" },
        };

        for (const auto& t : c_tests)
        {
            override_text_background(t.in, "44", out);
            REQUIRE(out.equals(t.expected), [&]() { printf("in: %s\nout: %s\n", t.in, out.c_str()); });
        }
    }
}

//------------------------------------------------------------------------------
TEST_CASE("Color overrides")
{
    class recording_terminal_out : public test_terminal_out
    {
    public:
        void write(const char* text, size_t length) noexcept override { output.concat(text, length); }
        bool has(const char* text) const { return strstr(output.c_str(), text) != nullptr; }
        str<> output;
    };

    MAKE_CLEANUP([](){
        for (bool transient : {false, true})
            clink_set_color_overrides(nullptr, transient);
        clink_set_border(nullptr);
        tib::term_redirect(nullptr);
    });

    settings::find("clink.colorize_input")->set("true");

    lua_state lua;
    lua_word_classifier lua_classifier(lua);
    const char* script = "\
        local c = clink.classifier(1) \
        function c:classify(commands) \
            commands[1].classifications:applycolor(1, 3, '95') \
            commands[1].classifications:applycolor(5, 3, '96;41') \
        end \
    ";
    REQUIRE_LUA_DO_STRING(lua, script);

    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    tester.get_editor()->set_classifier(lua_classifier);
    tester.feed_input("abc def ghi");

    str<> prompt("\x1b[32mPRO\x1b[mMPT>");
    str<> right("\x1b[33mRI\x1b[mGHT");
    init_prompt(prompt, right);

    recording_terminal_out out;
    tib::term_redirect(&out);

    auto redisplay = [&]() {
        out.output.clear();
        g_tib->force_redisplay();
        display_readline();
    };

    SECTION("no override")
    {
        redisplay();
        REQUIRE(out.has("\x1b[32mPRO\x1b[mMPT>"));
        REQUIRE(out.has("\x1b[0;95mabc"));
        REQUIRE(!out.has("48;5;17"));
    }

    SECTION("set and clear while editing")
    {
        REQUIRE_LUA_DO_STRING(lua, "assert(clink.getcoloroverrides() == nil)");
        REQUIRE_LUA_DO_STRING(lua, "clink.setcoloroverrides({ rpromptbg='45', inputbg='0;97;48;5;17' })");
        REQUIRE_LUA_DO_STRING(lua, "local t = clink.getcoloroverrides() assert(t.inputbg == '48;5;17' and t.rpromptbg == '45' and t.promptbg == nil)");
        REQUIRE_LUA_DO_STRING(lua, "assert(clink.getcoloroverrides(true) == nil)");

        out.output.clear();
        display_readline();
        // Prompt.
        REQUIRE(!out.has("48;5;17mMPT>"));
        REQUIRE(out.has("\x1b[33mRI\x1b[0;45mGHT"));
        // Custom colors, without and with an explicit background color.
        REQUIRE(out.has("\x1b[0;48;5;17;95mabc"));
        REQUIRE(out.has("\x1b[0;48;5;17;96;41mdef"));
        // The original prompt strings are not altered.
        REQUIRE(g_prompt.equals(prompt.c_str()));
        REQUIRE(g_rprompt.equals(right.c_str()));

        // The table is absolute, not incremental.
        REQUIRE_LUA_DO_STRING(lua, "clink.setcoloroverrides(false, { promptbg='44' })");
        REQUIRE_LUA_DO_STRING(lua, "local t = clink.getcoloroverrides() assert(t.inputbg == nil and t.promptbg == '44')");
        REQUIRE_LUA_DO_STRING(lua, "clink.setcoloroverrides()");
        REQUIRE_LUA_DO_STRING(lua, "assert(clink.getcoloroverrides() == nil)");
        out.output.clear();
        display_readline();
        REQUIRE(out.has("\x1b[0;95mabc"));
        REQUIRE(!out.has("48;5;17"));
        REQUIRE(!out.has("\x1b[0;45m"));
    }

    SECTION("left prompt")
    {
        color_overrides overrides;
        overrides.sparse_bg = "41";
        overrides.prompt_prefix_bg = "42";
        overrides.prompt_bg = "44";
        clink_set_color_overrides(&overrides);

        // Not applied until the prompt is set.
        redisplay();
        REQUIRE(out.has("\x1b[32mPRO\x1b[mMPT>"));

        line_editor* editor = tester.get_editor();
        out.output.clear();
        editor->set_prompt("\none\x1b[mtwo\nabc\x1b[mdef>", nullptr, true);
        REQUIRE(g_prompt_prefix.equals("\x1b[0;42m\none\x1b[0;42mtwo\n"));
        REQUIRE(strstr(g_prompt.c_str(), "\x1b[0;44mabc\x1b[0;44mdef>\x1b[m"));
        REQUIRE(out.has("\x1b[0;42mtwo"));
        REQUIRE(out.has("\x1b[0;44mdef>"));

        // The sparse line has its own color.
        setting* spacing = settings::find("prompt.spacing");
        REQUIRE(spacing != nullptr);
        spacing->set("sparse");
        editor->set_prompt("\none\nabc>", nullptr, true);
        spacing->set();
        REQUIRE(strstr(g_prompt_prefix.c_str(), "\x1b[0;41m\n\x1b[m\x1b[0;42mone\n"));
        REQUIRE(!strstr(g_prompt_prefix.c_str(), "\x1b[0;42m\n"));

        // The transient prompt has separate overrides.
        color_overrides transient;
        transient.prompt_bg = "45";
        clink_set_color_overrides(&transient, true);
        editor->set_prompt("one\ntwo>", nullptr, true, true);
        REQUIRE(g_prompt_prefix.equals("one\n"));
        REQUIRE(strstr(g_prompt.c_str(), "\x1b[0;45mtwo>"));

        // Displaying the transient prompt puts the display manager into
        // transient mode until the next reset.
        reset_display_readline();
    }

    SECTION("border and hint row are not affected")
    {
        tib::border_definition border;
        border.top_left = "{";
        border.top = "=";
        border.top_right = "}";
        border.left = "[[";
        border.right = "]]";
        clink_set_border(&border);
        color_overrides overrides;
        overrides.input_bg = "48;5;17";
        clink_set_color_overrides(&overrides);

        // The border is drawn first, then the content.
        redisplay();
        const char* const top = strchr(out.output.c_str(), '{');
        const char* const right_edge = strstr(out.output.c_str(), "]]");
        const char* const first = strstr(out.output.c_str(), "48;5;17");
        REQUIRE(top != nullptr);
        REQUIRE(right_edge != nullptr);
        REQUIRE(first != nullptr);
        REQUIRE(top < right_edge);
        REQUIRE(right_edge < first);

        // Hints are hidden by default if the suggestion list is enabled, and an
        // earlier test may have enabled it.
        setting* hide_hints = settings::find("suggestionlist.hide_hints");
        hide_hints->set("false");
        out.output.clear();
        force_comment_row("HINTTEXT");
        hide_hints->set();
        const char* const hint = strstr(out.output.c_str(), "HINTTEXT");
        REQUIRE(hint != nullptr);
        const char* last_bg = nullptr;
        for (const char* p = out.output.c_str(); (p = strstr(p, "48;5;17")) != nullptr && p < hint; ++p)
            last_bg = p;
        if (last_bg)
        {
            const char* const reset = strstr(last_bg, "\x1b[m");
            REQUIRE(reset != nullptr);
            REQUIRE(reset < hint);
        }
        REQUIRE(strstr(hint, "48;5;17") == nullptr);
    }
}
