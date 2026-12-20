// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h"

#include "line_editor_tester.h"
#include "line_editor_integration.h"
#include "char_reader_impl.h"
#include "history_db.h"
#include "history_list.h"
#include "rl_integration.h"
#include "rl/rl_module.h"
#include "rl/rl_commands.h"
#include "suggestions.h"

#include <core/settings.h>
#include <terminal/terminal.h>
#include <terminal/key_dispatcher.h>
#include <tib.h>
#include <vector>

extern "C" {
// #include <readline/history.h>
}

//------------------------------------------------------------------------------
// The key sequence that starts a read.  It must not be a prefix of any root
// binding (as Ctrl-X is), so that it resolves as soon as it is complete.
#define START_KEY "\x1b[99~"

//------------------------------------------------------------------------------
// Binds START_KEY in an overlay table on g_tib, to a private command that
// starts reading a codepoint or a number.
class read_starter
{
public:
    read_starter();
    ~read_starter();
    bool begin();
    void start(char_reader_callback callback)
    {
        m_callback = std::move(callback);
    }
    void start_number(read_number_callback callback, read_number_change_callback on_change, int32 max_number)
    {
        m_number_callback = std::move(callback);
        m_number_change = std::move(on_change);
        m_max_number = max_number;
    }
    bool activated() const { return m_activated; }

private:
    static int32_t read_start(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved);

    static read_starter* s_starter;

    std::shared_ptr<tib::contextual_mode> m_mode;
    char_reader_callback m_callback;
    read_number_callback m_number_callback;
    read_number_change_callback m_number_change;
    int32 m_max_number = 999999;
    bool m_activated = false;
};

//------------------------------------------------------------------------------
read_starter* read_starter::s_starter = nullptr;

//------------------------------------------------------------------------------
read_starter::read_starter()
: m_mode(std::make_shared<tib::contextual_mode>())
{
    static const tib::editor_command c_commands[] =
    {
        { "test-read-start", read_start },
    };

    auto table = std::make_shared<tib::key_table>();
    table->add(START_KEY, tib::binding_target_func("test-read-start"));
    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(std::move(table));

    m_mode->policy = tib::binding_policy::overlay;
    m_mode->bindings = std::move(tables);
    m_mode->set_commands(c_commands);

    assert(!s_starter);
    s_starter = this;
}

//------------------------------------------------------------------------------
read_starter::~read_starter()
{
    auto handle = m_mode->get_handle();
    handle.remove();

    assert(s_starter == this);
    s_starter = nullptr;
}

//------------------------------------------------------------------------------
bool read_starter::begin()
{
    return bool(g_tib->add_mode(m_mode, "test-read-start"));
}

//------------------------------------------------------------------------------
int32_t read_starter::read_start(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved)
{
    read_starter* const starter = s_starter;
    if (!starter)
        return 0;

    if (starter->m_number_callback)
        starter->m_activated = read_number(std::move(starter->m_number_callback),
                                           std::move(starter->m_number_change), starter->m_max_number);
    else
        starter->m_activated = read_one_codepoint(std::move(starter->m_callback));
    return 0;
}

//------------------------------------------------------------------------------
TEST_CASE("read number")
{
    line_editor_tester tester;
    read_starter start;
    REQUIRE(tester.get_editor()->update());
    REQUIRE(start.begin());

    read_number_result value;
    std::vector<int32> changes;
    int calls = 0;
    auto callback = [&](read_number_result result) { value = result; ++calls; };
    auto on_change = [&](int32 number) { changes.push_back(number); };

    start.start_number(callback, on_change, 25);
    tester.feed_input(START_KEY);
    REQUIRE(start.activated());
    REQUIRE(is_read_number_active());
    const std::vector<int32> initial{ -1 };
    REQUIRE(changes == initial);
    tester.feed_input("12\x08" "39"); // 9 would exceed the limit.
    const std::vector<int32> edited{ -1, 1, 12, 1, 13, 13 };
    REQUIRE(changes == edited);
    tester.feed_input("x\x01"); // Non-digits and control keys ding.
    REQUIRE(is_read_number_active());
    REQUIRE(calls == 0);
    REQUIRE(changes == edited);
    tester.feed_input("\r");
    REQUIRE(!is_read_number_active());
    REQUIRE(calls == 1);
    REQUIRE(value.success);
    REQUIRE(value.number == 13);

    start.start_number(callback, on_change, 25);
    tester.feed_input(START_KEY "7\x07");
    REQUIRE(calls == 2);
    REQUIRE(!value.success);
    REQUIRE(value.number == 7);
}

//------------------------------------------------------------------------------
TEST_CASE("read codepoint")
{
    line_editor_tester tester;
    read_starter start;
    REQUIRE(tester.get_editor()->update());
    REQUIRE(start.begin());

    char_reader_result result;
    int calls = 0;
    auto callback = [&](char_reader_result _result) { result = std::move(_result); ++calls; };

    start.start(callback);
    tester.feed_input(START_KEY);
    REQUIRE(start.activated());

    SECTION("ASCII")
    {
        tester.feed_input("x");
        REQUIRE(calls == 1);
        REQUIRE(result.success);
        REQUIRE(strcmp(result.utf8.c_str(), "x") == 0);
        REQUIRE(g_tib->get_text().empty());
    }

    SECTION("UTF-8")
    {
        tester.feed_input("\xf0\x9f\x98\x80");
        REQUIRE(calls == 1);
        REQUIRE(result.success);
        REQUIRE(strcmp(result.utf8.c_str(), "\xf0\x9f\x98\x80") == 0);
    }

    SECTION("two-byte UTF-8")
    {
        tester.feed_input("\xc3\xa9");
        REQUIRE(calls == 1);
        REQUIRE(result.success);
        REQUIRE(strcmp(result.utf8.c_str(), "\xc3\xa9") == 0);
    }

    SECTION("three-byte UTF-8")
    {
        tester.feed_input("\xe2\x82\xac");
        REQUIRE(calls == 1);
        REQUIRE(result.success);
        REQUIRE(strcmp(result.utf8.c_str(), "\xe2\x82\xac") == 0);
    }

    SECTION("invalid UTF-8")
    {
        tester.feed_input("\xf4\x90\x80\x80");
        REQUIRE(calls == 1);
        REQUIRE(!result.success);
        REQUIRE(result.utf8.empty());
    }

    SECTION("another read after callback")
    {
        tester.feed_input("x");
        REQUIRE(calls == 1);
        start.start(callback);
        tester.feed_input(START_KEY);
        REQUIRE(start.activated());
        tester.feed_input("y");
        REQUIRE(calls == 2);
        REQUIRE(strcmp(result.utf8.c_str(), "y") == 0);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("read codepoint controls")
{
    line_editor_tester tester;
    read_starter start;
    REQUIRE(tester.get_editor()->update());
    REQUIRE(start.begin());
    tester.feed_input("a");

    char_reader_result result;
    int calls = 0;
    auto callback = [&](char_reader_result _result) { result = std::move(_result); ++calls; };

    SECTION("control character")
    {
        start.start(callback);
        tester.feed_input(START_KEY);
        REQUIRE(start.activated());
        tester.feed_input("\x01");
        REQUIRE(calls == 1);
        REQUIRE(result.success);
        REQUIRE(strcmp(result.utf8.c_str(), "\x01") == 0);
        REQUIRE(g_tib->get_text() == "a");
    }

    SECTION("backspace character")
    {
        start.start(callback);
        tester.feed_input(START_KEY);
        REQUIRE(start.activated());
        tester.feed_input("\x08");
        REQUIRE(calls == 1);
        REQUIRE(result.success);
        REQUIRE(strcmp(result.utf8.c_str(), "\x08") == 0);
        REQUIRE(g_tib->get_text() == "a");
    }

    SECTION("Ctrl+G cancels")
    {
        start.start(callback);
        tester.feed_input(START_KEY);
        REQUIRE(start.activated());
        tester.feed_input("\x07");
        REQUIRE(calls == 1);
        REQUIRE(!result.success);
        REQUIRE(!is_char_reader_active());
        tester.feed_input("z");
        REQUIRE(g_tib->get_text() == "az");
    }

    SECTION("physical Esc cancels")
    {
        if (const char* esc = get_bindable_esc())
        {
            start.start(callback);
            tester.feed_input(START_KEY);
            REQUIRE(start.activated());
            tester.feed_input(esc);
            REQUIRE(calls == 1);
            REQUIRE(!result.success);
            REQUIRE(!is_char_reader_active());
            tester.feed_input("z");
            REQUIRE(g_tib->get_text() == "az");
        }
    }

    SECTION("partial UTF-8 then Ctrl+G cancels")
    {
        start.start(callback);
        tester.feed_input(START_KEY);
        REQUIRE(start.activated());
        tester.feed_input("\xc3\x07");
        REQUIRE(calls == 1);
        REQUIRE(!result.success);
        REQUIRE(!is_char_reader_active());
        tester.feed_input("z");
        REQUIRE(g_tib->get_text() == "az");
    }
}

//------------------------------------------------------------------------------
TEST_CASE("win copy up to char")
{
    setting* popup_color = settings::find("color.popup");
    REQUIRE(popup_color);
    str_moveable previous_popup_color;
    popup_color->get(previous_popup_color);
    REQUIRE(popup_color->set("cyan on black"));
    MAKE_CLEANUP([&]() { popup_color->set(previous_popup_color.c_str()); });

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    history_list* list = history_list::get();
    REQUIRE(!list);
    MAKE_CLEANUP([]() {
        // REVIEW: I think this clink_bind is no longer needed, per the
        // initialise_readline baseline tables change?
        clink_bind("\\eZ", nullptr, emacs_table);
        delete history_list::get();
    });
    list = new history_list();

    list->add_history("ab\xc3\xa9XYZ");
    list->reset_cursor();
    clink_bind("\\eZ", "win-copy-up-to-char", emacs_table);

    tester.feed_input("abZZ\x1b[D\x1b[D");
    REQUIRE(g_tib->get_caret() == 2);
    tester.feed_input("\x1bZ");
    REQUIRE(g_tib->get_text() == "abZZ");
    REQUIRE(is_char_reader_active());
    tester.feed_input("X");
    REQUIRE(!is_char_reader_active());
    REQUIRE(g_tib->get_text() == "ab\xc3\xa9Z");
    REQUIRE(g_tib->get_caret() == 4);

    tester.feed_input("\x1bZ");
    tester.feed_input("\x07"); // Ctrl+G cancels.
    REQUIRE(!is_char_reader_active());
    REQUIRE(g_tib->get_text() == "ab\xc3\xa9Z");
    tester.feed_input("Q");
    REQUIRE(g_tib->get_text() == "ab\xc3\xa9QZ");
}

//------------------------------------------------------------------------------
TEST_CASE("win copy up to char with suggestion list")
{
    setting* popup_color = settings::find("color.popup");
    REQUIRE(popup_color);
    str_moveable previous_popup_color;
    popup_color->get(previous_popup_color);
    REQUIRE(popup_color->set("cyan on black"));
    MAKE_CLEANUP([&]() { popup_color->set(previous_popup_color.c_str()); });

    setting* autosuggest = settings::find("autosuggest.enable");
    REQUIRE(autosuggest);
    str_moveable previous_setting;
    autosuggest->get(previous_setting);
    REQUIRE(autosuggest->set("true"));
    MAKE_CLEANUP([&]() { autosuggest->set(previous_setting.c_str()); });

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    history_list* list = history_list::get();
    REQUIRE(!list);
    MAKE_CLEANUP([]() {
        // REVIEW: I think this clink_bind is no longer needed, per the
        // initialise_readline baseline tables change?
        clink_bind("\\eZ", nullptr, emacs_table);
        delete history_list::get();
    });
    list = new history_list();

    list->add_history("ab\xc3\xa9XYZ");
    list->reset_cursor();
    clink_bind("\\eZ", "win-copy-up-to-char", emacs_table);

    tester.feed_input("abZZ\x1b[D\x1b[D");
    tester.feed_input("\x1bOQ"); // Activate the suggestion list.
    REQUIRE(is_suggestion_list_active(true));
    tester.feed_input("\x1bZ");
    REQUIRE(g_tib->get_text() == "abZZ");
    REQUIRE(is_char_reader_active());
    tester.feed_input("X");
    REQUIRE(!is_char_reader_active());
    REQUIRE(g_tib->get_text() == "ab\xc3\xa9Z");
}

//------------------------------------------------------------------------------
TEST_CASE("win delete up to char")
{
    setting* popup_color = settings::find("color.popup");
    REQUIRE(popup_color);
    str_moveable previous_popup_color;
    popup_color->get(previous_popup_color);
    REQUIRE(popup_color->set("cyan on black"));
    MAKE_CLEANUP([&]() { popup_color->set(previous_popup_color.c_str()); });

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    tester.feed_input("abX\xc3\xa9Z\x1b[D\x1b[D\x1b[D");
    REQUIRE(g_tib->get_caret() == 2);

    tester.feed_input("\x1bOS"); // F4.
    REQUIRE(is_char_reader_active());
    tester.feed_input("\xc3\xa9");
    REQUIRE(!is_char_reader_active());
    REQUIRE(g_tib->get_text() == "ab\xc3\xa9Z");
    REQUIRE(g_tib->get_caret() == 2);

    tester.feed_input("\x1bOS");
    tester.feed_input("Q"); // No match deletes through the end of the line.
    REQUIRE(g_tib->get_text() == "ab");

    tester.feed_input("cd\x1b[D\x1b[D");
    tester.feed_input("\x1bOS");
    REQUIRE(!g_key_dispatcher.is_bound("\x1b[D", 3)); // Two Left keys are both filtered.
    REQUIRE(!g_key_dispatcher.is_bound("\x1b[D", 3));
    tester.feed_input("\x07"); // Ctrl+G cancels.
    REQUIRE(!is_char_reader_active());
    REQUIRE(g_tib->get_text() == "abcd");
    tester.feed_input("Q");
    REQUIRE(g_tib->get_text() == "abQcd");

    if (const char* esc = get_bindable_esc())
    {
        tester.feed_input("\x1bOS");
        REQUIRE(is_char_reader_active());
        tester.feed_input(esc); // Physical Esc cancels.
        REQUIRE(!is_char_reader_active());
        REQUIRE(g_tib->get_text() == "abQcd");
        tester.feed_input("R");
        REQUIRE(g_tib->get_text() == "abQRcd");
    }
}

//------------------------------------------------------------------------------
TEST_CASE("win copy history number")
{
    setting* autosuggest = settings::find("autosuggest.enable");
    REQUIRE(autosuggest);
    str_moveable previous_autosuggest;
    autosuggest->get(previous_autosuggest);
    REQUIRE(autosuggest->set("true"));
    MAKE_CLEANUP([&]() { autosuggest->set(previous_autosuggest.c_str()); });

    setting* popup_color = settings::find("color.popup");
    REQUIRE(popup_color);
    str_moveable previous_popup_color;
    popup_color->get(previous_popup_color);
    REQUIRE(popup_color->set("cyan on black"));
    MAKE_CLEANUP([&]() { popup_color->set(previous_popup_color.c_str()); });

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    history_list* list = history_list::get();
    REQUIRE(!list);
    MAKE_CLEANUP([]() { delete history_list::get(); });
    list = new history_list();

    for (int i = 1; i <= 12; ++i)
    {
        str_moveable entry;
        entry.format("history %d", i);
        list->add_history(entry.c_str());
    }
    list->reset_cursor();

    tester.feed_input("draft");
    if (!is_suggestion_list_active(true))
        tester.feed_input("\x1bOQ"); // Activate the suggestion list.
    REQUIRE(is_suggestion_list_active(true));
    tester.feed_input("\x1b[20~"); // F9.
    REQUIRE(is_read_number_active());
    REQUIRE(g_tib->get_text() == "draft");
    tester.feed_input("12\x08" "2\r");
    REQUIRE(!is_read_number_active());
    REQUIRE(g_tib->get_text() == "history 12");
    REQUIRE(g_tib->get_caret() == g_tib->get_length());

    tester.feed_input("\x1b[20~2");
    REQUIRE(is_read_number_active());
    if (const char* esc = get_bindable_esc())
        tester.feed_input(esc);
    else
        tester.feed_input("\x1b");
    REQUIRE(!is_read_number_active());
    REQUIRE(g_tib->get_text() == "history 12");

    tester.feed_input("\x1b[20~1\r");
    REQUIRE(g_tib->get_text() == "history 1");
    tester.feed_input("\x1b[20~99\r"); // Out of range selects the last entry.
    REQUIRE(g_tib->get_text() == "history 12");
}

//------------------------------------------------------------------------------
TEST_CASE("Escape cancels numeric argument through tib bindings")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    tester.feed_input("original");
    const char* esc = get_bindable_esc();
    REQUIRE(esc != nullptr);

    // The abort keyseq comes from the root bindings, so the test table
    // replaces the root bindings rather than being added above them.
    auto table = std::make_shared<tib::key_table>();
    auto test_abort_binding = [&]()
    {
        g_tib->clear_all_bindings();
        g_tib->add_bindings(table, tib::binding_policy::exclusive);
        REQUIRE(g_tib->numeric_digit('2'));
        REQUIRE(g_tib->is_numeric_argument_mode());
        auto resolved = g_tib->lookup_command(tib::root_bindings, "abort");
        REQUIRE(resolved.is_func_name("abort"));

        str<> translated;
        REQUIRE(rl_module::get()->translate(esc, int32(strlen(esc)), translated));
        REQUIRE(translated.length() == resolved.sequence.length());
        REQUIRE(memcmp(translated.c_str(), resolved.sequence.c_str(), translated.length()) == 0);
        REQUIRE(g_tib->is_numeric_argument_mode());
        REQUIRE(g_tib->get_numeric_argument() == 2);
        REQUIRE(g_tib->get_text() == "original");

        // The test terminal supplies bytes directly, so feed the translation that
        // the real terminal's key tester would produce for physical Escape.
        tester.feed_input(translated.c_str());
        REQUIRE(!g_tib->is_numeric_argument_mode());
        REQUIRE(!g_tib->has_numeric_argument());
        REQUIRE(g_tib->get_text() == "original");
    };

    SECTION("default abort binding")
    {
        REQUIRE(table->add("\007", tib::binding_target_func("abort")));
        test_abort_binding();
    }

    SECTION("custom multibyte abort binding")
    {
        REQUIRE(table->add("\030z", tib::binding_target_func("ABORT")));
        REQUIRE(table->add("\007", tib::binding_target_func("forward-char")));
        test_abort_binding();
    }

    SECTION("no abort binding leaves translation output unchanged")
    {
        g_tib->clear_all_bindings();
        g_tib->add_bindings(table, tib::binding_policy::exclusive);
        REQUIRE(g_tib->numeric_digit('2'));
        str<> translated("unchanged");
        REQUIRE(!rl_module::get()->translate(esc, int32(strlen(esc)), translated));
        REQUIRE(translated.equals("unchanged"));
        REQUIRE(g_tib->is_numeric_argument_mode());
        REQUIRE(g_tib->get_text() == "original");
    }
}

//------------------------------------------------------------------------------
TEST_CASE("character search")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    MAKE_CLEANUP([]() {
        clink_bind("\\eZ", nullptr, emacs_table);
        clink_bind("\\eY", nullptr, emacs_table);
    });
    clink_bind("\\eZ", "character-search", emacs_table);
    clink_bind("\\eY", "character-search-backward", emacs_table);

    const char* text = "a\xc3\xa9" "b\xc3\xa9" "c\xc3\xa9" "a\xf0\x9f\x98\x80";
    tester.feed_input(text);

    const struct {
        const char* command;
        const char* target;
        int32 caret;
        int32 count;
        int32 expected;
    } cases[] = {
        { "\x1bZ", "\xc3\xa9", 0, 1, 1 },
        { "\x1bZ", "\xc3\xa9", 0, 2, 4 },
        { "\x1bZ", "\xc3\xa9", 1, 1, 4 }, // Skip the current character.
        { "\x1bY", "\xc3\xa9", 14, 1, 7 },
        { "\x1bY", "\xc3\xa9", 14, 2, 4 },
        { "\x1bY", "\xc3\xa9", 7, 1, 4 },
        { "\x1bZ", "\xc3\xa9", 14, -2, 4 },
        { "\x1bY", "\xc3\xa9", 0, -2, 4 },
        { "\x1bZ", "a", 0, 1, 9 },
        { "\x1bY", "a", 9, 1, 0 },
        { "\x1bZ", "\xf0\x9f\x98\x80", 0, 1, 10 },
        { "\x1bY", "\xf0\x9f\x98\x80", 14, 1, 10 },
        { "\x1bZ", "x", 4, 1, 4 }, // No match leaves the caret alone.
        { "\x1bY", "x", 4, 1, 4 },
        { "\x1bZ", "\xc3\xa9", 0, 4, 7 }, // Retain the last match.
        { "\x1bY", "\xc3\xa9", 14, 4, 1 },
        { "\x1bZ", "a", 14, 1, 14 },
        { "\x1bY", "a", 0, 1, 0 },
        { "\x1bZ", "a", 4, 0, 4 },
        { "\x1bY", "a", 4, 0, 4 },
    };

    for (const auto& c : cases)
    {
        g_tib->set_caret(c.caret);
        g_tib->set_numeric_argument(c.count);
        tester.feed_input(c.command);
        REQUIRE(is_char_reader_active());
        tester.feed_input(c.target);
        REQUIRE(!is_char_reader_active());
        REQUIRE(g_tib->get_caret() == c.expected);
        REQUIRE(g_tib->get_text() == text);
    }

    tester.feed_input("\x1bZ\x07"); // Ctrl+G cancels the pending search.
    REQUIRE(!is_char_reader_active());
    REQUIRE(g_tib->get_caret() == 4);
    REQUIRE(g_tib->get_text() == text);
}

//------------------------------------------------------------------------------
TEST_CASE("quoted insert through tib modes")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    const char* esc = get_bindable_esc();
    REQUIRE(esc != nullptr);

    SECTION("Control input is literal and preserves the public last command")
    {
        tester.feed_input("\x11\x01");
        REQUIRE(g_tib->get_text() == "\x01");
        REQUIRE(!g_tib->is_quoted_insert_pending());
        REQUIRE(strcmp(g_tib->get_last_command_name(), "quoted-insert") == 0);
        REQUIRE(g_tib->get_last_command_func() == tib::quoted_insert);
    }

    SECTION("The quoted-insert key quotes itself")
    {
        tester.feed_input("\x11\x11");
        REQUIRE(g_tib->get_text() == "\x11");
        REQUIRE(!g_tib->is_quoted_insert_pending());
    }

    SECTION("A quoted NUL consumes the quote without inserting text")
    {
        tester.feed_input("\x11");
        REQUIRE(g_tib->is_quoted_insert_pending());
        g_key_dispatcher.dispatch(0);
        REQUIRE(g_tib->get_text().empty());
        REQUIRE(!g_tib->is_quoted_insert_pending());
        tester.feed_input("x");
        REQUIRE(g_tib->get_text() == "x");
    }

    SECTION("Positive arguments repeat the quoted byte")
    {
        tester.feed_input("\x1b" "3\x11");
        REQUIRE(g_tib->is_quoted_insert_pending());
        REQUIRE(g_tib->get_numeric_argument() == 3);
        tester.feed_input("x");
        REQUIRE(g_tib->get_text() == "xxx");
        REQUIRE(!g_tib->is_quoted_insert_pending());
        REQUIRE(!g_tib->has_numeric_argument());
    }

    SECTION("Negative arguments quote successive bytes")
    {
        tester.feed_input("\x1b" "-2\x11" "a");
        REQUIRE(g_tib->get_text() == "a");
        REQUIRE(g_tib->is_quoted_insert_pending());
        tester.feed_input("\x01");
        REQUIRE(g_tib->get_text() == "a\x01");
        REQUIRE(!g_tib->is_quoted_insert_pending());
        REQUIRE(!g_tib->has_numeric_argument());
    }

    SECTION("Physical Escape is literal even with a numeric argument")
    {
        tester.feed_input("\x1b" "2\x11");
        str<> translated;
        REQUIRE(rl_module::get()->translate(esc, int32(strlen(esc)), translated));
        REQUIRE(translated.equals("\x1b"));
        REQUIRE(g_tib->get_numeric_argument() == 2);
        tester.feed_input(translated.c_str());
        REQUIRE(g_tib->get_text() == "\x1b\x1b");
        REQUIRE(!g_tib->is_quoted_insert_pending());
    }

    SECTION("Physical Escape is literal inside a parameter request")
    {
        tester.feed_input("draft\x1b" "pabc\x11");
        REQUIRE(g_tib->is_read_parameter());
        str<> translated;
        REQUIRE(rl_module::get()->translate(esc, int32(strlen(esc)), translated));
        REQUIRE(translated.equals("\x1b"));
        tester.feed_input(translated.c_str());
        REQUIRE(g_tib->is_read_parameter());
        REQUIRE(g_tib->get_text() == "abc\x1b");
        g_tib->cancel_read_parameter();
        REQUIRE(g_tib->get_text() == "draft");
    }

    SECTION("Finishing a parameter request cancels its inner quote")
    {
        tester.feed_input("draft\x1b" "pabc\x11");
        REQUIRE(g_tib->is_quoted_insert_pending());
        tib::cstring parameter;
        REQUIRE(g_tib->accept_read_parameter(parameter));
        REQUIRE(parameter == "abc");
        REQUIRE(!g_tib->is_quoted_insert_pending());
        tester.feed_input("x");
        REQUIRE(g_tib->get_text() == "draftx");
    }

    SECTION("execute-named-command does not allow quoted-insert")
    {
        tester.feed_input("draft\x1b" "xabc\x11");
        REQUIRE(is_reading_named_command());
        REQUIRE(!g_tib->is_quoted_insert_pending());
        tester.feed_input("\x16");
        REQUIRE(!g_tib->is_quoted_insert_pending());
        REQUIRE(g_tib->get_text() == "abc");
        g_tib->cancel_read_parameter();
        REQUIRE(!is_reading_named_command());
        REQUIRE(g_tib->get_text() == "draft");
    }

    SECTION("Reset cancels a pending quote")
    {
        tester.feed_input("\x11");
        REQUIRE(g_tib->is_quoted_insert_pending());
        g_tib->initialize("reset");
        REQUIRE(!g_tib->is_quoted_insert_pending());
        tester.feed_input("\x01" "x");
        REQUIRE(g_tib->get_text() == "xreset");
    }
}

//------------------------------------------------------------------------------
TEST_CASE("UTF8 self insert through tib bindings")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    tester.feed_input("\x1b" "2\xc3\xa9");
    REQUIRE(g_tib->get_text() == "\xc3\xa9\xc3\xa9");
    REQUIRE(!g_tib->is_quoted_insert_pending());
    REQUIRE(!g_tib->has_numeric_argument());
    REQUIRE(strcmp(g_tib->get_last_command_name(), "self-insert") == 0);
}

//------------------------------------------------------------------------------
TEST_CASE("what-is recognizes input pattern bindings")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    tester.capture_command_output();
    const char* input = "\x1b?x";
    const char* expected = "key inserts itself";

    SECTION("ASCII") {}
    SECTION("UTF8") { input = "\x1b?\xc3\xa9"; }
    SECTION("unbound escape sequence")
    {
        input = "\x1b?\x1b[99~";
        expected = "key is not bound";
    }
    SECTION("unbound prefix is not discarded")
    {
        // The resolver retries "\x1b\x10" (M-C-p) as "\x10" (C-p), but what-is
        // must report the whole key sequence, not the binding for "\x10".
        tester.feed_input("\x1b?\x1b\x10");
        REQUIRE(strstr(tester.get_command_output(), "key is not bound") != nullptr);
        REQUIRE(strstr(tester.get_command_output(), "previous-history") == nullptr);
        REQUIRE(g_tib->get_text().empty());
        return;
    }
    SECTION("lowercase version")
    {
        input = "\x1b?\x1b" "F";
        expected = "do-lowercase-version";
    }
    SECTION("literal binding takes precedence")
    {
        MAKE_CLEANUP([]() { clink_bind("x", nullptr, emacs_table); });
        clink_bind("x", "beginning-of-line", emacs_table);
        tester.feed_input(input);
        REQUIRE(strstr(tester.get_command_output(), "beginning-of-line") != nullptr);
        REQUIRE(strstr(tester.get_command_output(), "key inserts itself") == nullptr);
        return;
    }

    tester.feed_input(input);
    REQUIRE(strstr(tester.get_command_output(), expected) != nullptr);
    REQUIRE(g_tib->get_text().empty());
}

//------------------------------------------------------------------------------
TEST_CASE("what-is reports where suggestion list commands forward")
{
    setting* autosuggest = settings::find("autosuggest.enable");
    REQUIRE(autosuggest);
    str_moveable previous_autosuggest;
    autosuggest->get(previous_autosuggest);
    REQUIRE(autosuggest->set("true"));
    MAKE_CLEANUP([&]() { autosuggest->set(previous_autosuggest.c_str()); });

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    tester.capture_command_output();

    tester.feed_input("ab");
    if (!is_suggestion_list_active(true))
        tester.feed_input("\x1bOQ"); // Activate the suggestion list.
    REQUIRE(is_suggestion_list_active(false));

    SECTION("empty list") {}
    SECTION("list with rows")
    {
        suggestions list;
        list.set_line("ab");
        list.add("abc one", 0, "test", -1, 0, nullptr, -1);
        list.add("abc two", 0, "test", -1, 0, nullptr, -1);
        set_suggestions("ab", 0, &list);
        tester.feed_input("");
        REQUIRE(get_suggestion_list_height() > 0);
    }
    SECTION("selected suggestion")
    {
        suggestions list;
        list.set_line("ab");
        list.add("abc one", 0, "test", -1, 0, nullptr, -1);
        list.add("abc two", 0, "test", -1, 0, nullptr, -1);
        set_suggestions("ab", 0, &list);
        tester.feed_input("\x1b[B");
        REQUIRE(g_tib->get_text() == "abc one");
    }

    // what-is ends the prompt, which hides the suggestion list and suspends
    // its key bindings, so what-is reports the root bindings.
    tester.feed_input("\x1b?\x1b[5~");
    REQUIRE(strstr(tester.get_command_output(), "history-search-backward") != nullptr);
    tester.feed_input("\x1b?\x1b[A");
    tester.feed_input("\x1b?\x1b[B");
    REQUIRE(strstr(tester.get_command_output(), "suggestion-list-") == nullptr);
}

//------------------------------------------------------------------------------
TEST_CASE("do-lowercase-version")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());

    SECTION("invokes the lowercase binding")
    {
        tester.feed_input("one two\x01" "\x1b" "F");
        REQUIRE(g_tib->get_text() == "one two");
        REQUIRE(g_tib->get_caret() == 3);
        REQUIRE(strcmp(g_tib->get_last_command_name(), "forward-word") == 0);
    }

    SECTION("unbound lowercase key is not bound")
    {
        // Alt-j is not bound.
        tester.feed_input("one\x1b" "J");
        REQUIRE(g_tib->get_text() == "one");
    }
}

//------------------------------------------------------------------------------
TEST_CASE("what-is during macro playback")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    tester.capture_command_output();

    MAKE_CLEANUP([]() { clink_bind_macro("\\eY", nullptr, emacs_table); });
    clink_bind_macro("\\eY", "\\e?\\e[99~b", emacs_table);

    // Playback has no key sequence boundaries.  what-is must read exactly the
    // rest of the unbound key sequence, and leave the "b" to be inserted.
    tester.feed_input("\x1bY");
    REQUIRE(strstr(tester.get_command_output(), "key is not bound") != nullptr);
    REQUIRE(g_tib->get_text() == "b");
}

//------------------------------------------------------------------------------
TEST_CASE("what-is during macro playback : ambiguous key sequence")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    tester.capture_command_output();

    MAKE_CLEANUP([]() {
        clink_bind_macro("a", nullptr, emacs_table);
        clink_bind_macro("aa", nullptr, emacs_table);
        clink_bind_macro("\\eY", nullptr, emacs_table);
    });
    clink_bind_macro("a", "ABC", emacs_table);
    clink_bind_macro("aa", "XYZ", emacs_table);
    clink_bind_macro("\\eY", "\\e?ab", emacs_table);

    // Typed input would end the ambiguous "a" when input runs out.  Playback
    // must end it at the key sequence boundary, rather than reading on into
    // "ab" because more input is available.
    tester.feed_input("\x1bY");
    REQUIRE(strstr(tester.get_command_output(), "ABC") != nullptr);
    REQUIRE(strstr(tester.get_command_output(), "XYZ") == nullptr);
    REQUIRE(g_tib->get_text() == "b");
}
