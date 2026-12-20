// Copyright (c) 2016 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h" // (so that VSCode can parse the macros, since it parses the wrong pch.h file)

#include "env_fixture.h"
#include "fs_fixture.h"
#include "line_editor_tester.h"

#include <core/base.h>
#include <core/globber.h>
#include <core/os.h>
#include <core/settings.h>
#include <core/str.h>
#include <lib/history_db.h>
#include <lib/history_list.h>
#include <lib/rl_integration.h>
#include <terminal/terminal.h>
#include <terminal/key_dispatcher.h>
#include <utils/app_context.h>

#include <initializer_list>

extern "C" {
#include <readline/history.h>
};

//------------------------------------------------------------------------------
#define CTRL_A "\x01"
#define CTRL_E "\x05"
#define CTRL_N "\x0e"
#define CTRL_P "\x10"
#define CTRL_R "\x12"
#define ESC    "\x1b"

//------------------------------------------------------------------------------
static const char* get_history_path()
{
    static str<> path;
    app_context::get()->get_history_path(path);
    return path.c_str();
}

//------------------------------------------------------------------------------
struct test_history_db
    : public history_db
{
    test_history_db()
    : history_db(::get_history_path(), app_context::get()->get_id(), true/*use_master_bank*/)
    {
        initialise();
    }

    template<size_t N>
    test_history_db(const char* (&history_lines)[N], bool apply_dupe_mode=true)
    : history_db(::get_history_path(), app_context::get()->get_id(), true/*use_master_bank*/)
    {
        initialise();
        for (const char* line : history_lines)
            add(line, apply_dupe_mode);
        load_history_list();
    }

    ~test_history_db()
    {
        clear_history();
    }

    uint32 get_master_length() const
    {
        return (uint32)m_master_len;
    }

    uint32 get_master_deleted_count() const
    {
        return (uint32)m_master_deleted_count;
    }

    uint32 get_master_dropped_count() const
    {
        return (uint32)m_master_dropped_count;
    }

    const char* get_master_tag() const
    {
        return m_master_ctag.get();
    }

    uint32 get_master_tag_size() const
    {
        return uint32(m_master_ctag.size());
    }

    void set_min_compact_threshold(size_t threshold)
    {
        m_min_compact_threshold = threshold;
    }

    bool remove_by_index(int32 index)
    {
        return remove(m_index_map[index]);
    }

    bool remove_direct(const char* line)
    {
        rollback<void *> revert(m_bank_handles[bank_session].m_handle_removals, nullptr);
        return remove(line);
    }
};

//------------------------------------------------------------------------------
static void strip_lf(char* line)
{
    while (line)
    {
        size_t len = strlen(line);
        if (!len)
            break;
        len--;
        if (line[len] != '\n')
            break;
        line[len] = '\0';
    }
}

//------------------------------------------------------------------------------
int32 count_files()
{
    globber file_iter("*");
    file_iter.hidden(true);

    int32 file_count = 0;
    for (str<1, false> unused; file_iter.next(unused); ++file_count);

    return file_count;
}

//------------------------------------------------------------------------------
template <typename T>
void expect_files(const std::initializer_list<T>& names, bool exclusive=true)
{
    for (const char* name : names)
    {
        REQUIRE(os::get_path_type(name) != os::path_type_invalid, [&] () {
            printf("Missing '%s'\n", name);
        });
    }

    if (exclusive)
        REQUIRE(count_files() == names.size());
}



//------------------------------------------------------------------------------
TEST_CASE("history db")
{
    const char* line_set0[] = {
        "line_set0_0", "line_set0_1", "line_set0_2", "line_set0_3",
        "line_set0_4", "line_set0_5", "line_set0_6", "line_set0_7",
    };

    const char* line_set1[] = {
        "line_set1_0", "line_set1_1", "line_set1_2", "line_set1_3",
    };

    const char* master_path = "clink_history";
    const char* session_path = "clink_history_493";
    const char* removals_path = "clink_history_493.removals";
    const char* alive_path = "clink_history_493~";

    // Start with an empty state dir.
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);
    REQUIRE(count_files() == 0);

    // This sets the state id to something explicit.
    static const char* env_desc[] = {
        "=clink.id", "493",
        nullptr
    };
    env_fixture env(env_desc);

    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    SECTION("Alive file")
    {
        // Shared
        settings::find("history.shared")->set("true");
        {
            test_history_db history;
            expect_files({master_path, alive_path});
        }
        expect_files({master_path});

        // Sessioned
        settings::find("history.shared")->set("false");
        {
            test_history_db history;
            expect_files({master_path, session_path, removals_path, alive_path});
        }
        expect_files({master_path});
    }

    SECTION("Shared")
    {
        settings::find("history.shared")->set("true");
        settings::find("history.dupe_mode")->set("add");

        int32 line_bytes = 0;

        // Write a lot of lines, check it only goes to main file.
        {
            test_history_db history;
            REQUIRE(count_files() == 2);

            while (line_bytes < 64 * 1024)
            {
                for (const char* line : line_set0)
                {
                    REQUIRE(history.add(line));
                    line_bytes += int32(strlen(line)) + 1; // +1 for \n
                }
            }

            REQUIRE(os::get_file_size(master_path) == line_bytes + history.get_master_tag_size());
        }

        // Clear the history.
        {
            test_history_db history;
            history.clear();
            REQUIRE(os::get_file_size(master_path) == 0 + history.get_master_tag_size());
        }

        REQUIRE(count_files() == 1);
    }

    SECTION("Sessioned")
    {
        settings::find("history.shared")->set("false");
        settings::find("history.dupe_mode")->set("add");

        int32 line_bytes = 0;
        {
            test_history_db history;
            REQUIRE(count_files() == 3);

            REQUIRE(history.add(line_set0[0]));
            line_bytes += int32(strlen(line_set0[0])) + 1;

            REQUIRE(count_files() == 3);
            REQUIRE(os::get_file_size(session_path) == line_bytes);
            REQUIRE(os::get_file_size(master_path) == 0 + history.get_master_tag_size());

            line_bytes += history.get_master_tag_size(); // because reap()
        }

        REQUIRE(count_files() == 1);
        REQUIRE(os::get_file_size(master_path) == line_bytes);
    }

    SECTION("Sessioned erase_prev")
    {
        settings::find("history.shared")->set("false");
        settings::find("history.dupe_mode")->set("erase_prev");

        int32 line_bytes = 0;
        {
            test_history_db history;
            REQUIRE(count_files() == 4);

            REQUIRE(history.add(line_set0[0]));
            line_bytes += int32(strlen(line_set0[0])) + 1;

            REQUIRE(count_files() == 4);
            REQUIRE(os::get_file_size(session_path) == line_bytes);
            REQUIRE(os::get_file_size(removals_path) == 0 + history.get_master_tag_size());
            REQUIRE(os::get_file_size(master_path) == 0 + history.get_master_tag_size());

            line_bytes += history.get_master_tag_size(); // because reap()
        }

        REQUIRE(count_files() == 1);
        REQUIRE(os::get_file_size(master_path) == line_bytes);

        {
            int32 session_bytes = 0;

            test_history_db history;
            REQUIRE(count_files() == 4);

            REQUIRE(history.add(line_set0[0]));
            session_bytes += int32(strlen(line_set0[0])) + 1;

            REQUIRE(count_files() == 4);
            REQUIRE(os::get_file_size(session_path) == session_bytes);
            REQUIRE(os::get_file_size(removals_path) == 3 + history.get_master_tag_size());
            REQUIRE(os::get_file_size(master_path) == line_bytes);

            line_bytes += session_bytes; // because reap()
        }

        REQUIRE(count_files() == 1);
        REQUIRE(os::get_file_size(master_path) == line_bytes);

    }

    SECTION("line iter")
    {
        str<> lines;
        for (char i = 0; i < 8; ++i)
        {
            char c = 'a' + (i * 2);
            char line[] = { c, char(c + 1), '\n', 0 };
            lines << line;
        }

        FILE* out = fopen(session_path, "wb");
        fwrite(lines.c_str(), lines.length(), 1, out);
        fclose(out);

        test_history_db history;

        char buffer[256];
        str_iter line;
        int32 j = 0;
        for (int32 i = 0; i < sizeof_array(buffer); ++i)
        {
            history_db::iter iter = history.read_lines(buffer, i);
            char c = 'a';
            while (iter.next(line))
            {
                size_t line_length = line.length();
                REQUIRE(line_length == 1 || line_length == 2);

                REQUIRE(line.get_pointer()[0] == c++);
                if (line_length == 2)
                    REQUIRE(line.get_pointer()[1] == c++);
            }
        }
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history list")
{
    // Start with an empty state dir.
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);

    // This sets the state id to something explicit.
    static const char* env_desc[] = {
        "=clink.id", "493",
        nullptr
    };
    env_fixture env(env_desc);

    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    // Here be the tests.
    SECTION("Navigation")
    {
        static const char* history_lines[] = {
            "cmd1 arg1 arg2 arg3 arg4",
            "cmd2 arg1 arg2 arg3 arg4 extra",
            "cmd3 arg1 arg2 arg3 arg4",
        };

        test_history_db history(history_lines);

        line_editor_tester tester;

        SECTION("Ctrl-P 1")
        {
            tester.set_input(CTRL_P);
            tester.set_expected_output(history_lines[2]);
            tester.run();
        }

        SECTION("Ctrl-P 2")
        {
            tester.set_input(CTRL_P CTRL_P);
            tester.set_expected_output(history_lines[1]);
            tester.run();
        }

        SECTION("Ctrl-P 3")
        {
            tester.set_input(CTRL_P CTRL_P CTRL_P);
            tester.set_expected_output(history_lines[0]);
            tester.run();
        }

        SECTION("Ctrl-P 4")
        {
            tester.set_input(CTRL_P CTRL_P CTRL_P CTRL_P);
            tester.set_expected_output(history_lines[0]);
            tester.run();
        }

        SECTION("Ctrl-N 1")
        {
            tester.set_input("abc" CTRL_P CTRL_N);
            tester.set_expected_output("abc");
            tester.run();
        }

        SECTION("Ctrl-N 2")
        {
            tester.set_input(CTRL_P CTRL_P CTRL_P CTRL_P CTRL_N);
            tester.set_expected_output(history_lines[1]);
            tester.run();
        }
    }

    SECTION("Anchored")
    {
        static const char* history_lines[] = {
            "cmd first",
            "other cmd middle",
            "cmd second",
            "other latest",
        };

        test_history_db history(history_lines);

        line_editor_tester tester;

        MAKE_CLEANUP([]() {
            clink_bind("\\eZ", nullptr, emacs_table);
            clink_bind("\\eY", nullptr, emacs_table);
        });
        clink_bind("\\eZ", "history-search-backward", emacs_table);
        clink_bind("\\eY", "history-search-forward", emacs_table);

        SECTION("Backward 1")
        {
            tester.set_input("cmd" ESC"Z");
            tester.set_expected_output(history_lines[2]);
            tester.run();
        }

        SECTION("Backward 2")
        {
            tester.set_input("cmd" ESC"Z" ESC"Z");
            tester.set_expected_output(history_lines[0]);
            tester.run();
        }

        SECTION("Forward")
        {
            tester.set_input("cmd" ESC"Z" ESC"Z" ESC"Y");
            tester.set_expected_output(history_lines[2]);
            tester.run();
        }
    }

    SECTION("Substring")
    {
        static const char* history_lines[] = {
            "first arg",
            "unrelated middle",
            "second arg",
            "unrelated latest",
        };

        test_history_db history(history_lines);

        line_editor_tester tester;

        MAKE_CLEANUP([]() {
            clink_bind("\\eZ", nullptr, emacs_table);
            clink_bind("\\eY", nullptr, emacs_table);
        });
        clink_bind("\\eZ", "history-substring-search-backward", emacs_table);
        clink_bind("\\eY", "history-substring-search-forward", emacs_table);

        SECTION("Backward 1")
        {
            tester.set_input("arg" ESC"Z");
            tester.set_expected_output(history_lines[2]);
            tester.run();
        }

        SECTION("Backward 2")
        {
            tester.set_input("arg" ESC"Z" ESC"Z");
            tester.set_expected_output(history_lines[0]);
            tester.run();
        }

        SECTION("Forward")
        {
            tester.set_input("arg" ESC"Z" ESC"Z" ESC"Y");
            tester.set_expected_output(history_lines[2]);
            tester.run();
        }
    }

    SECTION("Search")
    {
        static const char* history_lines[] = {
            "cmd1 arg1 arg2 arg3 arg4",
            "cmd2 arg1 arg2 arg3 arg4 extra",
            "cmd3 arg1 arg2 arg3 arg4",
        };

        test_history_db history(history_lines);

        line_editor_tester tester;

        SECTION("Ctrl-R Ctrl-E")
        {
            tester.set_input(CTRL_R "extra" CTRL_E);
            tester.set_expected_output(history_lines[1]);
            tester.run();
        }

        SECTION("Ctrl-R Ctrl-A")
        {
            tester.set_input(CTRL_R "cmd1" CTRL_A);
            tester.set_expected_output(history_lines[0]);
            tester.run();
        }

        SECTION("Ctrl-R <Esc>")
        {
            tester.set_input(CTRL_R "cmd2" ESC);
            tester.set_expected_output(history_lines[1]);
            tester.run();
        }

        SECTION("Ctrl-R <Home>")
        {
            char kh_cap[] = "kh";
            char* kh = tgetstr(kh_cap, nullptr);

            str<> input;
            input << CTRL_R << "cmd2" << kh;

            tester.set_input(input.c_str());
            tester.set_expected_output(history_lines[1]);
            tester.run();
        }
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history list non-incremental search")
{
    // Start with an empty state dir.
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);

    // This sets the state id to something explicit.
    static const char* env_desc[] = {
        "=clink.id", "493",
        nullptr
    };
    env_fixture env(env_desc);

    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    static const char* history_lines[] = {
        "first arg",
        "unrelated middle",
        "second arg",
        "unrelated latest",
    };

    test_history_db history(history_lines);
    line_editor_tester tester;

    MAKE_CLEANUP([]() {
        clink_bind("\\eZ", nullptr, emacs_table);
        clink_bind("\\eY", nullptr, emacs_table);
    });
    clink_bind("\\eZ", "non-incremental-reverse-search-history-again", emacs_table);
    clink_bind("\\eY", "non-incremental-forward-search-history-again", emacs_table);

    SECTION("Reverse uses the supplied substring")
    {
        tester.set_input("original" ESC "p" "arg\r");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }

    SECTION("Reverse starts at the current history entry")
    {
        tester.set_input(CTRL_P CTRL_P ESC "p" "arg\r");
        tester.set_expected_output(history_lines[0]);
        tester.run();
    }

    SECTION("Forward")
    {
        tester.set_input(CTRL_P CTRL_P CTRL_P CTRL_P ESC "n" "arg\r");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }

    SECTION("Reverse numeric argument")
    {
        tester.set_input(ESC "2" ESC "p" "arg\r");
        tester.set_expected_output(history_lines[0]);
        tester.run();
    }

    SECTION("Negative numeric argument reverses direction")
    {
        tester.set_input(CTRL_P CTRL_P CTRL_P CTRL_P ESC "-1" ESC "p" "arg\r");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }

    SECTION("Forward numeric argument")
    {
        tester.set_input(CTRL_P ESC "-2" ESC "n" "arg\r");
        tester.set_expected_output(history_lines[0]);
        tester.run();
    }

    SECTION("Reverse again reuses the previous search without prompting")
    {
        tester.set_input(ESC "p" "arg\r" ESC "Z");
        tester.set_expected_output(history_lines[0]);
        tester.run();
    }

    SECTION("Forward again reuses the previous search without prompting")
    {
        tester.set_input(ESC "p" "arg\r" ESC "Z" ESC "Y");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }

    SECTION("Reverse again without a previous search leaves the line unchanged")
    {
        tester.set_input("original" ESC "Z");
        tester.set_expected_output("original");
        tester.run();
    }

    SECTION("Forward again without a previous search leaves the line unchanged")
    {
        tester.set_input(CTRL_P ESC "Y");
        tester.set_expected_output(history_lines[3]);
        tester.run();
    }

    SECTION("Reverse again honors a numeric argument")
    {
        REQUIRE(history.add("third arg"));
        history.load_history_list();
        tester.set_input(ESC "p" "arg\r" ESC "2" ESC "Z");
        tester.set_expected_output(history_lines[0]);
        tester.run();
    }

    SECTION("Forward again honors a numeric argument")
    {
        REQUIRE(history.add("third arg"));
        history.load_history_list();
        tester.set_input(ESC "p" "arg\r" ESC "2" ESC "Z" ESC "2" ESC "Y");
        tester.set_expected_output("third arg");
        tester.run();
    }

    SECTION("Reverse again with a negative argument searches forward")
    {
        tester.set_input(ESC "p" "arg\r" ESC "Z" ESC "-1" ESC "Z");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }

    SECTION("Forward again with a negative argument searches backward")
    {
        tester.set_input(ESC "p" "arg\r" ESC "-1" ESC "Y");
        tester.set_expected_output(history_lines[0]);
        tester.run();
    }

    SECTION("Again keeps the search after editing the input line")
    {
        tester.set_input(ESC "p" "arg\r" CTRL_E " extra" ESC "Z");
        tester.set_expected_output(history_lines[0]);
        tester.run();
    }

    SECTION("Again with no further match keeps the current line")
    {
        tester.set_input(ESC "p" "arg\r" ESC "Z" ESC "Z");
        tester.set_expected_output(history_lines[0]);
        tester.run();
    }

    SECTION("Empty input leaves the current line unchanged")
    {
        tester.set_input(ESC "p" "arg\r" ESC "p" "\r");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }

    SECTION("Uses the entire parameter regardless of caret position")
    {
        tester.set_input("original" ESC "p" "arg" CTRL_A "\r");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }

    SECTION("Cancel restores the original text and caret")
    {
        tester.set_input("original" CTRL_A ESC "p" "arg\x07" "x");
        tester.set_expected_output("xoriginal");
        tester.run();
    }

    SECTION("Backspace on an empty parameter cancels")
    {
        tester.set_input("original" ESC "p" "\x08");
        tester.set_expected_output("original");
        tester.run();
    }

    SECTION("No match restores the original text and caret")
    {
        tester.set_input("original" CTRL_A ESC "p" "missing\r" "x");
        tester.set_expected_output("xoriginal");
        tester.run();
    }

    SECTION("Returning to the new line restores its text")
    {
        tester.set_input("original" ESC "p" "arg\r" CTRL_N CTRL_N);
        tester.set_expected_output("original");
        tester.run();
    }

    SECTION("Undo does not undo navigating to the found entry")
    {
        tester.set_input("original" ESC "p" "arg\r" "\x1f");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }

    SECTION("Returning to the new line restores its undo history")
    {
        tester.set_input("original" ESC "p" "arg\r" CTRL_N CTRL_N "\x1f");
        tester.set_expected_output("");
        tester.run();
    }

    SECTION("New input replaces the previous search string")
    {
        tester.set_input(ESC "p" "arg\r" ESC "p" "middle\r");
        tester.set_expected_output(history_lines[1]);
        tester.run();
    }

    SECTION("Line feed accepts the parameter")
    {
        tester.set_input(ESC "p" "arg\n");
        tester.set_expected_output(history_lines[2]);
        tester.run();
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history list search bounds")
{
    std::unique_ptr<history_list> owned_history;
    if (!history_list::get())
        owned_history = std::make_unique<history_list>();
    auto* list = history_list::get();
    MAKE_CLEANUP([&]() { list->clear(); });

    const struct {
        const char* line;
        const char* needle;
        int32 caret;
        int32 direction;
        bool next;
        int32 begin;
        int32 end;
    } cases[] = {
        { "arg arg", "arg", 4, -1, false, 4, 7 },
        { "arg arg", "arg", 4, -1, true,  0, 3 },
        { "arg arg", "arg", 0, -1, true, -1, 0 },
        { "arg arg", "arg", 0,  1, false, 0, 3 },
        { "arg arg", "arg", 0,  1, true,  4, 7 },
        { "arg arg", "arg", 7,  1, false, -1, 0 },
        { "caf\xc3\xa9 caf\xc3\xa9", "\xc3\xa9 c", 3, -1, false, 3, 7 },
        { "caf\xc3\xa9 caf\xc3\xa9", "\xc3\xa9 c", 3, -1, true, -1, 0 },
        { "caf\xc3\xa9 caf\xc3\xa9", "\xc3\xa9",   3,  1, true, 9, 11 },
    };
    for (const auto& entry : cases)
    {
        list->clear();
        REQUIRE(list->add_history(entry.line));
        history_searcher searcher;
        searcher.init(*list, "", entry.caret, history_search_mode::incremental);
        searcher.init(*list, entry.needle, entry.caret, history_search_mode::incremental, false/*start_new*/);
        int32 begin;
        int32 end;
        const auto found = searcher.search(*list, 0, entry.direction, begin, end, entry.next);
        REQUIRE(found == (entry.begin < 0 ? -1 : 0));
        REQUIRE(begin == max(0, entry.begin));
        REQUIRE(end == entry.end);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history searcher invalidates state when list changes")
{
    std::unique_ptr<history_list> owned_history;
    if (!history_list::get())
        owned_history = std::make_unique<history_list>();
    auto* list = history_list::get();
    MAKE_CLEANUP([&]() { list->clear(); });

    const char* lines[] = { "x arg", "x arg", "y" };
    list->clear();
    for (const char* line : lines)
        REQUIRE(list->add_history(line));

    history_searcher searcher;
    searcher.init(*list, "arg", 0, history_search_mode::noninc);

    int32 begin;
    int32 end;
    REQUIRE(searcher.search(*list, list->length(), -1, begin, end) == 1);

    // Continuing skips duplicates of the last found line.
    REQUIRE(searcher.search(*list, 1, -1, begin, end) == -1);

    // After the entries change, the last found line is no longer valid, so
    // nothing is skipped; but the needle is retained.
    REQUIRE(list->add_history("z"));
    searcher.init(*list, nullptr, 0, history_search_mode::noninc, false/*start_new*/);
    REQUIRE(searcher.has_search_string());
    REQUIRE(searcher.search(*list, 1, -1, begin, end) == 0);
    REQUIRE(begin == 2);

    // After the list is cleared, the needle is discarded as well.
    list->clear();
    {
        auto xact = list->start_transaction();
        for (const char* line : lines)
            REQUIRE(list->add_history(line));
    }
    searcher.init(*list, nullptr, 0, history_search_mode::noninc, false/*start_new*/);
    REQUIRE(!searcher.has_search_string());
    REQUIRE(searcher.search(*list, list->length(), -1, begin, end) == -1);
}

//------------------------------------------------------------------------------
TEST_CASE("history list search preserves redo without a match")
{
    std::unique_ptr<history_list> owned_history;
    if (!history_list::get())
        owned_history = std::make_unique<history_list>();
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    tester.feed_input("draft\x1f");
    REQUIRE(g_tib->get_text().empty());
    tester.feed_input(CTRL_R "\n");
    REQUIRE(g_tib->redo());
    REQUIRE(g_tib->get_text() == "draft");
}

//------------------------------------------------------------------------------
TEST_CASE("history entries have separate undo histories")
{
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);
    static const char* env_desc[] = { "=clink.id", "493", nullptr };
    env_fixture env(env_desc);
    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    static const char* history_lines[] = {
        "b1",
        "b2 long",
        "unrelated",
    };
    test_history_db history(history_lines);
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    auto* list = history_list::get();

#define PGUP ESC "[5~"
#define PGDN ESC "[6~"

    SECTION("Edits to an entry are kept when navigating away and back")
    {
        tester.feed_input(CTRL_P " edit");
        REQUIRE(g_tib->get_text() == "unrelated edit");
        REQUIRE(list->is_live_modified());
        REQUIRE(list->is_modified(2));
        REQUIRE(strcmp(list->get_line(2, history_text::navigation), "unrelated edit") == 0);

        tester.feed_input(CTRL_P);
        REQUIRE(g_tib->get_text() == "b2 long");
        REQUIRE(!list->is_live_modified());
        REQUIRE(list->is_modified(2));
        REQUIRE(strcmp(list->get_line(2, history_text::navigation), "unrelated edit") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::general), "unrelated edit") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "unrelated") == 0);

        tester.feed_input(CTRL_N);
        REQUIRE(g_tib->get_text() == "unrelated edit");
        REQUIRE(list->is_live_modified());
        tester.feed_input("\x1f");
        REQUIRE(g_tib->get_text() == "unrelated");
        REQUIRE(!list->is_live_modified());

        // An entry undone back to its original text doesn't keep its undo
        // history.
        tester.feed_input(CTRL_P);
        REQUIRE(!list->is_modified(2));
        REQUIRE(strcmp(list->get_line(2, history_text::navigation), "unrelated") == 0);
    }

    const auto check_text_mode = [&](history_text mode, bool navigation_edited, bool general_edited) {
        const history_text previous = g_history_original_text;
        MAKE_CLEANUP([previous]() { g_history_original_text = previous; });
        g_history_original_text = mode;

        const auto expected = [](bool edited) { return edited ? "unrelated zzz" : "unrelated"; };

        // Stored edits.
        tester.feed_input(CTRL_P " zzz" CTRL_P);
        REQUIRE(g_tib->get_text() == "b2 long");
        REQUIRE(strcmp(list->get_line(2, history_text::navigation), expected(navigation_edited)) == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::general), expected(general_edited)) == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "unrelated") == 0);

        // Live edits.
        tester.feed_input(CTRL_N);
        REQUIRE(g_tib->get_text() == "unrelated zzz");
        REQUIRE(strcmp(list->get_line(2, history_text::navigation), expected(navigation_edited)) == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::general), expected(general_edited)) == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "unrelated") == 0);

        // Searching from the new input line finds the edited text only if
        // navigation sees it.
        tester.feed_input(CTRL_N "new" CTRL_R "zzz");
        REQUIRE(g_tib->get_text() == (navigation_edited ? "unrelated zzz" : "new"));
        tester.feed_input("\x07");
        REQUIRE(g_tib->get_text() == "new");
    };

    SECTION("Edited text everywhere")
    {
        check_text_mode(history_text::original, true, true);
    }

    SECTION("Edited text for navigation, original text elsewhere")
    {
        check_text_mode(history_text::general, true, false);
    }

    SECTION("Original text everywhere")
    {
        check_text_mode(history_text::navigation, false, false);
    }

    SECTION("The new input line keeps its text and undo history")
    {
        tester.feed_input("draft" CTRL_P);
        REQUIRE(g_tib->get_text() == "unrelated");
        REQUIRE(list->get_saved_entry());
        REQUIRE(strcmp(list->get_saved_entry()->m_line.get(), "draft") == 0);
        tester.feed_input(CTRL_N);
        REQUIRE(g_tib->get_text() == "draft");
        REQUIRE(!list->get_saved_entry());
        tester.feed_input("\x1f");
        REQUIRE(g_tib->get_text().empty());
    }

    SECTION("Navigating is not undoable")
    {
        tester.feed_input("draft" CTRL_P "\x1f");
        REQUIRE(g_tib->get_text() == "unrelated");
        REQUIRE(!list->is_live_modified());
    }

    SECTION("Ending the edit reverts only the live entry")
    {
        tester.feed_input(CTRL_P CTRL_P " x" CTRL_N " y");
        REQUIRE(list->is_modified(1));
        REQUIRE(list->is_modified(2));
        reset_tib();
        REQUIRE(!list->is_modified(2));
        REQUIRE(list->is_modified(1));
        REQUIRE(strcmp(list->get_line(1, history_text::general), "b2 long x") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::general), "unrelated") == 0);
        REQUIRE(!list->get_saved_entry());

        // Clearing the list discards the remaining edits.
        list->clear();
        REQUIRE(list->length() == 0);
    }

    SECTION("Removing the live entry discards its edits when leaving it")
    {
        tester.feed_input(CTRL_P CTRL_P " x");
        REQUIRE(list->is_live_modified());
        REQUIRE(list->remove_history(1));
        REQUIRE(!list->is_live_modified());
        REQUIRE(list->get_live_index() < 0);
        REQUIRE(g_tib->get_text() == "b2 long x");
        tester.feed_input(CTRL_N);
        REQUIRE(g_tib->get_text() == "unrelated");
        REQUIRE(!list->is_modified(0));
        REQUIRE(!list->is_modified(1));
    }

    SECTION("Searching after shortening an entry keeps its original text")
    {
        // Readline could lose the original text of an entry in this sequence.
        tester.feed_input(PGUP PGUP);
        REQUIRE(g_tib->get_text() == "b2 long");
        tester.feed_input("\x08\x08\x08\x08\x08\x08");
        REQUIRE(g_tib->get_text() == "b");
        tester.feed_input(PGUP PGUP PGUP);
        REQUIRE(g_tib->get_text() == "b1");
        tester.feed_input(CTRL_A "\x06" PGUP "\x1f"); // Home, Right, search, undo.
        REQUIRE(g_tib->get_text() == "b1");
        REQUIRE(list->is_modified(1));
        REQUIRE(strcmp(list->get_line(1, history_text::original), "b2 long") == 0);

        tester.feed_input(CTRL_N);
        REQUIRE(g_tib->get_text() == "b");
        tester.feed_input(ESC "r");
        REQUIRE(g_tib->get_text() == "b2 long");
    }

#undef PGUP
#undef PGDN
}

//------------------------------------------------------------------------------
TEST_CASE("history list incremental search")
{
    static const char* empty_fs[] = { nullptr };
    TEST_SCOPED(fs_fixture, fs, empty_fs);
    fs.make_current();
    static const char* env_desc[] = { "=clink.id", "493", nullptr };
    TEST_SCOPED(env_fixture, env, env_desc);
    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    TEST_SCOPED(app_context, context, context_desc);

    // The history is shared by all sections, so sections must not modify it.
    static const char* history_lines[] = {
        "caf\xc3\xa9" " extra",
        "one\ttwo",
        "one\x07\x1b" "two",
        "arg123 tail",
        "first arg",
        "second arg arg",
        "unrelated middle",
        "second arg arg",
        "unrelated latest",
    };
    enum { idx_arg123 = 3, idx_first, idx_dupe, idx_middle, idx_second, idx_latest };
    TEST_SCOPED(test_history_db, history, history_lines, false/*apply_dupe_mode*/);

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    auto* list = history_list::get();

    // Each pass starts a new input line at the end of the shared history.
    list->reset_cursor();
    REQUIRE(list->length() == sizeof_array(history_lines));
    for (int32 i = 0; i < list->length(); ++i)
    {
        REQUIRE(strcmp(list->get_line(i, history_text::original), history_lines[i]) == 0);
        REQUIRE(!list->is_modified(i));
    }

    SECTION("Needle updates the match and marked region immediately")
    {
        tester.feed_input(CTRL_R "arg");
        REQUIRE(g_tib->get_text() == history_lines[idx_second]);
        REQUIRE(g_tib->get_caret() == 11);
        REQUIRE(g_tib->get_mark() == 14);
        tester.feed_input(CTRL_R);
        REQUIRE(g_tib->get_caret() == 7);
        REQUIRE(list->get_index() == idx_second);
        tester.feed_input(CTRL_R);
        REQUIRE(g_tib->get_text() == history_lines[idx_first]);
        REQUIRE(list->get_index() == idx_first);
        REQUIRE(g_tib->get_caret() == 6);
    }

    SECTION("Search keys resolve directly and normal commands cross the fallback")
    {
        const auto count = g_tib->get_bindings().size();
        tester.feed_input(CTRL_R "arg");
        const auto& group = g_tib->get_bindings().back();
        const auto handle = group.handle;
        REQUIRE(group.policy == tib::binding_policy::fallback);
        REQUIRE(g_tib->get_bindings().size() == count + 1);
        REQUIRE(g_tib->lookup_keyseq(tib::live_bindings, CTRL_R).is_func_name("isearch-backward"));
        REQUIRE(g_tib->lookup_keyseq(tib::live_bindings, "\x08").is_func_name("isearch-backspace"));
        REQUIRE(g_tib->lookup_keyseq(tib::live_bindings, CTRL_A).is_func_name("beginning-of-line"));
        REQUIRE(handle); // Looking up a key must not commit the fallback.
        tester.feed_input(CTRL_A);
        REQUIRE(!handle);
        REQUIRE(g_tib->get_bindings().size() == count);
        REQUIRE(g_tib->get_caret() == 0);
        REQUIRE(strcmp(g_tib->get_last_command_name(), "beginning-of-line") == 0);
    }

    SECTION("Forward search starts at the caret in the current entry")
    {
        tester.feed_input(CTRL_P CTRL_P CTRL_A "\x13" "arg");
        REQUIRE(g_tib->get_caret() == 7);
        tester.feed_input("\x13");
        REQUIRE(g_tib->get_caret() == 11);
        REQUIRE(list->get_index() == idx_second);
    }

    SECTION("Changing direction retains the current match before advancing")
    {
        tester.feed_input(CTRL_R "arg" CTRL_R "\x13");
        REQUIRE(g_tib->get_caret() == 7);
        tester.feed_input("\x13");
        REQUIRE(g_tib->get_caret() == 11);
    }

    SECTION("History searcher retains the mode and effective search caret")
    {
        history_searcher searcher;
        searcher.init(*list, "", 0, history_search_mode::incremental);
        searcher.init(*list, "arg", 0, history_search_mode::incremental, false/*start_new*/);

        int32 begin;
        int32 end;
        int32 found;

        found = searcher.search(*list, idx_second, 1, begin, end);
        REQUIRE(found == idx_second);
        REQUIRE(begin == 7);

        found = searcher.search(*list, found, 1, begin, end, true);
        REQUIRE(found == idx_second);
        REQUIRE(begin == 11);
        found = searcher.search(*list, found, -1, begin, end, false);
        REQUIRE(found == idx_second);
        REQUIRE(begin == 11);
        found = searcher.search(*list, found, -1, begin, end, true);
        REQUIRE(found == idx_second);
        REQUIRE(begin == 7);

        // Refining the needle retains the last match position, even if the
        // displayed caret is elsewhere.
        searcher.init(*list, "arg ", 14, history_search_mode::incremental, false/*start_new*/);
        found = searcher.search(*list, found, -1, begin, end);
        REQUIRE(found == idx_second);
        REQUIRE(begin == 7);
        REQUIRE(end == 11);

        // An empty needle keeps the effective caret, including after a
        // failed search, and does not advance even when next is true.
        searcher.init(*list, "missing", 14, history_search_mode::incremental, false/*start_new*/);
        REQUIRE(searcher.search(*list, found, -1, begin, end) == -1);
        searcher.init(*list, "", 14, history_search_mode::incremental, false/*start_new*/);
        REQUIRE(searcher.search(*list, found, -1, begin, end, true) == found);
        REQUIRE(begin == 7);
        REQUIRE(end == 7);

        // Starting a new search explicitly resets the effective caret.  The
        // new input position can match an empty needle without a history line.
        searcher.init(*list, "", 4, history_search_mode::incremental);
        REQUIRE(searcher.search(*list, list->length(), 1, begin, end) == list->length());
        REQUIRE(begin == 4);
        REQUIRE(end == 4);

        // Empty non-incremental searches still fail.
        searcher.init(*list, "", 0, history_search_mode::noninc);
        REQUIRE(searcher.search(*list, idx_second, -1, begin, end) == -1);

        // A non-incremental search advances to another entry before matching.
        searcher.init(*list, "arg", 0, history_search_mode::noninc);
        found = searcher.search(*list, idx_second, -1, begin, end);
        REQUIRE(found == idx_dupe);
        REQUIRE(begin == 11);
    }

    SECTION("Incremental search starts at the original caret")
    {
        tester.feed_input(CTRL_P CTRL_P);
        g_tib->set_caret(10);
        tester.feed_input(CTRL_R "arg");
        REQUIRE(g_tib->get_caret() == 7);
        REQUIRE(g_tib->get_mark() == 10);
    }

    SECTION("Point-at-end display does not move the effective search caret")
    {
        str<> previous(rl_variable_value("history-point-at-end-of-substring-search"));
        MAKE_CLEANUP([&]() { rl_variable_bind("history-point-at-end-of-substring-search", previous.c_str()); });
        REQUIRE(rl_variable_bind("history-point-at-end-of-substring-search", "on") == 0);
        tester.feed_input(CTRL_R "arg");
        REQUIRE(g_tib->get_caret() == 14);
        REQUIRE(g_tib->get_mark() == 11);
        tester.feed_input(CTRL_R);
        REQUIRE(g_tib->get_caret() == 10);
        REQUIRE(g_tib->get_mark() == 7);
        tester.feed_input("\x13");
        REQUIRE(g_tib->get_caret() == 10);
        REQUIRE(g_tib->get_mark() == 7);
        tester.feed_input("\x13");
        REQUIRE(g_tib->get_caret() == 14);
        REQUIRE(g_tib->get_mark() == 11);
    }

    SECTION("Emptying a needle that never matched retains the original caret")
    {
        str<> previous(rl_variable_value("history-point-at-end-of-substring-search"));
        MAKE_CLEANUP([&]() { rl_variable_bind("history-point-at-end-of-substring-search", previous.c_str()); });
        REQUIRE(rl_variable_bind("history-point-at-end-of-substring-search", "on") == 0);
        tester.feed_input("draft");
        g_tib->set_caret(2);
        g_tib->set_mark(0);
        tester.feed_input(CTRL_R "zz\x08\x08");
        REQUIRE(g_tib->get_text() == "draft");
        REQUIRE(list->get_index() == list->length());
        REQUIRE(g_tib->get_caret() == 2);
        REQUIRE(g_tib->get_mark() == 2);
        REQUIRE(!g_tib->is_mark_active());
    }

    SECTION("Failure keeps the last match and backspace recovers")
    {
        tester.feed_input(CTRL_R "argZ");
        REQUIRE(g_tib->get_text() == history_lines[idx_second]);
        REQUIRE(g_tib->get_caret() == 11);
        REQUIRE(!g_tib->is_mark_active());
        tester.feed_input("\x08" CTRL_R);
        REQUIRE(g_tib->get_caret() == 7);
    }

    SECTION("Abort restores original text caret mark and history position")
    {
        tester.feed_input("draft" CTRL_A);
        g_tib->set_mark(3);
        tester.feed_input(CTRL_R "arg\x07");
        REQUIRE(g_tib->get_text() == "draft");
        REQUIRE(g_tib->get_caret() == 0);
        REQUIRE(g_tib->get_mark() == 3);
        REQUIRE(list->get_index() == list->length());
        REQUIRE(!list->get_saved_entry());
        tester.feed_input("x");
        REQUIRE(g_tib->get_text() == "xdraft");
    }

    SECTION("Abort restores an edited history entry")
    {
        tester.feed_input(CTRL_P CTRL_E " edited" CTRL_R "arg\x07");
        REQUIRE(g_tib->get_text() == "unrelated latest edited");
        REQUIRE(list->get_index() == idx_latest);

        // The entry's undo history is restored too.
        REQUIRE(list->is_live_modified());
        tester.feed_input("\x1f");
        REQUIRE(g_tib->get_text() == "unrelated latest");
        REQUIRE(!list->is_live_modified());
    }

    SECTION("Editing command finishes search and executes on the match")
    {
        tester.feed_input(CTRL_R "arg" CTRL_A "x");
        REQUIRE(g_tib->get_text() == "xsecond arg arg");
    }

    SECTION("Terminal key falls back and executes on the matched line")
    {
        tester.feed_input(CTRL_R "arg");
        const auto handle = g_tib->get_bindings().back().handle;
        tester.feed_input(ESC "[H");
        REQUIRE(!handle);
        REQUIRE(g_tib->get_caret() == 0);
        tester.feed_input("x");
        REQUIRE(g_tib->get_text() == "xsecond arg arg");
    }

    SECTION("Fallback key keeps the history position of the match")
    {
        tester.feed_input(CTRL_R "arg");
        REQUIRE(list->get_index() == idx_second);
        tester.feed_input(ESC "[H");
        REQUIRE(g_tib->get_text() == history_lines[idx_second]);
        REQUIRE(list->get_index() == idx_second);
    }

    SECTION("Physical Escape accepts without aborting")
    {
        tester.feed_input(CTRL_R "arg");
        tester.feed_input(get_bindable_esc());
        tester.feed_input("x");
        REQUIRE(g_tib->get_text() == "second arg xarg");
    }

    SECTION("Line feed accepts without executing a command")
    {
        tester.feed_input(CTRL_R "arg\n" "x");
        REQUIRE(g_tib->get_text() == "second arg xarg");
    }

    SECTION("Repeated empty needle recalls the last search")
    {
        tester.feed_input(CTRL_R "middle\n" CTRL_E CTRL_R CTRL_R);
        REQUIRE(g_tib->get_text() == history_lines[idx_middle]);
        REQUIRE(g_tib->get_caret() == 10);
        REQUIRE(g_tib->get_mark() == 16);
    }

    SECTION("Word yank extends the needle from the match")
    {
        tester.feed_input(CTRL_R "mi\x17");
        REQUIRE(g_tib->get_text() == history_lines[idx_middle]);
        REQUIRE(g_tib->get_mark() == 16);
    }

    SECTION("Word yank moves across spaces using native word movement")
    {
        tester.feed_input(CTRL_R "second\x17");
        REQUIRE(g_tib->get_caret() == 0);
        REQUIRE(g_tib->get_mark() == 10);
    }

    SECTION("Line yank extends through the end of the match")
    {
        tester.feed_input(CTRL_R "second\x19");
        REQUIRE(g_tib->get_mark() == g_tib->get_length());
        REQUIRE(g_tib->get_caret() == 0);
    }

    SECTION("Custom bindings retain their isearch meanings")
    {
        MAKE_CLEANUP([]() {
            clink_bind("\\eZ", nullptr, emacs_table);
            clink_bind("\\eY", nullptr, emacs_table);
            clink_bind("\\eX", nullptr, emacs_table);
        });
        clink_bind("\\eZ", "reverse-search-history", emacs_table);
        clink_bind("\\eY", "backward-delete-char", emacs_table);
        clink_bind("\\eX", "abort", emacs_table);
        tester.feed_input(ESC "ZargZ" ESC "Y" ESC "Z");
        REQUIRE(g_tib->get_caret() == 7);
        tester.feed_input(ESC "X");
        REQUIRE(g_tib->get_text().empty());
    }

    SECTION("Command aliases override default special-key actions")
    {
        const struct {
            const char* key;
            const char* binding;
            const char* search_command;
        } cases[] = {
            { "\x07", "reverse-search-history", "isearch-backward" },
            { "\x17", "forward-search-history", "isearch-forward" },
            { "\x19", "backward-delete-char", "isearch-backspace" },
            { "\x16", "abort", "isearch-cancel" },
            { "\x19", "unix-word-rubout", "isearch-yank-word" },
            { "\x16", "yank", "isearch-yank-line" },
            { "\x17", "yank", "isearch-yank-line" },
            { "\x07", "quoted-insert", "isearch-quoted-insert" },
            { "\x16", "end-of-line", "isearch-quoted-insert" },
        };
        for (const auto& entry : cases)
        {
            MAKE_CLEANUP([&]() { clink_bind(entry.key, nullptr, emacs_table); });
            clink_bind(entry.key, entry.binding, emacs_table);
            tester.feed_input(CTRL_R);
            REQUIRE(g_tib->lookup_keyseq(tib::live_bindings, entry.key).is_func_name(entry.search_command));
            tester.feed_input("\n");
        }
    }

    SECTION("Overridden search aliases remain normal editing commands")
    {
        auto lower = std::make_shared<tib::key_table>();
        auto upper = std::make_shared<tib::key_table>();
        lower->add(ESC "Z", tib::binding_target_func("reverse-search-history"));
        upper->add(ESC "Z", tib::binding_target_func("beginning-of-line"));
        auto lower_handle = g_tib->add_bindings(lower);
        auto upper_handle = g_tib->add_bindings(upper);
        MAKE_CLEANUP([&]() { lower_handle.remove(); upper_handle.remove(); });
        tester.feed_input(CTRL_R "arg");
        const auto search_handle = g_tib->get_bindings().back().handle;
        tester.feed_input(ESC "Z");
        REQUIRE(!search_handle);
        REQUIRE(g_tib->get_caret() == 0);
        REQUIRE(strcmp(g_tib->get_last_command_name(), "beginning-of-line") == 0);
    }

    SECTION("Forward search stops at the end of stored history")
    {
        tester.feed_input("draft arg" CTRL_R "arg" "\x13\x13");
        REQUIRE(g_tib->get_text() == history_lines[idx_second]);
        REQUIRE(list->get_index() == idx_second);
    }

    SECTION("Negative argument reverses the initial search direction")
    {
        tester.feed_input(CTRL_P CTRL_P CTRL_P CTRL_P CTRL_P CTRL_A ESC "-1" CTRL_R "arg");
        REQUIRE(g_tib->get_text() == history_lines[idx_first]);
        REQUIRE(list->get_index() == idx_first);
        REQUIRE(g_tib->get_caret() == 6);
    }

    SECTION("Unicode input and backspace preserve character boundaries")
    {
        tester.feed_input(CTRL_R "caf\xc3\xa9\x08");
        REQUIRE(g_tib->get_text() == "caf\xc3\xa9" " extra");
        REQUIRE(g_tib->get_mark() == 3);
    }

    SECTION("Quoted input includes a control character in the needle")
    {
        tester.feed_input(CTRL_R "one\x16\t");
        REQUIRE(g_tib->get_text() == "one\ttwo");
        REQUIRE(g_tib->get_mark() == 4);
    }

    SECTION("Unicode typing updates the search needle")
    {
        tester.feed_input(CTRL_R "caf\xc3\xa9");
        REQUIRE(g_tib->get_text() == "caf\xc3\xa9" " extra");
        REQUIRE(g_tib->get_caret() == 0);
        REQUIRE(g_tib->get_mark() == 5);
        REQUIRE(g_tib->lookup_keyseq(tib::live_bindings, "\xc3\xa9").is_func_name("isearch-self-insert"));
        tester.feed_input("\x07");
        REQUIRE(g_tib->get_text().empty());
    }

    SECTION("Quoted Unicode is collected before searching")
    {
        tester.feed_input(CTRL_R "caf\x16\xc3\xa9");
        REQUIRE(g_tib->get_text() == "caf\xc3\xa9" " extra");
        REQUIRE(g_tib->get_mark() == 5);
    }

    SECTION("Quoted abort and Escape are literal search input")
    {
        tester.feed_input(CTRL_R "one\x16\x07\x16");
        tester.feed_input(get_bindable_esc());
        REQUIRE(g_tib->get_text() == "one\x07\x1b" "two");
        REQUIRE(g_tib->get_mark() == 5);
        REQUIRE(g_tib->lookup_keyseq(tib::live_bindings, CTRL_R).is_func_name("isearch-backward"));
        tester.feed_input("\x07");
        REQUIRE(g_tib->get_text().empty());
    }

    SECTION("Identical history lines are skipped on repeat")
    {
        tester.feed_input(CTRL_R "arg" CTRL_R CTRL_R);
        REQUIRE(g_tib->get_text() == history_lines[idx_first]);
        REQUIRE(list->get_index() == idx_first);
    }

    SECTION("Search respects the case folding setting")
    {
        str<> previous(rl_variable_value("search-ignore-case"));
        MAKE_CLEANUP([&]() { rl_variable_bind("search-ignore-case", previous.c_str()); });
        REQUIRE(rl_variable_bind("search-ignore-case", "off") == 0);
        tester.feed_input(CTRL_R "ARG");
        REQUIRE(g_tib->get_text().empty());
        tester.feed_input("\x07");
        REQUIRE(rl_variable_bind("search-ignore-case", "on") == 0);
        tester.feed_input(CTRL_R "ARG");
        REQUIRE(g_tib->get_text() == history_lines[idx_second]);
        REQUIRE(g_tib->get_caret() == 11);
    }

    SECTION("Fuzzy accents preserve the match byte boundaries")
    {
        auto* fuzzy = settings::find("match.ignore_accent");
        REQUIRE(fuzzy);
        str<> previous;
        fuzzy->get(previous);
        MAKE_CLEANUP([&]() { fuzzy->set(previous.c_str()); });
        REQUIRE(fuzzy->set("true"));
        tester.feed_input(CTRL_R "cafe");
        REQUIRE(g_tib->get_caret() == 0);
        REQUIRE(g_tib->get_mark() == 5);
        tester.feed_input("\x19");
        REQUIRE(g_tib->get_mark() == g_tib->get_length());
    }

    SECTION("Custom search terminator accepts without executing")
    {
        str<> previous(rl_variable_value("isearch-terminators"));
        MAKE_CLEANUP([&]() { rl_variable_bind("isearch-terminators", previous.c_str()); });
        REQUIRE(rl_variable_bind("isearch-terminators", "\\C-t\\C-g") == 0);
        tester.feed_input(CTRL_R "arg\x14" "x");
        REQUIRE(g_tib->get_text() == "second arg xarg");
        tester.feed_input(CTRL_R "middle\x07"); // Abort takes precedence.
        REQUIRE(g_tib->get_text() == "second arg xarg");
    }

    SECTION("Word yank uses native word boundaries")
    {
        // The "ar" needle also matches the "arg" words in newer entries.
        tester.feed_input(CTRL_R "ar" CTRL_R CTRL_R CTRL_R);
        REQUIRE(list->get_index() == idx_arg123);
        tester.feed_input("\x17");
        REQUIRE(g_tib->get_caret() == 0);
        REQUIRE(g_tib->get_mark() == 6);
    }

    SECTION("Accepting the line removes the mode before editor reset")
    {
        tester.feed_input(CTRL_R "arg");
        const auto handle = g_tib->get_bindings().back().handle;
        tib::binding_resolver resolver;
        resolver.add_target(g_tib);
        auto resolved = resolver.step('\r');
        REQUIRE(resolved.dispatch());
        REQUIRE(!handle);
        REQUIRE(g_tib->is_done());
        REQUIRE(g_tib->get_text() == history_lines[idx_second]);
    }

    SECTION("Quoted needle input records and plays back in keyboard macros")
    {
        tester.feed_input("\x18" "(");
        const auto recorder = g_key_dispatcher.get_macro_recorder_if_recording();
        REQUIRE(recorder);
        tester.feed_input(CTRL_R "one\x16\t\n");
        tester.feed_input("\x18" ")");
        REQUIRE(!recorder->is_recording_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro() == CTRL_R "one\x16\t\n");
        tester.feed_input(CTRL_E "\x18" "e");
        REQUIRE(g_tib->get_text() == "one\ttwo");
        REQUIRE(g_tib->get_caret() == 0);
        REQUIRE(g_tib->get_mark() == 4);
    }

    SECTION("Search input records and plays back in keyboard macros")
    {
        tester.feed_input("\x18" "(");
        const auto recorder = g_key_dispatcher.get_macro_recorder_if_recording();
        REQUIRE(recorder);
        tester.feed_input(CTRL_R "arg\n");
        tester.feed_input("\x18" ")");
        REQUIRE(!recorder->is_recording_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro() == CTRL_R "arg\n");
        tester.feed_input(CTRL_E "\x18" "e");
        REQUIRE(g_tib->get_text() == history_lines[idx_second]);
        REQUIRE(g_tib->get_caret() == 11);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history list incremental search (empty)")
{
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);
    static const char* env_desc[] = { "=clink.id", "493", nullptr };
    env_fixture env(env_desc);
    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    test_history_db history;
    history.load_history_list();
    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    auto* list = history_list::get();
    REQUIRE(list->length() == 0);

    SECTION("Backspacing to an empty needle collapses the match at its start")
    {
        str<> previous(rl_variable_value("history-point-at-end-of-substring-search"));
        MAKE_CLEANUP([&]() { rl_variable_bind("history-point-at-end-of-substring-search", previous.c_str()); });
        REQUIRE(history.add("before switch after"));
        REQUIRE(list->length() == 1);
        const struct {
            bool point_at_end;
            bool reverse;
        } cases[] = {
            { false, true },
            { true,  true },
            { false, false },
            { true,  false },
        };
        for (const auto& entry : cases)
        {
            REQUIRE(rl_variable_bind("history-point-at-end-of-substring-search", entry.point_at_end ? "on" : "off") == 0);
            const char* command = entry.reverse ? CTRL_R : "\x13";
            // Start a new input line, which reverts the entry edited by the
            // previous case.
            reset_tib();
            list->reset_cursor();
            if (!entry.reverse)
                tester.feed_input(CTRL_P CTRL_A);
            tester.feed_input(command);
            tester.feed_input("switch\x08\x08\x08\x08\x08");
            REQUIRE(g_tib->get_caret() == (entry.point_at_end ? 8 : 7));

            // Repeating cannot find another occurrence.  Emptying the needle
            // must still use the retained match start after that failure.
            tester.feed_input(command);
            tester.feed_input("\x08");
            REQUIRE(g_tib->get_text() == "before switch after");
            REQUIRE(list->get_index() == 0);
            REQUIRE(g_tib->get_caret() == 7);
            REQUIRE(g_tib->get_mark() == 7);
            REQUIRE(!g_tib->is_mark_active());

            // New needle input continues from the same position.
            tester.feed_input("switch");
            REQUIRE(g_tib->get_caret() == (entry.point_at_end ? 13 : 7));
            tester.feed_input("\n" CTRL_E "\x15");
            REQUIRE(g_tib->get_text().empty());
        }
    }

    SECTION("Empty history leaves the input unchanged")
    {
        tester.feed_input("draft arg" CTRL_R "arg\x08\x08\x08");
        REQUIRE(g_tib->get_text() == "draft arg");
        REQUIRE(g_tib->get_caret() == g_tib->get_length());
        REQUIRE(!g_tib->is_mark_active());
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history expansion")
{
    // Start with an empty state dir.
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);

    // This sets the state id to something explicit.
    static const char* env_desc[] = {
        "=clink.id", "493",
        nullptr
    };
    env_fixture env(env_desc);

    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    // Fill the history. reload() call will fill Readline.
    static const char* history_lines[] = {
        "cmd1 arg1 arg2 arg3 arg4",
        "cmd2 arg1 arg2 arg3 arg4 extra",
        "cmd3 arg1 arg2 arg3 arg4",
    };

    test_history_db history(history_lines);

    SECTION("Expansion")
    {
        str<> out;

        SECTION("!0")
        {
            REQUIRE(history.expand("!0", out) == history_db::expand_error);
            REQUIRE(out.empty());
        }

        SECTION("!!")
        {
            REQUIRE(history.expand("!!", out) == history_db::expand_ok);
            REQUIRE(out.equals(history_lines[2]));
        }

        SECTION("!string")
        {
            REQUIRE(history.expand("!cmd2", out) == history_db::expand_ok);
            REQUIRE(out.equals(history_lines[1]));
        }

        SECTION("!1")
        {
            REQUIRE(history.expand("!1", out) == history_db::expand_ok);
            REQUIRE(out.equals(history_lines[0]));
        }

        SECTION("!#")
        {
            REQUIRE(history.expand("one two !#", out) == history_db::expand_ok);
            REQUIRE(out.equals("one two one two "));
        }

        SECTION("!?string")
        {
            history.add("one two");
            history.load_history_list();
            REQUIRE(history.expand("three !?one", out) == history_db::expand_ok);
            REQUIRE(out.equals("three one two"));
        }

        SECTION("!$")
        {
            REQUIRE(history.expand("cmdX !$", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmdX arg4"));
        }

        SECTION("!!:$")
        {
            REQUIRE(history.expand("cmdX !!:$", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmdX arg4"));
        }

        SECTION("!!:N-$")
        {
            REQUIRE(history.expand("cmdX !!:3-$", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmdX arg3 arg4"));
        }

        SECTION("!!:N*")
        {
            REQUIRE(history.expand("cmdX !!:2*", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmdX arg2 arg3 arg4"));
        }

        SECTION("!!:N")
        {
            REQUIRE(history.expand("cmdX !!:2", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmdX arg2"));
        }

        SECTION("!!:-N")
        {
            REQUIRE(history.expand("cmdX !!:-1", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmdX cmd3 arg1"));
        }

        SECTION("^X^Y^")
        {
            REQUIRE(history.expand("^arg1^123^", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmd3 123 arg2 arg3 arg4"));
        }

        SECTION("!X:s/Y/Z")
        {
            REQUIRE(history.expand("!cmd1:s/arg1/123", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmd1 123 arg2 arg3 arg4"));
        }

        SECTION("!?X?:")
        {
            REQUIRE(history.expand("cmdX !?extra?:*", out) == history_db::expand_ok);
            REQUIRE(out.equals("cmdX arg1 arg2 arg3 arg4 extra"));
        }
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history limit")
{
    const char* master_path = "clink_history";

    // Start with an empty state dir.
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);

    // This sets the state id to something explicit.
    static const char* env_desc[] = {
        "=clink.id", "493",
        nullptr
    };
    env_fixture env(env_desc);

    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    // Set history to shared with limit of 3 lines, so it compacts after
    // exceeding 3 deleted lines.
    static const char max_lines[] = "3";
    settings::find("history.shared")->set("true");
    settings::find("history.max_lines")->set(max_lines);
    settings::find("history.dupe_mode")->set("erase_prev");

    // Fill the history. reload() call will fill Readline.
    static const char* history_lines[] = {
        "cmd1 arg1 arg2 arg3 arg4",
        "cmd2 arg1 arg2 arg3 arg4 extra",
        "cmd3 arg1 arg2 arg3 arg4",
        "cmd4 arg1 arg2",
        "cmd5",
    };

    test_history_db history;
    history.set_min_compact_threshold(atoi(max_lines));

    concurrency_tag ctag;
    ctag.set(history.get_master_tag());

    for(const char* line : history_lines)
        history.add(line);
    history.load_history_list();

    SECTION("Stable ctag")
    {
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) == 0);
    }

    SECTION("Limited")
    {
        REQUIRE(history.get_master_length() == 3);
        REQUIRE(history.get_master_deleted_count() == 2);

        // Pruning without compacting keeps the history list in sync.
        history_list* list = history_list::get();
        REQUIRE(list->length() == 3);
        REQUIRE(strcmp(list->get_line(0, history_text::original), history_lines[3-1]) == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), history_lines[4-1]) == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), history_lines[5-1]) == 0);

        size_t line_bytes = (strlen(history_lines[1-1]) + 1 +
                             strlen(history_lines[2-1]) + 1 +
                             strlen(history_lines[3-1]) + 1 +
                             strlen(history_lines[4-1]) + 1 +
                             strlen(history_lines[5-1]) + 1);
        REQUIRE(os::get_file_size(master_path) == line_bytes + history.get_master_tag_size());
    }

    SECTION("Not compacted")
    {
        history.add(history_lines[5-1]);
        history.load_history_list();

        REQUIRE(history.get_master_length() == 3);
        REQUIRE(history.get_master_deleted_count() == 3);
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) == 0);

        size_t line_bytes = (strlen(history_lines[1-1]) + 1 +
                             strlen(history_lines[2-1]) + 1 +
                             strlen(history_lines[3-1]) + 1 +
                             strlen(history_lines[4-1]) + 1 +
                             strlen(history_lines[5-1]) + 1 +
                             strlen(history_lines[5-1]) + 1);
        REQUIRE(os::get_file_size(master_path) == line_bytes + history.get_master_tag_size());
    }

    SECTION("Compacted")
    {
        history.add(history_lines[5-1]);
        history.add(history_lines[5-1]);
        history.load_history_list();

        REQUIRE(history.get_master_length() == 3);
        REQUIRE(history.get_master_deleted_count() == 0);
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) != 0);

        // Compacting reloads the history list.
        history_list* list = history_list::get();
        REQUIRE(list->length() == 3);
        REQUIRE(strcmp(list->get_line(0, history_text::original), history_lines[3-1]) == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), history_lines[4-1]) == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), history_lines[5-1]) == 0);

        size_t line_bytes = (strlen(history_lines[3-1]) + 1 +
                             strlen(history_lines[4-1]) + 1 +
                             strlen(history_lines[5-1]) + 1);
        REQUIRE(os::get_file_size(master_path) == line_bytes + history.get_master_tag_size());

        ctag.clear();
        ctag.set(history.get_master_tag());

        SECTION("Not compacted again")
        {
            history.add(history_lines[2-1]);
            history.load_history_list();

            REQUIRE(history.get_master_length() == 3);
            REQUIRE(history.get_master_deleted_count() == 1);
            REQUIRE(strcmp( ctag.get(), history.get_master_tag() ) == 0);

            size_t line_bytes = (strlen(history_lines[3-1]) + 1 +
                                 strlen(history_lines[4-1]) + 1 +
                                 strlen(history_lines[5-1]) + 1 +
                                 strlen(history_lines[2-1]) + 1);
            REQUIRE(os::get_file_size(master_path) == line_bytes + history.get_master_tag_size());
        }
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history list capacity")
{
    history_list* list = history_list::get();
    REQUIRE(!list);
    MAKE_CLEANUP([list]() { delete history_list::get(); });
    list = new history_list();

    SECTION("Capacity is clamped")
    {
        list->set_capacity(0);
        REQUIRE(list->get_capacity() == 1);
        list->set_capacity(history_list::c_max_capacity + 1);
        REQUIRE(list->get_capacity() == history_list::c_max_capacity);
    }

    SECTION("Adding at capacity drops the oldest entry")
    {
        list->set_capacity(3);
        int32 dropped = -1;
        REQUIRE(list->add_history("a", nullptr, &dropped));
        REQUIRE(dropped == 0);
        REQUIRE(list->add_history("b"));
        REQUIRE(list->add_history("c"));
        REQUIRE(list->get_base() == 1);

        REQUIRE(list->set_index(2));
        REQUIRE(list->add_history("d", nullptr, &dropped));
        REQUIRE(dropped == 1);
        REQUIRE(list->length() == 3);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "b") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "d") == 0);
        REQUIRE(list->get_base() == 2);
        REQUIRE(list->get_index() == 1); // Still on "c".

        list->clear();
        REQUIRE(list->get_base() == 1);
    }

    SECTION("Lowering the capacity takes effect at the next add")
    {
        for (const char* line : { "a", "b", "c", "d", "e" })
            REQUIRE(list->add_history(line));
        list->set_capacity(2);
        REQUIRE(list->length() == 5);

        int32 dropped = -1;
        REQUIRE(list->add_history("f", nullptr, &dropped));
        REQUIRE(dropped == 4);
        REQUIRE(list->length() == 2);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "e") == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "f") == 0);
        REQUIRE(list->get_base() == 5);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history db capacity")
{
    const char* master_path = "clink_history";

    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);
    static const char* env_desc[] = { "=clink.id", "493", nullptr };
    env_fixture env(env_desc);
    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    settings::find("history.dupe_mode")->set("add");
    settings::find("history.time_stamp")->set("off");

    static const char* history_lines[] = {
        "cmd1", "cmd2", "cmd3", "cmd4", "cmd5", "cmd6",
    };

    SECTION("Loading keeps the newest lines")
    {
        settings::find("history.shared")->set("true");
        settings::find("history.max_lines")->set("0");

        test_history_db history;
        history_list* list = history_list::get();
        REQUIRE(!list);
        list = new history_list();

        for (const char* line : history_lines)
            REQUIRE(history.add(line));
        list->set_capacity(3);
        history.load_history_list();

        REQUIRE(list->length() == 3);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "cmd4") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "cmd6") == 0);
        REQUIRE(list->get_base() == 4);
        REQUIRE(history.get_master_length() == 3);
        REQUIRE(history.get_master_dropped_count() == 3);

        // History expansion numbers lines the same as the history file.
        str<> out;
        REQUIRE(history.expand("!5", out) == history_db::expand_ok);
        REQUIRE(out.equals("cmd5"));
        REQUIRE(history.expand("!2", out) == history_db::expand_error);

        // The index map stays parallel with the history list.
        REQUIRE(history.remove(int32(1)));
        REQUIRE(list->length() == 2);
        history.load_history_list();
        REQUIRE(list->length() == 3);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "cmd3") == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "cmd4") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "cmd6") == 0);

        SECTION("Adding at capacity drops the oldest line")
        {
            REQUIRE(history.add("cmd7"));
            REQUIRE(list->length() == 3);
            REQUIRE(strcmp(list->get_line(0, history_text::original), "cmd4") == 0);
            REQUIRE(strcmp(list->get_line(2, history_text::original), "cmd7") == 0);
            REQUIRE(list->get_base() == 4);
            REQUIRE(history.get_master_length() == 3);
            REQUIRE(history.get_master_dropped_count() == 3);

            REQUIRE(history.remove(int32(0)));
            history.load_history_list();
            REQUIRE(list->length() == 3);
            REQUIRE(strcmp(list->get_line(0, history_text::original), "cmd3") == 0);
            REQUIRE(strcmp(list->get_line(1, history_text::original), "cmd6") == 0);
            REQUIRE(strcmp(list->get_line(2, history_text::original), "cmd7") == 0);
        }
    }

    SECTION("Dropped lines over the limit trigger compacting")
    {
        settings::find("history.shared")->set("true");
        settings::find("history.max_lines")->set("2");

        test_history_db history;
        history_list* list = history_list::get();
        REQUIRE(!list);
        list = new history_list();

        history.set_min_compact_threshold(2);
        for (const char* line : history_lines)
            REQUIRE(history.add(line));
        list->set_capacity(3);
        history.load_history_list();

        // 3 dropped plus 1 pruned exceeds the threshold, so the master bank
        // was rewritten with only the newest 2 lines.
        REQUIRE(list->length() == 2);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "cmd5") == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "cmd6") == 0);
        REQUIRE(list->get_base() == 1);
        REQUIRE(history.get_master_length() == 2);
        REQUIRE(history.get_master_deleted_count() == 0);
        REQUIRE(history.get_master_dropped_count() == 0);
        REQUIRE(os::get_file_size(master_path) == 5 + 5 + history.get_master_tag_size());
    }

    SECTION("Dropped lines under the threshold don't trigger compacting")
    {
        settings::find("history.shared")->set("true");
        settings::find("history.max_lines")->set("2");

        test_history_db history;
        history_list* list = history_list::get();
        REQUIRE(!list);
        list = new history_list();

        history.set_min_compact_threshold(10);
        for (const char* line : history_lines)
            REQUIRE(history.add(line));
        list->set_capacity(3);
        history.load_history_list();

        REQUIRE(list->length() == 2);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "cmd5") == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "cmd6") == 0);
        REQUIRE(list->get_base() == 4);
        REQUIRE(history.get_master_length() == 2);
        REQUIRE(history.get_master_deleted_count() == 1);
        REQUIRE(history.get_master_dropped_count() == 3);
        REQUIRE(os::get_file_size(master_path) == 6 * 5 + history.get_master_tag_size());
    }

    SECTION("Session lines dropping master lines within the limit don't compact")
    {
        settings::find("history.shared")->set("false");
        settings::find("history.max_lines")->set("10");

        {
            test_history_db history;
            for (int32 i = 0; i < 3; ++i)
                REQUIRE(history.add(history_lines[i]));
        }

        test_history_db history;
        history_list* list = history_list::get();
        REQUIRE(!list);
        list = new history_list();

        history.set_min_compact_threshold(1);
        concurrency_tag ctag;
        ctag.set(history.get_master_tag());
        for (int32 i = 3; i < 5; ++i)
            REQUIRE(history.add(history_lines[i]));
        list->set_capacity(3);
        history.load_history_list();

        REQUIRE(list->length() == 3);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "cmd3") == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "cmd4") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "cmd5") == 0);
        REQUIRE(list->get_base() == 3);
        REQUIRE(history.get_master_length() == 1);
        REQUIRE(history.get_master_dropped_count() == 2);
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) == 0);

        // The index map stays parallel across the bank boundary.
        REQUIRE(history.remove(int32(1)));
        history.load_history_list();
        REQUIRE(list->length() == 3);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "cmd2") == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "cmd3") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "cmd5") == 0);
    }

    SECTION("Session lines can drop all master lines without pruning")
    {
        settings::find("history.shared")->set("false");
        settings::find("history.max_lines")->set("0");

        str<> line;
        {
            test_history_db history;
            for (int32 i = 1; i <= 5; ++i)
            {
                line.format("master%d", i);
                REQUIRE(history.add(line.c_str()));
            }
        }
        const auto master_size = os::get_file_size(master_path);

        test_history_db history;
        history_list* list = history_list::get();
        REQUIRE(!list);
        list = new history_list();

        history.set_min_compact_threshold(1);
        concurrency_tag ctag;
        ctag.set(history.get_master_tag());
        for (int32 i = 1; i <= 15; ++i)
        {
            line.format("session%d", i);
            REQUIRE(history.add(line.c_str()));
        }
        list->set_capacity(10);
        history.load_history_list();

        // The list holds the newest 10 session lines.
        REQUIRE(list->length() == 10);
        for (int32 i = 0; i < 10; ++i)
        {
            line.format("session%d", i + 6);
            REQUIRE(strcmp(list->get_line(i, history_text::original), line.c_str()) == 0);
        }
        REQUIRE(list->get_base() == 11);
        REQUIRE(history.get_master_length() == 0);
        REQUIRE(history.get_master_dropped_count() == 5);
        REQUIRE(history.get_master_deleted_count() == 0);

        // The master bank wasn't pruned or compacted.
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) == 0);
        REQUIRE(os::get_file_size(master_path) == master_size);

        // The index map stays parallel with the history list.
        REQUIRE(history.remove(int32(0)));
        history.load_history_list();
        REQUIRE(list->length() == 10);
        REQUIRE(strcmp(list->get_line(0, history_text::original), "session5") == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "session7") == 0);
        REQUIRE(list->get_base() == 10);
        REQUIRE(history.get_master_dropped_count() == 5);
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) == 0);
        REQUIRE(os::get_file_size(master_path) == master_size);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history unique")
{
    const char* master_path = "clink_history";

    // Start with an empty state dir.
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);

    // This sets the state id to something explicit.
    static const char* env_desc[] = {
        "=clink.id", "493",
        nullptr
    };
    env_fixture env(env_desc);

    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    // Set history to shared with default limit (to relax preceding low limit),
    // and allow duplicates.
    settings::find("history.shared")->set("true");
    settings::find("history.max_lines")->set();
    settings::find("history.dupe_mode")->set("add");

    // Fill the history. reload() call will fill Readline.
    static const char* history_lines[] = {
        "aaa",
        "bbb",
        "ccc",
        "ccc",
        "bbb",
        "aaa",
        "bbb",
        "bbb",
        "bbb",
    };

    test_history_db history;
    history.clear();

    concurrency_tag ctag;
    ctag.set(history.get_master_tag());

    for(const char* line : history_lines)
        history.add(line);
    history.load_history_list();

    SECTION("Stable ctag")
    {
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) == 0);
    }

    SECTION("Duplicates")
    {
        REQUIRE(history.get_master_length() == sizeof_array(history_lines));
        REQUIRE(history.get_master_deleted_count() == 0);
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) == 0);
    }

    SECTION("Unique")
    {
        history.compact(true/*force*/, true/*uniq*/);
        history.load_history_list();

        REQUIRE(history.get_master_length() == 3);
        REQUIRE(history.get_master_deleted_count() == 0);
        REQUIRE(strcmp(ctag.get(), history.get_master_tag()) != 0);

        history_list* list = history_list::get();
        REQUIRE(strcmp(list->get_line(0, history_text::original), "ccc") == 0);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "aaa") == 0);
        REQUIRE(strcmp(list->get_line(2, history_text::original), "bbb") == 0);
    }
}

//------------------------------------------------------------------------------
TEST_CASE("history removals ctag")
{
    const char* master_path = "clink_history";
    const char* session_path = "clink_history_493";
    const char* removals_path = "clink_history_493.removals";
    const char* alive_path = "clink_history_493~";

    // Start with an empty state dir.
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);

    // This sets the state id to something explicit.
    static const char* env_desc[] = {
        "=clink.id", "493",
        nullptr
    };
    env_fixture env(env_desc);

    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    settings::find("history.shared")->set("false");
    settings::find("history.max_lines")->set("10");
    settings::find("history.dupe_mode")->set("erase_prev");

    SECTION("Cache invalid")
    {
        static const char* history_lines[] = {
            "echo alpha",
            "echo charlie delta",
            "echo foxtrot golf ",
        };

        concurrency_tag orig_ctag;

        {
            test_history_db history;
            history.clear();
            history.load_history_list(true); // initialize ctag

            orig_ctag.set(history.get_master_tag());
            REQUIRE(!orig_ctag.empty());

            for(const char* line : history_lines)
                history.add(line);

            expect_files({master_path, session_path, removals_path, alive_path});
        }

        expect_files({master_path});

        {
            test_history_db history;
            history.load_history_list(false);

            // Remove first line from master history directly.
            REQUIRE(history.remove_direct(history_lines[0]));

            // Compact, which throws off the line ids.
            {
                test_history_db separate_instance;
                separate_instance.compact(true/*force*/);
                REQUIRE(strcmp(orig_ctag.get(), separate_instance.get_master_tag()) != 0);
            }

            // Remove line index 1 (second line).  This uses the cached line_id,
            // which has been invalidated by the compaction, and therefore the
            // deletion should fail because the ctags no longer match between
            // the history history file and the session's removals file.
            REQUIRE(!history.remove_by_index(1));
        }

        expect_files({master_path});
    }

    SECTION("Compact translates")
    {
        char buffer[128];

        static const char* history_lines[] = {
            "|cho alpha",               // Marked for deletion!
            "echo charlie delta",
            "echo foxtrot golf ",
        };

        // Populate history.
        {
            test_history_db history;
            history.clear();
            history.load_history_list(true); // initialize ctag

            for(const char* line : history_lines)
                REQUIRE(history.add(line));

            expect_files({master_path, session_path, removals_path, alive_path});
        }

        // Queue a deferred deletion (in the .removals file).
        {
            test_history_db history;
            history.load_history_list(false);

            REQUIRE(history.remove(history_lines[1]));

            // At this point:
            //  - The first history entry is marked for deletion.
            //  - The second history entry has a deferred removal.

            // Verify offset in removals file BEFORE compacting.
            {
                FILE* file = fopen(removals_path, "rb");
                REQUIRE(file != nullptr);
                REQUIRE(fgets(buffer, sizeof_array(buffer), file));
                REQUIRE(strncmp(buffer, "|CTAG", 5) == 0);
                const int32 expected_offset = int32(strlen(buffer) + strlen(history_lines[0]) + 1);
                REQUIRE(fgets(buffer, sizeof_array(buffer), file));
                REQUIRE(atoi(buffer) == expected_offset);
                fclose(file);
            }

            history.compact(true/*force*/);

            // Verify offset in removals file AFTER compacting.
            {
                FILE* file = fopen(removals_path, "rb");
                REQUIRE(file != nullptr);
                REQUIRE(fgets(buffer, sizeof_array(buffer), file));
                REQUIRE(strncmp(buffer, "|CTAG", 5) == 0);
                const int32 expected_offset = int32(strlen(buffer));
                REQUIRE(fgets(buffer, sizeof_array(buffer), file));
                REQUIRE(atoi(buffer) == expected_offset);
                fclose(file);
            }

            // Verify history file content.
            {
                FILE* file = fopen(master_path, "rb");
                REQUIRE(file != nullptr);
                REQUIRE(fgets(buffer, sizeof_array(buffer), file));
                REQUIRE(strncmp(buffer, "|CTAG", 5) == 0);
                REQUIRE(!strchr(buffer + 1, '|'));

                // history_lines[0] should be gone.

                // history_lines[1] should match.
                REQUIRE(fgets(buffer, sizeof_array(buffer), file));
                strip_lf(buffer);
                REQUIRE(strcmp(buffer, history_lines[1]) == 0);

                // history_lines[2] should match.
                REQUIRE(fgets(buffer, sizeof_array(buffer), file));
                strip_lf(buffer);
                REQUIRE(strcmp(buffer, history_lines[2]) == 0);

                REQUIRE(!fgets(buffer, sizeof_array(buffer), file));
                fclose(file);
            }

            expect_files({master_path, session_path, removals_path, alive_path});
        }

        expect_files({master_path});

        // Verify the final history file content.
        {
            FILE* file = fopen(master_path, "rb");
            REQUIRE(file != nullptr);
            REQUIRE(fgets(buffer, sizeof_array(buffer), file));
            REQUIRE(strncmp(buffer, "|CTAG", 5) == 0);
            REQUIRE(!strchr(buffer + 1, '|'));

            // history_lines[1] should be marked for deletion.
            REQUIRE(fgets(buffer, sizeof_array(buffer), file));
            REQUIRE(buffer[0] == '|');
            strip_lf(buffer);
            REQUIRE(strcmp(buffer + 1, history_lines[1] + 1) == 0);

            // history_lines[2] should match.
            REQUIRE(fgets(buffer, sizeof_array(buffer), file));
            strip_lf(buffer);
            REQUIRE(strcmp(buffer, history_lines[2]) == 0);

            REQUIRE(!fgets(buffer, sizeof_array(buffer), file));
            fclose(file);
        }
    }
}

//------------------------------------------------------------------------------
TEST_CASE("add-history and remove-history")
{
    const char* empty_fs[] = { nullptr };
    fs_fixture fs(empty_fs);
    static const char* env_desc[] = { "=clink.id", "493", nullptr };
    env_fixture env(env_desc);
    app_context::desc context_desc;
    context_desc.inherit_id = true;
    str_base(context_desc.state_dir).copy(fs.get_root());
    app_context context(context_desc);

    settings::find("history.dupe_mode")->set("add");
    settings::find("history.time_stamp")->set("off");
    MAKE_CLEANUP([]() { settings::find("history.dupe_mode")->set("add"); });

    static const char* history_lines[] = {
        "alpha one",
        "beta",
        "alpha two",
        "gamma",
        "alpha three",
    };

    // The commands use history_database::get(), so this can't use
    // test_history_db.
    history_database history(get_history_path(), app_context::get()->get_id(), true/*use_master_bank*/);
    history.initialise();
    for (const char* line : history_lines)
        history.add(line);
    history.load_history_list();
    MAKE_CLEANUP([]() { clear_history(); });

    line_editor_tester tester;
    REQUIRE(tester.get_editor()->update());
    auto* list = history_list::get();
    REQUIRE(list->length() == 5);

    const auto count_line = [list](const char* line) {
        int32 count = 0;
        for (int32 i = 0; i < list->length(); ++i)
            if (strcmp(list->get_line(i, history_text::original), line) == 0)
                ++count;
        return count;
    };
    const auto has_line = [&count_line](const char* line) {
        return count_line(line) > 0;
    };

#define ALT_CTRL_D ESC "\x04"
#define ALT_CTRL_K ESC "\x0b"
#define PGUP ESC "[5~"

    SECTION("Default bindings")
    {
        REQUIRE(g_tib->lookup_keyseq(tib::live_bindings, ALT_CTRL_K).is_func_name("add-history"));
        REQUIRE(g_tib->lookup_keyseq(tib::live_bindings, ALT_CTRL_D).is_func_name("remove-history"));
    }

    SECTION("add-history appends and clears the line")
    {
        tester.feed_input("delta" ALT_CTRL_K);
        REQUIRE(g_tib->get_text().empty());
        REQUIRE(list->length() == 6);
        REQUIRE(strcmp(list->get_line(5, history_text::original), "delta") == 0);
        REQUIRE(list->get_index() == list->length());
        REQUIRE(!list->get_saved_entry());
        const char* timestamp = list->get_entry(5)->m_timestamp.get();
        REQUIRE((!timestamp || !*timestamp));

        tester.feed_input(CTRL_P);
        REQUIRE(g_tib->get_text() == "delta");

        history.load_history_list(false/*can_clean*/);
        REQUIRE(list->length() == 6);
        REQUIRE(strcmp(list->get_line(5, history_text::original), "delta") == 0);
    }

    SECTION("add-history from a recalled entry discards the saved line")
    {
        tester.feed_input("draft" CTRL_P CTRL_P " edited" ALT_CTRL_K);
        REQUIRE(g_tib->get_text().empty());
        REQUIRE(list->length() == 6);
        REQUIRE(strcmp(list->get_line(5, history_text::original), "gamma edited") == 0);
        REQUIRE(list->get_index() == list->length());
        REQUIRE(!list->get_saved_entry());
    }

    SECTION("add-history on an empty line does nothing")
    {
        tester.feed_input(ALT_CTRL_K);
        REQUIRE(list->length() == 5);
    }

    SECTION("remove-history after previous-history")
    {
        tester.feed_input(CTRL_P CTRL_P);
        REQUIRE(g_tib->get_text() == "gamma");
        tester.feed_input(ALT_CTRL_D);
        REQUIRE(list->length() == 4);
        REQUIRE(!has_line("gamma"));
        REQUIRE(g_tib->get_text() == "alpha two");
        REQUIRE(list->get_index() == 2);

        history.load_history_list(false/*can_clean*/);
        REQUIRE(list->length() == 4);
        REQUIRE(!has_line("gamma"));
    }

    SECTION("remove-history refuses a modified entry even if its text matches")
    {
        tester.feed_input(CTRL_P CTRL_P "x\x08");
        REQUIRE(g_tib->get_text() == "gamma");
        REQUIRE(list->is_live_modified());
        tester.feed_input(ALT_CTRL_D);
        REQUIRE(list->length() == 5);
        REQUIRE(has_line("gamma"));
        REQUIRE(g_tib->get_text() == "gamma");
    }

    SECTION("remove-history at the oldest entry moves to the next entry")
    {
        tester.feed_input(CTRL_P CTRL_P CTRL_P CTRL_P CTRL_P);
        REQUIRE(g_tib->get_text() == "alpha one");
        tester.feed_input(ALT_CTRL_D);
        REQUIRE(list->length() == 4);
        REQUIRE(g_tib->get_text() == "beta");
        REQUIRE(list->get_index() == 0);
    }

    SECTION("remove-history continues an anchored search")
    {
        tester.feed_input("alpha" PGUP);
        REQUIRE(g_tib->get_text() == "alpha three");
        tester.feed_input(ALT_CTRL_D);
        REQUIRE(list->length() == 4);
        REQUIRE(g_tib->get_text() == "alpha two");
        REQUIRE(list->get_index() == 2);
        REQUIRE(strcmp(g_tib->get_last_command_name(), "history-search-backward") == 0);

        // The search continues with the same search string.
        tester.feed_input(PGUP);
        REQUIRE(g_tib->get_text() == "alpha one");
        REQUIRE(list->get_index() == 0);
    }

    SECTION("remove-history with no other search matches clears the line")
    {
        tester.feed_input("gam" PGUP);
        REQUIRE(g_tib->get_text() == "gamma");
        tester.feed_input(ALT_CTRL_D);
        REQUIRE(list->length() == 4);
        REQUIRE(!has_line("gamma"));
        REQUIRE(g_tib->get_text().empty());
        REQUIRE(list->get_index() == list->length());
        REQUIRE(!list->get_saved_entry());
    }

    SECTION("remove-history refuses an edited line")
    {
        tester.feed_input(CTRL_P "x" ALT_CTRL_D);
        REQUIRE(list->length() == 5);
        REQUIRE(g_tib->get_text() == "alpha threex");
    }

    SECTION("remove-history on the new line does nothing")
    {
        tester.feed_input("draft" ALT_CTRL_D);
        REQUIRE(list->length() == 5);
        REQUIRE(g_tib->get_text() == "draft");
    }

    SECTION("remove-history removes an entry added by add-history")
    {
        tester.feed_input("delta" ALT_CTRL_K CTRL_P);
        REQUIRE(g_tib->get_text() == "delta");
        tester.feed_input(ALT_CTRL_D);
        REQUIRE(list->length() == 5);
        REQUIRE(!has_line("delta"));
        REQUIRE(g_tib->get_text() == "alpha three");

        history.load_history_list(false/*can_clean*/);
        REQUIRE(!has_line("delta"));
    }

    SECTION("add-history adds duplicates regardless of dupe_mode")
    {
        const char* mode = "ignore";
        SECTION("ignore") {}
        SECTION("erase_prev") { mode = "erase_prev"; }
        settings::find("history.dupe_mode")->set(mode);

        tester.feed_input("beta" ALT_CTRL_K);
        REQUIRE(list->length() == 6);
        REQUIRE(count_line("beta") == 2);

        history.load_history_list(false/*can_clean*/);
        REQUIRE(list->length() == 6);
        REQUIRE(count_line("beta") == 2);
    }

    SECTION("remove-history removes only the added duplicate")
    {
        tester.feed_input("beta" ALT_CTRL_K CTRL_P ALT_CTRL_D);
        REQUIRE(list->length() == 5);
        REQUIRE(count_line("beta") == 1);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "beta") == 0);

        history.load_history_list(false/*can_clean*/);
        REQUIRE(list->length() == 5);
        REQUIRE(count_line("beta") == 1);
        REQUIRE(strcmp(list->get_line(1, history_text::original), "beta") == 0);
    }

    SECTION("Index map stays parallel across several added lines")
    {
        tester.feed_input("delta" ALT_CTRL_K "epsilon" ALT_CTRL_K "zeta" ALT_CTRL_K);
        REQUIRE(list->length() == 8);
        tester.feed_input(CTRL_P CTRL_P);
        REQUIRE(g_tib->get_text() == "epsilon");
        tester.feed_input(ALT_CTRL_D);
        REQUIRE(list->length() == 7);

        history.load_history_list(false/*can_clean*/);
        REQUIRE(list->length() == 7);
        REQUIRE(!has_line("epsilon"));
        REQUIRE(has_line("delta"));
        REQUIRE(has_line("zeta"));
    }

    SECTION("erase_prev keeps the history list in sync")
    {
        settings::find("history.dupe_mode")->set("erase_prev");
        REQUIRE(history.add("beta"));
        REQUIRE(list->length() == 5);
        REQUIRE(count_line("beta") == 1);
        REQUIRE(strcmp(list->get_line(4, history_text::original), "beta") == 0);

        // Removing by index removes the corresponding line.
        REQUIRE(strcmp(list->get_line(2, history_text::original), "gamma") == 0);
        REQUIRE(history.remove(int32(2)));
        REQUIRE(list->length() == 4);
        REQUIRE(!has_line("gamma"));

        history.load_history_list(false/*can_clean*/);
        REQUIRE(list->length() == 4);
        REQUIRE(!has_line("gamma"));
        REQUIRE(strcmp(list->get_line(3, history_text::original), "beta") == 0);
    }

    SECTION("remove by index refuses an index past the end")
    {
        REQUIRE(!history.remove(int32(5)));
        REQUIRE(list->length() == 5);
    }

    SECTION("remove by index removes an in-memory-only entry")
    {
        REQUIRE(list->add_history("memory only"));
        REQUIRE(list->length() == 6);
        REQUIRE(history.remove(int32(5)));
        REQUIRE(list->length() == 5);
        REQUIRE(!has_line("memory only"));

        // The index map is still parallel with the history list.
        REQUIRE(history.remove(int32(3)));
        REQUIRE(!has_line("gamma"));
        history.load_history_list(false/*can_clean*/);
        REQUIRE(list->length() == 4);
        REQUIRE(!has_line("gamma"));
    }

    SECTION("clear empties the history list")
    {
        history.clear();
        REQUIRE(list->length() == 0);

        REQUIRE(history.add("delta"));
        REQUIRE(list->length() == 1);
        REQUIRE(history.remove(int32(0)));
        REQUIRE(list->length() == 0);

        history.load_history_list(false/*can_clean*/);
        REQUIRE(list->length() == 0);
    }

#undef ALT_CTRL_D
#undef ALT_CTRL_K
#undef PGUP
}
