// Copyright (c) 2015 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "lua_state.h"
#include "lua_script_loader.h"
#include "lua_task_manager.h"
#include "rl_buffer_lua.h"
#include "line_state_lua.h"

#include <core/settings.h>
#include <core/str.h>
#include <core/str_tokeniser.h>
#include <core/os.h>
#include <core/cwd_restorer.h>
#include <core/debugheap.h>
#include <core/callstack.h>
#include <core/log.h>
#include <lib/cmd_tokenisers.h>
#include <lib/recognizer.h>
#include <lib/line_editor_integration.h>
#include <lib/rl_integration.h>
#include <terminal/terminal_helpers.h>

#include <memory>
#include <map>
#include <string>
#include <assert.h>

extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
#include <lstate.h>
}

#ifdef DEBUG
#include <tib.h> // for tib::display_accumulator in an assert.
#endif

class line_buffer;
extern line_buffer* g_rl_buffer;

//------------------------------------------------------------------------------
bool g_force_load_debugger = false;

//------------------------------------------------------------------------------
static setting_bool g_lua_debug(
    "lua.debug",
    "Enables Lua debugging",
    "Loads a simple embedded command line debugger when enabled.\n"
    "The debugger can be activated by inserting a pause() call, which will act\n"
    "as a breakpoint.  Or the debugger can be activated by traceback() calls or\n"
    "Lua errors by turning on the lua.break_on_traceback or lua.break_on_error\n"
    "settings, respectively.",
    false);

static setting_str g_lua_path(
    "lua.path",
    "'require' search path",
    "Value to append to package.path.  Used to search for Lua scripts specified\n"
    "in require() statements.",
    "");

static setting_bool g_lua_tracebackonerror(
    "lua.traceback_on_error",
    "Prints stack trace on Lua errors",
    false);

static setting_bool g_lua_breakontraceback(
    "lua.break_on_traceback",
    "Breaks into Lua debugger on traceback",
    "Breaks into the Lua debugger on traceback() calls, if lua.debug is enabled.",
    false);

setting_bool g_lua_breakonerror(
    "lua.break_on_error",
    "Breaks into Lua debugger on Lua errors",
    "Breaks into the Lua debugger on Lua errors, if lua.debug is enabled.",
    false);

setting_bool g_lua_strict(
    "lua.strict",
    "Fail on argument errors",
    "When enabled, argument errors cause Lua scripts to fail.  This may expose\n"
    "bugs in some older scripts, causing them to fail where they used to succeed.\n"
    "In that case you can try turning this off, but please alert the script owner\n"
    "about the issue so they can fix the script.",
    true);

static setting_int g_lua_throttle_coroutines(
    "lua.throttle_interval",
    "Restricts coroutine execution",
    "This is off (0) by default, which allows coroutines to freely control\n"
    "their own execution times and rates.  If coroutines interfere with\n"
    "responsiveness, you can set this to a number that restricts how often (in\n"
    "seconds) a long-running coroutine can actually run.  Until v1.7.17, the\n"
    "default value was 5 seconds, but now it's 0 (no throttling).",
    0);

extern setting_bool g_debug_log_terminal;
#ifdef _MSC_VER
extern setting_bool g_debug_log_output_callstacks;
#endif



//------------------------------------------------------------------------------
void internal_lua_initialise(lua_state&, bool lua_interpreter=false);
void internal_lua_revoke(lua_state&);
void clink_lua_initialise(lua_state&, bool lua_interpreter=false);
void os_lua_initialise(lua_state&, bool lua_interpreter=false);
void io_lua_initialise(lua_state&);
void console_lua_initialise(lua_state&, bool lua_interpreter=false);
void path_lua_initialise(lua_state&);
void rl_lua_initialise(lua_state&, bool lua_interpreter=false);
void settings_lua_initialise(lua_state&);
void string_lua_initialise(lua_state&);
void unicode_lua_initialise(lua_state&);
void http_lua_initialise(lua_state&);
void log_lua_initialise(lua_state&);



//------------------------------------------------------------------------------
bool is_main_coroutine(lua_State* state)
{
    return G(state)->mainthread == state;
}

//------------------------------------------------------------------------------
checked_num<int32> checkinteger(lua_State* L, int32 index)
{
    int32 isnum;
    lua_Integer d = lua_tointegerx(L, index, &isnum);
    if (!isnum && g_lua_strict.get())
        d = luaL_checkinteger(L, index);
    return checked_num<int32>(int32(d), !!isnum);
}

//------------------------------------------------------------------------------
checked_num<int32> optinteger(lua_State* L, int32 index, int32 default_value)
{
    if (lua_isnoneornil(L, index))
        return checked_num<int32>(default_value);

    return checkinteger(L, index);
}

//------------------------------------------------------------------------------
checked_num<lua_Number> checknumber(lua_State* L, int32 index)
{
    int32 isnum;
    lua_Number d = lua_tonumberx(L, index, &isnum);
    if (!isnum && g_lua_strict.get())
        d = luaL_checknumber(L, index);
    return checked_num<lua_Number>(d, !!isnum);
}

//------------------------------------------------------------------------------
checked_num<lua_Number> optnumber(lua_State* L, int32 index, lua_Number default_value)
{
    if (lua_isnoneornil(L, index))
        return checked_num<lua_Number>(default_value);

    return checknumber(L, index);
}

//------------------------------------------------------------------------------
const char* checkstring(lua_State* L, int32 index)
{
    if (g_lua_strict.get())
        return luaL_checkstring(L, index);

    if (lua_gettop(L) < index || !lua_isstring(L, index))
        return nullptr;

    return lua_tostring(L, index);
}

//------------------------------------------------------------------------------
const char* optstring(lua_State* L, int32 index, const char* default_value)
{
    if (g_lua_strict.get())
        return luaL_optstring(L, index, default_value);

    if (lua_gettop(L) < index || !lua_isstring(L, index))
        return default_value;

    return lua_tostring(L, index);
}

//------------------------------------------------------------------------------
void set_table_integer(lua_State* L, const char* name, int32 value)
{
    lua_pushstring(L, name);
    lua_pushinteger(L, value);
    lua_rawset(L, -3);
}

//------------------------------------------------------------------------------
void set_table_string(lua_State* L, const char* name, const str_base& value)
{
    lua_pushstring(L, name);
    lua_pushlstring(L, value.c_str(), value.length());
    lua_rawset(L, -3);
}

//------------------------------------------------------------------------------
void set_table_string(lua_State* L, const char* name, const char* value, size_t len)
{
    lua_pushstring(L, name);
    lua_pushlstring(L, value, len);
    lua_rawset(L, -3);
}

//------------------------------------------------------------------------------
void set_table_string(lua_State* L, const char* name, const char* value)
{
    lua_pushstring(L, name);
    lua_pushstring(L, value);
    lua_rawset(L, -3);
}



//------------------------------------------------------------------------------
void report_pcall_error(int32 status, const char* error, const char* func_name)
{
    static const struct
    {
        int32 status;
        const char* msg;
    }
    c_status_messages[] =
    {
        { LUA_OK,           "LUA_OK" },
        { LUA_YIELD,        "LUA_YIELD" },
        { LUA_ERRRUN,       "LUA_ERRRUN" },
        { LUA_ERRSYNTAX,    "LUA_ERRSYNTAX" },
        { LUA_ERRMEM,       "LUA_ERRMEM" },
        { LUA_ERRGCMM,      "LUA_ERRGCMM" },
        { LUA_ERRERR,       "LUA_ERRERR" },
    };

    if (error && !*error)
        error = nullptr;

    const bool already_reported = (status == LUA_ERRRUN && !error);

    str<> msg;
    if (func_name)
    {
        msg << "\nerror executing function '" << func_name << "'";
        msg << (already_reported ? "." : ":");
    }

    // Add error message string.  Except assume that LUA_ERRRUN with no error
    // message means _error_handler (etc) already printed the error message.
    if (error)
    {
        msg << "\n" << error;
    }
    else if (status != LUA_ERRRUN)
    {
        for (const auto& sm : c_status_messages)
        {
            if (sm.status == status)
            {
                error = sm.msg;
                break;
            }
        }
        if (error)
            msg << "\nLua status " << error << ".";
        else
        {
            msg << "\nunrecognized Lua status ";
            str<> tmp;
            tmp.format("%d.", status);
            msg << tmp.c_str();
        }
    }

    if (!msg.empty())
        puts(msg.c_str());
}



//------------------------------------------------------------------------------
enum class global_state : uint32
{
    none                = 0x00,
    in_luafunc          = 0x01,
    in_onfiltermatches  = 0x02,
#ifdef DEBUG
    in_coroutine        = 0x80,
#endif
};
DEFINE_ENUM_FLAG_OPERATORS(global_state);

//------------------------------------------------------------------------------
bool lua_state::s_internal = false;
bool lua_state::s_interpreter = false;
bool lua_state::s_in_luafunc = false;
bool lua_state::s_in_onfiltermatches = false;
#ifdef DEBUG
bool lua_state::s_in_coroutine = false;
#endif

//------------------------------------------------------------------------------
// Instrumentation for measuring lua_state init costs in tests, and caching of
// bytecode for clink's own scripts.  Both are inactive while s_test_support is
// nullptr; the test program calls init_lua_state_timings_and_cache().
struct lua_state_test_support
{
    struct script_info
    {
        double          load = 0;
        uint32          count = 0;
        uint32          hits = 0;
    };

    int32               load_file(lua_State* L, const char* path);

    lua_init_timings    timings;
    bool                in_initialise = false;
    std::map<std::string, script_info> scripts;
    std::map<std::string, std::string> bytecode;
};
static std::unique_ptr<lua_state_test_support> s_test_support;

//------------------------------------------------------------------------------
static int32 bytecode_writer(lua_State*, const void* p, size_t sz, void* ud)
{
    static_cast<std::string*>(ud)->append(static_cast<const char*>(p), sz);
    return 0;
}

//------------------------------------------------------------------------------
int32 lua_state_test_support::load_file(lua_State* L, const char* path)
{
    script_info& info = scripts[path];
    ++info.count;

    const auto it = bytecode.find(path);
    if (it != bytecode.end())
    {
        ++timings.cache_hits;
        ++info.hits;
        str<> chunkname;
        chunkname << "@" << path;
        return luaL_loadbuffer(L, it->second.data(), it->second.size(), chunkname.c_str());
    }

    ++timings.cache_misses;
    const int32 err = luaL_loadfile(L, path);
    if (!err)
    {
        std::string bc;
        if (!lua_dump(L, bytecode_writer, &bc))
            bytecode.emplace(path, std::move(bc));
    }
    return err;
}

//------------------------------------------------------------------------------
void init_lua_state_timings_and_cache()
{
    if (!s_test_support)
        s_test_support = std::make_unique<lua_state_test_support>();
}

//------------------------------------------------------------------------------
const lua_init_timings* get_lua_init_timings()
{
    return s_test_support ? &s_test_support->timings : nullptr;
}

//------------------------------------------------------------------------------
uint32 get_lua_init_count()
{
    return s_test_support ? s_test_support->timings.init_count : 0;
}

//------------------------------------------------------------------------------
double get_lua_init_total_seconds()
{
    return s_test_support ? s_test_support->timings.total() : 0;
}

//------------------------------------------------------------------------------
void print_lua_script_load_timings()
{
    if (!s_test_support)
        return;

    str<> s;
    s.format("\n%-55s %6s %6s %8s\n", "script", "count", "hits", "load ms");
    clink_write(s.c_str(), s.length());

    for (const auto& it : s_test_support->scripts)
    {
        const char* name = strstr(it.first.c_str(), "/../../clink/");
        name = (name ? name + 7 : it.first.c_str());
        s.format("%-55s %6u %6u %8.1f\n", name, it.second.count, it.second.hits,
                 it.second.load * 1000);
        clink_write(s.c_str(), s.length());
    }
}

//------------------------------------------------------------------------------
lua_state::lua_state(lua_state_flags flags)
: m_state(nullptr)
{
    initialise(flags);
}

//------------------------------------------------------------------------------
lua_state::~lua_state()
{
    shutdown();
}

//------------------------------------------------------------------------------
void lua_state::initialise(lua_state_flags flags)
{
    assert(!s_internal);

    shutdown();

    lua_state_test_support* const ts = s_test_support.get();
    if (ts)
        ++ts->timings.init_count;

    const bool interpreter = !!int32(flags & lua_state_flags::interpreter);
    const bool no_env = !!int32(flags & lua_state_flags::no_env);

    s_interpreter = interpreter;

    const double t0 = ts ? os::clock() : 0;

    // Create a new Lua state.
    m_state = luaL_newstate();

    // Suspend collection during initialization.
    lua_gc(m_state, LUA_GCSTOP, 0);

    if (no_env)
    {
        // Signal for libraries to ignore env. vars.
        lua_pushboolean(m_state, 1);
        lua_setfield(m_state, LUA_REGISTRYINDEX, "LUA_NOENV");
    }

    // Open the standard Lua libraries.
    luaL_openlibs(m_state);

    // Set up the package.path value for require() statements.
    str<280> path;
    if (!os::get_env("lua_path_" LUA_VERSION_MAJOR "_" LUA_VERSION_MINOR, path))
        os::get_env("lua_path", path);

    const char* p = g_lua_path.get();
    if (*p)
    {
        if (!path.empty())
            path << ";";

        path << p;
    }

    if (!path.empty())
    {
        lua_getglobal(m_state, "package");
        set_table_string(m_state, "path", path);
    }

    lua_state& self = *this;

    const double t1 = ts ? os::clock() : 0;
    if (ts)
        ts->timings.newstate += t1 - t0;

    // Initialize API namespaces.
    internal_lua_initialise(self, interpreter);
    clink_lua_initialise(self, interpreter);
    os_lua_initialise(self, interpreter);
    io_lua_initialise(self);
    console_lua_initialise(self, interpreter);
    path_lua_initialise(self);
    rl_lua_initialise(self, interpreter);
    settings_lua_initialise(self);
    string_lua_initialise(self);
    unicode_lua_initialise(self);
    http_lua_initialise(self);
    log_lua_initialise(self);

    if (ts)
    {
        ts->timings.c_api += os::clock() - t1;
        ts->in_initialise = true;
    }

    // Load the debugger.
    if (g_force_load_debugger || g_lua_debug.get())
        lua_load_script(self, lib, debugger);

    // Load core scripts.
    lua_load_script(self, lib, error);
    lua_load_script(self, lib, core);
    lua_load_script(self, lib, console);
    if (!interpreter)
    {
        lua_load_script(self, lib, events);
        lua_load_script(self, lib, coroutines);
    }

    // Load match generator scripts.
    if (!interpreter)
    {
        lua_load_script(self, lib, generator);
        lua_load_script(self, lib, classifier);
        lua_load_script(self, lib, hinter);
        lua_load_script(self, lib, arguments);
    }

    if (ts)
        ts->in_initialise = false;

    lua_gc(m_state, LUA_GCRESTART, 0);  // Resume collection.
}

//------------------------------------------------------------------------------
void lua_state::shutdown()
{
    if (m_state == nullptr)
        return;

    lua_state_test_support* const ts = s_test_support.get();
    const double t0 = ts ? os::clock() : 0;

    shutdown_task_manager(false/*final*/);

    lua_close(m_state);
    m_state = nullptr;

    if (ts)
        ts->timings.shutdown += os::clock() - t0;

    s_interpreter = false;
}

//------------------------------------------------------------------------------
#ifdef DEBUG
lua_State* lua_state::get_state() const
{
    assert(!s_in_coroutine);
    return m_state;
}
#endif

//------------------------------------------------------------------------------
bool lua_state::do_string(const char* string, str_base* error, const char* name)
{
    return do_string(string, strlen(string), error, name);
}

//------------------------------------------------------------------------------
bool lua_state::do_string(const char* string, size_t length, str_base* error, const char* name)
{
    lua_State* L = get_state();

    save_stack_top ss(L);

    int32 err = luaL_loadbuffer(L, string, length, name ? name : string);
    if (err)
    {
        if (error)
            *error = lua_tostring(L, -1);
        else if (g_lua_debug.get())
        {
            if (const char* errmsg = lua_tostring(L, -1))
            {
                puts("");
                puts(errmsg);
            }
        }
        return false;
    }

    err = pcall(L, 0, LUA_MULTRET, error);
    if (err)
        return false;

    return true;
}

//------------------------------------------------------------------------------
bool lua_state::do_file(const char* path)
{
    lua_State* L = get_state();

    save_stack_top ss(L);

    // Timing and bytecode caching apply only to clink's own scripts, which are
    // loaded while s_internal is set.
    lua_state_test_support* const ts = s_internal ? s_test_support.get() : nullptr;
    double t0 = ts ? os::clock() : 0;

    int32 err;
    if (ts)
    {
        err = ts->load_file(L, path);
        const double elapsed = os::clock() - t0;
        (ts->in_initialise ? ts->timings.core_load : ts->timings.extra_load) += elapsed;
        ts->scripts[path].load += elapsed;
    }
    else
    {
        err = luaL_loadfile(L, path);
    }

    if (err)
    {
        if (g_lua_debug.get())
        {
            if (const char* errmsg = lua_tostring(L, -1))
                puts(errmsg);
        }
        return false;
    }

    if (ts)
        t0 = os::clock();
    err = pcall(L, 0, LUA_MULTRET);
    if (ts)
        (ts->in_initialise ? ts->timings.core_exec : ts->timings.extra_exec) += os::clock() - t0;
    if (err)
        return false;

    return true;
}

//------------------------------------------------------------------------------
bool lua_state::push_named_function(lua_State* L, const char* func_name, str_base* e)
{
    const int32 top = lua_gettop(L);

    bool first = true;
    str_iter part;
    str_tokeniser name_parts(func_name, ".");
    str<> global;
    const char* error = nullptr;
    while (name_parts.next(part))
    {
        if (first)
        {
            global.concat(part.get_pointer(), part.length());
            lua_getglobal(L, global.c_str());
            first = false;
        }
        else
        {
            if (lua_isnil(L, -1))
            {
                error = "'%s' is nil";
report_error:
                if (e)
                {
                    e->format("can't execute '%s'", func_name);
                    if (error)
                    {
                        str<> tmp;
                        tmp.format(error, global.c_str());
                        (*e) << "; " << tmp;
                    }
                    (*e) << "\n";
                }
                assert(top + 1 == lua_gettop(L));
                return false;
            }
            else if (!lua_istable(L, -1))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
                error = "'%s' is not a table";
                goto report_error;
            }

            lua_pushlstring(L, part.get_pointer(), part.length());
            lua_rawget(L, -2);

            // Move the result and pop extra so this always leaves only one
            // value on the stack.
            assert(top + 2 == lua_gettop(L));
            lua_insert(L, -2);
            lua_pop(L, 1);
            assert(top + 1 == lua_gettop(L));

            global.clear();
            global.concat(func_name, int32(part.get_pointer() - func_name + part.length()));
        }
    }

    if (first || !lua_isfunction(L, -1))
    {
        if (!first)
            lua_pop(L, 1);
        lua_pushnil(L);
        error = "not a function";
        goto report_error;
    }

    if (e)
        e->clear();
    assert(top + 1 == lua_gettop(L));
    return true;
}

//------------------------------------------------------------------------------
int32 lua_state::pcall_silent(lua_State* L, int32 nargs, int32 nresults, str_base* error)
{
    // Lua scripts can have a side effect of changing the console mode (e.g. if
    // they spawn another process, such as in a prompt filter), so always
    // save/restore the console mode around Lua pcalls.
    DWORD modeIn, modeOut;
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    BOOL has_modeIn = GetConsoleMode(hIn, &modeIn);
    BOOL has_modeOut = GetConsoleMode(hOut, &modeOut);
    if (has_modeIn)
        modeIn = cleanup_console_input_mode(modeIn);

    // Calculate stack position for message handler.
    int32 hpos = lua_gettop(L) - nargs;

    // Push our error message handler.
    lua_getglobal(L, "_error_handler");

    // Move it before function and arguments.
    lua_insert(L, hpos);

    // Call lua_pcall with custom handler.
    int32 ret = lua_pcall(L, nargs, nresults, hpos);

    // Remove custom error message handler from stack.
    lua_remove(L, hpos);

    // Always pop the error message, because callers tend to forget to.
    if (ret != LUA_OK)
    {
        if (error)
        {
            const char* errmsg = lua_tostring(L, -1);
            *error = errmsg ? errmsg : "";
        }
        lua_pop(L, 1);
    }

    // Restore the console mode.
    bool different = false;
    if (has_modeOut)
    {
        DWORD afterOut;
        GetConsoleMode(hOut, &afterOut);
        if (modeOut != afterOut)
        {
            different = true;
            SetConsoleMode(hOut, modeOut);
        }
    }
    if (has_modeIn)
    {
        DWORD afterIn;
        GetConsoleMode(hIn, &afterIn);
        if (modeIn != afterIn)
        {
            different = true;
            SetConsoleMode(hIn, modeIn);
        }
    }
    if (different)
        debug_show_console_mode(nullptr, "Lua pcall");
    return ret;
}

//------------------------------------------------------------------------------
int32 lua_state::pcall(lua_State* L, int32 nargs, int32 nresults, str_base* error)
{
    str<> errmsg;
    const int32 ret = pcall_silent(L, nargs, nresults, error ? error : &errmsg);
    if (ret != LUA_OK && !error)
        report_pcall_error(ret, errmsg.c_str());
    return ret;
}

//------------------------------------------------------------------------------
#ifdef DEBUG
void dump_lua_stack(lua_State* L, int32 pos)
{
    static const char *const lua_type_names[] =
    {
        "LUA_TNONE",
        "LUA_TNIL",
        "LUA_TBOOLEAN",
        "LUA_TLIGHTUSERDATA",
        "LUA_TNUMBER",
        "LUA_TSTRING",
        "LUA_TTABLE",
        "LUA_TFUNCTION",
        "LUA_TUSERDATA",
        "LUA_TTHREAD",
    };

    int32 top = lua_gettop(L);
    if (pos >= 0)
        pos -= top;

    printf("LUA_STACK from %d to %d:\n", top + pos, top);
    while (pos < 0)
    {
        int32 type = lua_type(L, pos);
        const char* type_name = lua_type_names[type + 1];

        printf("[%d] type %s ", pos, type_name);
        switch (type)
        {
        case LUA_TNIL:
            puts("nil");
            break;
        case LUA_TBOOLEAN:
            puts(lua_toboolean(L, pos) ? "true" : "false");
            break;
        case LUA_TNUMBER:
            {
                LUA_NUMBER tmp = lua_tonumber(L, pos);
                printf("%f\n", tmp);
            }
            break;
        case LUA_TSTRING:
            {
                const char* tmp = lua_tostring(L, pos);
                if (tmp)
                    printf("\"%s\"\n", tmp);
                else
                    puts("nil");
            }
            break;
        default:
            puts("");
            break;
        }

        pos++;
    }
}
#endif

//------------------------------------------------------------------------------
void lua_state::activate_clinkprompt_module(lua_State* L, const char* module)
{
    save_stack_top ss(L);

    if (push_named_function(L, "clink._internal._activate_clinkprompt_module"))
    {
        if (module)
            lua_pushstring(L, module);
        if (pcall(L, module ? 1 : 0, 1) != LUA_OK)
            return;
        const char* err = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
        if (err)
        {
            assert(*err);
            puts(err);
        }
    }
}

//------------------------------------------------------------------------------
void lua_state::load_colortheme_in_memory(lua_State* L, const char* theme)
{
    if (!theme || !*theme)
        return;

    save_stack_top ss(L);

    if (lua_state::push_named_function(L, "clink._internal._load_colortheme_in_memory"))
    {
        lua_pushstring(L, theme);
        pcall(L, 1, 0);
    }
}

//------------------------------------------------------------------------------
void lua_state::activate_clinkprompt_module(const char* module)
{
    activate_clinkprompt_module(get_state(), module);
}

//------------------------------------------------------------------------------
void lua_state::load_colortheme_in_memory(const char* theme)
{
    load_colortheme_in_memory(get_state(), theme);
}

//------------------------------------------------------------------------------
// Calls any event_name callbacks registered by scripts.  Arguments can be
// passed by passing nargs equal to the number of pushed arguments.  On success,
// the stack is left with nret return values.  On error, the stack is popped to
// the original level and then nargs are popped.
bool lua_state::send_event_internal(lua_State* L, const char* event_name, const char* event_mechanism, const int32 nargs, const int32 nret)
{
    const int32 top = lua_gettop(L);
    const int32 pos = top - nargs;
    assert(pos >= 0);

    // Push the global _send_event function.
    lua_getglobal(L, "clink");
    lua_pushliteral(L, "_internal");
    lua_rawget(L, -2);
    lua_pushstring(L, event_mechanism);
    lua_rawget(L, -2);
    if (lua_isnil(L, -1))
    {
        lua_settop(L, top);
        lua_pop(L, nargs);
        return false;
    }
    lua_insert(L, -3);
    lua_pop(L, 2);

    // Push the event name.
    lua_pushstring(L, event_name);

    // Move event name and mechanism (e.g. "_send_event") before nargs.
    if (pos < top)
    {
        int32 ins = pos - lua_gettop(L);
        lua_insert(L, ins);
        lua_insert(L, ins);
    }

    // Preserve cwd around events.
    os::cwd_restorer cwd;

    // Call the event callback.
    const bool ok = (pcall(L, 1 + nargs, nret) == 0);
    if (!ok)
    {
        assert(lua_gettop(L) == top - nargs); // nargs were already pushed.
        return false;
    }

    assert(lua_gettop(L) == top + (nret - nargs)); // nargs were already pushed.
    return true;
}

//------------------------------------------------------------------------------
// Calls any event_name callbacks registered by scripts.
bool lua_state::send_event(lua_State* L, const char* event_name, int32 nargs)
{
    return send_event_internal(L, event_name, "_send_event", nargs);
}

//------------------------------------------------------------------------------
// Calls any event_name callbacks registered by scripts.
bool lua_state::send_event(const char* event_name, int32 nargs)
{
    return send_event(get_state(), event_name, nargs);
}

//------------------------------------------------------------------------------
// Calls any event_name callbacks registered by scripts.
bool lua_state::send_event_string_out(const char* event_name, str_base& out, int32 nargs)
{
    lua_State* L = get_state();

    if (!send_event_internal(L, event_name, "_send_event_string_out", nargs, 1))
        return false;

    if (lua_isstring(L, -1))
        out = lua_tostring(L, -1);

    lua_pop(L, 1);
    return true;
}

//------------------------------------------------------------------------------
// Calls any event_name callbacks registered by scripts.
bool lua_state::send_event_cancelable(const char* event_name, int32 nargs)
{
    lua_State* L = get_state();

    if (!send_event_internal(L, event_name, "_send_event_cancelable", nargs, 1))
        return false;

    const bool canceled = (lua_isboolean(L, -1) && !lua_toboolean(L, -1));

    lua_pop(L, 1);
    return canceled;
}

//------------------------------------------------------------------------------
// Calls any event_name callbacks registered by scripts.
bool lua_state::send_event_cancelable_string_inout(const char* event_name, const char* string, str_base& out, std::list<str_moveable>* more_out)
{
    lua_State* L = get_state();

    if (!string)
        string = "";

    lua_pushstring(L, string);

    if (!send_event_internal(L, event_name, "_send_event_cancelable_string_inout", 1, 1))
        return false;

    if (lua_isstring(L, -1))
    {
        out = lua_tostring(L, -1);
    }
    else if (lua_istable(L, -1))
    {
        out.clear();

        const size_t len = lua_rawlen(L, -1);
        for (uint32 i = 1; i <= len; ++i)
        {
            lua_rawgeti(L, -1, i);
            if (lua_isstring(L, -1))
            {
                const char* s = lua_tostring(L, -1);
                if (i == 1)
                    out = s;
                else if (more_out)
                    more_out->emplace_back(s);
                lua_pop(L, 1);
            }
        }
    }

    lua_pop(L, 1);
    return true;
}

//------------------------------------------------------------------------------
bool lua_state::send_oncommand_event(line_state& line, const char* command, bool quoted, recognition recog, const char* file)
{
    assert(recog != recognition::unknown);
    if (recog != recognition::unrecognized && recog != recognition::executable)
        return false;

    lua_State* L = get_state();
    line_state_lua line_lua(line);

    const char* type;
    if (!quoted && !!is_cmd_command(command))
        type = "command";
    else if (recog == recognition::executable)
        type = "executable";
    else
        type = "unrecognized";

    line_lua.push(L);

    lua_createtable(L, 0, 4);

    set_table_string(L, "command", command);

    lua_pushliteral(L, "quoted");
    lua_pushboolean(L, quoted);
    lua_rawset(L, -3);

    set_table_string(L, "type", type);
    set_table_string(L, "file", file);

    return send_event(L, "oncommand", 2);
}

//------------------------------------------------------------------------------
bool lua_state::send_oninputlinechanged_event(const char* line)
{
    lua_State* L = get_state();
    lua_pushstring(L, line);
    return send_event(L, "oninputlinechanged", 1);
}

//------------------------------------------------------------------------------
bool lua_state::send_onhistory_event(const char* line, str_base& override_add)
{
    lua_State* L = get_state();

    lua_pushstring(L, line);
    if (!send_event_internal(L, "onhistory", "_send_event_cancelable_override_string", 1, 1))
        return false;

    const bool canceled = (lua_isboolean(L, -1) && !lua_toboolean(L, -1));
    if (lua_isstring(L, -1))
        override_add = lua_tostring(L, -1);

    lua_pop(L, 1);
    return canceled;

}

//------------------------------------------------------------------------------
bool lua_state::get_command_word(line_state& line, str_base& command_word, bool& quoted, recognition& recog, str_base& file)
{
    lua_State* L = get_state();
    save_stack_top ss(L);

    command_word.clear();
    quoted = false;
    recog = recognition::unknown;
    file.clear();

    // Call to Lua to calculate prefix length.
    lua_state::push_named_function(L, "clink._internal._get_command_word");

    line_state_lua line_lua(line);
    line_lua.push(L);

    os::cwd_restorer cwd;

    if (lua_state::pcall(L, 1, 4) != 0)
        return false;

    if (lua_isstring(L, -4))
        command_word = lua_tostring(L, -4);

    quoted = !!lua_toboolean(L, -3);

    if (lua_isstring(L, -2))
    {
        const char* r = lua_tostring(L, -2);
        if (r)
        {
            switch (*r)
            {
            case 'x':   recog = recognition::executable; break;
            case 'u':   recog = recognition::unrecognized; break;
            }
        }

        const char* f = lua_tostring(L, -1);
        file = f;
    }

    return !command_word.empty();
}

//------------------------------------------------------------------------------
bool lua_state::call_lua_rl_global_function(const char* func_name, const line_state* line)
{
    assert(!tib::display_accumulator::active());

    lua_State* L = get_state();
    save_stack_top ss(L);

    rl_buffer_lua buffer(*g_rl_buffer);
    std::unique_ptr<line_state_lua> line_lua = std::unique_ptr<line_state_lua>(line ? new line_state_lua(*line) : nullptr);

    str<> msg;
    if (!push_named_function(L, func_name, &msg))
    {
        buffer.do_begin_output();
        puts(msg.c_str());
        return false;
    }

    override_last_command(nullptr, nullptr);

    buffer.push(L);
    if (line_lua)
        line_lua->push(L);
    else
        lua_pushnil(L);

    rollback<bool> rb(s_in_luafunc, true);
    str<> error;
    const int32 ret = pcall_silent(L, 2, 0, &error);

    set_pending_luafunc(func_name);

    if (ret != LUA_OK)
    {
        buffer.do_begin_output();
        report_pcall_error(ret, error.c_str(), func_name);
        return false;
    }

    return true;
}

//------------------------------------------------------------------------------
int32 lua_state::call_onfiltermatches(lua_State* L, int32 nargs, int32 nresults)
{
    rollback<bool> rb(s_in_onfiltermatches, true);
    return pcall(L, nargs, nresults);
}

//------------------------------------------------------------------------------
uint32 lua_state::save_global_states(bool new_coroutine)
{
    global_state states = global_state::none;
    if (new_coroutine)
    {
#ifdef DEBUG
        states |= global_state::in_coroutine;
#endif
    }
    else
    {
        if (is_in_luafunc())            states |= global_state::in_luafunc;
        if (is_in_onfiltermatches())    states |= global_state::in_onfiltermatches;
#ifdef DEBUG
        if (s_in_coroutine)             states |= global_state::in_coroutine;
#endif
    }
    return uint32(states);
}

//------------------------------------------------------------------------------
void lua_state::restore_global_states(uint32 _states)
{
    global_state states = global_state(_states);
    s_in_luafunc = (states & global_state::in_luafunc) != global_state::none;
    s_in_onfiltermatches = (states & global_state::in_onfiltermatches) != global_state::none;
#ifdef DEBUG
    s_in_coroutine = (states & global_state::in_coroutine) != global_state::none;
#endif
}

//------------------------------------------------------------------------------
#ifdef DEBUG
void lua_state::dump_stack(int32 pos)
{
    dump_lua_stack(get_state(), pos);
}
#endif



//------------------------------------------------------------------------------
save_stack_top::save_stack_top(lua_State* L)
: m_state(L)
, m_top(lua_gettop(L))
{
}

//------------------------------------------------------------------------------
save_stack_top::~save_stack_top()
{
    assert(lua_gettop(m_state) >= m_top);
    lua_settop(m_state, m_top);
}



//------------------------------------------------------------------------------
#ifdef DEBUG
assert_stack_top::assert_stack_top(lua_State* L, int32 delta)
: m_state(L)
, m_top(lua_gettop(L))
, m_delta(delta)
{
}

assert_stack_top::~assert_stack_top()
{
    assert(lua_gettop(m_state) == m_top + m_delta);
}

void assert_stack_top::verify(int32 delta) const
{
    assert(lua_gettop(m_state) == m_top + delta);
}
#else
assert_stack_top::assert_stack_top(lua_State*, int32) {}
assert_stack_top::~assert_stack_top() {}
void assert_stack_top::verify(int32) const {}
#endif



//------------------------------------------------------------------------------
void get_lua_srcinfo(lua_State* L, str_base& out)
{
    lua_Debug ar = {};
    lua_getstack(L, 1, &ar);
    lua_getinfo(L, "Sl", &ar);
    const char* source = ar.source ? ar.source : "?";

    out.clear();
    out.format("%s:%d", source, ar.currentline);
}



//------------------------------------------------------------------------------
static FILE* s_lua_conout = nullptr;
void set_lua_conout(FILE* file) { s_lua_conout = file; }
bool is_lua_conout(FILE* file) { return s_lua_conout && file == s_lua_conout; }

//------------------------------------------------------------------------------
bool g_direct_lua_fwrite = false;
extern "C" size_t lua_fwrite(void const* buffer, size_t size, size_t count, FILE* stream)
{
    // The C runtime implementation of fwrite has two undesirable
    // characteristics when printing a UTF8 string:  it performs one
    // WriteConsoleW call PER BYTE and it cannot print non-ASCII
    // codepoints (nor can printf or fprintf).
    //
    // This replacement for fwrite adds optional logging and converts from
    // UTF8 to UTF16 when writing to a console handle.

    if ((stream == stderr || stream == stdout || is_lua_conout(stream)) &&
        size == 1 &&
        !(count & ~uint32(0x7fffffff)) &&
        !g_direct_lua_fwrite)
    {
        DWORD dw;
        HANDLE h = get_std_handle(stream == stderr ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
        if (GetConsoleMode(h, &dw))
        {
            // Maybe log.
            assert(!suppress_implicit_write_console_logging::is_suppressed()); // How?!
            if (g_debug_log_terminal.get())
            {
                LOGCURSORPOS(h);
                LOG("%s \"%.*s\", %d", (stream == stderr) ? "LUACONERR" : "LUACONOUT", count, buffer, count);
#ifdef _MSC_VER
                if (g_debug_log_output_callstacks.get())
                {
                    char stk[8192];
                    format_callstack(2, 20, stk, sizeof(stk), false);
                    LOG("%s", stk);
                }
#endif
            }

            // Print the buffer.
            suppress_write_console_logging nolog;
            clink_write(static_cast<const char*>(buffer), uint32(count));
            return count;
        }
    }

    return fwrite(buffer, size, count, stream);
}

//------------------------------------------------------------------------------
extern "C" int lua_fprintf(FILE* stream, const char* format, ...)
{
    va_list args;
    va_start(args, format);

    str_moveable tmp;
    tmp.vformat(format, args);

    int ret = 0;
    if (!tmp.empty())
    {
        const size_t ret2 = lua_fwrite(tmp.c_str(), 1, tmp.length(), stream);
        if (ret2)
        {
            assert(!(ret2 & ~0x7fffffff));
            ret = int(ret2);
        }
        else
        {
            ret = -1;
        }
    }

    va_end(args);
    return ret;
}



//------------------------------------------------------------------------------
#ifdef USE_MEMORY_TRACKING
extern "C" DECLALLOCATOR DECLRESTRICT void* __cdecl dbgluarealloc(void* pv, size_t size)
{
    pv = dbgrealloc_(pv, size, 0|memSkipOneFrame|memIgnoreLeak|memNoSizeCheck);
    if (pv)
    {
        dbgsetignore(pv);
        dbgsetlabel(pv, "LUA alloc", false);
    }
    return pv;
}
#endif
