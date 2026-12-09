// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "maybe_windows.h"
#include "test.h"
#include "test_util.h"
#include "tib.h"
#include "tib_private.h"

class self_insert_tester : public tib::editor_context
{
    typedef tib::editor_context base;

public:
    int32_t             dispatch(const tib::cstring& sequence, int32_t key, const tib::binding_target* binding, const tib::resolved_binding* resolved) noexcept override;
    uint32_t            get_dispatch_count() const noexcept { return m_dispatch_count; }

private:
    uint32_t            m_dispatch_count = 0;
};

int32_t self_insert_tester::dispatch(const tib::cstring& sequence, int32_t key, const tib::binding_target* binding, const tib::resolved_binding* resolved) noexcept
{
    ++m_dispatch_count;
    return base::dispatch(sequence, key, binding, resolved);
}

static void dispatch_macro(const char* text, std::shared_ptr<self_insert_tester>& input, tib::binding_resolver& resolver)
{
    tib::cstring macro(text);
    macro.append("\r");
    REQUIRE(input->push_macro_text(macro.c_str(), macro.length()) > 0);
    REQUIRE(!input->count_error_messages());

    for (;;)
    {
        const int32_t c = tib::term_in();
        REQUIRE(c >= 0);
        if (c == '\r')
            break;

        auto resolved = resolver.step(uint8_t(c));
        if (resolved.more())
            continue;
        REQUIRE(resolved.is_func_name("self-insert"));
        REQUIRE(resolved.dispatch());
    }
}

static std::shared_ptr<tib::key_table> make_quoted_insert_key_table(bool numeric_argument=false, bool include_abort=false)
{
    auto table = tib::make_default_key_table(numeric_argument);
    table->add("\021", tib::binding_target_func("quoted-insert"));
    if (include_abort)
        table->add("\007", tib::binding_target_func("abort"));
    return table;
}

static std::shared_ptr<tib::key_table> make_universal_argument_key_table(bool quoted_insert=false)
{
    auto table = tib::make_default_key_table(true/*numeric_argument*/);
    table->add("\025", tib::binding_target_func("universal-argument"));
    if (quoted_insert)
        table->add("\021", tib::binding_target_func("quoted-insert"));
    return table;
}

static tib::binding_handle invoke_quoted_insert(tib::binding_resolver& resolver)
{
    auto resolved = resolver.step('\021');
    REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
    REQUIRE(resolved.binding_target.is_func_name("quoted-insert"));
    REQUIRE(resolved.dispatch());
    auto target = resolved.dispatcher_target.lock();
    REQUIRE(target != nullptr);
    REQUIRE(!target->get_bindings().empty());
    return target->get_bindings().back().handle;
}

TEST_CASE("Quoted insert")
{
    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(make_quoted_insert_key_table(), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(input);

    SECTION("Inserts any valid input byte literally")
    {
        const uint8_t bytes[] = { 0x01, '\r', 0x1b, 0x7f, 0x80, 0xf9 };
        for (const uint8_t c : bytes)
        {
            auto byte_input = std::make_shared<self_insert_tester>();
            byte_input->initialize();
            byte_input->add_bindings(make_quoted_insert_key_table(), tib::binding_policy::exclusive);

            tib::binding_resolver byte_resolver;
            byte_resolver.add_target(byte_input);
            invoke_quoted_insert(byte_resolver);

            auto resolved = byte_resolver.step(c);
            REQUIRE(resolved.is_func_name("quoted-insert-byte"));
            REQUIRE(resolved.sequence.length() == 1);
            REQUIRE(uint8_t(resolved.sequence.c_str()[0]) == c);
            REQUIRE(resolved.dispatch());

            REQUIRE(byte_input->get_text().length() == 1);
            REQUIRE(uint8_t(byte_input->get_text().c_str()[0]) == c);
            REQUIRE(!strcmp(byte_input->get_last_command_name(), "quoted-insert"));
            REQUIRE(byte_input->get_last_command_func() == tib::quoted_insert);
        }
    }

    SECTION("Applies to exactly one byte")
    {
        invoke_quoted_insert(resolver);

        auto resolved = resolver.step('\r');
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatch());
        REQUIRE(!input->is_done());
        REQUIRE(input->get_text() == "\r");

        resolved = resolver.step('\r');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("accept-line"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->is_done());
    }

    SECTION("Does not invoke an abort binding")
    {
        auto table = make_quoted_insert_key_table(false/*numeric_argument*/, true/*include_abort*/);
        input->add_bindings(std::move(table), tib::binding_policy::exclusive);

        invoke_quoted_insert(resolver);
        auto resolved = resolver.step('\007');
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == tib::cstring("\007", 1));

        resolved = resolver.step('\007');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("abort"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == tib::cstring("\007", 1));
    }

    SECTION("Starting quoted input preserves the active mark")
    {
        input->initialize("abc");
        input->set_mark(1);
        input->set_mark_active();
        invoke_quoted_insert(resolver);
        REQUIRE(input->is_mark_active());
        auto resolved = resolver.step('x');
        REQUIRE(resolved.dispatch());
        REQUIRE(!input->is_mark_active());
        REQUIRE(input->get_text() == "abcx");
    }

    SECTION("Positive numeric argument repeats the next byte")
    {
        input->set_numeric_argument(5);
        invoke_quoted_insert(resolver);
        REQUIRE(input->get_numeric_argument() == 5);

        auto resolved = resolver.step('\r');
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "\r\r\r\r\r");
        REQUIRE(!input->has_numeric_argument());

        resolved = resolver.step('\r');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("accept-line"));
    }

    SECTION("Negative numeric argument quotes the next N bytes")
    {
        input->set_numeric_argument(-3);
        invoke_quoted_insert(resolver);
        REQUIRE(input->get_numeric_argument() == -3);

        const uint8_t bytes[] = { '\r', 0x1b, 0x01 };
        int remaining = -3;
        for (const uint8_t c : bytes)
        {
            auto resolved = resolver.step(c);
            REQUIRE(resolved.is_func_name("quoted-insert-byte"));
            REQUIRE(resolved.dispatch());
            if (++remaining < 0)
                REQUIRE(input->get_numeric_argument() == remaining);
            else
                REQUIRE(!input->has_numeric_argument());
        }
        REQUIRE(input->get_text() == "\r\x1b\x01");

        auto resolved = resolver.step('\r');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("accept-line"));
    }

    SECTION("Proper negative digit argument quotes exactly N bytes")
    {
        tib::editor_quirks quirks;
        quirks.bash_digit_argument = false;
        input->set_quirks(quirks);
        input->add_bindings(make_quoted_insert_key_table(true/*numeric_argument*/), tib::binding_policy::exclusive);

        auto resolved = resolver.step('\x1b');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::more);
        resolved = resolver.step('-');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_numeric_argument() == -1);

        resolved = resolver.step('\x1b');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::more);
        resolved = resolver.step('2');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_numeric_argument() == -2);

        invoke_quoted_insert(resolver);
        for (int32_t n = 0; n < 2; ++n)
        {
            resolved = resolver.step('\x7f');
            REQUIRE(resolved.is_func_name("quoted-insert-byte"));
            REQUIRE(resolved.dispatch());
        }
        REQUIRE(input->get_text() == "\x7f\x7f");

        resolved = resolver.step('\x7f');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("del-char-left"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "\x7f");
    }

    SECTION("Bash digit argument includes the implicit one")
    {
        tib::editor_quirks quirks;
        quirks.bash_digit_argument = true;
        input->set_quirks(quirks);
        input->add_bindings(make_quoted_insert_key_table(true/*numeric_argument*/), tib::binding_policy::exclusive);

        auto resolved = resolver.step('\x1b');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::more);
        resolved = resolver.step('-');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.dispatch());

        resolved = resolver.step('\x1b');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::more);
        resolved = resolver.step('2');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_numeric_argument() == -12);
    }

    SECTION("Discards a pending binding prefix")
    {
        auto resolved = resolver.step('\x1b');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::more);

        invoke_quoted_insert(resolver);
        resolved = resolver.step('x');
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "x");
    }

    SECTION("Clearing targets preserves target-owned quoted input")
    {
        auto quote = invoke_quoted_insert(resolver);
        resolver.clear_targets();
        resolver.add_target(input);

        auto resolved = resolver.step('\r');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        quote.remove();
    }

    SECTION("Returns quoted input to the initiating target")
    {
        auto other = std::make_shared<self_insert_tester>();
        other->initialize();

        auto other_table = std::make_shared<tib::key_table>();
        REQUIRE(other_table->add("x", tib::binding_target_func("accept-line")));
        other->add_bindings(std::move(other_table), tib::binding_policy::exclusive);
        resolver.add_target(other);

        invoke_quoted_insert(resolver);
        auto resolved = resolver.step('x');
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatcher_target.lock() == input);
        REQUIRE(input->get_text().empty());
        REQUIRE(other->get_text().empty());
        REQUIRE(!other->is_done());
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "x");
        REQUIRE(other->get_text().empty());
        REQUIRE(!other->is_done());
    }
}

TEST_CASE("Digit argument uses a modal key table")
{
    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(tib::make_default_key_table(true/*numeric_argument*/), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(input);

    auto resolved = resolver.step('\x1b');
    REQUIRE(resolved.outcome == tib::dispatch_outcome::more);
    resolved = resolver.step('0');
    REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
    REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_numeric_argument() == 0);

    resolved = resolver.step('1');
    REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
    REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_numeric_argument() == 1);

    resolved = resolver.step('\x1b');
    REQUIRE(resolved.outcome == tib::dispatch_outcome::more);
    resolved = resolver.step('2');
    REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
    REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_numeric_argument() == 12);

    resolved = resolver.step('x');
    REQUIRE(resolved.is_func_name("self-insert"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "xxxxxxxxxxxx");
    REQUIRE(!input->has_numeric_argument());

    resolved = resolver.step('3');
    REQUIRE(resolved.is_func_name("self-insert"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "xxxxxxxxxxxx3");
}

TEST_CASE("Universal argument uses a modal key table")
{
    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(make_universal_argument_key_table(), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(input);

    auto invoke_universal_argument = [&]()
    {
        auto resolved = resolver.step('\025');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("universal-argument"));
        REQUIRE(resolved.dispatch());
    };

    auto invoke_digit_argument = [&](char digit)
    {
        auto resolved = resolver.step('\x1b');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::more);
        resolved = resolver.step(digit);
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
        REQUIRE(resolved.dispatch());
    };

    SECTION("Supplies four and repeated invocations multiply by four")
    {
        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 4);
        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 16);

        auto resolved = resolver.step('x');
        REQUIRE(resolved.is_func_name("self-insert"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "xxxxxxxxxxxxxxxx");
        REQUIRE(!input->has_numeric_argument());
    }

    SECTION("Raw digits replace the implicit value")
    {
        invoke_universal_argument();
        for (const char c : "12")
        {
            if (!c)
                break;
            auto resolved = resolver.step(c);
            REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
            REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
            REQUIRE(resolved.dispatch());
        }
        REQUIRE(input->get_numeric_argument() == 12);

        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 12);

        auto resolved = resolver.step('x');
        REQUIRE(resolved.is_func_name("self-insert"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "xxxxxxxxxxxx");
    }

    SECTION("First invocation preserves an existing digit argument")
    {
        input->add_bindings(make_universal_argument_key_table(), tib::binding_policy::exclusive);
        invoke_digit_argument('5');
        REQUIRE(input->get_numeric_argument() == 5);

        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 5);
        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 20);
        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 80);
    }

    SECTION("First invocation after raw digits preserves their value")
    {
        invoke_universal_argument();

        auto resolved = resolver.step('5');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_numeric_argument() == 5);

        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 5);
        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 20);
        invoke_universal_argument();
        REQUIRE(input->get_numeric_argument() == 80);
    }

    SECTION("Accepts a leading minus before raw digits")
    {
        input->add_bindings(make_universal_argument_key_table(true/*quoted_insert*/), tib::binding_policy::exclusive);
        invoke_universal_argument();

        for (const char c : "-3")
        {
            if (!c)
                break;
            auto resolved = resolver.step(c);
            REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
            REQUIRE(resolved.binding_target.is_func_name("digit-argument"));
            REQUIRE(resolved.dispatch());
        }
        REQUIRE(input->get_numeric_argument() == -3);

        invoke_quoted_insert(resolver);
        for (const char c : "abc")
        {
            if (!c)
                break;
            auto resolved = resolver.step(c);
            REQUIRE(resolved.is_func_name("quoted-insert-byte"));
            REQUIRE(resolved.dispatch());
        }
        REQUIRE(input->get_text() == "abc");
        REQUIRE(!input->has_numeric_argument());
    }
}

TEST_CASE("Uppercase Alt input invokes do-lowercase-version")
{
    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(input);

    SECTION("Resolves to do-lowercase-version")
    {
        for (char key : { 'C', 'L', 'T', 'U' })
        {
            REQUIRE(resolver.step('\x1b').more());
            const auto resolved = resolver.step(key);
            REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
            REQUIRE(resolved.key == key);
            REQUIRE(resolved.sequence.length() == 2);
            REQUIRE(resolved.sequence.c_str()[0] == '\x1b');
            REQUIRE(resolved.sequence.c_str()[1] == key);
            REQUIRE(resolved.binding_target.is_func_name("do-lowercase-version"));
        }
    }

    SECTION("Dispatches the lowercase binding without replaying input")
    {
        input->initialize("mIXEd");
        input->set_caret(0);

        REQUIRE(resolver.step('\x1b').more());
        auto resolved = resolver.step('C');
        REQUIRE(resolved.is_func_name("do-lowercase-version"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "Mixed");
        REQUIRE(input->get_dispatch_count() == 2);
        REQUIRE(strcmp(input->get_last_command_name(), "capitalize") == 0);
    }

    SECTION("Preserves a numeric argument for the lowercase binding")
    {
        auto table = make_self_insert_key_table();
        REQUIRE(table->add("\x1b" "X", tib::binding_target_func("do-lowercase-version")));
        REQUIRE(table->add("\x1b" "x", tib::binding_target_func("forward-char")));
        input->add_bindings(std::move(table), tib::binding_policy::exclusive);

        input->initialize("abcdef");
        input->set_caret(0);
        input->set_numeric_argument(3);

        REQUIRE(resolver.step('\x1b').more());
        auto resolved = resolver.step('X');
        REQUIRE(resolved.is_func_name("do-lowercase-version"));
        REQUIRE(input->has_numeric_argument());
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_caret() == 3);
        REQUIRE(!input->has_numeric_argument());
    }

    SECTION("Missing lowercase binding is the same as an unbound key sequence")
    {
        auto table = make_self_insert_key_table();
        REQUIRE(table->add("\x1b" "X", tib::binding_target_func("do-lowercase-version")));
        input->add_bindings(std::move(table), tib::binding_policy::exclusive);
        input->set_numeric_argument(3);

        REQUIRE(resolver.step('\x1b').more());
        auto resolved = resolver.step('X');
        REQUIRE(resolved.is_func_name("do-lowercase-version"));
        REQUIRE(resolved.sequence == "\x1b" "X");
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text().empty());
        REQUIRE(!input->has_numeric_argument());
        REQUIRE(strcmp(input->get_last_command_name(), "do-lowercase-version") != 0);
    }

    SECTION("Hides a binding for the same key sequence in another key table")
    {
        auto base = std::make_shared<tib::key_table>();
        REQUIRE(base->add("\x1b" "X", tib::binding_target_func("accept-line")));
        auto overlay = std::make_shared<tib::key_table>();
        REQUIRE(overlay->add("\x1b" "X", tib::binding_target_func("do-lowercase-version")));
        auto tables = std::make_shared<tib::key_table_list>();
        tables->push_back(std::move(base));
        tables->push_back(std::move(overlay));
        input->add_bindings(std::move(tables), tib::binding_policy::exclusive);

        REQUIRE(resolver.step('\x1b').more());
        auto resolved = resolver.step('X');
        REQUIRE(resolved.is_func_name("do-lowercase-version"));
        REQUIRE(resolved.dispatch());
        REQUIRE(!input->is_done());
    }

    SECTION("Uses a lowercase binding from another key table")
    {
        auto base = std::make_shared<tib::key_table>();
        REQUIRE(base->add("\x1b" "x", tib::binding_target_func("accept-line")));
        auto overlay = std::make_shared<tib::key_table>();
        REQUIRE(overlay->add("\x1b" "X", tib::binding_target_func("do-lowercase-version")));
        auto tables = std::make_shared<tib::key_table_list>();
        tables->push_back(std::move(base));
        tables->push_back(std::move(overlay));
        input->add_bindings(std::move(tables), tib::binding_policy::exclusive);

        REQUIRE(resolver.step('\x1b').more());
        auto resolved = resolver.step('X');
        REQUIRE(resolved.is_func_name("do-lowercase-version"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->is_done());
    }

    SECTION("Lowercase binding can be a macro")
    {
        auto table = make_self_insert_key_table();
        REQUIRE(table->add("\x1b" "X", tib::binding_target_func("do-lowercase-version")));
        REQUIRE(table->add("\x1b" "x", tib::binding_target_macro("ab")));
        input->add_bindings(std::move(table), tib::binding_policy::exclusive);

        REQUIRE(resolver.step('\x1b').more());
        auto resolved = resolver.step('X');
        REQUIRE(resolved.is_func_name("do-lowercase-version"));
        REQUIRE(resolved.dispatch());
        REQUIRE(tib::term_has_macro_input());
        REQUIRE(tib::term_in() == 'a');
        REQUIRE(tib::term_in() == 'b');
        REQUIRE(!tib::term_has_macro_input());
    }
}

TEST_CASE("Quoted insert does not read ahead")
{
    REQUIRE(!tib::g_optimize_self_insert);
    const bool optimize_self_insert = tib::g_optimize_self_insert;
    MAKE_CLEANUP([optimize_self_insert]() { tib::g_optimize_self_insert = optimize_self_insert; });
    tib::g_optimize_self_insert = true;

    test_input_stream stream("ab");

    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(make_quoted_insert_key_table(), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(input);
    invoke_quoted_insert(resolver);

    auto resolved = resolver.step(uint8_t(tib::term_in()));
    REQUIRE(resolved.is_func_name("quoted-insert-byte"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_dispatch_count() == 2);
    REQUIRE(!stream.empty());
    REQUIRE(input->get_text() == "a");

    resolved = resolver.step(uint8_t(tib::term_in()));
    REQUIRE(resolved.is_func_name("self-insert"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_dispatch_count() == 3);
    REQUIRE(stream.empty());
    REQUIRE(input->get_text() == "ab");

    // Rapid typed input joins into a single undo entry.
    input->undo();
    REQUIRE(input->get_text().empty());
}

// Steps all but the last byte of a multibyte quoted unit, verifying that each
// waits for more input, and then returns the result of stepping the last byte.
static tib::resolved_binding step_quoted_codepoint(tib::binding_resolver& resolver, const char* codepoint)
{
    const size_t length = strlen(codepoint);
    REQUIRE(length > 0);
    for (size_t i = 0; i + 1 < length; ++i)
    {
        auto resolved = resolver.step(uint8_t(codepoint[i]));
        REQUIRE(resolved.more());
        // The one-byte fallback makes the partial codepoint ambiguous, so a
        // timeout can commit it.
        REQUIRE(resolved.ambiguous());
    }
    return resolver.step(uint8_t(codepoint[length - 1]));
}

TEST_CASE("Quoted insert of UTF8")
{
    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(make_quoted_insert_key_table(), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(input);

    SECTION("Quotes a complete codepoint as a unit")
    {
        const char* const codepoints[] = { "\xc2\xa2", "\xe2\x82\xac", "\xf0\x9f\x98\x80" };
        for (const char* const codepoint : codepoints)
        {
            input->initialize();
            invoke_quoted_insert(resolver);

            auto resolved = step_quoted_codepoint(resolver, codepoint);
            REQUIRE(resolved.is_func_name("quoted-insert-byte"));
            REQUIRE(resolved.sequence == tib::cstring(codepoint));
            REQUIRE(resolved.dispatch());
            REQUIRE(input->get_text() == tib::cstring(codepoint));
            REQUIRE(!input->is_quoted_insert_pending());
            REQUIRE(!strcmp(input->get_last_command_name(), "quoted-insert"));

            resolved = resolver.step('\r');
            REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
            REQUIRE(resolved.binding_target.is_func_name("accept-line"));
        }
    }

    SECTION("Quoting the first codepoint of a ZWJ sequence preserves the sequence")
    {
        // U+1F469 WOMAN, U+200D ZERO WIDTH JOINER, U+1F3ED FACTORY.
        const char woman[] = "\xf0\x9f\x91\xa9";
        const char zwj[] = "\xe2\x80\x8d";
        const char factory[] = "\xf0\x9f\x8f\xad";

        invoke_quoted_insert(resolver);
        auto resolved = step_quoted_codepoint(resolver, woman);
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatch());

        for (const char* const codepoint : { zwj, factory })
        {
            const size_t length = strlen(codepoint);
            for (size_t i = 0; i < length; ++i)
            {
                resolved = resolver.step(uint8_t(codepoint[i]));
                if (i + 1 < length)
                    REQUIRE(resolved.more());
            }
            REQUIRE(resolved.is_func_name("self-insert"));
            REQUIRE(resolved.dispatch());
        }

        tib::cstring expected(woman);
        expected.append(zwj);
        expected.append(factory);
        REQUIRE(input->get_text() == expected);
    }

    SECTION("Positive numeric argument repeats the whole codepoint")
    {
        const char codepoint[] = "\xf0\x9f\x98\x80";
        input->set_numeric_argument(3);
        invoke_quoted_insert(resolver);

        auto resolved = step_quoted_codepoint(resolver, codepoint);
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatch());

        tib::cstring expected;
        for (int32_t n = 0; n < 3; ++n)
            expected.append(codepoint);
        REQUIRE(input->get_text() == expected);
        REQUIRE(!input->has_numeric_argument());

        input->undo();
        REQUIRE(input->get_text().empty());
    }

    SECTION("Negative numeric argument counts codepoints")
    {
        const char codepoint[] = "\xf0\x9f\x98\x80";
        input->set_numeric_argument(-2);
        invoke_quoted_insert(resolver);

        auto resolved = step_quoted_codepoint(resolver, codepoint);
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_numeric_argument() == -1);
        REQUIRE(input->is_quoted_insert_pending());

        resolved = resolver.step('\r');
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.dispatch());
        REQUIRE(!input->has_numeric_argument());
        REQUIRE(!input->is_quoted_insert_pending());

        tib::cstring expected(codepoint);
        expected.append("\r");
        REQUIRE(input->get_text() == expected);

        resolved = resolver.step('\r');
        REQUIRE(resolved.outcome == tib::dispatch_outcome::match);
        REQUIRE(resolved.binding_target.is_func_name("accept-line"));
    }

    SECTION("Timeout on a partial codepoint quotes the lead byte")
    {
        invoke_quoted_insert(resolver);
        auto resolved = resolver.step(0xf0);
        REQUIRE(resolved.more());
        REQUIRE(resolved.ambiguous());

        resolved = resolver.resolve_pending();
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.sequence == "\xf0");
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "\xf0");
        REQUIRE(!input->is_quoted_insert_pending());

        resolved = resolver.step('x');
        REQUIRE(resolved.is_func_name("self-insert"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "\xf0x");
    }

    SECTION("Lead byte followed by a non-continuation byte quotes only the lead byte")
    {
        invoke_quoted_insert(resolver);
        REQUIRE(resolver.step(0xf0).more());

        auto resolved = resolver.step('a');
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.sequence == "\xf0");
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "\xf0");
        REQUIRE(!input->is_quoted_insert_pending());

        // The mismatched byte is replayed through the ordinary bindings.
        REQUIRE(tib::term_in() == 'a');
        resolved = resolver.step('a');
        REQUIRE(resolved.is_func_name("self-insert"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "\xf0" "a");
    }
}

TEST_CASE("Self insert optimization")
{
    REQUIRE(!tib::g_optimize_self_insert);
    const bool optimize_self_insert = tib::g_optimize_self_insert;
    MAKE_CLEANUP([optimize_self_insert]() { tib::g_optimize_self_insert = optimize_self_insert; });

    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(input);

    const char utf8[] = "\xf0\x9f\x9a\xa8\xf0\x9f\x98\x8eHello";

    SECTION("Disabled")
    {
        dispatch_macro(utf8, input, resolver);
        REQUIRE(input->get_dispatch_count() == 7);
        REQUIRE(input->get_text() == tib::cstring(utf8));
    }

    SECTION("Enabled")
    {
        tib::g_optimize_self_insert = true;
        dispatch_macro(utf8, input, resolver);
        REQUIRE(input->get_dispatch_count() == 1);
        REQUIRE(input->get_text() == tib::cstring(utf8));
    }
}

TEST_CASE("Numeric self insert repeats a complete UTF8 codepoint")
{
    const char* const codepoints[] = { "\xc2\xa2", "\xe2\x82\xac", "\xf0\x9f\x98\x80" };
    for (const char* const codepoint : codepoints)
    {
        auto input = std::make_shared<self_insert_tester>();
        input->initialize();
        input->add_bindings(tib::make_default_key_table(true/*numeric_argument*/), tib::binding_policy::exclusive);

        tib::binding_resolver resolver;
        resolver.add_target(input);

        REQUIRE(resolver.step('\x1b').more());
        auto argument = resolver.step('2');
        REQUIRE(argument.is_func_name("digit-argument"));
        REQUIRE(argument.dispatch());
        REQUIRE(input->get_numeric_argument() == 2);

        const size_t length = strlen(codepoint);
        for (size_t i = 0; i < length; ++i)
        {
            auto resolved = resolver.step(uint8_t(codepoint[i]));
            if (i + 1 < length)
            {
                REQUIRE(resolved.more());
                REQUIRE(!resolved.ambiguous());
                REQUIRE(resolver.resolve_pending().more());
            }
            else
            {
                REQUIRE(resolved.is_func_name("self-insert"));
                REQUIRE(resolved.sequence == tib::cstring(codepoint));
                REQUIRE(resolved.dispatch());
            }
        }

        tib::cstring expected(codepoint);
        expected.append(codepoint);
        REQUIRE(input->get_text() == expected);
        REQUIRE(input->get_dispatch_count() == 2);
        REQUIRE(!input->has_numeric_argument());
        input->undo();
        REQUIRE(input->get_text().empty());
    }
}

TEST_CASE("Malformed UTF8 self insert does not stall subsequent input")
{
    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);
    tib::binding_resolver resolver;
    resolver.add_target(input);

    REQUIRE(resolver.step(0xf0).more());
    REQUIRE(resolver.step(0x80).outcome == tib::dispatch_outcome::miss);
    auto resolved = resolver.step('x');
    REQUIRE(resolved.is_func_name("self-insert"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "x");
}

TEST_CASE("Self insert optimization respects bindings")
{
    const bool optimize_self_insert = tib::g_optimize_self_insert;
    MAKE_CLEANUP([optimize_self_insert]() { tib::g_optimize_self_insert = optimize_self_insert; });
    tib::g_optimize_self_insert = true;

    SECTION("Stops before a bound printable byte")
    {
        test_input_stream stream("abx");
        auto input = std::make_shared<self_insert_tester>();
        input->initialize();
        auto table = tib::make_default_key_table();
        REQUIRE(table->add("x", tib::binding_target_func("toggle-overwrite-mode")));
        input->add_bindings(table, tib::binding_policy::exclusive);

        tib::binding_resolver resolver;
        resolver.add_target(input);
        auto resolved = resolver.step(uint8_t(tib::term_in()));
        REQUIRE(resolved.is_func_name("self-insert"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "ab");
        REQUIRE(tib::term_in_peek() == 'x');
        REQUIRE(tib::term_in() == 'x');
        REQUIRE(input->get_dispatch_count() == 1);
    }

    SECTION("Stops before a printable binding prefix")
    {
        test_input_stream stream("abc");
        auto input = std::make_shared<self_insert_tester>();
        input->initialize();
        auto table = tib::make_default_key_table();
        REQUIRE(table->add("bc", tib::binding_target_func("toggle-overwrite-mode")));
        input->add_bindings(table, tib::binding_policy::exclusive);

        tib::binding_resolver resolver;
        resolver.add_target(input);
        auto resolved = resolver.step(uint8_t(tib::term_in()));
        REQUIRE(resolved.is_func_name("self-insert"));

        tib::binding_resolver probe(&resolved);
        REQUIRE(probe.step('b').outcome == tib::dispatch_outcome::more);
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "a");
        REQUIRE(tib::term_in_peek() == 'b');
        REQUIRE(tib::term_in() == 'b');
        REQUIRE(input->get_dispatch_count() == 1);
    }

    SECTION("Replays UTF8 lookahead when a codepoint is bound")
    {
        test_input_stream stream("a\xc2\xa2");
        auto input = std::make_shared<self_insert_tester>();
        input->initialize();
        auto table = tib::make_default_key_table();
        REQUIRE(table->add("\xc2\xa2", tib::binding_target_func("toggle-overwrite-mode")));
        input->add_bindings(table, tib::binding_policy::exclusive);

        tib::binding_resolver resolver;
        resolver.add_target(input);
        auto resolved = resolver.step(uint8_t(tib::term_in()));
        REQUIRE(resolved.is_func_name("self-insert"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "a");
        REQUIRE(tib::term_in() == 0xc2);
        resolved = resolver.step(0xc2);
        REQUIRE(resolved.more());
        resolved = resolver.step(uint8_t(tib::term_in()));
        REQUIRE(resolved.is_func_name("toggle-overwrite-mode"));
        REQUIRE(resolved.dispatch());
        REQUIRE(input->get_text() == "a");
        REQUIRE(input->get_overwrite_mode());
    }

    SECTION("Does not dispatch after the producing resolver expires")
    {
        test_input_stream stream("b");
        auto input = std::make_shared<self_insert_tester>();
        input->initialize();
        input->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);

        tib::resolved_binding resolved;
        {
            tib::binding_resolver resolver;
            resolver.add_target(input);
            resolved = resolver.step('a');
        }
        REQUIRE(resolved.is_func_name("self-insert"));

        REQUIRE(!resolved.dispatch());
        REQUIRE(input->get_text().empty());
        REQUIRE(input->get_dispatch_count() == 0);
        REQUIRE(tib::term_in() == 'b');
    }

    SECTION("A forwarded command without a resolved binding does not read ahead")
    {
        test_input_stream stream("b");
        tib::editor_context input;
        input.initialize();
        REQUIRE(dispatch_self_insert(input, "a", 'a') == 0);
        REQUIRE(input.get_text() == "a");
        REQUIRE(tib::term_in() == 'b');
    }
}

TEST_CASE("Optimized self insert undo grouping")
{
    REQUIRE(!tib::g_optimize_self_insert);
    const bool optimize_self_insert = tib::g_optimize_self_insert;
    MAKE_CLEANUP([optimize_self_insert]() { tib::g_optimize_self_insert = optimize_self_insert; });
    tib::g_optimize_self_insert = true;

    auto input = std::make_shared<self_insert_tester>();
    input->initialize();
    input->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(input);

    const char utf8[] = "\xf0\x9f\x9a\xa8\xf0\x9f\x98\x8eHello";
    dispatch_macro(utf8, input, resolver);
    REQUIRE(input->get_dispatch_count() == 1);
    REQUIRE(input->get_text() == tib::cstring(utf8));

    input->undo();
    REQUIRE(input->get_text().empty());

    input->redo();
    REQUIRE(input->get_text() == tib::cstring(utf8));
}

static int32_t capture_character(tib::editor_context&, int32_t, const char*, const tib::resolved_binding*);
static int32_t cancel_capture(tib::editor_context&, int32_t, const char*, const tib::resolved_binding*);

class character_reader : public tib::editor_context
{
public:
    void start()
    {
        auto table = std::make_shared<tib::key_table>();
        table->add("%s", tib::binding_target_func("test-capture-character"), true);
        table->add("\007", tib::binding_target_func("test-cancel-capture"));
        auto tables = std::make_shared<tib::key_table_list>();
        tables->push_back(table);
        static const tib::editor_command commands[] = {
            { "test-capture-character", capture_character },
            { "test-cancel-capture", cancel_capture },
        };
        auto mode = std::make_shared<tib::contextual_mode>();
        mode->bindings = tables;
        mode->policy = tib::binding_policy::exclusive;
        mode->set_commands(commands);
        capture = add_mode(mode, "character-reader");
    }
    tib::binding_handle capture;
    std::function<void(const tib::cstring&)> on_character;
};

static int32_t capture_character(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding* resolved)
{
    auto& reader = static_cast<character_reader&>(ctx);
    const tib::cstring character(resolved->sequence);
    reader.end_mode(reader.capture, false);
    reader.on_character(character);
    return 0;
}

static int32_t cancel_capture(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*)
{
    static_cast<character_reader&>(ctx).capture.remove();
    return 0;
}

TEST_CASE("A command reads a character using an exclusive pattern table")
{
    const bool optimize = tib::g_optimize_self_insert;
    MAKE_CLEANUP([optimize]() { tib::g_optimize_self_insert = optimize; });
    tib::g_optimize_self_insert = true;
    auto reader = std::make_shared<character_reader>();
    reader->initialize("original");
    auto base = tib::make_default_key_table();
    REQUIRE(base->add("\xf0\x9f\x98\x80x", tib::binding_target_func("accept-line")));
    reader->add_bindings(base, tib::binding_policy::exclusive);
    reader->start();
    tib::binding_resolver resolver;
    resolver.add_target(reader);
    int received = 0;
    reader->on_character = [&](const tib::cstring& character) {
        REQUIRE(!reader->capture);
        REQUIRE(character == (received ? "x" : "\xf0\x9f\x98\x80"));
        ++received;
        if (received == 1)
            reader->start();
    };

    test_input_stream stream("\xf0\x9f\x98\x80xy");
    for (int i = 0; i < 4; ++i)
    {
        auto resolved = resolver.step(uint8_t(tib::term_in()));
        if (i < 3)
            REQUIRE(resolved.more());
        else
        {
            REQUIRE(resolved.is_func_name("test-capture-character"));
            REQUIRE(resolved.dispatch());
        }
    }
    REQUIRE(received == 1);
    REQUIRE(reader->capture);
    REQUIRE(reader->get_text() == "original");
    REQUIRE(tib::term_in_peek() == 'x');
    auto resolved = resolver.step(uint8_t(tib::term_in()));
    REQUIRE(resolved.dispatch());
    REQUIRE(received == 2);
    REQUIRE(!reader->capture);
    REQUIRE(reader->get_text() == "original");
    REQUIRE(tib::term_in_peek() == 'y');

    reader->start();
    resolved = resolver.step('\002');
    REQUIRE(resolved.outcome == tib::dispatch_outcome::miss);
    REQUIRE(reader->capture);
    resolved = resolver.step('\007');
    REQUIRE(resolved.is_func_name("test-cancel-capture"));
    REQUIRE(resolved.dispatch());
    REQUIRE(!reader->capture);
    REQUIRE(received == 2);
    REQUIRE(tib::term_in() == 'y');
    REQUIRE(stream.empty());
}

TEST_CASE("Quoted input binding mode lifetime")
{
    auto input = std::make_shared<tib::editor_context>();
    input->initialize();
    input->add_bindings(make_quoted_insert_key_table(), tib::binding_policy::exclusive);
    tib::binding_resolver resolver;
    resolver.add_target(input);
    auto quote = invoke_quoted_insert(resolver);

    SECTION("Resolution and probing do not consume the mode")
    {
        REQUIRE(resolver.is_keyseq_recognized("\0\xff", 2));
        REQUIRE(quote);
        auto resolved = resolver.step('\r');
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.params.empty());
        REQUIRE(resolved.sequence == "\r");
        REQUIRE(quote);
        resolver.reset();
        REQUIRE(quote);
        REQUIRE(input->get_text().empty());
        REQUIRE(resolved.dispatch());
        REQUIRE(!quote);
        REQUIRE(input->get_text() == "\r");
    }

    SECTION("NUL is captured and consumed without inserting")
    {
        auto resolved = resolver.step(0);
        REQUIRE(resolved.is_func_name("quoted-insert-byte"));
        REQUIRE(resolved.params.empty());
        REQUIRE(resolved.sequence.equals("\0", 1));
        REQUIRE(resolved.dispatch());
        REQUIRE(!quote);
        REQUIRE(input->get_text().empty());
    }

    SECTION("Zero repeats consume one byte")
    {
        quote.remove();
        input->set_numeric_argument(0);
        quote = invoke_quoted_insert(resolver);
        auto resolved = resolver.step('\r');
        REQUIRE(resolved.dispatch());
        REQUIRE(!quote);
        REQUIRE(input->get_text().empty());
        REQUIRE(resolver.step('\r').is_func_name("accept-line"));
    }

    SECTION("Negative count consumes NUL as one of the quoted bytes")
    {
        quote.remove();
        input->set_numeric_argument(-2);
        quote = invoke_quoted_insert(resolver);
        auto resolved = resolver.step(0);
        REQUIRE(resolved.dispatch());
        REQUIRE(quote);
        resolved = resolver.step('\r');
        REQUIRE(resolved.dispatch());
        REQUIRE(!quote);
        REQUIRE(input->get_text() == "\r");
    }

    SECTION("Explicit cancellation restores normal bindings")
    {
        quote.remove();
        REQUIRE(!quote);
        REQUIRE(resolver.step('\r').is_func_name("accept-line"));
    }

    SECTION("Editor reset cancels the mode")
    {
        input->reset_state();
        REQUIRE(!quote);
        REQUIRE(resolver.step('\r').is_func_name("accept-line"));
    }

    SECTION("Initialization cancels the mode")
    {
        input->initialize();
        REQUIRE(!quote);
        REQUIRE(resolver.step('\r').is_func_name("accept-line"));
    }

    SECTION("Finishing input cancels the mode")
    {
        input->set_done();
        REQUIRE(!quote);
    }

    SECTION("Removing the mode registration cancels it")
    {
        auto handle = input->get_bindings().back().handle;
        handle.remove();
        REQUIRE(!quote);
        REQUIRE(resolver.step('\r').is_func_name("accept-line"));
    }

    SECTION("Other targets retain normal binding priority")
    {
        auto earlier = std::make_shared<tib::editor_context>();
        earlier->initialize();
        auto table = std::make_shared<tib::key_table>();
        REQUIRE(table->add("x", tib::binding_target_func("accept-line")));
        earlier->add_bindings(table, tib::binding_policy::exclusive);
        resolver.clear_targets();
        resolver.add_target(earlier);
        resolver.add_target(input);
        auto resolved = resolver.step('x');
        REQUIRE(resolved.is_func_name("accept-line"));
        REQUIRE(resolved.dispatcher_target.lock() == earlier);
        REQUIRE(resolved.dispatch());
        REQUIRE(earlier->is_done());
        REQUIRE(quote);
        REQUIRE(input->get_text().empty());
    }
}

TEST_CASE("Self insert does not use unrelated pattern parameters")
{
    const bool optimize = tib::g_optimize_self_insert;
    MAKE_CLEANUP([optimize]() { tib::g_optimize_self_insert = optimize; });
    tib::g_optimize_self_insert = true;
    auto input = std::make_shared<tib::editor_context>();
    input->initialize();
    auto table = tib::make_default_key_table();
    REQUIRE(table->add("[%#]", tib::binding_target_func("self-insert"), true));
    input->add_bindings(table, tib::binding_policy::exclusive);
    tib::binding_resolver resolver;
    resolver.add_target(input);
    test_input_stream stream("x");
    REQUIRE(resolver.step('[').more());
    REQUIRE(resolver.step('1').more());
    REQUIRE(resolver.step('2').more());
    auto resolved = resolver.step(']');
    REQUIRE(resolved.is_func_name("self-insert"));
    REQUIRE(resolved.params.size() == 1);
    REQUIRE(resolved.params[0] == "12");
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "]");
    REQUIRE(tib::term_in() == 'x');
}

TEST_CASE("Self insert batching preserves binding fallback notifications")
{
    struct callbacks : tib::editor_callbacks
    {
        bool installed = false;
        uint32_t fallbacks = 0;
        tib::binding_handle mode;
        bool on_dispatch(tib::editor_context& ctx, const char*) override
        {
            if (!installed)
            {
                installed = true;
                mode = ctx.add_bindings(std::make_shared<tib::key_table>(), tib::binding_policy::fallback);
            }
            return false;
        }
        void on_binding_fallback(tib::editor_context&, const tib::binding_handle& crossed) override
        {
            REQUIRE(crossed == mode);
            ++fallbacks;
            mode.remove();
        }
    } callback;
    const bool optimize = tib::g_optimize_self_insert;
    MAKE_CLEANUP([optimize]() { tib::g_optimize_self_insert = optimize; });
    tib::g_optimize_self_insert = true;
    auto input = std::make_shared<tib::editor_context>();
    input->initialize();
    input->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);
    input->set_callbacks(&callback);
    tib::binding_resolver resolver;
    resolver.add_target(input);
    test_input_stream stream("ab");
    auto resolved = resolver.step(uint8_t(tib::term_in()));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "a");
    REQUIRE(callback.fallbacks == 0);
    REQUIRE(tib::term_in_peek() == 'b');
    resolved = resolver.step(uint8_t(tib::term_in()));
    REQUIRE(resolved.has_binding_fallback());
    REQUIRE(resolved.dispatch());
    REQUIRE(callback.fallbacks == 1);
    REQUIRE(!callback.mode);
    REQUIRE(input->get_text() == "ab");
    input->set_callbacks(nullptr);
}

TEST_CASE("Unbound dispatch does not synthesize self insert")
{
    tib::editor_context input;
    input.initialize("original");
    REQUIRE(input.dispatch("x", 'x', nullptr, nullptr) < 0);
    REQUIRE(input.get_text() == "original");
    REQUIRE(dispatch_self_insert(input, "x", 'x') == 0);
    REQUIRE(input.get_text() == "originalx");
}

TEST_CASE("Quoted input rejects a second start and quotes its own key")
{
    auto input = std::make_shared<tib::editor_context>();
    input->initialize();
    input->add_bindings(make_quoted_insert_key_table(), tib::binding_policy::exclusive);
    REQUIRE(tib::editor_context::lookup_registered_command("quoted-insert-byte") == nullptr);
    REQUIRE(input->find_available_command("quoted-insert-byte") == nullptr);
    input->set_numeric_argument(3);
    auto quote = input->start_quoted_insert();
    REQUIRE(quote);
    const auto count = input->get_bindings().size();
    REQUIRE(input->find_available_command("quoted-insert-byte") != nullptr);

    REQUIRE(!input->start_quoted_insert());
    REQUIRE(input->get_bindings().size() == count);
    REQUIRE(quote);
    REQUIRE(input->get_numeric_argument() == 3);

    tib::binding_resolver resolver;
    resolver.add_target(input);
    auto resolved = resolver.step('\021');
    REQUIRE(resolved.is_func_name("quoted-insert-byte"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == tib::cstring("\021\021\021", 3));
    REQUIRE(!quote);
    REQUIRE(input->find_available_command("quoted-insert-byte") == nullptr);
}

TEST_CASE("Quoted input inside a parameter request restores the request")
{
    auto input = std::make_shared<tib::editor_context>();
    input->initialize("original");
    auto request = std::make_shared<tib::parameter_request>();
    request->initial_text = "parameter";
    REQUIRE(input->start_read_parameter(request));
    input->end_of_input();
    const auto quote = input->start_quoted_insert();
    REQUIRE(quote);
    tib::binding_resolver resolver;
    resolver.add_target(input);
    auto resolved = resolver.step('\r');
    REQUIRE(resolved.dispatch());
    REQUIRE(!quote);
    REQUIRE(input->is_read_parameter());
    REQUIRE(input->get_text() == "parameter\r");
    tib::cstring parameter;
    REQUIRE(input->accept_read_parameter(parameter));
    REQUIRE(parameter == "parameter\r");
    REQUIRE(input->get_text() == "original");
}

TEST_CASE("Debug names do not identify built-in quoted state")
{
    auto input = std::make_shared<tib::editor_context>();
    input->initialize();
    auto unrelated = std::make_shared<tib::contextual_mode>();
    auto unrelated_tables = std::make_shared<tib::key_table_list>();
    unrelated_tables->push_back(std::make_shared<tib::key_table>());
    unrelated->bindings = unrelated_tables;
    auto handle = input->add_mode(unrelated, "quoted-insert");
    REQUIRE(handle);
    REQUIRE(input->find_available_command("quoted-insert-byte") == nullptr);
    auto quote = input->start_quoted_insert();
    REQUIRE(quote);
    REQUIRE(quote != handle);
    tib::binding_resolver resolver;
    resolver.add_target(input);
    auto resolved = resolver.step('x');
    REQUIRE(resolved.is_func_name("quoted-insert-byte"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "x");
    REQUIRE(!quote);
    REQUIRE(input->find_available_command("quoted-insert-byte") == nullptr);
    REQUIRE(handle);
    handle.remove();
}

TEST_CASE("Parameter request policies take precedence over existing quoted bindings")
{
    auto input = std::make_shared<tib::editor_context>();
    input->initialize("original");
    input->set_numeric_argument(2);
    const auto quote = input->start_quoted_insert();
    REQUIRE(quote);
    auto request = std::make_shared<tib::parameter_request>();
    request->initial_text = "parameter";
    REQUIRE(input->start_read_parameter(request));
    REQUIRE(quote);
    REQUIRE(!input->start_quoted_insert()); // Suspension does not allow a second quote.
    SECTION("Accepting the request exposes the quoted bindings")
    {
        tib::cstring parameter;
        REQUIRE(input->accept_read_parameter(parameter));
        REQUIRE(parameter == "parameter");
    }
    SECTION("Cancelling the request exposes the quoted bindings")
    {
        input->cancel_read_parameter();
    }
    REQUIRE(input->get_text() == "original");
    REQUIRE(quote);
    tib::binding_resolver resolver;
    resolver.add_target(input);
    auto resolved = resolver.step('x');
    REQUIRE(resolved.is_func_name("quoted-insert-byte"));
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "originalxx");
    REQUIRE(!quote);
}

TEST_CASE("Cancelling quoted input allows another operation")
{
    auto input = std::make_shared<tib::editor_context>();
    input->initialize();
    auto first = input->start_quoted_insert();
    REQUIRE(first);
    first.remove();
    REQUIRE(!first);
    input->set_numeric_argument(2);
    const auto next = input->start_quoted_insert();
    REQUIRE(next);
    tib::binding_resolver resolver;
    resolver.add_target(input);
    auto resolved = resolver.step('x');
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "xx");
    REQUIRE(!next);
}

TEST_CASE("Ending an outer contextual mode cancels quoted input")
{
    auto input = std::make_shared<tib::editor_context>();
    input->initialize();
    auto mode = std::make_shared<tib::contextual_mode>();
    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(std::make_shared<tib::key_table>());
    mode->bindings = tables;
    const auto outer = input->add_mode(mode, "outer");
    const auto quote = input->start_quoted_insert();
    REQUIRE(quote);
    input->end_mode(outer, false);
    REQUIRE(!outer);
    REQUIRE(!quote);
    REQUIRE(input->find_available_command("quoted-insert-byte") == nullptr);
    auto next = input->start_quoted_insert();
    REQUIRE(next);
    tib::binding_resolver resolver;
    resolver.add_target(input);
    auto resolved = resolver.step('x');
    REQUIRE(resolved.dispatch());
    REQUIRE(input->get_text() == "x");
    REQUIRE(!next);
}

TEST_CASE("Finishing a parameter request cancels its pending quoted input")
{
    auto input = std::make_shared<tib::editor_context>();
    input->initialize("original");
    auto request = std::make_shared<tib::parameter_request>();
    request->initial_text = "parameter";
    REQUIRE(input->start_read_parameter(request));
    const auto quote = input->start_quoted_insert();
    REQUIRE(quote);
    SECTION("Accepting the request")
    {
        tib::cstring parameter;
        REQUIRE(input->accept_read_parameter(parameter));
        REQUIRE(parameter == "parameter");
    }
    SECTION("Cancelling the request")
    {
        input->cancel_read_parameter();
    }
    REQUIRE(!quote);
    REQUIRE(input->get_text() == "original");
    REQUIRE(input->find_available_command("quoted-insert-byte") == nullptr);
    auto next = input->start_quoted_insert();
    REQUIRE(next);
    next.remove();
}
