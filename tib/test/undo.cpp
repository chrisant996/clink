// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "maybe_windows.h"
#include "test.h"
#include "test_util.h"
#include "tib.h"
#include "tib_private.h"

static void invoke_command(tib::editor_context& context, const char* name)
{
    const auto command = tib::editor_context::lookup_registered_command(name);
    REQUIRE(command != nullptr);
    REQUIRE(command(context, 0, name, nullptr) == 0);
}

TEST_CASE("Undo grouping")
{
    tib::editor_context context;
    context.initialize();

    SECTION("Merge insert into previous group")
    {
        const char utf8[] =
            "\xc2\xa2"          // U+00A2, 2 bytes.
            "\xe2\x82\xac"      // U+20AC, 3 bytes.
            "\xf0\x90\x8d\x88"; // U+10348, 4 bytes.
        for (const char c : utf8)
        {
            if (c)
                context.insert_char(c);
        }
        REQUIRE(context.get_text() == tib::cstring(utf8));

        context.undo();
        REQUIRE(context.get_text() == "\xc2\xa2\xe2\x82\xac");

        context.undo();
        REQUIRE(context.get_text() == "\xc2\xa2");

        context.undo();
        REQUIRE(context.get_text().empty());

        context.redo();
        REQUIRE(context.get_text() == "\xc2\xa2");

        context.redo();
        REQUIRE(context.get_text() == "\xc2\xa2\xe2\x82\xac");

        context.redo();
        REQUIRE(context.get_text() == tib::cstring(utf8));
    }

    SECTION("Continuation byte without previous group")
    {
        context.insert_char(char(0x80));
        context.undo();
        REQUIRE(context.get_text().empty());
    }

    SECTION("ASCII bytes remain separate groups")
    {
        context.insert_char('a');
        context.insert_char('b');
        context.undo();
        REQUIRE(context.get_text() == "a");
    }

    SECTION("Inserting empty text adds no undo entry")
    {
        context.insert_text("");
        context.insert_text("x", 0);
        context.insert_char('a');
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
        REQUIRE(!context.undo());
        REQUIRE(context.redo());
        REQUIRE(context.get_text() == "a");
    }
}

TEST_CASE("Typed undo joining rules")
{
    SECTION("Rapid input always joins")
    {
        REQUIRE(tib::can_join_typed_undo(0.05, 0, false, false));
        REQUIRE(tib::can_join_typed_undo(0.05, 100, false, false));
        REQUIRE(tib::can_join_typed_undo(0.05, 5, true, false));
    }

    SECTION("Input after a long pause never joins")
    {
        REQUIRE(!tib::can_join_typed_undo(5.0, 1, false, false));
        REQUIRE(!tib::can_join_typed_undo(10.0, 1, false, true));
    }

    SECTION("Moderately paced input joins up to 20 characters")
    {
        REQUIRE(tib::can_join_typed_undo(1.0, 1, false, false));
        REQUIRE(tib::can_join_typed_undo(1.0, 19, false, false));
        REQUIRE(!tib::can_join_typed_undo(1.0, 20, false, false));
    }

    SECTION("Moderately paced input starts a new entry at a word")
    {
        REQUIRE(tib::can_join_typed_undo(1.0, 3, false, true));     // "abc" + " "
        REQUIRE(tib::can_join_typed_undo(1.0, 4, true, true));      // "abc " + " "
        REQUIRE(!tib::can_join_typed_undo(1.0, 4, true, false));    // "abc " + "d"
    }
}

TEST_CASE("Typed input joins undo entries")
{
    tib::editor_context context;
    context.initialize();

    const auto type = [&context](const char* s) {
        context.insert_typed_text(s, strlen(s), context.get_overwrite_mode());
    };

    SECTION("Rapid typed input joins")
    {
        type("a");
        type("b");
        type("c");
        REQUIRE(context.get_text() == "abc");
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
        REQUIRE(context.redo());
        REQUIRE(context.get_text() == "abc");
    }

    SECTION("Multibyte typed input joins")
    {
        type("\xf0\x9f\x98\x80");   // U+1F600
        type("x");
        type("\xe2\x82\xac");       // U+20AC
        type("yz");                 // A batch.
        REQUIRE(context.get_text() == "\xf0\x9f\x98\x80x\xe2\x82\xacyz");
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
    }

    SECTION("Typed bytes of a codepoint join")
    {
        type("a");
        type("\xe2");
        type("\x82");
        type("\xac");
        REQUIRE(context.get_text() == "a\xe2\x82\xac");
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
    }

    SECTION("Non-typed insertion does not join")
    {
        context.insert_char('a');
        context.insert_char('b');
        type("c");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "a");
    }

    SECTION("Another edit starts a new entry")
    {
        type("a");
        type("b");
        context.insert_text("XY");
        type("c");
        REQUIRE(context.get_text() == "abXYc");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "abXY");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
    }

    SECTION("Deleting starts a new entry")
    {
        type("a");
        type("b");
        REQUIRE(context.backspace());
        type("c");
        REQUIRE(context.get_text() == "ac");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "a");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
    }

    SECTION("Moving the caret starts a new entry")
    {
        type("a");
        type("b");
        context.set_caret(1);
        type("x");
        REQUIRE(context.get_text() == "axb");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
    }

    SECTION("Replacing a selection starts a new entry")
    {
        type("a");
        type("b");
        context.set_selection(2, 1);
        REQUIRE(context.get_selection_state().has_selection());
        type("x");
        REQUIRE(context.get_text() == "ax");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
    }

    SECTION("Typed input after undo does not join")
    {
        type("a");
        type("b");
        context.insert_text("XY");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
        type("c");
        REQUIRE(context.get_text() == "abc");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
    }

    SECTION("Typed input nested in an undo group does not join")
    {
        context.begin_undo_group();
        type("a");
        type("b");
        context.end_undo_group();
        type("c");
        REQUIRE(context.get_text() == "abc");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
    }

    SECTION("Switching overwrite mode starts a new entry")
    {
        type("a");
        type("b");
        context.set_overwrite_mode(true);
        type("c");
        REQUIRE(context.get_text() == "abc");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "ab");
    }

    SECTION("Overwrite mode typed input joins")
    {
        context.initialize("abcdef");
        context.set_caret(0);
        context.clear_undo();
        context.set_overwrite_mode(true);
        type("x");
        type("y");
        type("\xe2");               // U+20AC typed one byte at a time.
        type("\x82");
        type("\xac");
        type("z");
        REQUIRE(context.get_text() == "xy\xe2\x82\xac" "zef");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "abcdef");
        REQUIRE(context.get_selection_state().get_caret() == 0);
        REQUIRE(context.redo());
        REQUIRE(context.get_text() == "xy\xe2\x82\xac" "zef");
    }
}

TEST_CASE("Undo all command")
{
    tib::editor_context context;
    context.initialize("original");
    context.set_selection(0, 4);
    context.clear_undo();

    context.insert_text(" one");
    context.insert_text(" two");
    context.set_caret(3);

    invoke_command(context, "undo-all");
    REQUIRE(context.get_text() == "original");
    REQUIRE(context.get_selection_state().get_anchor() == 0);
    REQUIRE(context.get_selection_state().get_caret() == 4);

    SECTION("Redo restores each change individually")
    {
        context.redo();
        REQUIRE(context.get_text() == " oneinal");

        context.redo();
        REQUIRE(context.get_text() == " one twoinal");
        REQUIRE(context.get_selection_state().get_caret() == 8);

        context.undo();
        REQUIRE(context.get_text() == " oneinal");
    }

    SECTION("A new edit replaces the redo records")
    {
        context.insert_text(" replacement");
        context.redo();
        REQUIRE(context.get_text() == " replacementinal");
    }
}

TEST_CASE("Undo all command after undo")
{
    tib::editor_context context;
    context.initialize();
    context.insert_text("one");
    context.insert_text(" two");
    context.insert_text(" three");
    context.undo();
    REQUIRE(context.get_text() == "one two");

    invoke_command(context, "undo-all");
    REQUIRE(context.get_text().empty());

    context.redo();
    REQUIRE(context.get_text() == "one");
    context.redo();
    REQUIRE(context.get_text() == "one two");
    context.redo();
    REQUIRE(context.get_text() == "one two three");
}

TEST_CASE("Undo merge since an undo id")
{
    tib::editor_context context;
    context.initialize();
    context.insert_text("start");

    SECTION("Merges entries after the id's entry into one")
    {
        const tib::undo_id id = context.get_current_undo_id();
        REQUIRE(id != 0);
        context.insert_text(" one");
        context.insert_text(" two");
        context.insert_text(" three");
        REQUIRE(context.merge_undo_since(id));
        REQUIRE(context.get_text() == "start one two three");

        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "start");
        REQUIRE(context.get_selection_state().get_caret() == 5);

        REQUIRE(context.redo());
        REQUIRE(context.get_text() == "start one two three");
        REQUIRE(context.get_selection_state().get_caret() == 19);

        REQUIRE(context.undo());
        REQUIRE(context.undo());
        REQUIRE(context.get_text().empty());
    }

    SECTION("No entries or one entry after the id's entry")
    {
        const tib::undo_id id = context.get_current_undo_id();
        REQUIRE(context.merge_undo_since(id));
        REQUIRE(context.get_text() == "start");
        context.insert_text(" one");
        REQUIRE(context.merge_undo_since(id));
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "start");
    }

    SECTION("Merges only through the current entry")
    {
        const tib::undo_id id = context.get_current_undo_id();
        context.insert_text(" one");
        context.insert_text(" two");
        context.insert_text(" three");
        REQUIRE(context.undo());
        REQUIRE(context.merge_undo_since(id));
        REQUIRE(context.get_text() == "start one two");

        REQUIRE(context.redo());
        REQUIRE(context.get_text() == "start one two three");
        REQUIRE(context.undo());
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "start");
    }

    SECTION("Id of an entry undone past is unreachable")
    {
        context.insert_text(" one");
        const tib::undo_id id = context.get_current_undo_id();
        context.insert_text(" two");
        REQUIRE(context.undo());
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "start");
        REQUIRE(!context.merge_undo_since(id));
    }

    SECTION("Id invalid after clearing undo")
    {
        const tib::undo_id id = context.get_current_undo_id();
        context.clear_undo();
        context.insert_text(" one");
        REQUIRE(!context.merge_undo_since(id));
        REQUIRE(!context.merge_undo_since(0));
    }

    SECTION("No current id while an undo group is open")
    {
        context.begin_undo_group();
        REQUIRE(context.get_current_undo_id() == 0);
        context.end_undo_group();
    }
}

TEST_CASE("Undo history state")
{
    tib::editor_context context;
    context.initialize("start");

    REQUIRE(!context.get_undo_history().is_modified());
    context.insert_text(" more");
    REQUIRE(context.get_undo_history().is_modified());
    REQUIRE(context.undo());
    REQUIRE(!context.get_undo_history().is_modified());

    tib::undo_history history = context.exchange_undo_history(tib::undo_history(), "");
    REQUIRE(!history.empty());
    REQUIRE(!history.is_modified());
    REQUIRE(history.get_current_text() != nullptr);
    REQUIRE(*history.get_current_text() == "start");

    // A deferred initial snapshot is neither modified nor has current text.
    history = context.exchange_undo_history(std::move(history), nullptr);
    REQUIRE(context.get_text() == "start");
    REQUIRE(!history.is_modified());
    REQUIRE(history.get_current_text() == nullptr);

    tib::undo_history moved(std::move(history));
    REQUIRE(history.empty());
    REQUIRE(!history.is_modified());
    REQUIRE(history.get_current_text() == nullptr);
    REQUIRE(!moved.empty());
}

TEST_CASE("Exchange undo history")
{
    tib::editor_context context;
    context.initialize("first");
    context.insert_text(" one");
    context.insert_text(" two");
    REQUIRE(context.get_text() == "first one two");

    // Exchanging in an empty undo history loads the given text, with nothing
    // to undo.
    tib::undo_history first = context.exchange_undo_history(tib::undo_history(), "second");
    REQUIRE(first.is_modified());
    REQUIRE(*first.get_current_text() == "first one two");
    REQUIRE(context.get_text() == "second");
    REQUIRE(context.get_caret() == 6);
    REQUIRE(!context.is_mark_active());
    REQUIRE(!context.undo());
    REQUIRE(context.get_text() == "second");

    SECTION("The first change undoes back to the loaded text")
    {
        context.set_caret(0);
        context.insert_text(">");
        REQUIRE(context.get_text() == ">second");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "second");
        REQUIRE(context.get_caret() == 0);
        REQUIRE(!context.undo());
    }

    SECTION("Round trip preserves undo and redo")
    {
        context.insert_text(" edit");
        tib::undo_history second = context.exchange_undo_history(std::move(first), "ignored");
        REQUIRE(*second.get_current_text() == "second edit");
        REQUIRE(context.get_text() == "first one two");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "first one");

        // Undone entries remain available for redo after a round trip.
        first = context.exchange_undo_history(std::move(second), nullptr);
        REQUIRE(first.is_modified());
        REQUIRE(*first.get_current_text() == "first one");
        REQUIRE(context.get_text() == "second edit");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "second");

        second = context.exchange_undo_history(std::move(first), nullptr);
        REQUIRE(context.get_text() == "first one");
        REQUIRE(context.redo());
        REQUIRE(context.get_text() == "first one two");
        REQUIRE(context.undo_all());
        REQUIRE(context.get_text() == "first");

        // Undone back to the initial snapshot is not modified.
        first = context.exchange_undo_history(std::move(second), nullptr);
        REQUIRE(!first.is_modified());
        REQUIRE(*first.get_current_text() == "first");
        REQUIRE(context.get_text() == "second");
    }

    SECTION("An open undo group continues in the incoming undo history")
    {
        context.begin_undo_group();
        context.insert_text(" grouped");
        tib::undo_history second = context.exchange_undo_history(std::move(first), nullptr);
        REQUIRE(context.get_text() == "first one two");
        REQUIRE(*second.get_current_text() == "second grouped");
        context.insert_text(" more");
        context.end_undo_group();
        REQUIRE(context.get_text() == "first one two more");

        // The rest of the group became one entry in the incoming history.
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "first one two");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "first one");

        // The outgoing history's group entry was completed.
        first = context.exchange_undo_history(std::move(second), nullptr);
        REQUIRE(context.get_text() == "second grouped");
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "second");
    }

    SECTION("Undo ids are unique across undo histories")
    {
        const tib::undo_id second_id = context.get_current_undo_id();
        REQUIRE(second_id != 0);
        context.exchange_undo_history(std::move(first), nullptr);
        REQUIRE(context.get_current_undo_id() != second_id);
        context.insert_text(" three");
        REQUIRE(!context.merge_undo_since(second_id));
    }
}

TEST_CASE("Input changing notifications")
{
    struct callbacks : tib::editor_callbacks
    {
        std::vector<std::pair<tib::input_change, size_t>> changes;
        void on_input_changing(tib::editor_context& ctx, tib::input_change change) override
        {
            changes.emplace_back(change, ctx.get_length());
        }
    } callback;

    // Reading a parameter requires the context to be owned by a shared_ptr.
    auto input = std::make_shared<tib::editor_context>();
    tib::editor_context& context = *input;
    context.set_callbacks(&callback);
    MAKE_CLEANUP([&context]() { context.set_callbacks(nullptr); });

    // Initializing doesn't notify, even with text.
    context.initialize("abc");
    REQUIRE(callback.changes.empty());

    // Each notification happens before its change.
    const auto require_one = [&](tib::input_change change, size_t length) {
        REQUIRE(callback.changes.size() == 1);
        REQUIRE(callback.changes[0].first == change);
        REQUIRE(callback.changes[0].second == length);
        callback.changes.clear();
    };

    context.initialize();
    context.insert_char('x');
    require_one(tib::input_change::edit, 0);

    context.insert_text("yz");
    require_one(tib::input_change::edit, 1);

    context.remove_text(0, 1);
    require_one(tib::input_change::edit, 3);

    context.undo();
    require_one(tib::input_change::edit, 2);

    context.redo();
    require_one(tib::input_change::edit, 3);

    context.undo_all();
    require_one(tib::input_change::edit, 2);

    // Overwrite input notifies once per typed character.
    context.insert_char('o', true);
    require_one(tib::input_change::edit, 0);
    context.insert_char('p', true);
    require_one(tib::input_change::edit, 1);

    // Nothing to undo or redo doesn't notify.
    context.initialize();
    REQUIRE(!context.undo());
    REQUIRE(!context.redo());
    REQUIRE(callback.changes.empty());

    context.insert_text("abc");
    callback.changes.clear();
    context.exchange_undo_history(tib::undo_history(), "other");
    require_one(tib::input_change::replace, 3);

    // Editing a parameter doesn't notify, nor does starting or ending it.
    auto request = std::make_shared<tib::parameter_request>();
    REQUIRE(context.start_read_parameter(request));
    context.insert_text("param");
    context.remove_text(0, 1);
    context.cancel_read_parameter();
    REQUIRE(callback.changes.empty());
    REQUIRE(context.get_text() == "other");
}
