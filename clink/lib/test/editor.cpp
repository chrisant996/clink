// Copyright (c) 2020 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "line_editor_tester.h"
#include "line_editor_integration.h"
#include "editor_module.h"
#include "line_state.h"
#include "word_collector.h"
#include "rl_integration.h"
#include "history_list.h"
#include "suggestions.h"
#include "clink_ctrlevent.h"
#include "clink_signal.h"

#include <core/array.h>
#include <core/os.h>
#include <core/settings.h>
#include <lib/display_readline.h>
#include <lib/line_buffer.h>
#include <lib/popup.h>
#include <lib/word_classifier.h>
#include <lua/lua_state.h>
#include <terminal/terminal.h>
#include <terminal/terminal_host.h>

#include <signal.h>
#include <string>
#include <vector>

extern line_buffer* g_rl_buffer;

extern "C" int _rl_screenwidth;
extern "C" int _rl_screenheight;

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
#undef ESC // Readline defines it as a character.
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
    // When columns is 0, the screen is infinitely wide.
    screen_terminal_out(int32 rows, int32 columns=0) : m_rows(rows), m_columns(columns), m_y(rows - 1) {}

    void write(const char* text, size_t length) noexcept override
    {
        for (const char* const end = text + length; text < end;)
        {
            char c = *(text++);
            if ((uint8(c) & 0xc0) == 0x80)
                continue; // UTF8 continuation byte.
            if (uint8(c) >= 0x80)
                c = '#'; // Non-ASCII characters are treated as 1 column.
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
                // Wrap when the next character is written, like a terminal.
                if (m_columns && m_x >= m_columns)
                    line_feed();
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

    // Returns the text of the rows from the top row through the last row that
    // isn't blank.
    std::vector<std::string> get_rows_text() const
    {
        std::vector<std::string> rows;
        for (int32 i = int32(m_rows.size()); i--;)
            rows.emplace_back(from_bottom(i));
        while (!rows.empty() && rows.back().empty())
            rows.pop_back();
        return rows;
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
        case 'H':   assert(!n); m_x = m_y = 0; break; // Only supports home.
        case 'K':   row.resize(min<size_t>(row.length(), m_x)); break;
        case 'J':
            if (n == 3)
                break; // There's no scrollback to clear.
            if (n == 2)
            {
                for (auto& r : m_rows)
                    r.clear();
                break;
            }
            row.resize(min<size_t>(row.length(), m_x));
            for (size_t i = m_y + 1; i < m_rows.size(); ++i)
                m_rows[i].clear();
            break;
        }
    }

    std::vector<std::string> m_rows;
    const int32 m_columns;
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
TEST_CASE("Terminal size")
{
    // Everything must use the size of the active terminal, not the size of the
    // console the tests are running in.  These sizes are unusual so they won't
    // match the console by accident.
    test_terminal_out::set_size(97, 33);
    MAKE_CLEANUP([](){ test_terminal_out::set_size(); });

    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);

    auto verify = [](int32 columns, int32 rows)
    {
        const tib::coord size = tib::get_terminal_size();
        auto dump = [&]()
        {
            printf("expected %dx%d, term %dx%d, tib %dx%d, readline %dx%d\n", columns, rows,
                   term_get_columns(), term_get_rows(), size.x, size.y, _rl_screenwidth, _rl_screenheight);
        };
        REQUIRE(term_get_columns() == columns, dump);
        REQUIRE(term_get_rows() == rows, dump);
        REQUIRE(size.x == columns, dump);
        REQUIRE(size.y == rows, dump);
        REQUIRE(_rl_screenwidth == columns, dump);
        REQUIRE(_rl_screenheight == rows, dump);

        str<> value;
        REQUIRE(os::get_env("COLUMNS", value));
        REQUIRE(atoi(value.c_str()) == columns);
        REQUIRE(os::get_env("LINES", value));
        REQUIRE(atoi(value.c_str()) == rows);
    };

    verify(97, 33);

    tester.feed_input("abc");
    force_redisplay_readline();
    display_readline();
    REQUIRE(g_tib->get_term_size().x == 97);
    REQUIRE(g_tib->get_term_size().y == 33);

    // The terminal is resized.
    test_terminal_out::set_size(61, 19);
    refresh_terminal_size();
    verify(61, 19);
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

//------------------------------------------------------------------------------
TEST_CASE("Redraw commands")
{
    typedef std::vector<std::string> rows;

    lua_state lua;
    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    tester.feed_input("abc");

    // Must happen after the editor has started, because that resets the key
    // tables.
    clink_bind("\\eZ", "redraw-current-line", emacs_table);
    clink_bind("\\eY", "clear-screen", emacs_table);
    clink_bind("\\eX", "clear-display", emacs_table);
    clink_bind("\\eW", "print-last-kbd-macro", emacs_table);

    screen_terminal_out screen(16);
    // Must run before screen is destroyed, since tester uses the terminal in
    // its destructor.
    MAKE_CLEANUP([](){
        for (const char* key : { "\\eZ", "\\eY", "\\eX", "\\eW", "\\eV" })
            clink_bind(key, nullptr, emacs_table);
        clink_set_border(nullptr);
        reset_display_readline();
        tib::term_redirect(nullptr);
    });
    tib::term_redirect(&screen);

    auto dump = [&]() { screen.dump(); };
    auto print = [](const char* text) { clink_write(text, int32(strlen(text))); };

    // Start with the prompt at the top of the screen.
    auto start = [&](const char* prompt) {
        print("\x1b[H\x1b[2J");
        reset_display_readline();
        tester.get_editor()->set_prompt(prompt, nullptr, false/*redisplay*/);
        force_redisplay_readline();
        display_readline();
    };

    start("one\ntwo\n>");
    REQUIRE(screen.get_rows_text() == rows({ "one", "two", ">abc" }), dump);

    SECTION("clear")
    {
        for (const char* key : { "\x1bY", "\x1bX" })
        {
            // Print a new prompt below some output.
            end_prompt(1);
            print("output\n");
            force_redisplay_readline();
            display_readline();
            REQUIRE(screen.get_rows_text() == rows({ "one", "two", ">abc", "output", "one", "two", ">abc" }), dump);

            tester.feed_input(key);
            REQUIRE(screen.get_rows_text() == rows({ "one", "two", ">abc" }), dump);
        }
    }

    SECTION("clear with numeric argument only refreshes")
    {
        end_prompt(1);
        print("output\n");
        force_redisplay_readline();
        display_readline();
        const rows before = screen.get_rows_text();

        tester.feed_input("\x1b" "1\x1bY");
        REQUIRE(screen.get_rows_text() == before, dump);
    }

    SECTION("refresh")
    {
        tib::border_definition border;
        border.top = "=";
        border.bottom = "-";

        for (const bool use_border : { false, true })
        {
            clink_set_border(use_border ? &border : nullptr);
            start("one\ntwo\n>");

            const rows before = screen.get_rows_text();
            const int32 cursor = screen.cursor_from_bottom();
            REQUIRE(before.size() == (use_border ? 5 : 3), dump);

            // Nothing changes, and the prompt isn't duplicated.
            tester.feed_input("\x1bZ");
            REQUIRE(screen.get_rows_text() == before, dump);
            REQUIRE(screen.cursor_from_bottom() == cursor, dump);

            // It repairs the input row if something else overwrote it.  The
            // cursor must return to where the display expects it to be.
            print("\rXXXXXXXXXX\x1b[5G");
            REQUIRE(screen.get_rows_text() != before, dump);
            tester.feed_input("\x1bZ");
            REQUIRE(screen.get_rows_text() == before, dump);
            REQUIRE(screen.cursor_from_bottom() == cursor, dump);
        }
    }

    SECTION("mark stays active")
    {
        g_tib->set_mark(1);

        // Verify that a command normally deactivates the mark.
        g_tib->set_mark_active(true);
        tester.feed_input(CTRL_E);
        REQUIRE(!g_tib->is_mark_active());

        for (const char* key : { "\x1bY", "\x1bX", "\x1bZ" })
        {
            g_tib->set_mark_active(true);
            tester.feed_input(key);
            REQUIRE(g_tib->is_mark_active());

            tester.feed_input(CTRL_E);
            REQUIRE(!g_tib->is_mark_active());
        }
    }

    SECTION("whole prompt after command output")
    {
        // The command only ends the prompt and prints; it doesn't request a
        // redisplay.
        tester.feed_input(CTRL_X "(d" CTRL_X ")");
        REQUIRE(screen.get_rows_text() == rows({ "one", "two", ">abcd" }), dump);
        tester.feed_input("\x1bW");
        REQUIRE(screen.get_rows_text() == rows({ "one", "two", ">abcd", "d", "one", "two", ">abcd" }), dump);
    }

    SECTION("whole prompt after error messages")
    {
        // A macro that invokes itself reports an error.
        clink_bind_macro("\\eV", "\\eV", emacs_table);
        tester.feed_input("\x1bV");
        rows actual = screen.get_rows_text();
        REQUIRE(actual.size() == 9, dump);
        REQUIRE(actual[4].find("Maximum macro execution depth exceeded") == 0, dump);
        actual[4] = "MESSAGE";
        REQUIRE(actual == rows({ "one", "two", ">abc", "", "MESSAGE", "", "one", "two", ">abc" }), dump);
    }

    SECTION("luafunc output isn't interrupted by the prompt")
    {
        // rl.invokecommand() can redisplay if a redisplay has been requested,
        // but rl_buffer:beginoutput() must not request one.
        REQUIRE_LUA_DO_STRING(lua, "\
            function test_output(rl_buffer) \
                rl_buffer:beginoutput() \
                clink.print('out1') \
                rl.invokecommand('beginning-of-line') \
                clink.print('out2') \
            end \
        ");
        REQUIRE(lua.call_lua_rl_global_function("test_output", nullptr));
        REQUIRE(screen.get_rows_text() == rows({ "one", "two", ">abc", "out1", "out2" }), dump);
        display_readline();
        REQUIRE(screen.get_rows_text() == rows({ "one", "two", ">abc", "out1", "out2", "one", "two", ">abc" }), dump);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("Refresh redraws suggestion list")
{
    setting* const autosuggest = settings::find("autosuggest.enable");
    REQUIRE(autosuggest);
    str_moveable previous_autosuggest;
    autosuggest->get(previous_autosuggest);
    REQUIRE(autosuggest->set("true"));
    MAKE_CLEANUP([&]() { autosuggest->set(previous_autosuggest.c_str()); });

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    clink_bind("\\eZ", "redraw-current-line", emacs_table);

    screen_terminal_out screen(16);
    // Must run before screen is destroyed, since tester uses the terminal in
    // its destructor.
    MAKE_CLEANUP([](){
        clink_bind("\\eZ", nullptr, emacs_table);
        reset_display_readline();
        tib::term_redirect(nullptr);
    });
    tib::term_redirect(&screen);

    reset_display_readline();
    tester.get_editor()->set_prompt("one\ntwo\n>", nullptr, false/*redisplay*/);
    force_redisplay_readline();
    display_readline();

    // An earlier test may have activated the suggestion list, and it stays
    // activated for later tests.  So restore it afterwards.
    tester.feed_input("ab");
    const bool was_active = is_suggestion_list_active(true/*even_if_hidden*/);
    auto toggle = [&]() { tester.feed_input("\x1bOQ"); };
    MAKE_CLEANUP([&]() {
        if (is_suggestion_list_active(true/*even_if_hidden*/) != was_active)
            toggle();
    });
    if (!was_active)
        toggle();
    REQUIRE(is_suggestion_list_active(false/*even_if_hidden*/));

    auto dump = [&]() { screen.dump(); };

    // Refreshing doesn't make an empty list appear.
    REQUIRE(get_suggestion_list_height() == 0);
    tester.feed_input("\x1bZ");
    REQUIRE(get_suggestion_list_height() == 0);

    suggestions list;
    list.set_line("ab");
    list.add("abc one", 0, "test", -1, 0, nullptr, -1);
    list.add("abc two", 0, "test", -1, 0, nullptr, -1);
    set_suggestions("ab", 0, &list);

    // First with no selected suggestion, then with a selected suggestion.
    for (const char* key : { "", "\x1b[B" })
    {
        tester.feed_input(key);
        REQUIRE(get_suggestion_list_height() == 3); // Header and two items.

        const std::vector<std::string> before = screen.get_rows_text();
        const int32 cursor = screen.cursor_from_bottom();

        // Overwrite the list, and return the cursor to where it was.
        int16 x, y;
        REQUIRE(screen.get_cursor_pos(x, y));
        str<> junk;
        junk.format("\nXXXXXXXXXX\nXXXXXXXXXX\nXXXXXXXXXX\x1b[3A\x1b[%dG", x + 1);
        clink_write(junk.c_str(), junk.length());
        REQUIRE(screen.get_rows_text() != before, dump);
        REQUIRE(screen.cursor_from_bottom() == cursor, dump);

        tester.feed_input("\x1bZ");
        REQUIRE(screen.get_rows_text() == before, dump);
        REQUIRE(screen.cursor_from_bottom() == cursor, dump);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("Prompt info")
{
    std::unique_ptr<history_list> owned_history;
    if (!history_list::get())
        owned_history = std::make_unique<history_list>();

    line_editor::desc desc(nullptr);
    line_editor_tester tester(desc, "&|", nullptr);
    tester.feed_input("abc");

    const int32 width = tib::get_terminal_size().x;
    screen_terminal_out screen(20, width);
    // Must run before screen is destroyed, since tester uses the terminal in
    // its destructor.
    MAKE_CLEANUP([](){
        clink_set_border(nullptr);
        init_display_readline();
        reset_display_readline();
        test_terminal_out::set_cursor_source(nullptr);
        tib::term_redirect(nullptr);
    });
    tib::term_redirect(&screen);
    test_terminal_out::set_cursor_source(&screen);

    tib::border_definition border;
    border.top = "=";
    border.bottom = "-";

    line_editor* const editor = tester.get_editor();

    // An earlier test may have enabled the suggestion list, which hides hints.
    setting* const hide_hints = settings::find("suggestionlist.hide_hints");
    hide_hints->set("false");
    MAKE_CLEANUP([hide_hints](){ hide_hints->set(); });

    // These are 0-based rows, calculated the same way as rl.getpromptinfo().
    int32 prompt_row = 0;
    int32 input_row = 0;
    int32 input_rows = 0;
    auto query = [&]()
    {
        const displayed_prompt& info = get_displayed_prompt();
        const int32 origin = 19 - screen.cursor_from_bottom() - info.cursor_row;
        prompt_row = origin - info.prefix_rows;
        input_row = origin + info.input_offset;
        input_rows = info.input_rows;
    };

    auto dump = [&]()
    {
        screen.dump();
        printf("prompt row %d, input row %d, input rows %d\n", prompt_row, input_row, input_rows);
    };
    auto row_text = [&](int32 row) { return (row >= 0 && row < 20) ? screen.from_bottom(19 - row) : std::string(); };
    auto has = [&](int32 row, const char* text) { return row_text(row).find(text) != std::string::npos; };

    auto set_prompt = [&](const char* prompt)
    {
        // Start in a new row.  Setting the same prompt again doesn't redisplay
        // it, so force it.
        clink_write("\nprevious\n", 10);
        init_display_readline();
        reset_display_readline();
        editor->set_prompt(prompt, nullptr, false);
        force_redisplay_readline();
        display_readline();
    };
    auto set_text = [](const char* text)
    {
        g_tib->remove_text(0, tib::textpos_t(g_tib->get_length()));
        g_tib->insert_text(text);
        display_readline();
    };

    // The second line of the prompt and the last line of the prompt both wrap.
    // The terminal width affects whether the last row has room for the input.
    const std::string wrapped = "line 1\nline 2" + std::string(width, 'x') + "\nlast" + std::string(width - 2, 'y') + ">";

    SECTION("wrapped")
    {
        for (const bool use_border : { false, true })
        {
            clink_set_border(use_border ? &border : nullptr);
            set_prompt(wrapped.c_str());
            query();
            REQUIRE(row_text(prompt_row) == "line 1", dump);
            REQUIRE(get_displayed_prompt().prefix_rows == 3, dump);
            REQUIRE(input_row == prompt_row + 3 + use_border + 1, dump);
            REQUIRE(has(input_row, ">abc"), dump);
            REQUIRE(input_rows == 1 + use_border, dump);
            REQUIRE(has(input_row + 1, "---") == use_border, dump);
        }
    }

    SECTION("sparse")
    {
        for (const bool use_border : { false, true })
        {
            clink_set_border(use_border ? &border : nullptr);
            set_prompt("\none\n>");
            query();
            REQUIRE(row_text(prompt_row - 1) == "previous", dump);
            REQUIRE(row_text(prompt_row) == "", dump);
            REQUIRE(row_text(prompt_row + 1) == "one", dump);
            REQUIRE(get_displayed_prompt().prefix_rows == 2, dump);
            REQUIRE(has(input_row, ">abc"), dump);
        }
    }

    SECTION("comment row")
    {
        for (const bool use_border : { false, true })
        {
            clink_set_border(use_border ? &border : nullptr);
            set_prompt("one\n>");
            force_comment_row("HINT");
            query();
            REQUIRE(row_text(prompt_row) == "one", dump);
            REQUIRE(input_rows == 1 + use_border, dump);
            REQUIRE(has(input_row + input_rows, "HINT"), dump);
        }
    }

    SECTION("ended")
    {
        for (const bool use_border : { false, true })
        {
            clink_set_border(use_border ? &border : nullptr);
            const std::string texts[] = { "abc", "abc" + std::string(width, 'z') };
            for (const auto& text : texts)
            {
                set_prompt("one\ntwo\n>");
                set_text(text.c_str());
                g_tib->set_caret(0);
                display_readline();
                query();
                const int32 rows = 1 + (text.length() > 3) + use_border;
                REQUIRE(input_rows == rows, dump);
                REQUIRE(row_text(prompt_row) == "one", dump);

                // The cursor is in the row after the input area, which isn't
                // tracked, so the rows are 1 greater than the actual rows.
                end_prompt(-1);
                query();
                REQUIRE(row_text(prompt_row - 1) == "one", dump);
                REQUIRE(has(input_row - 1, ">abc"), dump);
                REQUIRE(input_rows == rows, dump);

                // Other output isn't tracked, either.
                clink_write("1\n2\n3\n", 6);
                query();
                REQUIRE(row_text(prompt_row - 4) == "one", dump);
                REQUIRE(has(input_row - 4, ">abc"), dump);

                // Resetting forgets the prompt that ended.
                init_display_readline();
                reset_display_readline();
                query();
                REQUIRE(get_displayed_prompt().prefix.empty(), dump);
                REQUIRE(get_displayed_prompt().prompt.empty(), dump);
                REQUIRE(prompt_row == 19 - screen.cursor_from_bottom(), dump);
                REQUIRE(input_row == prompt_row, dump);
                REQUIRE(input_rows == 1, dump);
            }
        }
    }

    SECTION("signaled")
    {
        for (const bool use_border : { false, true })
        {
            clink_set_border(use_border ? &border : nullptr);
            set_prompt("one\n>");
            clink_set_signaled(SIGINT);
            clink_handle_signal(SIGINT);
            query();
            REQUIRE(row_text(prompt_row - 1) == "one", dump);
            REQUIRE(has(input_row - 1, ">"), dump);
        }
    }

    SECTION("signaled in the first of several rows")
    {
        for (const bool use_border : { false, true })
        {
            clink_set_border(use_border ? &border : nullptr);
            set_prompt("one\n>");
            set_text(("abc" + std::string(width * 2, 'z')).c_str());
            g_tib->set_caret(0);
            display_readline();
            clink_set_signaled(SIGINT);
            clink_handle_signal(SIGINT);
            query();
            REQUIRE(input_rows == 3 + use_border, dump);
            REQUIRE(row_text(prompt_row - 1) == "one", dump);
            // The cursor is below all of the input rows.
            REQUIRE(has(input_row - 1 + 2, "zzz"), dump);
            REQUIRE(19 - screen.cursor_from_bottom() == input_row - 1 + input_rows, dump);
        }
    }

    auto end_line_by_signal = [&](bool use_list, bool use_items)
    {
        const bool was_active = is_suggestion_list_active(true/*even_if_hidden*/);
        if (was_active != use_list)
            tester.feed_input("\x1bOQ");
        REQUIRE(is_suggestion_list_active(true/*even_if_hidden*/) == use_list);
        clink_set_border(nullptr);
        set_prompt("one\n>");
        set_text(("abc" + std::string(width * 2, 'z')).c_str());
        if (use_items)
        {
            suggestions list;
            list.set_line("abc");
            list.add("abc one", 0, "test", -1, 0, nullptr, -1);
            list.add("abc two", 0, "test", -1, 0, nullptr, -1);
            set_suggestions("abc", 0, &list);
            tester.feed_input("");
            REQUIRE(get_suggestion_list_height() == 3, dump);
        }
        g_tib->set_caret(0);
        display_readline();
        query();
        const int32 rows = input_rows;
        clink_set_signaled(SIGINT);
        editor->update();
        query();
        REQUIRE(input_rows == rows, dump);
        REQUIRE(has(input_row - 1 + 2, "zzz"), dump);
        REQUIRE(19 - screen.cursor_from_bottom() == input_row - 1 + input_rows, dump);
        // The suggestion list is erased.
        for (int32 row = 0; row < 20; ++row)
            REQUIRE(!has(row, "test(2)"), dump);
    };

    SECTION("signal erases the comment row")
    {
        clink_set_border(nullptr);
        set_prompt("one\n>");
        force_comment_row("HINT");
        query();
        REQUIRE(has(input_row + 1, "HINT"), dump);
        clink_set_signaled(SIGINT);
        clink_handle_signal(SIGINT);
        query();
        REQUIRE(has(input_row - 1, ">"), dump);
        REQUIRE(19 - screen.cursor_from_bottom() == input_row, dump);
        for (int32 row = input_row; row < 20; ++row)
            REQUIRE(row_text(row).empty(), dump);
    }

    SECTION("signal lands on the phantom row")
    {
        clink_set_border(nullptr);
        set_prompt("one\n>");
        set_text(std::string(width - 1, 'z').c_str());
        g_tib->clear_additional_lines();
        g_tib->display();
        REQUIRE(g_tib->get_displayed_row_counts().phantom, dump);
        g_tib->set_caret(0);
        g_tib->display();
        clink_set_signaled(SIGINT);
        clink_handle_signal(SIGINT);
        query();
        REQUIRE(input_rows == 1, dump);
        REQUIRE(has(input_row - 1, ">^Czzz"), dump);
        REQUIRE(19 - screen.cursor_from_bottom() == input_row, dump);
    }

    SECTION("signal while the caret is in the phantom row")
    {
        clink_set_border(nullptr);
        set_prompt("one\n>");
        set_text(std::string(width - 1, 'z').c_str());
        g_tib->clear_additional_lines();
        g_tib->display();
        REQUIRE(g_tib->get_displayed_row_counts().phantom, dump);
        clink_set_signaled(SIGINT);
        clink_handle_signal(SIGINT);
        query();
        // The signal character is in the row, so it isn't blank anymore.
        REQUIRE(input_rows == 2, dump);
        REQUIRE(has(input_row - 1, ">zzz"), dump);
        REQUIRE(row_text(input_row) == "^C", dump);
        REQUIRE(19 - screen.cursor_from_bottom() == input_row + 1, dump);
    }

    SECTION("signal ends the line, without a suggestion list")
    {
        end_line_by_signal(false, false);
    }

    SECTION("signal ends the line, with a suggestion list")
    {
        end_line_by_signal(true, false);
    }

    SECTION("signal ends the line, with items in the suggestion list")
    {
        end_line_by_signal(true, true);
    }

    SECTION("canceling a popup list redisplays the input line it covered")
    {
        // Avoid querying the console colors, which tests don't allow.
        setting* const popup_color = settings::find("color.popup");
        popup_color->set("cyan on black");
        MAKE_CLEANUP([popup_color](){ popup_color->set(); });

        clear_history();
        history_list::get()->add_history("item1");
        history_list::get()->add_history("item2");
        history_list::get()->reset_cursor();
        MAKE_CLEANUP([](){ clear_history(); });
        clink_bind("\\eZ", "clink-popup-history", emacs_table);
        MAKE_CLEANUP([](){ clink_bind("\\eZ", nullptr, emacs_table); });

        clink_set_border(nullptr);
        set_prompt("one\n>");
        set_text(("item" + std::string(width * 2, 'z')).c_str());
        g_tib->set_caret(0);
        display_readline();
        tester.feed_input("\x1bZ\x07");
        // Showing the popup list can scroll the screen, so find the input.
        query();
        REQUIRE(input_rows == 3, dump);
        REQUIRE(row_text(prompt_row) == "one", dump);
        REQUIRE(has(input_row, ">itemzzz"), dump);
        REQUIRE(row_text(input_row + 1) == std::string(width, 'z'), dump);
        REQUIRE(row_text(input_row + 2) == "zzzzz", dump);
    }

    SECTION("signal ends a popup list that covers the input line")
    {
        clink_set_border(nullptr);
        set_prompt("one\n>");
        set_text(("abc" + std::string(width * 2, 'z')).c_str());
        g_tib->set_caret(0);
        display_readline();
        query();
        const int32 rows = input_rows;

        // Avoid querying the console colors, which tests don't allow.
        setting* const popup_color = settings::find("color.popup");
        popup_color->set("cyan on black");
        MAKE_CLEANUP([popup_color](){ popup_color->set(); });

        // The signal ends the popup list as soon as it waits for input.
        static const char* const c_items[] = { "item1", "item2", "item3" };
        clink_set_signaled(SIGINT);
        const popup_results results = activate_text_list("POPUP", const_cast<const char**>(c_items), 3, 0, false/*has_columns*/, nullptr);
        REQUIRE(results.m_result == popup_result::cancel, dump);
        REQUIRE(clink_is_signaled() == SIGINT, dump);
        for (int32 row = 0; row < 20; ++row)
            REQUIRE(!has(row, "item"), dump);

        editor->update();
        query();
        REQUIRE(input_rows == rows, dump);
        REQUIRE(row_text(prompt_row - 1) == "one", dump);
        REQUIRE(has(input_row - 1, ">^Cczzz"), dump);
        REQUIRE(row_text(input_row) == std::string(width, 'z'), dump);
        REQUIRE(row_text(input_row + 1) == "zzzz", dump);
        REQUIRE(19 - screen.cursor_from_bottom() == input_row - 1 + input_rows, dump);
    }

    SECTION("full last row")
    {
        clink_set_border(nullptr);
        for (const bool reserve_comment_row : { false, true })
        {
            set_prompt("one\n>");
            set_text(std::string(width - 1, 'z').c_str());
            // Whether display_readline() reserves a comment row depends on
            // whether an input hint was ever shown, including by other tests.
            if (reserve_comment_row)
            {
                force_comment_row("HINT");
            }
            else
            {
                g_tib->clear_additional_lines();
                g_tib->display();
            }
            // It isn't a phantom row while the comment row is beneath it.
            REQUIRE(g_tib->get_displayed_row_counts().phantom == !reserve_comment_row, dump);
            query();
            REQUIRE(row_text(prompt_row) == "one", dump);
            REQUIRE(has(input_row, ">zzz"), dump);
            REQUIRE(input_rows == 2, dump);
            end_prompt(-1);
            query();
            REQUIRE(row_text(prompt_row - 1) == "one", dump);
            REQUIRE(has(input_row - 1, ">zzz"), dump);
            // Ending the prompt clears the comment row, and then the blank
            // row for the caret is a phantom row, which is erased.
            REQUIRE(input_rows == 1, dump);
            REQUIRE(19 - screen.cursor_from_bottom() == input_row, dump);
        }
    }

    SECTION("refresh after more output")
    {
        clink_set_border(nullptr);
        set_prompt("one\ntwo\n>");
        end_prompt(1);
        clink_write("output 1\noutput 2\n", 18);
        editor->set_prompt("three\n>", nullptr, true/*redisplay*/);
        query();
        REQUIRE(row_text(prompt_row) == "three", dump);
        REQUIRE(row_text(prompt_row - 1) == "output 2", dump);
        REQUIRE(row_text(prompt_row - 2) == "output 1", dump);
    }

    SECTION("scrolled by a list below the input")
    {
        clink_set_border(nullptr);
        set_prompt("one\n>");
        query();
        const int32 old_prompt_row = prompt_row;
        {
            resync_rl_cursor_pos resync;
            clink_write("\nlist\nlist\x1b[2A", 14);
        }
        query();
        // A reserved comment row absorbs one of the lines, so the exact number of
        // rows scrolled depends on whether an input hint was ever shown.
        REQUIRE(prompt_row < old_prompt_row, dump);
        REQUIRE(row_text(prompt_row) == "one", dump);
    }
}
