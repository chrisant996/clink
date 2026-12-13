// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "clatch.h"

#include "line_editor_tester.h"
#include "history_list.h"
#include "rl_integration.h"

#include <core/base.h>
#include <tib.h>

extern "C" {
#include <readline/readline.h>
#include <readline/rldefs.h>
}

//------------------------------------------------------------------------------
// The test terminal uses the bindable VIESC sequence (terminal.raw_esc is off).
#define VIESC   "\x1b[27;27~"
#define BKSP    "\x08"

//------------------------------------------------------------------------------
static void vi_test(const char* input, const char* expected, void (*bind)()=nullptr)
{
    line_editor_tester tester;
    rollback<int> rb_mode(rl_editing_mode, vi_mode);
    // Creating the tester reinitializes the key tables, so bind afterwards.
    if (bind)
        bind();
    tester.set_input(input);
    tester.set_expected_output(expected);
    tester.run();
}



//------------------------------------------------------------------------------
TEST_CASE("vi mode : insert and command mode")
{
    SECTION("Esc backs up one")         { vi_test("abc" VIESC "iX", "abXc"); }
    SECTION("0 goes to beginning")      { vi_test("abc" VIESC "0iX", "Xabc"); }
    SECTION("a appends")                { vi_test("abc" VIESC "0aX", "aXbc"); }
    SECTION("A appends at end")         { vi_test("abc" VIESC "0AX", "abcX"); }
    SECTION("I inserts at column 0")    { vi_test("  abc" VIESC "IX", "X  abc"); }
    SECTION("x at end backs up")        { vi_test("abc" VIESC "xx", "a"); }
    SECTION("X rubs out")               { vi_test("abc" VIESC "X", "ac"); }
}

//------------------------------------------------------------------------------
TEST_CASE("vi mode : motions")
{
    SECTION("w")                        { vi_test("foo.bar baz" VIESC "0wiX", "fooX.bar baz"); }
    SECTION("W")                        { vi_test("foo.bar baz" VIESC "0WiX", "foo.bar Xbaz"); }
    SECTION("b")                        { vi_test("foo.bar baz" VIESC "$biX", "foo.bar Xbaz"); }
    SECTION("B")                        { vi_test("foo.bar baz" VIESC "$BBiX", "Xfoo.bar baz"); }
    SECTION("e")                        { vi_test("foo.bar baz" VIESC "0eiX", "foXo.bar baz"); }
    SECTION("E")                        { vi_test("foo.bar baz" VIESC "0EiX", "foo.baXr baz"); }
    SECTION("count")                    { vi_test("a b c d" VIESC "02wiX", "a b Xc d"); }
    SECTION("^")                        { vi_test("  abc" VIESC "^iX", "  Xabc"); }
    SECTION("|")                        { vi_test("abcdef" VIESC "3|iX", "abXcdef"); }
    SECTION("%")                        { vi_test("(a(b)c)" VIESC "0%iX", "(a(b)cX)"); }
    SECTION("f and ;")                  { vi_test("a,b,c,d" VIESC "0f,;iX", "a,bX,c,d"); }
    SECTION("t")                        { vi_test("abc,def" VIESC "0t,iX", "abXc,def"); }
    SECTION("F and ,")                  { vi_test("a,b,c,d" VIESC "F,,iX", "a,b,cX,d"); }
    SECTION("marks")                    { vi_test("abcdef" VIESC "0lma$`aiX", "aXbcdef"); }
}

//------------------------------------------------------------------------------
TEST_CASE("vi mode : operators")
{
    SECTION("dw")                       { vi_test("one two three" VIESC "0dw", "two three"); }
    SECTION("cw acts like ce")          { vi_test("one two three" VIESC "0cwX", "X two three"); }
    SECTION("d2w")                      { vi_test("a b c d e f g h" VIESC "0d2w", "c d e f g h"); }
    SECTION("2d3w")                     { vi_test("a b c d e f g h" VIESC "02d3w", "g h"); }
    SECTION("dd")                       { vi_test("one two" VIESC "dd", ""); }
    SECTION("cc")                       { vi_test("one two" VIESC "ccX", "X"); }
    SECTION("D")                        { vi_test("one two" VIESC "0wD", "one "); }
    SECTION("C")                        { vi_test("one two" VIESC "0wCX", "one X"); }
    SECTION("s")                        { vi_test("abc" VIESC "0sX", "Xbc"); }
    SECTION("S")                        { vi_test("abc" VIESC "SX", "X"); }
    SECTION("d%")                       { vi_test("x(ab)y" VIESC "0f(d%", "xy"); }
    SECTION("d% backward")              { vi_test("x(ab)y" VIESC "0f)d%", "xy"); }
    SECTION("c% backward")              { vi_test("x(ab)y" VIESC "0f)c%Z", "xZy"); }
    SECTION("y% is inclusive")          { vi_test("x(ab)y" VIESC "0f(y%P", "x(ab)(ab)y"); }
    SECTION("y% backward")              { vi_test("x(ab)y" VIESC "0f)y%P", "x(ab(ab))y"); }
    SECTION("dt")                       { vi_test("abc,def" VIESC "0dt,", ",def"); }
    SECTION("df missing char")          { vi_test("abc" VIESC "0dfziX", "Xabc"); }
    SECTION("ch at column 0")           { vi_test("abc" VIESC "0chX", "Xabc"); }
    SECTION("d`a")                      { vi_test("abcdef" VIESC "0ma$d`a", "f"); }
    SECTION("yw and P")                 { vi_test("abc" VIESC "0ywP", "abcabc"); }
    SECTION("non-motion cancels")       { vi_test("abc" VIESC "0dxiX", "Xabc"); }
}

//------------------------------------------------------------------------------
TEST_CASE("vi mode : editing")
{
    SECTION("xp")                       { vi_test("abc" VIESC "0xp", "bac"); }
    SECTION("r with count")             { vi_test("abcd" VIESC "03rx", "xxxd"); }
    SECTION("~ skips non-letters")      { vi_test("a-b" VIESC "0~~~", "A-B"); }
    SECTION("R and backspace")          { vi_test("abcd" VIESC "0RXY" BKSP VIESC, "Xbcd"); }
    SECTION("R appends at end")         { vi_test("ab" VIESC "0RXYZ" VIESC, "XYZ"); }
}

//------------------------------------------------------------------------------
TEST_CASE("vi mode : redo")
{
    SECTION("insert")                   { vi_test("x" VIESC "afoo bar" VIESC ".", "xfoo barfoo bar"); }
    SECTION("d3w")                      { vi_test("a b c d e f g" VIESC "0d3w.", "g"); }
    SECTION("cw")                       { vi_test("one two three" VIESC "0cwxyz" VIESC "w.", "xyz xyz three"); }
    SECTION("r")                        { vi_test("abcd" VIESC "0rxl.", "xxcd"); }
    SECTION("x with count")             { vi_test("abcdefg" VIESC "02x.", "efg"); }
    SECTION("explicit count")           { vi_test("abcdefg" VIESC "0x3.", "efg"); }
}

//------------------------------------------------------------------------------
TEST_CASE("vi mode : undo")
{
    SECTION("insert is one undo step")  { vi_test("abc" VIESC "afoo bar baz" VIESC "u", "abc"); }
    SECTION("change is one undo step")  { vi_test("one two" VIESC "0cwxyz" VIESC "u", "one two"); }
    SECTION("no undo past first Esc")   { vi_test("abc" VIESC "u", "abc"); }
}

//------------------------------------------------------------------------------
TEST_CASE("vi mode : key tables")
{
    SECTION("vi-command binding")
    {
        vi_test("abc" VIESC "0z", "bc", [](){
            clink_bind("z", "vi-delete", vi_movement_table);
        });
    }

    SECTION("vi-insert binding")
    {
        vi_test("abc\x0f" "0iX", "Xabc", [](){
            clink_bind("\\C-o", "vi-movement-mode", vi_insertion_table);
        });
    }

    SECTION("emacs-editing-mode")
    {
        vi_test("abc" VIESC "\x05" "\x01X", "Xabc");
    }
}

//------------------------------------------------------------------------------
TEST_CASE("vi mode : history")
{
    line_editor_tester tester;
    rollback<int> rb_mode(rl_editing_mode, vi_mode);
    REQUIRE(tester.get_editor()->update());

    history_list* list = history_list::get();
    REQUIRE(!list);
    MAKE_CLEANUP([]() { delete history_list::get(); });
    list = new history_list();

    list->add_history("alpha 1");
    list->add_history("beta 2");
    list->add_history("alpha 3");
    list->add_history("gamma 4");
    list->reset_cursor();

    SECTION("/ searches older")
    {
        tester.feed_input("x" VIESC "/alpha\r");
        REQUIRE(g_tib->get_text() == "alpha 3");
        REQUIRE(g_tib->get_caret() == 0);

        tester.feed_input("n");
        REQUIRE(g_tib->get_text() == "alpha 1");
        REQUIRE(g_tib->get_caret() == 0);

        tester.feed_input("N");
        REQUIRE(g_tib->get_text() == "alpha 3");
        REQUIRE(g_tib->get_caret() == 0);
    }

    SECTION("? searches newer")
    {
        tester.feed_input("x" VIESC "G");
        REQUIRE(g_tib->get_text() == "alpha 1");
        tester.feed_input("?alpha\r");
        REQUIRE(g_tib->get_text() == "alpha 3");
        REQUIRE(g_tib->get_caret() == 0);
    }

    SECTION("empty search reuses previous")
    {
        tester.feed_input("x" VIESC "/alpha\r" "/\r");
        REQUIRE(g_tib->get_text() == "alpha 1");
    }

    SECTION("failed search leaves line")
    {
        tester.feed_input("x" VIESC "/zzz\r");
        REQUIRE(g_tib->get_text() == "x");
    }

    SECTION("G fetches oldest")
    {
        tester.feed_input("x" VIESC "G");
        REQUIRE(g_tib->get_text() == "alpha 1");
        REQUIRE(g_tib->get_caret() == 0);
    }

    SECTION("count G fetches entry")
    {
        tester.feed_input("x" VIESC "2G");
        REQUIRE(g_tib->get_text() == "beta 2");
        REQUIRE(g_tib->get_caret() == 0);
    }

    SECTION("count G out of range")
    {
        tester.feed_input("x" VIESC "9G");
        REQUIRE(g_tib->get_text() == "x");
    }
}
