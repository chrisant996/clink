// Copyright (c) 2020 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "line_editor_tester.h"
#include "editor_module.h"
#include "line_state.h"
#include "word_collector.h"
#include "rl_integration.h"
#include "history_list.h"

#include <core/array.h>
#include <lib/display_readline.h>
#include <lib/line_buffer.h>
#include <lib/word_classifier.h>
#include <terminal/terminal.h>

#include <string>
#include <vector>

extern line_buffer* g_rl_buffer;

//------------------------------------------------------------------------------
#define CTRL_A "\x01"
#define CTRL_E "\x05"
#define CTRL_F "\x06"
#define CTRL_N "\x0e"
#define CTRL_O "\x0f"
#define CTRL_P "\x10"
#define CTRL_Q "\x11"
#define CTRL_U "\x15"
#define CTRL_X "\x18"
#define ESC    "\x1b"

//------------------------------------------------------------------------------
struct delim_module
    : public editor_module
{
    virtual void    on_begin_line(const context& context) override {}
    virtual void    on_end_line() override {}
    virtual void    on_need_input() override {}
    virtual void    on_matches_changed(const context& context, const line_state& line, const char* needle) override;
    virtual void    on_terminal_resize(int32 columns, int32 rows, const context& context) override {}
    virtual void    on_signal(int32 sig) override {}
    uint8           delim = 'a';
};

//------------------------------------------------------------------------------
void delim_module::on_matches_changed(const context& context, const line_state& line, const char* needle)
{
    //const line_state& line = context.line;

    uint32 word_count = line.get_word_count();
    REQUIRE(word_count > 0);

    const word* word = &line.get_words().back();
    delim = word->delim;
}



//------------------------------------------------------------------------------
TEST_CASE("editor")
{
    line_editor::desc desc(nullptr);
    //desc.word_delims = " =";
    line_editor_tester tester(desc, nullptr, " =");

    delim_module module;
    line_editor* editor = tester.get_editor();
    editor->add_module(module);

    SECTION("first")
    {
        SECTION("0") { tester.set_input(""); }
        SECTION("1") { tester.set_input("one"); }
        SECTION("2") { tester.set_input("one t\b\b"); }

        tester.run(true);
        REQUIRE(module.delim == '\0');
    }

    SECTION("space")
    {
        SECTION("0") { tester.set_input("one "); }
        SECTION("1") { tester.set_input("one t\b"); }
        SECTION("2") { tester.set_input("one two"); }
        SECTION("3") { tester.set_input("one two t\b\b"); }
        SECTION("4") { tester.set_input("one= "); }
        SECTION("5") { tester.set_input("one= two"); }
        SECTION("6") { tester.set_input("one= two t\b\b"); }
        SECTION("7") { tester.set_input("one= = two"); }

        tester.run(true);
        REQUIRE(module.delim == ' ');
    }

    SECTION("equals")
    {
        SECTION("0") { tester.set_input("one two="); }
        SECTION("1") { tester.set_input("one two ="); }
        SECTION("2") { tester.set_input("one two=t\b"); }
        SECTION("3") { tester.set_input("one two =t\b"); }
        SECTION("4") { tester.set_input("one two=three"); }
        SECTION("5") { tester.set_input("one two=three f\b\b"); }

        tester.run(true);
        REQUIRE(module.delim == '=');
    }
}

//------------------------------------------------------------------------------
TEST_CASE("editor ambiguous binding")
{
    line_editor_tester tester;
    line_editor* editor = tester.get_editor();

    REQUIRE(editor->update());

    MAKE_CLEANUP([](){
        clink_bind_macro("a", nullptr, emacs_table);
        clink_bind_macro("aa", nullptr, emacs_table);
    });
    clink_bind_macro("a", "ABC", emacs_table);
    clink_bind_macro("aa", "XYZ", emacs_table);

    SECTION("no timeout")
    {
        tester.set_input("aa");
        tester.set_expected_output("XYZ");
        tester.run();
    }

    SECTION("binding miss")
    {
        tester.set_input("ab");
        tester.set_expected_output("ABCb");
        tester.run();
    }

    SECTION("ambiguous timeout")
    {
        tester.set_simulate_timeouts();
        tester.feed_input("a");
        tester.set_input("a");
        tester.set_expected_output("ABCABC");
        tester.run();
    }

    SECTION("ambiguous timeout accepts line")
    {
        // A binding dispatched by the timeout must end the line the same way
        // as a binding dispatched by a key.
        clink_bind("a", "accept-line", emacs_table);
        tester.set_simulate_timeouts();
        REQUIRE(!tester.feed_input("xa", true/*allow_line_end*/));
        str<> line;
        REQUIRE(editor->get_line(line));
        REQUIRE(line.equals("x"));
    }
}

//------------------------------------------------------------------------------
TEST_CASE("keyboard macro : record")
{
    line_editor_tester tester;

    // Record a kbd macro.
    tester.set_input(CTRL_X"(" "ab" CTRL_X")");
    tester.set_expected_output("ab");
    tester.run();

    // Verify number argument with call-last-kbd-macro.
    tester.set_input(/*ALT-2 arg*/ ESC"2" /*call-last-kbd-macro*/ CTRL_X"e");
    tester.set_expected_output("abab");
    tester.run();

    // Verify calling an empty kbd macro has no effect.
    tester.set_input(CTRL_X"(" CTRL_X")" CTRL_X"e");
    tester.set_expected_output("");
    tester.run();
}

//------------------------------------------------------------------------------
TEST_CASE("keyboard macro : incomplete dispatch")
{
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    tib::binding_resolver resolver;
    resolver.add_target(g_tib->weak_from_this());
    auto recorder = resolver.get_macro_recorder();
    REQUIRE(recorder->start_kbd_macro(false));
    REQUIRE(resolver.step('x').dispatch());

    // Neither a prefix nor a timeout without a complete binding is a dispatch.
    auto prefix = resolver.step('\x18');
    REQUIRE(prefix.more());
    auto timeout = resolver.resolve_pending();
    REQUIRE(timeout.more());
    REQUIRE(g_tib->get_text() == "x");
    REQUIRE(recorder->discard_last_recorded_keyseq());
    REQUIRE(recorder->end_kbd_macro());
    REQUIRE(recorder->get_last_kbd_macro().empty());
}

//------------------------------------------------------------------------------
TEST_CASE("keyboard macro : print")
{
    line_editor_tester tester;

    MAKE_CLEANUP([](){ clink_bind("\\eZ", nullptr, emacs_table); });
    clink_bind("\\eZ", "print-last-kbd-macro", emacs_table);

    tester.set_input(CTRL_X"(" "a" CTRL_Q CTRL_A CTRL_X")" ESC"Z");
    tester.set_expected_output("a" CTRL_A);
    tester.capture_command_output();
    tester.run();

    REQUIRE(strstr(tester.get_command_output(), "a\\C-q\\C-a\n") != nullptr);
}

//------------------------------------------------------------------------------
TEST_CASE("keyboard macro : input read by a command")
{
    line_editor_tester tester;

    MAKE_CLEANUP([](){
        clink_bind("\\e[", nullptr, emacs_table);
        clink_bind("\\eZ", nullptr, emacs_table);
    });
    clink_bind("\\e[", "skip-csi-sequence", emacs_table);
    clink_bind("\\eZ", "print-last-kbd-macro", emacs_table);

    // skip-csi-sequence reads the rest of the sequence itself, outside of
    // dispatch; those bytes must be recorded.
    tester.set_input(CTRL_X"(" "a" ESC"[1;5Z" "b" CTRL_X")" ESC"Z");
    tester.set_expected_output("ab");
    tester.capture_command_output();
    tester.run();

    REQUIRE(strstr(tester.get_command_output(), "a\\e[1;5Zb\n") != nullptr);

    // Playback must supply the rest of the sequence to skip-csi-sequence,
    // rather than letting it consume the "b".
    tester.set_input(CTRL_X"e");
    tester.set_expected_output("ab");
    tester.run();
}

//------------------------------------------------------------------------------
TEST_CASE("keyboard macro : what-is while recording")
{
    line_editor_tester tester;

    MAKE_CLEANUP([](){
        clink_bind("\\eW", nullptr, emacs_table);
        clink_bind("\\eZ", nullptr, emacs_table);
    });
    clink_bind("\\eW", "clink-what-is", emacs_table);
    clink_bind("\\eZ", "print-last-kbd-macro", emacs_table);

    // clink-what-is consumes the "b", and the recording includes both the key
    // sequence that invoked it and the key sequence it read.
    tester.set_input(CTRL_X"(" "a" ESC"W" "b" "c" CTRL_X")" ESC"Z");
    tester.set_expected_output("ac");
    tester.capture_command_output();
    tester.run();

    REQUIRE(strstr(tester.get_command_output(), "key inserts itself") != nullptr);
    REQUIRE(strstr(tester.get_command_output(), "a\\eWbc\n") != nullptr);

    // Playback must do what was recorded:  clink-what-is consumes only the
    // "b", and the "c" is inserted.
    tester.set_input(CTRL_X"e");
    tester.set_expected_output("ac");
    tester.capture_command_output();
    tester.run();

    REQUIRE(strstr(tester.get_command_output(), "key inserts itself") != nullptr);
}

//------------------------------------------------------------------------------
TEST_CASE("operate and get next")
{
    std::unique_ptr<history_list> owned_history;
    if (!history_list::get())
        owned_history = std::make_unique<history_list>();

    line_editor_tester tester;
    line_editor* editor = tester.get_editor();
    REQUIRE(editor->update());
    clear_history();
    MAKE_CLEANUP([]() { clear_history(); });
    history_list* list = history_list::get();
    list->add_history("one");
    list->add_history("two");
    list->add_history("three");
    list->reset_cursor();

    tester.feed_input(CTRL_P CTRL_P); // Recall the second entry.
    REQUIRE(g_tib->get_text() == "two");

    const char* expected = "three";
    int32 expected_index = 2;
    bool pending = true;
    SECTION("next entry") {}
    SECTION("edited entry") { tester.feed_input(" edited"); }
    SECTION("search result")
    {
        tester.feed_input(CTRL_N CTRL_N CTRL_U "tw" ESC"[5~"); // Ctrl+U, prefix, history search.
        REQUIRE(g_tib->get_text() == "two");
    }
    SECTION("explicit entry")
    {
        g_tib->set_numeric_argument(2);
        expected = "two";
        expected_index = 1;
    }
    SECTION("zero argument")
    {
        g_tib->set_numeric_argument(0);
        expected = "one";
        expected_index = 0;
    }
    SECTION("negative argument")
    {
        g_tib->set_numeric_argument(-1);
        expected = "";
        pending = false;
    }
    SECTION("past end")
    {
        g_tib->set_numeric_argument(999);
        expected = "";
        expected_index = 3;
    }
    SECTION("last entry")
    {
        tester.feed_input(CTRL_N);
        expected = "";
        expected_index = 3;
    }
    SECTION("new line")
    {
        tester.feed_input(CTRL_N CTRL_N);
        expected = "";
        expected_index = 3;
    }
    SECTION("empty history")
    {
        clear_history();
        expected = "";
        expected_index = 0;
    }

    str_moveable accepted(g_tib->get_text().c_str());
    auto binding = g_tib->lookup_keyseq(tib::live_bindings, CTRL_O);
    REQUIRE(binding.is_func_name("operate-and-get-next"));
    REQUIRE(g_tib->dispatch(binding.sequence, binding.key, &binding.binding_target, &binding) == 0);
    REQUIRE(g_tib->is_done());
    REQUIRE(has_saved_history() == pending);
    str<> line;
    REQUIRE(editor->get_line(line));
    REQUIRE(line.equals(accepted.c_str()));

    // Starting the next prompt consumes the saved position exactly once.
    REQUIRE(editor->update());
    REQUIRE(!has_saved_history());
    REQUIRE(g_tib->get_text() == expected);
    REQUIRE(g_tib->get_caret() == g_tib->get_length());
    if (pending)
        REQUIRE(list->get_index() == expected_index);
}

//------------------------------------------------------------------------------
TEST_CASE("operate and get next replay")
{
    std::unique_ptr<history_list> owned_history;
    if (!history_list::get())
        owned_history = std::make_unique<history_list>();

    clear_history();
    MAKE_CLEANUP([]() { clear_history(); });

    history_list* list = history_list::get();
    list->add_history("one");
    list->add_history("two");
    list->add_history("three");
    list->reset_cursor();

    line_editor_tester tester;
    line_editor* editor = tester.get_editor();

    REQUIRE(editor->update());
    tester.feed_input(CTRL_P CTRL_P CTRL_P);

    for (const char* expected : { "one", "two", "three" })
    {
        REQUIRE(g_tib->get_text() == expected);
        auto binding = g_tib->lookup_keyseq(tib::live_bindings, CTRL_O);
        REQUIRE(g_tib->dispatch(binding.sequence, binding.key, &binding.binding_target, &binding) == 0);
        str<> line;
        REQUIRE(editor->get_line(line));
        REQUIRE(line.equals(expected));
        REQUIRE(has_saved_history());
        REQUIRE(editor->update());
        REQUIRE(!has_saved_history());
    }

    REQUIRE(g_tib->get_text().empty());
    REQUIRE(list->get_index() == list->length());
    REQUIRE(list->length() == 3);
}

//------------------------------------------------------------------------------
TEST_CASE("history preserve point")
{
    std::unique_ptr<history_list> owned_history;
    if (!history_list::get())
        owned_history = std::make_unique<history_list>();

    line_editor_tester tester;
    line_editor* editor = tester.get_editor();
    REQUIRE(editor->update());

    // Set after constructing the tester, because constructing rl_module
    // restores the initial values of config variables.
    const int32 old_preserve_point = _rl_history_preserve_point;
    _rl_history_preserve_point = 1;
    _rl_history_saved_point = -1;
    MAKE_CLEANUP([old_preserve_point]() {
        _rl_history_preserve_point = old_preserve_point;
        _rl_history_saved_point = -1;
        clear_history();
    });

    clear_history();
    history_list* list = history_list::get();
    list->add_history("one");
    list->add_history("two");
    list->add_history("three");
    list->reset_cursor();

    const auto accept_line = [editor]() {
        auto binding = g_tib->lookup_keyseq(tib::live_bindings, "\r");
        REQUIRE(binding.is_func_name("accept-line"));
        REQUIRE(g_tib->dispatch(binding.sequence, binding.key, &binding.binding_target, &binding) == 0);
        REQUIRE(g_tib->is_done());
        str<> line;
        REQUIRE(editor->get_line(line));
    };

    SECTION("disabled")
    {
        _rl_history_preserve_point = 0;
        tester.feed_input("abcdef" CTRL_A CTRL_F CTRL_P);
        REQUIRE(g_tib->get_text() == "three");
        REQUIRE(g_tib->get_caret() == g_tib->get_length());
    }

    SECTION("navigate")
    {
        tester.feed_input("abcdef" CTRL_A CTRL_F CTRL_P);
        REQUIRE(g_tib->get_text() == "three");
        REQUIRE(g_tib->get_caret() == 1);

        // The target column persists, even after moving the caret.
        tester.feed_input(CTRL_E CTRL_P);
        REQUIRE(g_tib->get_text() == "two");
        REQUIRE(g_tib->get_caret() == 1);

        tester.feed_input(CTRL_N);
        REQUIRE(g_tib->get_text() == "three");
        REQUIRE(g_tib->get_caret() == 1);

        // The new input line at the end of history puts the caret at the end.
        tester.feed_input(CTRL_N);
        REQUIRE(g_tib->get_text() == "abcdef");
        REQUIRE(g_tib->get_caret() == g_tib->get_length());
    }

    SECTION("clamp")
    {
        tester.feed_input("abcdef" CTRL_A CTRL_F CTRL_F CTRL_F CTRL_F CTRL_P);
        REQUIRE(g_tib->get_text() == "three");
        REQUIRE(g_tib->get_caret() == 4);

        tester.feed_input(CTRL_P);
        REQUIRE(g_tib->get_text() == "two");
        REQUIRE(g_tib->get_caret() == g_tib->get_length());
    }

    SECTION("at end")
    {
        tester.feed_input("abcdef" CTRL_P);
        REQUIRE(g_tib->get_text() == "three");
        REQUIRE(g_tib->get_caret() == g_tib->get_length());
    }

    SECTION("accept saves point")
    {
        tester.feed_input(CTRL_P CTRL_A CTRL_F CTRL_F);
        REQUIRE(g_tib->get_text() == "three");
        REQUIRE(g_tib->get_caret() == 2);
        accept_line();

        REQUIRE(editor->update());
        list->reset_cursor();
        REQUIRE(g_tib->get_text().empty());
        tester.feed_input(CTRL_P);
        REQUIRE(g_tib->get_text() == "three");
        REQUIRE(g_tib->get_caret() == 2);
    }

    SECTION("accept at end")
    {
        tester.feed_input("abc" CTRL_A CTRL_F CTRL_P);
        REQUIRE(g_tib->get_caret() == 1);
        tester.feed_input(CTRL_E);
        accept_line();

        REQUIRE(editor->update());
        list->reset_cursor();
        tester.feed_input(CTRL_P);
        REQUIRE(g_tib->get_text() == "three");
        REQUIRE(g_tib->get_caret() == g_tib->get_length());
    }
}

//------------------------------------------------------------------------------
TEST_CASE("yank history argument")
{
    std::unique_ptr<history_list> owned_history;
    if (!history_list::get())
        owned_history = std::make_unique<history_list>();

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    clear_history();
    MAKE_CLEANUP([]() { clear_history(); });
    history_list* list = history_list::get();
    list->add_history("old first oldest");
    list->add_history("echo \"two words\" older");
    list->add_history("cmd alpha newest");
    list->reset_cursor();

    const char* input = ESC".";
    const char* expected = "newest";
    SECTION("last") {}
    SECTION("nth default") { input = ESC"\x19"; expected = "alpha"; }
    SECTION("nth zero") { input = ESC"0" ESC"\x19"; expected = "cmd"; }
    SECTION("nth positive") { input = ESC"2" ESC"\x19"; }
    SECTION("nth negative") { input = ESC"-1" ESC"\x19"; expected = "alpha"; }
    SECTION("nth out of range") { input = ESC"9" ESC"\x19"; expected = ""; }
    SECTION("nth repeated inserts") { input = ESC"\x19" ESC"\x19"; expected = "alphaalpha"; }
    SECTION("last explicit argument") { input = ESC"0" ESC"."; expected = "cmd"; }
    SECTION("last cycles") { input = ESC"." ESC"."; expected = "older"; }
    SECTION("last retains argument") { input = ESC"1" ESC"." ESC"."; expected = "\"two words\""; }
    SECTION("last reverses") { input = ESC"." ESC"." ESC"-" ESC"."; }
    SECTION("last keeps direction") { input = ESC"." ESC"." ESC"." ESC"-" ESC"." ESC"."; }
    SECTION("last restarts after editing") { input = ESC"." " " ESC"."; expected = "newest newest"; }
    SECTION("last boundary") { input = "prefix " ESC"." ESC"." ESC"." ESC"."; expected = "prefix "; }
    SECTION("last recovers after failure") { input = ESC"." ESC"." ESC"." ESC"." ESC"-" ESC"."; expected = "oldest"; }
    SECTION("last undo") { input = "prefix " ESC"." ESC"." "\x1f"; expected = "prefix "; }
    SECTION("insert at caret") { input = "suffix" CTRL_A ESC"."; expected = "newestsuffix"; }
    SECTION("previous to recalled entry")
    {
        tester.feed_input(CTRL_P CTRL_U);
        expected = "older";
    }
    SECTION("empty history")
    {
        clear_history();
        expected = "";
    }

    const auto index = list->get_index();
    tester.set_input(input);
    tester.set_expected_output(expected);
    tester.run();
    REQUIRE(list->get_index() == index);
}

//------------------------------------------------------------------------------
// Emulates enough of a terminal to verify what ends up on the screen.  The
// cursor starts on the bottom row.
class screen_terminal_out : public test_terminal_out
{
public:
    screen_terminal_out(int32 rows) : m_rows(rows), m_y(rows - 1) {}

    void write(const char* text, size_t length) noexcept override
    {
        for (const char* const end = text + length; text < end;)
        {
            const char c = *(text++);
            if (c == '\r')
                m_x = 0;
            else if (c == '\n')
                line_feed();
            else if (c == '\b')
                m_x = max<int32>(m_x - 1, 0);
            else if (c == '\x1b' && text < end && *text == '[')
            {
                ++text;
                int32 n = 0;
                while (text < end && !(*text >= '@' && *text <= '~'))
                {
                    if (*text >= '0' && *text <= '9')
                        n = n * 10 + (*text - '0');
                    ++text;
                }
                if (text < end)
                    csi(*(text++), n);
            }
            else if (c == '\x1b' && text < end && *text == ']')
            {
                while (text < end && *text != '\a' && *text != '\\')
                    ++text;
                if (text < end)
                    ++text;
            }
            else if (uint8(c) >= ' ')
            {
                std::string& row = m_rows[m_y];
                if (row.length() <= size_t(m_x))
                    row.resize(m_x + 1, ' ');
                row[m_x++] = c;
            }
        }
    }

    // Returns the text of a row, counting up from the bottom row.
    std::string from_bottom(int32 index) const
    {
        std::string row = m_rows[m_rows.size() - 1 - index];
        while (!row.empty() && row.back() == ' ')
            row.pop_back();
        return row;
    }

    bool get_cursor_pos(int16& x, int16& y) const override
    {
        x = int16(m_x);
        y = int16(m_y);
        return true;
    }

    int32 cursor_from_bottom() const { return int32(m_rows.size()) - 1 - m_y; }

    void dump() const
    {
        for (const auto& row : m_rows)
            printf("|%s\n", row.c_str());
        printf("cursor %d,%d\n", m_x, m_y);
    }

private:
    void line_feed()
    {
        // Windows consoles return to the first column on LF, by default.
        m_x = 0;
        if (m_y + 1 < int32(m_rows.size()))
        {
            ++m_y;
            return;
        }
        m_rows.erase(m_rows.begin());
        m_rows.emplace_back();
    }

    void csi(char final, int32 n)
    {
        std::string& row = m_rows[m_y];
        switch (final)
        {
        case 'A':   m_y = max<int32>(m_y - max<int32>(n, 1), 0); break;
        case 'B':   m_y = min<int32>(m_y + max<int32>(n, 1), int32(m_rows.size()) - 1); break;
        case 'G':   m_x = max<int32>(n, 1) - 1; break;
        case 'K':   row.resize(min<size_t>(row.length(), m_x)); break;
        case 'J':
            row.resize(min<size_t>(row.length(), m_x));
            for (size_t i = m_y + 1; i < m_rows.size(); ++i)
                m_rows[i].clear();
            break;
        }
    }

    std::vector<std::string> m_rows;
    int32 m_x = 0;
    int32 m_y = 0;
};

//------------------------------------------------------------------------------
TEST_CASE("Prompt height changes at bottom of terminal")
{
    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    tester.feed_input("abc");

    screen_terminal_out screen(12);
    // Must run before screen is destroyed, since tester uses the terminal in
    // its destructor.
    MAKE_CLEANUP([](){
        clink_set_border(nullptr);
        reset_display_readline();
        tib::term_redirect(nullptr);
    });
    tib::term_redirect(&screen);

    // The short borders keep the rows easy to compare.
    tib::border_definition border;
    border.top = "=";
    border.bottom = "-";

    line_editor* const editor = tester.get_editor();

    // An earlier test may have enabled the suggestion list, which hides hints.
    setting* const hide_hints = settings::find("suggestionlist.hide_hints");
    hide_hints->set("false");
    MAKE_CLEANUP([hide_hints](){ hide_hints->set(); });

    for (const bool use_border : { false, true })
    {
        clink_set_border(use_border ? &border : nullptr);
        reset_display_readline();
        editor->set_prompt("one\n>", nullptr, true);
        force_comment_row("HINT");

        static const char* const c_prompts[] =
        {
            "one\ntwo\n>",
            "one\ntwo\nthree\nfour\n>",
            "one\ntwo\n>",
            ">",
            "one\ntwo\nthree\n>",
        };

        for (const char* prompt : c_prompts)
        {
            editor->set_prompt(prompt, nullptr, true);

            // Find the hint row; the prompt can move up when it shrinks.
            int32 hint = 0;
            while (hint < 11 && screen.from_bottom(hint) != "HINT")
                ++hint;

            auto dump = [&]() { printf("border %d, prompt '%s'\n", use_border, prompt); screen.dump(); };
            REQUIRE(screen.from_bottom(hint) == "HINT", dump);
            for (int32 i = 0; i < hint; ++i)
                REQUIRE(screen.from_bottom(i).empty(), dump);

            int32 row = hint + 1;
            if (use_border)
                REQUIRE(screen.from_bottom(row++).substr(0, 4) == "----", dump);
            REQUIRE(screen.cursor_from_bottom() == row, dump);
            REQUIRE(screen.from_bottom(row++).substr(0, 4) == ">abc", dump);
            if (use_border)
                REQUIRE(screen.from_bottom(row++).substr(0, 4) == "====", dump);

            // The rows of the prompt prefix are above the input.
            std::vector<std::string> prefix;
            const char* begin = prompt;
            for (const char* p = prompt; *p; ++p)
            {
                if (*p == '\n')
                {
                    prefix.emplace_back(begin, p - begin);
                    begin = p + 1;
                }
            }
            for (size_t i = prefix.size(); i--;)
                REQUIRE(screen.from_bottom(row++) == prefix[i], dump);
        }
    }
}

//------------------------------------------------------------------------------
TEST_CASE("Set prompt")
{
    class recording_terminal_out : public test_terminal_out
    {
    public:
        void write(const char* text, size_t length) noexcept override { output.append(text, length); }
        bool has(const char* text) const { return output.find(text) != std::string::npos; }
        std::string output;
    };

    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    tester.feed_input("abc");

    recording_terminal_out out;
    // Must run before out is destroyed, since tester uses the terminal in its
    // destructor.
    MAKE_CLEANUP([](){
        clink_set_color_overrides(nullptr);
        reset_display_readline();
        tib::term_redirect(nullptr);
    });
    tib::term_redirect(&out);

    line_editor* const editor = tester.get_editor();
    auto dump = [&]() { printf("%s\n", out.output.c_str()); };

    static const char c_prompt[] = "\x1b[32mone\x1b[m\n\x1b[33mtwo>";
    static const char c_rprompt[] = "\x1b[34mright";
    editor->set_prompt(c_prompt, c_rprompt, true);
    REQUIRE(out.has("one"), dump);
    REQUIRE(out.has("two>"), dump);
    REQUIRE(out.has("right"), dump);
    out.output.clear();

    SECTION("same prompt")
    {
        editor->set_prompt(c_prompt, c_rprompt, true);
        REQUIRE(out.output.empty(), dump);
    }

    SECTION("different color")
    {
        editor->set_prompt("\x1b[32mone\x1b[m\n\x1b[35mtwo>", c_rprompt, true);
        REQUIRE(out.has("one"), dump);
        REQUIRE(out.has("\x1b[35mtwo>"), dump);
    }

    SECTION("different right prompt")
    {
        editor->set_prompt(c_prompt, "\x1b[34mother", true);
        REQUIRE(out.has("two>"), dump);
        REQUIRE(out.has("other"), dump);
    }

    SECTION("markers are stripped")
    {
        // Scripts may still use Readline's convention for marking escape
        // codes.  The prompt is the same except for the markers.
        editor->set_prompt("\001\x1b[32m\002one\001\x1b[m\002\n\001\x1b[33m\002two>", "\001\x1b[34m\002right", true);
        REQUIRE(out.output.empty(), dump);
        REQUIRE(!strpbrk(g_prompt_prefix.c_str(), "\001\002"));
        REQUIRE(!strpbrk(g_prompt.c_str(), "\001\002"));
        REQUIRE(!strpbrk(g_rprompt.c_str(), "\001\002"));
        REQUIRE(!strpbrk(get_last_prompt(), "\001\002"));
    }

    SECTION("same prompt but different prompt background")
    {
        color_overrides overrides;
        overrides.prompt_bg = "44";
        clink_set_color_overrides(&overrides);
        editor->set_prompt(c_prompt, c_rprompt, true);
        REQUIRE(out.has("\x1b[0;44m"), dump);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("Count prompt lines")
{
    const int32 width = 40;
    auto text = [](int32 n, char c='x') { return std::string(n, c); };
    auto count = [width](const std::string& s) { return count_prompt_lines(s.c_str(), width, width); };

    REQUIRE(count_prompt_lines(nullptr, width, width) == 0);
    REQUIRE(count("") == 0);
    REQUIRE(count("\n") == 1);
    REQUIRE(count("\n\n") == 2);
    REQUIRE(count("one\r\ntwo\n") == 2);

    // Wrapping.
    REQUIRE(count(text(width) + "\n") == 1);
    REQUIRE(count(text(width + 1) + "\n") == 2);
    REQUIRE(count(text(width * 2) + "\n") == 2);
    REQUIRE(count(text(width * 2 + 1) + "\n") == 3);

    // Trailing spaces can wrap.
    REQUIRE(count("one" + text(width - 3, ' ') + "\n") == 1);
    REQUIRE(count("one" + text(width - 2, ' ') + "\n") == 2);

    // Text after the last newline.
    REQUIRE(count("one\ntwo") == 1);
    REQUIRE(count("one\n" + text(width)) == 1);
    REQUIRE(count("one\n" + text(width + 1)) == 2);

    // Escape codes don't take any space.
    REQUIRE(count("\x1b[32m" + text(width) + "\x1b[m\n") == 1);
    REQUIRE(count("\x1b]0;" + text(width) + "\a" + text(width) + "\n") == 1);

    // A wide character that doesn't fit at the end of a row wraps.
    REQUIRE(count(text(width - 2) + "\xe4\xb8\xad\n") == 1);
    REQUIRE(count(text(width - 1) + "\xe4\xb8\xad\n") == 2);

    // Tabs.
    REQUIRE(count("\t" + text(width - 8) + "\n") == 1);
    REQUIRE(count("\t" + text(width - 7) + "\n") == 2);

    // Reflow.  The expected values match what "clink reflowtest" observed.
    auto reflow = [width](const std::string& s, int32 new_width) { return count_prompt_lines(s.c_str(), width, new_width); };
    REQUIRE(reflow("\n\n", 35) == 2);
    REQUIRE(reflow(text(39) + "\n", 35) == 2);
    REQUIRE(reflow(text(39) + "\n", 50) == 1);
    REQUIRE(reflow(text(47) + "\n", 35) == 2);
    REQUIRE(reflow(text(47) + "\n", 50) == 1);

    // Reflow discards spaces before a newline.
    REQUIRE(reflow("abc" + text(36, ' ') + "\n", 35) == 1);
    REQUIRE(reflow("abc" + text(36, ' ') + "\n", 50) == 1);

    // Reflow keeps spaces in a row that wrapped.
    REQUIRE(reflow("abc" + text(44, ' ') + "\n", 35) == 2);
    REQUIRE(reflow("abc" + text(44, ' ') + "\n", 50) == 1);
    REQUIRE(reflow(text(40) + text(7, ' ') + "\n", 35) == 2);
    REQUIRE(reflow(text(40) + text(7, ' ') + "\n", 50) == 1);
}

//------------------------------------------------------------------------------
TEST_CASE("Prompt height changes below output")
{
    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    tester.feed_input("abc");

    screen_terminal_out screen(12);
    // Must run before screen is destroyed, since tester uses the terminal in
    // its destructor.
    MAKE_CLEANUP([](){
        reset_display_readline();
        tib::term_redirect(nullptr);
    });
    tib::term_redirect(&screen);

    line_editor* const editor = tester.get_editor();
    reset_display_readline();
    clink_write("out1\nout2\n", 10);

    struct prompt_rows
    {
        const char* prompt;
        std::vector<const char*> rows;      // From the bottom up.
    };

    const prompt_rows c_prompts[] =
    {
        { "a1\n>",              { ">abc", "a1" } },
        { "b1\nb2\nb3\nb4\n>",  { ">abc", "b4", "b3", "b2", "b1" } },
        { "c1\nc2\n>",          { ">abc", "c2", "c1" } },
        { ">",                  { ">abc" } },
        { "d1\nd2\nd3\n>",      { ">abc", "d3", "d2", "d1" } },
    };

    for (const auto& p : c_prompts)
    {
        editor->set_prompt(p.prompt, nullptr, true);

        auto dump = [&]() { printf("prompt '%s'\n", p.prompt); screen.dump(); };

        // The prompt can move up when it shrinks.
        int32 row = 0;
        while (row < 11 && screen.from_bottom(row).empty())
            ++row;

        for (const char* expected : p.rows)
            REQUIRE(screen.from_bottom(row++) == expected, dump);

        // Nothing is left over from the old prompt, and no output is lost.
        REQUIRE(screen.from_bottom(row++) == "out2", dump);
        REQUIRE(screen.from_bottom(row++) == "out1", dump);
        REQUIRE(screen.from_bottom(row++) == "", dump);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("Redisplay after output")
{
    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    tester.feed_input("abc");

    screen_terminal_out screen(12);
    // Must run before screen is destroyed, since tester uses the terminal in
    // its destructor.
    MAKE_CLEANUP([](){
        reset_display_readline();
        tib::term_redirect(nullptr);
    });
    tib::term_redirect(&screen);

    line_editor* const editor = tester.get_editor();
    reset_display_readline();
    editor->set_prompt("one\ntwo\n>", nullptr, true);

    auto dump = [&]() { screen.dump(); };
    auto verify = [&](std::initializer_list<const char*> rows)
    {
        int32 row = 0;
        for (const char* expected : rows)
            REQUIRE(screen.from_bottom(row++) == expected, dump);
    };

    // The same as what rl_buffer:refreshline() does.
    auto refresh = []() {
        defer_clear_lines(false);
        force_redisplay_readline();
        display_readline();
    };

    verify({ ">abc", "two", "one", "" });

    SECTION("still displayed")
    {
        refresh();
        verify({ ">abc", "two", "one", "" });
    }

    SECTION("transient")
    {
        editor->set_prompt("four\n$", nullptr, true, true);
        int32 row = 0;
        while (row < 11 && screen.from_bottom(row).empty())
            ++row;
        REQUIRE(screen.from_bottom(row) == "$abc", dump);
        REQUIRE(screen.from_bottom(row + 1) == "four", dump);
        REQUIRE(screen.from_bottom(row + 2) == "", dump);
    }

    SECTION("prompt ended")
    {
        // The same as using rl_buffer:beginoutput(), print(), and
        // rl_buffer:refreshline().
        end_prompt(1);
        clink_write("diag1\ndiag2\n", 12);
        refresh();
        verify({ ">abc", "two", "one", "diag2", "diag1", ">abc", "two", "one", "" });

        // Now it's displayed again.
        refresh();
        verify({ ">abc", "two", "one", "diag2", "diag1", ">abc", "two", "one", "" });
    }
}

//------------------------------------------------------------------------------
class printing_classifier : public word_classifier
{
public:
    void classify(const line_states& lines, word_classifications& classifications, bool test) override
    {
        if (m_text)
        {
            clink_write(m_text, int32(strlen(m_text)));
            forget_display();
            m_text = nullptr;
        }
    }

    const char* m_text = nullptr;
};

//------------------------------------------------------------------------------
TEST_CASE("Forget display")
{
    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    tester.feed_input("abc");

    printing_classifier classifier;
    line_editor* const editor = tester.get_editor();

    screen_terminal_out screen(12);
    // Must run before screen is destroyed, since tester uses the terminal in
    // its destructor.
    MAKE_CLEANUP([](){
        reset_display_readline();
        test_terminal_out::set_cursor_source(nullptr);
        tib::term_redirect(nullptr);
    });
    tib::term_redirect(&screen);
    test_terminal_out::set_cursor_source(&screen);

    reset_display_readline();
    editor->set_prompt("one\ntwo\n>", nullptr, true);

    auto dump = [&]() { screen.dump(); };
    auto print = [](const char* text) { clink_write(text, int32(strlen(text))); };

    // Verifies the rows from the bottom up, ignoring blank rows at the bottom.
    auto verify = [&](std::initializer_list<const char*> rows)
    {
        int32 row = 0;
        while (row < 11 && screen.from_bottom(row).empty())
            ++row;
        REQUIRE(screen.cursor_from_bottom() == row, dump);
        for (const char* expected : rows)
            REQUIRE(screen.from_bottom(row++) == expected, dump);
    };

    verify({ ">abc", "two", "one" });

    SECTION("print then forget")
    {
        print("\ndiag1\ndiag2\n");
        forget_display();
        maybe_redisplay_readline();
        verify({ ">abc", "two", "one", "diag2", "diag1", ">abc", "two", "one" });

        // Later updates are normal again.
        g_tib->insert_text("d");
        display_readline();
        verify({ ">abcd", "two", "one", "diag2", "diag1", ">abc" });
    }

    SECTION("forget then print")
    {
        forget_display();
        print("\ndiag1\ndiag2\n");
        maybe_redisplay_readline();
        verify({ ">abc", "two", "one", "diag2", "diag1", ">abc" });
    }

    SECTION("text")
    {
        print("\ndiag");
        forget_display("old marker");
        forget_display("marker");
        forget_display();
        maybe_redisplay_readline();
        verify({ ">abc", "two", "one", "marker", "diag", ">abc" });

        // The text is only printed once.
        forget_display();
        maybe_redisplay_readline();
        verify({ ">abc", "two", "one", ">abc", "two", "one", "marker" });
    }

    SECTION("no line feed")
    {
        print("\ndiag");
        forget_display();
        maybe_redisplay_readline();
        verify({ ">abc", "two", "one", "diag", ">abc" });
    }

    SECTION("prompt refilter")
    {
        print("\ndiag1\ndiag2\ndiag3\n");
        forget_display();
        editor->set_prompt("three\n>", nullptr, true);
        verify({ ">abc", "three", "diag3", "diag2", "diag1", ">abc" });
    }

    SECTION("transient prompt")
    {
        print("\ndiag1\ndiag2\ndiag3\n");
        forget_display();
        editor->set_prompt("$", nullptr, true, true);
        verify({ "$abc", "diag3", "diag2", "diag1", ">abc" });
    }

    SECTION("end prompt")
    {
        print("\ndiag1\ndiag2\ndiag3\n");
        forget_display();
        end_prompt(1);
        force_redisplay_readline();
        display_readline();
        verify({ ">abc", "two", "one", "", "diag3", "diag2", "diag1", ">abc" });
    }

    SECTION("resize")
    {
        print("\ndiag1\ndiag2\ndiag3\n");
        forget_display();
        resize_readline_display(g_prompt.c_str(), *g_rl_buffer, g_prompt.c_str(), g_rprompt.c_str());
        verify({ ">abc", "two", "one", "diag3", "diag2", "diag1", ">abc" });
    }

    SECTION("resize with no line feed")
    {
        print("\ndiag");
        forget_display();
        resize_readline_display(g_prompt.c_str(), *g_rl_buffer, g_prompt.c_str(), g_rprompt.c_str());
        verify({ ">abc", "two", "one", "diag", ">abc" });
    }

    SECTION("resize with nothing printed")
    {
        forget_display();
        resize_readline_display(g_prompt.c_str(), *g_rl_buffer, g_prompt.c_str(), g_rprompt.c_str());
        verify({ ">abc", "two", "one", ">abc", "two", "one" });
    }

    SECTION("resize after prompt ended")
    {
        // The display isn't forgotten, but nothing is displayed.
        end_prompt(1);
        print("diag");
        resize_readline_display(g_prompt.c_str(), *g_rl_buffer, g_prompt.c_str(), g_rprompt.c_str());
        verify({ ">abc", "two", "one", "diag", ">abc" });
    }

    SECTION("transient prompt with no line feed")
    {
        print("\ndiag");
        forget_display();
        editor->set_prompt("$", nullptr, true, true);
        verify({ "$abc", "diag", ">abc" });
    }

    SECTION("prompt already ended")
    {
        end_prompt(1);
        print("diag");
        forget_display("marker");

        // The same as what rl_buffer:refreshline() does.
        defer_clear_lines(false);
        force_redisplay_readline();
        display_readline();
        verify({ ">abc", "two", "one", "marker", "diag", ">abc" });
    }

    SECTION("classifier during resize")
    {
        editor->set_classifier(classifier);
        g_tib->insert_text("d");
        classifier.m_text = "diag1\ndiag2\n";
        resize_readline_display(g_prompt.c_str(), *g_rl_buffer, g_prompt.c_str(), g_rprompt.c_str());
        verify({ ">abcd", "two", "one", "diag2", "diag1", "" });
    }

    SECTION("classifier")
    {
        editor->set_classifier(classifier);
        g_tib->insert_text("d");
        classifier.m_text = "\ndiag1\ndiag2\n";
        display_readline();
        verify({ ">abcd", "two", "one", "diag2", "diag1", ">abc" });
    }
}
