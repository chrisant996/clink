// Copyright (c) 2016 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <exception>
#include <functional>
#include <utility>
#include <vector>

#include <core/str.h>
#include <core/os.h>
#include <core/callstack.h>

namespace clatch {

struct section;
inline void fail_no_throw(section* failed_section, const char* expr, const char* file, int32 line);

//------------------------------------------------------------------------------
struct colors
{
    static void initialize();
    static bool get_colored() { return *get_colored_storage(); }
    static const char* get_ok() { return get_colored() ? "\x1b[92m" : ""; }
    static const char* get_error() { return get_colored() ? "\x1b[91m" : ""; }
    static const char* get_warning() { return get_colored() ? "\x1b[93m" : ""; }
    static const char* get_normal() { return get_colored() ? "\x1b[m" : ""; }

private:
    static bool* get_colored_storage() { static bool s_colored = false; return &s_colored; }
};

//------------------------------------------------------------------------------
struct section
{
    void add_child(section* child) {
        child->m_parent = this;
        if (section* tail = m_child)
        {
            for (; tail->m_sibling != nullptr; tail = tail->m_sibling);
            tail->m_sibling = child;
        }
        else
            m_child = child;
    }

    void enter(section*& tree_iter, const char* name) {
        m_name = name;
        m_native_assert_count = 0;

        if (m_parent == nullptr)
            if (section* parent = get_outer_store())
                parent->add_child(this);

        for (; tree_iter->m_child != nullptr; tree_iter = tree_iter->m_child)
            tree_iter->m_active = true;
        tree_iter->m_active = true;

        get_outer_store() = this;

        // Retain the executed section path after its scopes have ended, so
        // that failure traces show accurate section context in which the
        // failure occurred.  The outer store is incorrect for tracing during
        // any outer code that runs after a section ends.
        if (m_active)
            get_trace_store() = this;
    }

    void leave() {
        get_outer_store() = m_parent;
        if (!m_parent)
            get_trace_store() = nullptr;
    }

    static section*&    get_outer_store() { static section* section; return section; }
    static section*&    get_trace_store() { static section* section; return section; }

    explicit            operator bool () { return m_active; }
    const char*         m_name = "";
    section*            m_parent = nullptr;
    section*            m_child = nullptr;
    section*            m_sibling = nullptr;
    uint32              m_assert_count = 0;
    uint32              m_native_assert_count = 0;
    bool                m_active = false;

    struct scope
    {
                        scope(section*& tree_iter, section& section, const char* name) : m_section(&section) { m_section->enter(tree_iter, name); }
                        ~scope()
                        {
                            if (m_section->m_native_assert_count)
                                fail_no_throw(m_section, nullptr, nullptr, 0);
                            m_section->leave();
                        }
        explicit        operator bool () { return bool(*m_section); }
        section*        m_section;
    };
};

//------------------------------------------------------------------------------
struct test
{
    typedef void        (test_func)(section*&);
    static test*&       get_head() { static test* head; return head; }
    static test*&       get_tail() { static test* tail; return tail; }
    test*               m_next = nullptr;
    test_func*          m_func;
    const char*         m_name;

    test(const char* name, test_func* func)
    : m_func(func)
    , m_name(name)
    {
        if (get_head() == nullptr)
            get_head() = this;

        if (test* tail = get_tail())
            tail->m_next = this;
        get_tail() = this;
    }
};

//------------------------------------------------------------------------------
struct prepare_test
{
    typedef std::function<void(void)> prepare_func;

    static prepare_func& get_pre_func() { static prepare_func func; return func; }
    static prepare_func& get_post_func() { static prepare_func func; return func; }
};

//------------------------------------------------------------------------------
struct cleanup
{
                        cleanup(std::function<void(void)>&& func) : m_func(std::move(func)) {}
                        ~cleanup() { if (m_func) m_func(); }
    std::function<void(void)> m_func;
};

//------------------------------------------------------------------------------
// Clatch runs a TEST_CASE body once per leaf SECTION.  A test-scoped object is
// constructed the first time its TEST_SCOPED() line executes, the same object
// is reused by later passes through the TEST_CASE body, and it is destroyed
// after the TEST_CASE's last pass.  Objects are destroyed in reverse order of
// construction.
struct test_scoped
{
    struct holder_base
    {
        virtual         ~holder_base() noexcept(false) = default;
    };

    template <typename T>
    struct holder : public holder_base
    {
        template <typename... Args>
                        holder(Args&&... args) : m_value(std::forward<Args>(args)...) {}
        T               m_value;
    };

    template <typename T, typename F>
    static T& get(const void* key, F&& make)
    {
        auto& list = get_list();
        for (const auto& entry : list)
        {
            if (entry.first == key)
                return static_cast<holder<T>*>(entry.second)->m_value;
        }
        holder<T>* h = make();
        list.emplace_back(key, h);
        return h->m_value;
    }

    // The root section is made current so that REQUIRE works in destructors.
    static int destroy_all(section& root)
    {
        section*& outer = section::get_outer_store();
        section* const prev = outer;
        outer = &root;

        int failures = 0;
        auto& list = get_list();
        while (!list.empty())
        {
            holder_base* const h = list.back().second;
            list.pop_back();
            try
            {
                delete h;
            }
            catch (...)
            {
                ++failures;
            }
        }

        outer = prev;
        return failures;
    }

private:
    static std::vector<std::pair<const void*, holder_base*>>& get_list()
    {
        static std::vector<std::pair<const void*, holder_base*>> s_list;
        return s_list;
    }
};

//------------------------------------------------------------------------------
inline void list()
{
    for (test* test = test::get_head(); test != nullptr; test = test->m_next)
        puts(test->m_name);
}

//------------------------------------------------------------------------------
inline void record_assertion_section()
{
    section* const current = section::get_outer_store();
    if (current)
        ++current->m_native_assert_count;
}

//------------------------------------------------------------------------------
inline bool run(const char* prefix="", int32 times=0)
{
    int32 fail_count = 0;
    int32 test_count = 0;
    int32 assert_count = 0;
    auto previous_assertion_hook = g_assertion_hook;
    g_assertion_hook = record_assertion_section;

    str<> temp_dir;
    if (!os::get_temp_dir(temp_dir))
    {
        printf("%sUnable to get temporary directory.%s\r\n", colors::get_error(), colors::get_normal());
        return false;
    }

    for (test* test = test::get_head(); test != nullptr; test = test->m_next)
    {
        // Cheap lower-case prefix test.
        const char* a = prefix, *b = test->m_name;
        for (; *a && (*a & ~0x20) == (*b & ~0x20); ++a, ++b);
        if (*a)
            continue;

        ++test_count;
        printf(".........%s %s", times ? "........" : "", test->m_name);
        fflush(stdout);

        section root;
        const double clock = os::clock();

        // Ensure consistent test results even when filtering tests by prefix.
        os::set_current_dir(temp_dir.c_str());

        // Invoke an optional preparation function before each test.
        if (prepare_test::get_pre_func())
            prepare_test::get_pre_func()();

        bool caught = false;
        try
        {
            section* tree_iter = &root;
            do
            {
                section::scope x = section::scope(tree_iter, root, test->m_name);

                const auto num_assertions = get_num_assertions();

                (test->m_func)(tree_iter);

                if (num_assertions < get_num_assertions())
                {
                    if (g_use_gui_assertions)
                    {
                        printf("\r%sassert%s \n", colors::get_error(), colors::get_normal());
                        fflush(stdout);
                    }
                    throw std::exception();
                }

                for (section* parent; parent = tree_iter->m_parent; tree_iter = parent)
                {
                    tree_iter->m_active = false;
                    if (tree_iter = tree_iter->m_sibling)
                        break;
                }
            }
            while (tree_iter != &root);
        }
        catch (...)
        {
            caught = true;
            ++fail_count;
        }

        if (auto destory_failures = test_scoped::destroy_all(root))
        {
            caught = true;
            fail_count += destory_failures;
        }

        assert_count += root.m_assert_count;

        if (!caught)
        {
            printf("\r%sok%s ", colors::get_ok(), colors::get_normal());
            if (times)
            {
                const uint32 elapsed = uint32((os::clock() - clock) * 1000);
                const char* time_color = (elapsed >= 300) ? colors::get_warning() : colors:: get_normal();
                printf("%s%5u ms%s ", time_color, elapsed, colors::get_normal());
            }
            printf("\n");
            fflush(stdout);
        }

        // Invoke an optional cleanup function after each test.
        if (prepare_test::get_post_func())
            prepare_test::get_post_func()();
    }

    const char* tests_color = fail_count ?  colors::get_normal() : colors::get_ok();
    const char* failed_color = fail_count ? colors::get_error() : colors::get_normal();
    printf("\n %stests:%d%s  %sfailed:%d%s  asserts:%d\n",
           tests_color, test_count, colors::get_normal(),
           failed_color, fail_count, colors::get_normal(),
           assert_count);

    g_assertion_hook = previous_assertion_hook;
    return (fail_count == 0);
}

//------------------------------------------------------------------------------
inline void fail_no_throw(section* failed_section, const char* expr, const char* file, int32 line)
{
    const bool has_expr = (expr && file);
    if (has_expr)
        puts("");
    printf(colors::get_error());
    if (has_expr)
    {
        printf(" expr; %s\n", expr);
        printf("where; %s(%d)\n", file, line);
    }
    else
    {
        puts("failed;");
    }
    printf("trace; ");
    for (; failed_section != nullptr; failed_section = failed_section->m_parent)
        printf("%s\n       ", failed_section->m_name);
    printf(colors::get_normal());
    puts("");
    fflush(stdout);
}

//------------------------------------------------------------------------------
inline void fail(const char* expr, const char* file, int32 line)
{
    section* failed_section = clatch::section::get_trace_store();
    fail_no_throw(failed_section, expr, file, line);
    throw std::exception();
}

//------------------------------------------------------------------------------
template <typename callback>
void fail(const char* expr, const char* file, int32 line, callback&& cb)
{
    puts("");
    printf(colors::get_error());
    cb();
    printf(colors::get_normal());
    fail(expr, file, line);
}

} // namespace clatch

//------------------------------------------------------------------------------
#define CLATCH_IDENT__(d, b) _clatch_##d##_##b
#define CLATCH_IDENT_(d, b)  CLATCH_IDENT__(d, b)
#define CLATCH_IDENT(d)      CLATCH_IDENT_(d, __LINE__)

#define TEST_CASE(name)\
    static void CLATCH_IDENT(test_func)(clatch::section*&);\
    static clatch::test CLATCH_IDENT(test)(name, CLATCH_IDENT(test_func));\
    static void CLATCH_IDENT(test_func)(clatch::section*& _clatch_tree_iter)

#define SECTION(name)\
    static clatch::section CLATCH_IDENT(section);\
    if (clatch::section::scope CLATCH_IDENT(scope) = clatch::section::scope(_clatch_tree_iter, CLATCH_IDENT(section), name))

// Declares `type& name`, referring to an object constructed with the given
// arguments the first time this line executes in a TEST_CASE, and reused for
// the rest of the TEST_CASE.  The arguments are only evaluated when the object
// is constructed.  See clatch::test_scoped.
#define TEST_SCOPED(type, name, ...)\
    static const char CLATCH_IDENT(scoped_key) = 0;\
    type& name = clatch::test_scoped::get<type>(&CLATCH_IDENT(scoped_key), [&]() {\
        return new clatch::test_scoped::holder<type>(__VA_ARGS__); })

#define MAKE_CLEANUP(lambda)\
    clatch::cleanup CLATCH_IDENT(cleanup)(std::move(lambda));


#define SECTIONNAME()\
    clatch::section::get_outer_store()->m_name

#define REQUIRE(expr, ...)\
    do {\
        auto* _clatch_s = clatch::section::get_outer_store();\
        for (; _clatch_s->m_parent != nullptr; _clatch_s = _clatch_s->m_parent);\
        ++_clatch_s->m_assert_count;\
        \
        if (!(expr))\
            clatch::fail(#expr, __FILE__, __LINE__, ##__VA_ARGS__);\
    } while (0)

#define REQUIRE_LUA_DO_STRING(lua, script)\
    do {\
        str<> errmsg;\
        REQUIRE(lua.do_string(script, &errmsg), [&]() {\
            puts(errmsg.length() ? errmsg.c_str() : "<no error message>");\
        });\
    } while (0)
