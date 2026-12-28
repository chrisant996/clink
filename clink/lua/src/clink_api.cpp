// Copyright (c) 2015 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "lua_state.h"
#include "lua_input_idle.h"
#include "line_state_lua.h"
#include "line_states_lua.h"
#include "prompt.h"
#include "async_lua_task.h"
#include "command_link_dialog.h"
#include "sessionstream.h"
#include "../../app/src/version.h" // Ugh.

#include <core/base.h>
#include <core/os.h>
#include <core/cwd_restorer.h>
#include <core/str_compare.h>
#include <core/str_transform.h>
#include <core/str_unordered_set.h>
#include <core/settings.h>
#include <core/linear_allocator.h>
#include <core/callstack.h>
#include <core/debugheap.h>
#include <lib/popup.h>
#include <lib/cmd_tokenisers.h>
#include <lib/history_list.h>
#include <lib/display_readline.h>
#include <lib/reclassify.h>
#include <lib/recognizer.h>
#include <lib/matches_lookaside.h>
#include <lib/line_editor_integration.h>
#include <lib/rl_integration.h>
#include <lib/suggestions.h>
#include <lib/slash_translation.h>
#include <lib/host_callbacks.h>
#include <terminal/terminal_helpers.h>
#include <terminal/screen_buffer.h>
#include <shellapi.h>

extern "C" {
#include <lua.h>
#include <readline/history.h>
}

#include <tib.h>

#include <share.h>
#include <mutex>



//------------------------------------------------------------------------------
void set_test_harness() { tib::set_test_harness(); }
bool is_test_harness() { return tib::is_test_harness(); }



//------------------------------------------------------------------------------
extern setting_enum g_dupe_mode;
extern setting_bool g_lua_breakonerror;
extern setting_bool g_match_wild;



//------------------------------------------------------------------------------
/// -name:  clink.print
/// -ver:   1.2.11
/// -arg:   ...
/// This works like
/// <a href="https://www.lua.org/manual/5.2/manual.html#pdf-print">print()</a>,
/// but this supports ANSI escape codes and Unicode.
///
/// If the special value <code>NONL</code> is included anywhere in the argument
/// list then the usual trailing newline is omitted.  This can sometimes be
/// useful particularly when printing certain ANSI escape codes.
///
/// <strong>Note:</strong>  In Clink versions before v1.2.11 the
/// <code>clink.print()</code> API exists (undocumented) but accepts exactly one
/// string argument and is therefore not fully compatible with normal
/// <a href="https://www.lua.org/manual/5.2/manual.html#pdf-print">print()</a>
/// syntax.  If you use fewer or more than 1 argument or if the argument is not
/// a string, then first checking the Clink version (e.g.
/// <a href="#clink.version_encoded">clink.version_encoded</a>) can avoid
/// runtime errors.
/// -show:  clink.print("\x1b[32mgreen\x1b[m \x1b[35mmagenta\x1b[m")
/// -show:  -- Outputs "green" in green, a space, and "magenta" in magenta.
/// -show:
/// -show:  local a = "hello"
/// -show:  local world = 73
/// -show:  clink.print("a", a, "world", world)
/// -show:  -- Outputs "a       hello   world   73".
/// -show:
/// -show:  clink.print("hello", NONL)
/// -show:  clink.print("world")
/// -show:  -- Outputs "helloworld".
static int32 clink_print(lua_State* state)
{
    str<> out;
    bool nl = true;
    bool err = false;

    int32 n = lua_gettop(state);            // Number of arguments.
    lua_getglobal(state, "NONL");           // Special value `NONL`.
    lua_getglobal(state, "tostring");       // Function to convert to string (reused each loop iteration).

    int32 printed = 0;
    for (int32 i = 1; i <= n; i++)
    {
        // Check for magic `NONL` value.
        if (lua_compare(state, -2, i, LUA_OPEQ))
        {
            nl = false;
            continue;
        }

        // Call function to convert arg to a string.
        lua_pushvalue(state, -1);           // Function to be called (tostring).
        lua_pushvalue(state, i);            // Value to print.
        if (lua_state::pcall(state, 1, 1) != 0)
        {
            if (const char* error = lua_tostring(state, -1))
            {
                puts("");
                puts(error);
            }
            return 0;
        }

        // Get result from the tostring call.
        size_t l;
        const char* s = lua_tolstring(state, -1, &l);
        if (s == NULL)
        {
            err = true;
            break;                          // Allow accumulated output to be printed before erroring out.
        }
        lua_pop(state, 1);                  // Pop result.

        // Add tab character to the output.
        if (printed++)
            out << "\t";

        // Add string result to the output.
        out.concat(s, int32(l));
    }

    if (nl)
        out.concat("\n");
    clink_write(out.c_str(), out.length());

    if (err)
        return luaL_error(state, LUA_QL("tostring") " must return a string to " LUA_QL("print"));

    return 0;
}

//------------------------------------------------------------------------------
/// -name:  CLINK_EXE
/// -ver:   1.0.0
/// -var:   string
/// The full path to the Clink executable file.

//------------------------------------------------------------------------------
/// -name:  clink.version_encoded
/// -ver:   1.1.10
/// -var:   integer
/// The Clink version number encoded as a single integer following the format
/// <span class="arg">Mmmmpppp</span> where <span class="arg">M</span> is the
/// major part, <span class="arg">m</span> is the minor part, and
/// <span class="arg">p</span> is the patch part of the version number.
///
/// For example, Clink v95.6.723 would be <code>950060723</code>.
///
/// This format makes it easy to test for feature availability by encoding
/// version numbers from the release notes.

//------------------------------------------------------------------------------
/// -name:  clink.version_major
/// -ver:   1.1.10
/// -var:   integer
/// The major part of the Clink version number.
/// For v<strong>1</strong>.2.3.a0f14d the major version is 1.

//------------------------------------------------------------------------------
/// -name:  clink.version_minor
/// -ver:   1.1.10
/// -var:   integer
/// The minor part of the Clink version number.
/// For v1.<strong>2</strong>.3.a0f14d the minor version is 2.

//------------------------------------------------------------------------------
/// -name:  clink.version_patch
/// -ver:   1.1.10
/// -var:   integer
/// The patch part of the Clink version number.
/// For v1.2.<strong>3</strong>.a0f14d the patch version is 3.

//------------------------------------------------------------------------------
/// -name:  clink.version_commit
/// -ver:   1.1.10
/// -var:   string
/// The commit part of the Clink version number.
/// For v1.2.3.<strong>a0f14d</strong> the commit part is a0f14d.



// BEGIN -- Clink 0.4.8 API compatibility --------------------------------------

extern "C" {
#include "lua.h"
#include <compat/config.h>
#include <readline/rlprivate.h>
}

extern int32 get_clink_setting(lua_State* state);
extern int32 glob_impl(lua_State* state, bool dirs_only, bool back_compat);
extern int32 lua_execute(lua_State* state);
extern int32 get_screen_info_impl(lua_State* state, bool back_compat);

//------------------------------------------------------------------------------
/// -name:  clink.get_console_aliases
/// -deprecated: os.getaliases

//------------------------------------------------------------------------------
/// -name:  clink.get_cwd
/// -deprecated: os.getcwd

//------------------------------------------------------------------------------
/// -name:  clink.get_env
/// -deprecated: os.getenv

//------------------------------------------------------------------------------
/// -name:  clink.get_env_var_names
/// -deprecated: os.getenvnames

//------------------------------------------------------------------------------
/// -name:  clink.find_dirs
/// -deprecated: os.globdirs
/// -arg:   mask:string
/// -arg:   [case_map:boolean]
/// The <span class="arg">case_map</span> argument is ignored, because match
/// generators are no longer responsible for filtering matches.  The match
/// pipeline itself handles that internally now.
int32 old_glob_dirs(lua_State* state)
{
    return glob_impl(state, true, true/*back_compat*/);
}

//------------------------------------------------------------------------------
/// -name:  clink.find_files
/// -deprecated: os.globfiles
/// -arg:   mask:string
/// -arg:   [case_map:boolean]
/// The <span class="arg">case_map</span> argument is ignored, because match
/// generators are no longer responsible for filtering matches.  The match
/// pipeline itself handles that internally now.
int32 old_glob_files(lua_State* state)
{
    return glob_impl(state, false, true/*back_compat*/);
}

//------------------------------------------------------------------------------
/// -name:  clink.get_setting_str
/// -deprecated: settings.get
static int32 get_setting_str(lua_State* state)
{
    return get_clink_setting(state);
}

//------------------------------------------------------------------------------
/// -name:  clink.get_setting_int
/// -deprecated: settings.get
static int32 get_setting_int(lua_State* state)
{
    return get_clink_setting(state);
}

//------------------------------------------------------------------------------
/// -name:  clink.is_dir
/// -deprecated: os.isdir

//------------------------------------------------------------------------------
/// -name:  clink.get_rl_variable
/// -deprecated: rl.getvariable
static int32 get_rl_variable(lua_State* state)
{
    // Check we've got at least one string argument.
    if (lua_gettop(state) == 0 || !lua_isstring(state, 1))
        return 0;

    const char* string = lua_tostring(state, 1);
    const char* rl_cvar = rl_variable_value(string);
    if (rl_cvar == nullptr)
        return 0;

    lua_pushstring(state, rl_cvar);
    return 1;
}

//------------------------------------------------------------------------------
/// -name:  clink.is_rl_variable_true
/// -deprecated: rl.isvariabletrue
static int32 is_rl_variable_true(lua_State* state)
{
    int32 i;
    const char* cvar_value;

    i = get_rl_variable(state);
    if (i == 0)
    {
        return 0;
    }

    cvar_value = lua_tostring(state, -1);
    i = (_stricmp(cvar_value, "on") == 0) || (_stricmp(cvar_value, "1") == 0);
    lua_pop(state, 1);
    lua_pushboolean(state, i);

    return 1;
}

//------------------------------------------------------------------------------
/// -name:  clink.slash_translation
/// -deprecated: clink.translateslashes
/// -arg:   type:integer
/// Controls how Clink will translate the path separating slashes for the
/// current path being completed. Values for <span class="arg">type</span> are;
/// <ul>
/// <li>-1 - no translation</li>
/// <li>0 - to backslashes</li>
/// <li>1 - to forward slashes</li>
/// </ul>
static int32 api_slash_translation(lua_State* state)
{
    if (lua_gettop(state) == 0)
        return 0;

    if (!lua_isnumber(state, 1))
        return 0;

    int32 mode = int32(lua_tointeger(state, 1));
    if (mode < 0)           mode = slash_translation::off;
    else if (mode == 0)     mode = slash_translation::backslash;
    else if (mode == 1)     mode = slash_translation::slash;
    else                    mode = slash_translation::system;

    extern void set_slash_translation(int32 mode);
    set_slash_translation(mode);
    return 0;
}

//------------------------------------------------------------------------------
/// -name:  clink.get_host_process
/// -deprecated:
/// Always returns "clink"; this corresponds to the "clink" word in the
/// <code>$if clink</code> directives in Readline's .inputrc file.
static int32 get_host_process(lua_State* state)
{
    lua_pushstring(state, rl_readline_name);
    return 1;
}

//------------------------------------------------------------------------------
/// -name:  clink.get_screen_info
/// -deprecated: os.getscreeninfo
/// <strong>Note:</strong> The field names are different between
/// <code>os.getscreeninfo()</code> and the v0.4.9 implementation of
/// <code>clink.get_screen_info</code>.
static int32 get_screen_info(lua_State* state)
{
    return get_screen_info_impl(state, true/*back_compat*/);
}



// END -- Clink 0.4.8 API compatibility ----------------------------------------



//------------------------------------------------------------------------------
static int32 map_string(lua_State* state, transform_mode mode)
{
    // Check we've got at least one argument...
    if (lua_gettop(state) == 0)
        return 0;

    // ...and that the argument is a string.
    if (!lua_isstring(state, 1))
        return 0;

    const char* string = lua_tostring(state, 1);
    size_t length = strlen(string);

    str<> text;
    if (length)
        str_transform(string, length, text, mode);

    if (_rl_completion_case_map)
    {
        for (uint32 i = 0; i < text.length(); ++i)
        {
            if (text[i] == '-' && (mode != transform_mode::upper))
                text.data()[i] = '_';
            else if (text[i] == '_' && (mode == transform_mode::upper))
                text.data()[i] = '-';
        }
    }

    lua_pushlstring(state, text.c_str(), text.length());

    return 1;
}

//------------------------------------------------------------------------------
/// -name:  clink.lower
/// -ver:   0.4.9
/// -arg:   text:string
/// -ret:   string
/// This API correctly converts UTF8 strings to lowercase, with international
/// linguistic awareness.
/// -show:  clink.lower("Hello World") -- returns "hello world"
/// -show:  clink.lower("ÁÈÏõû")       -- returns "áèïõû"
static int32 to_lowercase(lua_State* state)
{
    return map_string(state, transform_mode::lower);
}

//------------------------------------------------------------------------------
/// -name:  clink.upper
/// -ver:   1.1.5
/// -arg:   text:string
/// -ret:   string
/// This API correctly converts UTF8 strings to uppercase, with international
/// linguistic awareness.
/// -show:  clink.upper("Hello World") -- returns "HELLO WORLD"
/// -show:  clink.lower("áèïÕÛ")       -- returns "ÁÈÏÕÛ"
static int32 to_uppercase(lua_State* state)
{
    return map_string(state, transform_mode::upper);
}

//------------------------------------------------------------------------------
/// -name:  clink.popuplist
/// -ver:   1.2.17
/// -arg:   title:string
/// -arg:   items:table
/// -arg:   [index:integer]
/// -arg:   [del_callback:function]
/// -ret:   string, boolean, integer
/// Displays a popup list and returns the selected item.  May only be used
/// within a <a href="#luakeybindings">luafunc: key binding</a> or inside a
/// function registered with
/// <a href="#clink.onfiltermatches">clink.onfiltermatches()</a>.
///
/// <span class="arg">title</span> is required and captions the popup list.
///
/// <span class="arg">items</span> is a table of strings to display.
///
/// <span class="arg">index</span> optionally specifies the default item (or 1
/// if omitted).
///
/// <span class="arg">del_callback</span> optionally specifies a callback
/// function to be called when <kbd>Del</kbd> is pressed.  The function receives
/// the index of the selected item.  If the function returns true then the item
/// is deleted from the popup list.  This requires Clink v1.3.41 or higher.
///
/// The function returns one of the following:
/// <ul>
/// <li>nil if the popup is canceled or an error occurs.
/// <li>Three values:
/// <ul>
/// <li>string indicating the <code>value</code> field from the selected item
/// (or the <code>display</code> field if no value field is present).
/// <li>boolean which is true if the item was selected with <kbd>Shift</kbd> or
/// <kbd>Ctrl</kbd> pressed.
/// <li>integer indicating the index of the selected item in the original
/// <span class="arg">items</span> table.
/// </ul>
/// </ul>
///
/// Alternatively, the <span class="arg">items</span> argument can be a table of
/// tables with the following scheme:
/// -show:  {
/// -show:      {
/// -show:          value       = "...",   -- Required; this is returned if the item is chosen.
/// -show:          display     = "...",   -- Optional; displayed instead of value.
/// -show:          description = "...",   -- Optional; displayed in a dimmed color in a second column.
/// -show:      },
/// -show:      ...
/// -show:  }
///
/// The <code>value</code> field is returned if the item is chosen.
///
/// The optional <code>display</code> field is displayed in the popup list
/// instead of the <code>value</code> field.
///
/// The optional <code>description</code> field is displayed in a dimmed color
/// in a second column.  If it contains tab characters (<code>"\t"</code>) the
/// description string is split into multiple columns (up to 3).
///
/// Starting in v1.3.18, if any description contains a tab character, then the
/// descriptions are automatically aligned in a column.
///
/// Otherwise, the descriptions follow immediately after the display field.
/// They can be aligned in a column by making all of the display fields be the
/// same number of character cells.
///
/// Starting in v1.4.0, the <span class="arg">items</span> table may optionally
/// include any of the following fields to customize the popup list.  The color
/// strings must be
/// <a href="https://en.wikipedia.org/wiki/ANSI_escape_code#SGR">SGR parameters</a>
/// and will be automatically converted into the corresponding ANSI escape code.
/// -show:  {
/// -show:      height          = 20,       -- Preferred height, not counting the border.
/// -show:      width           = 60,       -- Preferred width, not counting the border.
/// -show:      reverse         = true,     -- Start at bottom; search upwards.
/// -show:      searchmode      = "filter", -- Use "find" or "filter" to override the default search mode (in v1.6.13 and higher).
/// -show:      colors = {                  -- Override the popup colors using any colors in this table.
/// -show:          items       = "97;44",  -- The items color (e.g. bright white on blue).
/// -show:          desc        = "...",    -- The description color.
/// -show:          border      = "...",    -- The border color (defaults to items color).
/// -show:          header      = "...",    -- The title color (defaults to border).
/// -show:          footer      = "...",    -- The footer message color (defaults to border color).
/// -show:          select      = "...",    -- The selected item color (defaults to reverse video of items color).
/// -show:          selectdesc  = "...",    -- The selected item description color (defaults to selected item color).
/// -show:      }
/// -show:  }
#pragma region popup_list

static struct popup_del_callback_info
{
    lua_State*      m_state = nullptr;
    int32           m_ref = LUA_REFNIL;

    bool empty() const
    {
        return !m_state || m_ref == LUA_REFNIL;
    }

    bool init(lua_State* state, int32 idx)
    {
        assert(!m_state);
        m_ref = luaL_ref(state, LUA_REGISTRYINDEX);
        if (m_ref != LUA_REFNIL)
            m_state = state;
        return !empty();
    }

    void clear()
    {
        if (m_state && m_ref != LUA_REFNIL)
            luaL_unref(m_state, LUA_REGISTRYINDEX, m_ref);
        m_state = nullptr;
        m_ref = LUA_REFNIL;
    }

    bool call(int32 index)
    {
        if (empty())
            return false;
        lua_rawgeti(m_state, LUA_REGISTRYINDEX, m_ref);
        lua_pushinteger(m_state, index + 1);
        if (lua_state::pcall(m_state, 1, 1) != 0)
            return false;
        return lua_toboolean(m_state, -1);
    }
} s_del_callback_info;

static bool popup_del_callback(int32 index)
{
    return s_del_callback_info.call(index);
}

static int32 popup_list(lua_State* state)
{
    LUA_ONLYONMAIN(state, "clink.popuplist");

    if (is_display_readline_busy() ||
        (!lua_state::is_in_luafunc() &&
         !lua_state::is_in_onfiltermatches() &&
         !lua_state::is_interpreter()))
        return luaL_error(state, "use of " LUA_QL("clink.popuplist") " is restricted");

    enum arg_indices { makevaluesonebased, argTitle, argItems, argIndex, argDelCallback};

    const char* title = checkstring(state, argTitle);
    const bool has_index = !lua_isnoneornil(state, argIndex);
    const auto _index = optinteger(state, argIndex, 1);
    if (!title || !_index.isnum() || !lua_istable(state, argItems))
        return 0;
    int32 index = _index - 1;

    int32 num_items = int32(lua_rawlen(state, argItems));
    if (!num_items)
        return 0;

#ifdef DEBUG
    int32 top = lua_gettop(state);
#endif

    std::vector<autoptr<const char>> free_items;
    std::vector<const char*> items;
    free_items.reserve(num_items);
    items.reserve(num_items);
    for (int32 i = 1; i <= num_items; ++i)
    {
        lua_rawgeti(state, argItems, i);

        const char* value = nullptr;
        const char* display = nullptr;
        const char* description = nullptr;

        if (lua_istable(state, -1))
        {
            lua_pushliteral(state, "value");
            lua_rawget(state, -2);
            if (lua_isstring(state, -1))
                value = lua_tostring(state, -1);
            lua_pop(state, 1);

            lua_pushliteral(state, "display");
            lua_rawget(state, -2);
            if (lua_isstring(state, -1))
                display = lua_tostring(state, -1);
            lua_pop(state, 1);

            lua_pushliteral(state, "description");
            lua_rawget(state, -2);
            if (lua_isstring(state, -1))
                description = lua_tostring(state, -1);
            lua_pop(state, 1);
        }
        else
        {
            display = lua_tostring(state, -1);
        }

        if (!value && !display)
            value = display = "";
        else if (!display)
            display = value;
        else if (!value)
            value = display;

        size_t alloc_size = 3; // NUL terminators.
        alloc_size += strlen(value);
        alloc_size += strlen(display);
        if (description) alloc_size += strlen(description);

        str_moveable s;
        s.reserve(alloc_size);

        {
            char* p = s.data();
            append_string_into_buffer(p, value);
            append_string_into_buffer(p, display);
            append_string_into_buffer(p, description, true/*allow_tabs*/);
        }

        const char* p = s.detach();
        free_items.emplace_back(p);
        items.emplace_back(p);

        lua_pop(state, 1);
    }

#ifdef DEBUG
    assert(lua_gettop(state) == top);
    assert(num_items == items.size());
#endif

    if (index >= items.size()) index = items.size() - 1;
    if (index < 0) index = 0;

    popup_config config;

    if (lua_isfunction(state, argDelCallback))
    {
        lua_pushvalue(state, argDelCallback);
        if (s_del_callback_info.init(state, -1))
            config.del_callback = popup_del_callback;
    }

    lua_pushliteral(state, "height");
    lua_rawget(state, argItems);
    if (lua_isnumber(state, -1))
    {
        int32 n = lua_tointeger(state, -1);
        if (n > 0)
            config.height = n;
    }
    lua_pop(state, 1);

    lua_pushliteral(state, "width");
    lua_rawget(state, argItems);
    if (lua_isnumber(state, -1))
    {
        int32 n = lua_tointeger(state, -1);
        if (n > 0)
            config.width = n;
    }
    lua_pop(state, 1);

    lua_pushliteral(state, "reverse");
    lua_rawget(state, argItems);
    config.reverse = lua_toboolean(state, -1);
    if (config.reverse && !has_index)
        index = num_items - 1;
    lua_pop(state, 1);

    lua_pushliteral(state, "searchmode");
    lua_rawget(state, argItems);
    if (lua_isstring(state, -1))
    {
        const char* searchmode = lua_tostring(state, -1);
        if (searchmode)
        {
            if (stricmp(searchmode, "find") == 0)
                config.search_mode = 0;
            else if (stricmp(searchmode, "filter") == 0)
                config.search_mode = 1;
        }
    }
    lua_pop(state, 1);

    lua_pushliteral(state, "colors");
    lua_rawget(state, argItems);
    if (lua_istable(state, -1))
    {
        const char* s;

        lua_pushliteral(state, "items");
        lua_rawget(state, -2);
        if (s = lua_tostring(state, -1))
            config.colors.items = s;
        lua_pop(state, 1);

        lua_pushliteral(state, "desc");
        lua_rawget(state, -2);
        if (s = lua_tostring(state, -1))
            config.colors.desc = s;
        lua_pop(state, 1);

        lua_pushliteral(state, "border");
        lua_rawget(state, -2);
        if (s = lua_tostring(state, -1))
            config.colors.border = s;
        lua_pop(state, 1);

        lua_pushliteral(state, "header");
        lua_rawget(state, -2);
        if (s = lua_tostring(state, -1))
            config.colors.header = s;
        lua_pop(state, 1);

        lua_pushliteral(state, "footer");
        lua_rawget(state, -2);
        if (s = lua_tostring(state, -1))
            config.colors.footer = s;
        lua_pop(state, 1);

        lua_pushliteral(state, "select");
        lua_rawget(state, -2);
        if (s = lua_tostring(state, -1))
            config.colors.select = s;
        lua_pop(state, 1);

        lua_pushliteral(state, "selectdesc");
        lua_rawget(state, -2);
        if (s = lua_tostring(state, -1))
            config.colors.selectdesc = s;
        lua_pop(state, 1);
    }
    lua_pop(state, 1);

    const popup_results results = activate_text_list(title, &*items.begin(), int32(items.size()), index, true/*has_columns*/, &config);

    s_del_callback_info.clear();

    switch (results.m_result)
    {
    case popup_result::select:
    case popup_result::use:
        lua_pushlstring(state, results.m_text.c_str(), results.m_text.length());
        lua_pushboolean(state, (results.m_result == popup_result::select));
        lua_pushinteger(state, results.m_index + 1);
        return 3;
    }

    return 0;
}

#pragma endregion popup_list

//------------------------------------------------------------------------------
/// -name:  clink.getpopuplistcolors
/// -ver:   1.4.0
/// -ret:   table
/// Returns the default popup colors in a table with the following scheme:
/// -show:  {
/// -show:      items      = "...",   -- The SGR parameters for the items color.
/// -show:      desc       = "...",   -- The SGR parameters for the description color.
/// -show:      -- Clink v1.7.0 adds the following colors to the table:
/// -show:      border     = "...",   -- The SGR parameters for the border color.
/// -show:      header     = "...",   -- The SGR parameters for the title color.
/// -show:      footer     = "...",   -- The SGR parameters for the footer message color.
/// -show:      select     = "...",   -- The SGR parameters for the selected item color.
/// -show:      selectdesc = "...",   -- The SGR parameters for the selected item description color.
/// -show:  }
/// See
/// <a href="https://en.wikipedia.org/wiki/ANSI_escape_code#SGR">SGR parameters</a>
/// for more information on ANSI escape codes for colors.
static int32 get_popup_list_colors(lua_State* state)
{
    struct table_t {
        const char* name;
        const char* value;
    };

    lua_createtable(state, 0, 7);
    {
        struct table_t table[] = {
            { "items", get_popup_colors() },
            { "desc", get_popup_desc_colors() },
            { "border", get_popup_border_colors() },
            { "header", get_popup_header_colors() },
            { "footer", get_popup_footer_colors() },
            { "select", get_popup_select_colors() },
            { "selectdesc", get_popup_selectdesc_colors() },
        };

        for (uint32 i = 0; i < sizeof_array(table); ++i)
        {
            const char* value = table[i].value;
            if (value[0] == '0' && value[1] == ';')
                value += 2;
            lua_pushstring(state, table[i].name);
            lua_pushstring(state, value);
            lua_rawset(state, -3);
        }
    }

    return 1;
}

//------------------------------------------------------------------------------
/// -name:  clink.getsession
/// -ver:   1.1.44
/// -ret:   string
/// Returns the current Clink session id.
///
/// This is needed when using
/// <a href="https://www.lua.org/manual/5.2/manual.html#pdf-io.popen">io.popen()</a>
/// (or similar functions) to invoke <code>clink history</code> or <code>clink
/// info</code> while Clink is installed for autorun.  The popen API spawns a
/// new CMD.exe, which gets a new Clink instance injected, so the history or
/// info command will use the new session unless explicitly directed to use the
/// calling session.
/// -show:  local exe = string.format('"%s" --session %s', CLINK_EXE, clink.getsession())
/// -show:  local r = io.popen('2>nul '..exe..' history')
/// -show:  if r then
/// -show:      for line in r:lines() do
/// -show:          print(line)
/// -show:      end
/// -show:      r:close()
/// -show:  end
static int32 get_session(lua_State* state)
{
    str<32> session;
    session.format("%d", GetCurrentProcessId());
    lua_pushlstring(state, session.c_str(), session.length());
    return 1;
}

//------------------------------------------------------------------------------
/// -name:  clink.getansihost
/// -ver:   1.1.48
/// -ret:   string
/// Returns up to two strings indicating who Clink thinks will currently handle
/// ANSI escape codes.
///
/// The first returned string is the "current" handler.  This can change based
/// on the <code><a href="#terminal_emulation">terminal.emulation</a></code>
/// setting.
///
/// Starting in v1.4.26 a second string can be returned which indicates the
/// "native" handler.  This is what Clink has detected as the terminal host and
/// is not affected by the `terminal.emulation` setting.
///
/// The returned strings will always be <code>"unknown"</code> until the first
/// edit prompt (see <a href="#clink.onbeginedit">clink.onbeginedit()</a>).
///
/// These can be useful in choosing what kind of ANSI escape codes to use, but
/// are a best guess and are not necessarily 100% reliable.
///
/// <table>
/// <tr><th>Return</th><th>Description</th></tr>
/// <tr><td>"unknown"</td><td>Clink doesn't know.</td></tr>
/// <tr><td>"clink"</td><td>Clink is emulating ANSI support.  256 color and 24 bit color escape
///     codes are mapped to the nearest of the 16 basic colors.</td></tr>
/// <tr><td>"conemu"</td><td>Clink thinks ANSI escape codes will be handled by ConEmu.</td></tr>
/// <tr><td>"ansicon"</td><td>Clink thinks ANSI escape codes will be handled by ANSICON.</td></tr>
/// <tr><td>"winterminal"</td><td>Clink thinks ANSI escape codes will be handled by Windows
///     Terminal.</td></tr>
/// <tr><td>"wezterm"</td><td>Clink thinks ANSI escape codes will be handled by WezTerm.</td></tr>
/// <tr><td>"winconsole"</td><td>Clink thinks ANSI escape codes will be handled by the default
///     console support in Windows, but Clink detected a terminal replacement that won't support 256
///     color or 24 bit color.</td></tr>
/// <tr><td>"winconsolev2"</td><td>Clink thinks ANSI escape codes will be handled by the default
///     console support in Windows, or it might be handled by a terminal replacement that Clink
///     wasn't able to detect.</td></tr>
/// </table>
static int32 get_ansi_host(lua_State* state)
{
    str<> tmp;

    size_t current_handler = size_t(get_current_ansi_handler(&tmp));
    lua_pushlstring(state, tmp.c_str(), tmp.length());

    size_t native_handler = size_t(get_native_ansi_handler(&tmp));
    lua_pushlstring(state, tmp.c_str(), tmp.length());

    return 2;
}

//------------------------------------------------------------------------------
/// -name:  clink.translateslashes
/// -ver:   1.2.7
/// -arg:   [mode:integer]
/// -ret:   integer
/// This overrides how Clink translates slashes in completion matches, which is
/// normally determined by the
/// <code><a href="#match_translate_slashes">match.translate_slashes</a></code>
/// setting.
///
/// This is reset every time match generation is invoked, so use a generator to
/// set this.
///
/// The <span class="arg">mode</span> specifies how to translate slashes when
/// generators add matches:
/// <table>
/// <tr><th>Mode</th><th>Description</th></tr>
/// <tr><td><code>0</code></td><td>No translation.</td></tr>
/// <tr><td><code>1</code></td><td>Translate using the system path separator (backslash on Windows).</td></tr>
/// <tr><td><code>2</code></td><td>Translate to slashes (<code>/</code>).</td></tr>
/// <tr><td><code>3</code></td><td>Translate to backslashes (<code>\</code>).</td></tr>
/// <tr><td><code>4</code></td><td>Translate using the first kind of slash found in the word being completed, or the system path separator if there are no slashes yet.  (Only available in Clink v1.6.16 and higher.)</td></tr>
/// </table>
///
/// If <span class="arg">mode</span> is omitted, then the function returns the
/// current slash translation mode without changing it.
///
/// <strong>Note:</strong>  Clink always generates file matches using the
/// system path separator (backslash on Windows), regardless what path
/// separator may have been typed as input.  Setting this to <code>0</code>
/// does not disable normalizing typed input paths when invoking completion;
/// it only disables translating slashes in custom generators.
/// -show:  -- This example affects all match generators, by using priority -1 to
/// -show:  -- run first and returning false to let generators continue.
/// -show:  -- To instead affect only one generator, call clink.translateslashes()
/// -show:  -- in its :generate() function and return true.
/// -show:  local force_slashes = clink.generator(-1)
/// -show:  function force_slashes:generate()
/// -show:      clink.translateslashes(2)  -- Convert to slashes.
/// -show:      return false               -- Allow generators to continue.
/// -show:  end
static int32 translate_slashes(lua_State* state)
{
    extern void set_slash_translation(int32 mode);
    extern int32 get_slash_translation();

    if (lua_isnoneornil(state, 1))
    {
        lua_pushinteger(state, get_slash_translation());
        return 1;
    }

    const auto _mode = checkinteger(state, 1);
    if (!_mode.isnum())
        return 0;
    int32 mode = _mode;

    if (mode < slash_translation::off || mode >= slash_translation::max)
        mode = slash_translation::system;

    set_slash_translation(mode);
    return 0;
}

//------------------------------------------------------------------------------
/// -name:  clink.opensessionstream
/// -ver:   1.8.0
/// -arg:   name:string
/// -arg:   [mode:string]
/// -ret:   stream
/// Opens or creates a named in-memory stream that behaves like a Lua file
/// handle.  Unlike <code>io.open</code>, the stream is not stored in the file
/// system.  Instead it lives entirely in memory and exists for the duration
/// of the current Clink session.
///
/// The <span class="arg">name</span> string identifies the stream.  Any calls
/// with the same <span class="arg">name</span> string access the same stream.
///
/// The <span class="arg">mode</span> string can be any of the following:
/// <ul>
/// <li><code>"r"</code>: opens for read (the default), fails if the stream doesn't exist;
/// <li><code>"w"</code>: opens for write, all previous data is erased, creates the stream if it doesn't exist;
/// <li><code>"wx"</code>: opens for write, but fail if the stream already exists;
/// <li><code>"a"</code>: opens for writing at the end of the stream (append), writing is only allowed at the end of stream, creates the stream if it doesn't exist;
/// <li><code>"r+"</code>: opens for read and write, all previous data is preserved, fails if the stream doesn't exist;
/// <li><code>"w+"</code>: opens for read and write, all previous data is erased, creates the stream if it doesn't exist;
/// <li><code>"w+x"</code>: opens for read and write, all previous data is erased, but fail if the stream already exists;
/// <li><code>"a+"</code>: opens for reading and writing at the end of the stream (append), writing is only allowed at the end of stream, creates the stream if it doesn't exist.
/// </ul>
///
/// The <span class="arg">mode</span> string can also have a <code>'b'</code> at
/// the end to open the stream in binary mode.
///
/// Session streams are limited to 4 MB in size.
///
/// Scripts can use this function when data needs to survive across Lua VM
/// reboots, but not across different Clink sessions.  The `clink-reload`
/// command reboots the Lua VM inside the current Clink session, causing all
/// variables to be lost.  However, session streams created by
/// `clink.opensessionstream` are not lost.
/// -show:  -- Create or open a session stream named "history"
/// -show:  local s = clink.opensessionstream("my_history_stream", "w")
/// -show:  s:write("first command\n")
/// -show:  s:write("second command\n")
/// -show:  s:close()
/// -show:
/// -show:  -- Reopen the same stream later in the session
/// -show:  local r = clink.opensessionstream("my_history_stream", "r")
/// -show:  for line in r:lines() do
/// -show:      print(line)
/// -show:  end
/// -show:  r:close()
static int32 open_session_stream(lua_State* state)
{
    const char* name = checkstring(state, 1);
    const char* mode = optstring(state, 2, "r");
    if (!name || !*name || !mode)
        return 0;

    luaL_SessionStream::OpenFlags flags = luaL_SessionStream::OpenFlags::NONE;
    const bool wr = (*mode == 'w');
    if (*mode == 'r')
        flags |= luaL_SessionStream::OpenFlags::READ;
    else if (*mode == 'w')
        flags |= luaL_SessionStream::OpenFlags::CREATE | luaL_SessionStream::OpenFlags::WRITE;
    else if (*mode == 'a')
        flags |= luaL_SessionStream::OpenFlags::CREATE | luaL_SessionStream::OpenFlags::WRITE | luaL_SessionStream::OpenFlags::APPEND;
    else
    {
bad_mode:
        luaL_argcheck(state, false, 2, "invalid mode");
    }
    ++mode;
    if (*mode == '+')
    {
        flags |= luaL_SessionStream::OpenFlags::READ | luaL_SessionStream::OpenFlags::WRITE;
        ++mode;
    }
    if (wr && *mode == 'x')
    {
        flags |= luaL_SessionStream::OpenFlags::ONLYCREATE;
        ++mode;
    }
    if (*mode == 'b')
    {
        flags |= luaL_SessionStream::OpenFlags::BINARY;
        ++mode;
    }
    if (*mode)
        goto bad_mode;
    auto* ss = luaL_SessionStream::make_new(state, name, flags, wr/*clear*/);
    return ss ? 1 : luaL_fileresult(state, 0, name);
}

//------------------------------------------------------------------------------
static const struct { const char* name; const char* tib::border_definition::* member; } c_border_fields[] =
{
    { "topleft",        &tib::border_definition::top_left },
    { "top",            &tib::border_definition::top },
    { "topright",       &tib::border_definition::top_right },
    { "left",           &tib::border_definition::left },
    { "right",          &tib::border_definition::right },
    { "bottomleft",     &tib::border_definition::bottom_left },
    { "bottom",         &tib::border_definition::bottom },
    { "bottomright",    &tib::border_definition::bottom_right },
    { "left2",          &tib::border_definition::left_2 },
    { "right2",         &tib::border_definition::right_2 },
};

//------------------------------------------------------------------------------
/// -name:  clink.setborder
/// -ver:   1.99.6
/// -arg:   [transient:boolean], [border:table]
/// Sets a border around the input line.
///
/// If the <span class="arg">transient</span> argument is omitted or false,
/// then it sets the border for the normal prompt.  Otherwise it sets the
/// border for the transient prompt.
///
/// The <span class="arg">border</span> table defines a border to be drawn
/// around the input text, the last line of the prompt, and the right side
/// prompt.  If <span class="arg">border</span> is nil or omitted or isn't a
/// table, then the border is cleared.
///
/// TODO: document the fields in the border table.
/// -show:  local left_margin  = "      "
/// -show:  local right_margin = "  "
/// -show:  local padding      = " "
/// -show:
/// -show:  local rounded_border = {
/// -show:      topleft     = left_margin..unicode.char(0x256d),
/// -show:      top         =              unicode.char(0x2500),
/// -show:      topright    =              unicode.char(0x256e)..right_margin,
/// -show:
/// -show:      left        = left_margin..unicode.char(0x2502)..padding,
/// -show:      right       =     padding..unicode.char(0x2502)..right_margin,
/// -show:
/// -show:      bottomleft  = left_margin..unicode.char(0x2570),
/// -show:      bottom      =              unicode.char(0x2500),
/// -show:      bottomright =              unicode.char(0x256f)..right_margin,
/// -show:  }
/// -show:
/// -show:  local p = clink.promptfilter()
/// -show:
/// -show:  function p:filter()
/// -show:      -- Apply a border.
/// -show:      clink.setborder(rounded_border)
/// -show:      return os.getcwd().."> "
/// -show:  end
/// -show:
/// -show:  function p:transientfilter()
/// -show:      -- No border for transient prompt.
/// -show:      clink.setborder(true, nil)
/// -show:      return "> "
/// -show:  end
static int32 set_border(lua_State* state)
{
    const int32 index_transient = lua_istable(state, 1) ? 0 : 1;
    const int32 index_border = index_transient + 1;
    const bool transient = (index_transient > 0 && lua_toboolean(state, index_transient));

    if (!lua_istable(state, index_border))
    {
        clink_set_border(nullptr, transient);
        return 0;
    }

    lua_pushvalue(state, index_border);
    int pop_count = 1;

    tib::border_definition b;
    bool all_zero_width = true;
    for (const auto& field : c_border_fields)
    {
        ++pop_count;
        lua_pushstring(state, field.name);
        lua_rawget(state, 0 - pop_count);
        const char* value = lua_tostring(state, -1);
        const uint32 width = value ? cell_count(value, strlen(value)) : 0;
        if (width && width <= 100)
        {
            b.*field.member = value;
            all_zero_width = false;
        }
        else
        {
            b.*field.member = nullptr;
        }
    }

    // b contains borrowed strings from the Lua stack; must finish using b
    // before calling lua_pop.
    const tib::border_definition* border = all_zero_width ? nullptr : &b;
    clink_set_border(border, transient);

    lua_pop(state, pop_count);
    return 0;
}

//------------------------------------------------------------------------------
/// -name:  clink.getborder
/// -ver:   1.99.6
/// -arg:   [transient:boolean]
/// -ret:   table | nil
/// Gets the current border, if any.  Returns a table describing the current
/// border, or nil if there is no border.
///
/// If the <span class="arg">transient</span> argument is omitted or false,
/// then it gets the border for the normal prompt.  Otherwise it gets the
/// border for the transient prompt.
///
/// Refer to <a href="#clink.setborder">clink.setborder()</a> for details
/// about the border table fields.
static int32 get_border(lua_State* state)
{
    const int32 index_transient = lua_istable(state, 1) ? 0 : 1;
    const bool transient = (index_transient > 0 && lua_toboolean(state, index_transient));

    const auto b = clink_get_border(transient);
    if (!b)
        return 0;

    lua_createtable(state, 0, int32(_countof(c_border_fields)));
    for (const auto& field : c_border_fields)
    {
        if (const char* value = b->*field.member)
        {
            lua_pushstring(state, field.name);
            lua_pushstring(state, value);
            lua_rawset(state, -3);
        }
    }
    return 1;
}

//------------------------------------------------------------------------------
static const struct { const char* name; const char* color_overrides::* member; } c_color_override_fields[] =
{
    { "sparsebg",       &color_overrides::sparse_bg },
    { "promptprefixbg", &color_overrides::prompt_prefix_bg },
    { "promptbg",       &color_overrides::prompt_bg },
    { "rpromptbg",      &color_overrides::rprompt_bg },
    { "inputbg",        &color_overrides::input_bg },
};

//------------------------------------------------------------------------------
/// -name:  clink.setcoloroverrides
/// -ver:   1.99.7
/// -arg:   [transient:boolean], [overrides:table]
/// Overrides the default background color in the prompt and input line.
///
/// If the <span class="arg">transient</span> argument is omitted or false,
/// then it sets the overrides for the normal prompt.  Otherwise it sets the
/// overrides for the transient prompt.
///
/// The <span class="arg">overrides</span> table replaces all of the previous
/// overrides.  Any fields that are omitted have no override.  If
/// <span class="arg">overrides</span> is nil or omitted or isn't a table, then
/// all of the overrides are cleared.  To change only some of the overrides, use
/// <a href="#clink.getcoloroverrides">clink.getcoloroverrides()</a> to get the
/// current overrides, modify the table, and set the modified table.
///
/// The <span class="arg">overrides</span> table can include any of the
/// following fields:
/// -show:  local overrides = {
/// -show:      sparsebg        = "44", -- The blank line added when the prompt.spacing setting is "sparse".
/// -show:      promptprefixbg  = "44", -- The multiline prompt prefix, minus its last line.
/// -show:      promptbg        = "44", -- The last line of the prompt.
/// -show:      rpromptbg       = "44", -- The right side prompt.
/// -show:      inputbg         = "44", -- The input area, including messages.
/// -show:  }
///
/// Each field is a string with
/// <a href="https://en.wikipedia.org/wiki/ANSI_escape_code#SGR">SGR parameters</a>
/// that specify a background color; anything other than the background color
/// is ignored.
///
/// An override applies wherever its area uses the default background color.
/// Colors that specify a background color are not affected.  The overrides do
/// not apply to the border (see
/// <a href="#clink.setborder">clink.setborder()</a>), or to anything below the
/// input line.
///
/// <strong>Note:</strong> The <code>sparsebg</code>,
/// <code>promptprefixbg</code>, and <code>promptbg</code> overrides are applied
/// only when the prompt is filtered.  Changing them does not affect a prompt
/// that is already displayed, until the prompt is filtered again (see
/// <a href="#clink.refilterprompt">clink.refilterprompt()</a>).  The
/// <code>rpromptbg</code> and <code>inputbg</code> overrides are applied
/// whenever the input line is displayed.
///
/// The transient prompt never has a sparse blank line, so
/// <code>sparsebg</code> has no effect on the transient prompt.
/// -show:  local p = clink.promptfilter()
/// -show:
/// -show:  function p:filter()
/// -show:      -- Color setting syntax can be converted into SGR parameters.
/// -show:      local bg = settings.parsecolor("on blue")
/// -show:      clink.setcoloroverrides({ promptprefixbg=bg, promptbg="48;2;30;30;60" })
/// -show:  end
/// -show:
/// -show:  -- Change only the input area.
/// -show:  local overrides = clink.getcoloroverrides() or {}
/// -show:  overrides.inputbg = "48;2;30;30;60"
/// -show:  clink.setcoloroverrides(overrides)
/// -show:
/// -show:  clink.setcoloroverrides()       -- Clear normal overrides.
/// -show:  clink.setcoloroverrides(true)   -- Clear transient overrides.
static int32 set_color_overrides(lua_State* state)
{
    const int32 index_transient = lua_istable(state, 1) ? 0 : 1;
    const int32 index_overrides = index_transient + 1;
    const bool transient = (index_transient > 0 && lua_toboolean(state, index_transient));

    if (!lua_istable(state, index_overrides))
    {
        clink_set_color_overrides(nullptr, transient);
        return 0;
    }

    // overrides contains borrowed strings from the Lua stack; must finish
    // using it before popping them.
    color_overrides overrides;
    for (const auto& field : c_color_override_fields)
    {
        lua_pushstring(state, field.name);
        lua_rawget(state, index_overrides);
        overrides.*field.member = lua_tostring(state, -1);
    }
    clink_set_color_overrides(&overrides, transient);

    lua_pop(state, int32(_countof(c_color_override_fields)));
    return 0;
}

//------------------------------------------------------------------------------
/// -name:  clink.getcoloroverrides
/// -ver:   1.99.7
/// -arg:   [transient:boolean]
/// -ret:   table | nil
/// Gets the current color overrides, if any.  Returns a table describing the
/// current overrides, or nil if there are no overrides.
///
/// If the <span class="arg">transient</span> argument is omitted or false,
/// then it gets the overrides for the normal prompt.  Otherwise it gets the
/// overrides for the transient prompt.
///
/// Refer to <a href="#clink.setcoloroverrides">clink.setcoloroverrides()</a>
/// for details about the table fields.
static int32 get_color_overrides(lua_State* state)
{
    const bool transient = lua_toboolean(state, 1);

    color_overrides overrides;
    if (!clink_get_color_overrides(overrides, transient))
        return 0;

    lua_createtable(state, 0, int32(_countof(c_color_override_fields)));
    for (const auto& field : c_color_override_fields)
    {
        if (const char* value = overrides.*field.member)
        {
            lua_pushstring(state, field.name);
            lua_pushstring(state, value);
            lua_rawset(state, -3);
        }
    }
    return 1;
}

//------------------------------------------------------------------------------
/// -name:  clink.reload
/// -ver:   1.2.29
/// Reloads Lua scripts and the .inputrc config file at the next prompt.
static int32 reload(lua_State* state)
{
    force_reload_scripts();
    return 0;
}

//------------------------------------------------------------------------------
/// -name:  clink.reclassifyline
/// -ver:   1.3.9
/// Reclassify the input line text again and refresh the input line display.
static int32 reclassify_line(lua_State* state)
{
    if (is_main_coroutine(state))
        reclassify(reclassify_reason::force);
    else
        lua_input_idle::signal_reclassify();
    return 0;
}

//------------------------------------------------------------------------------
/// -name:  clink.refilterprompt
/// -ver:   1.2.46
/// Invoke the prompt filters again and refresh the prompt.
///
/// <strong>Note:</strong> This can potentially be expensive; call this only
/// infrequently.
extern bool g_filtering_in_progress;
int32 g_prompt_refilter = 0;
static int32 refilter_prompt(lua_State* state)
{
    if (g_filtering_in_progress)
        return luaL_error(state, LUA_QL("clink.refilterprompt") " may not be used within a prompt filter");

    // Classifiers and hinters run in the middle of updating the display.
    // Refiltering the prompt would move the cursor out from under it.
    // There's no conceivable reason where it would make sense for them to
    // trigger a refilter.
    if (is_display_readline_busy())
        return 0;

    // If a conhost console is scrolled, then suppress refiltering until the
    // console is no longer scrolled.
    if (defer_refilter(is_terminal_scrolled()))
        return 0;

    // If called from a coroutine, schedule the refilter to happen when control
    // returns to the main coroutine.
    if (!is_main_coroutine(state))
    {
        save_stack_top ss(state);

        lua_getglobal(state, "clink");              // -4
        lua_pushliteral(state, "runonmain");        // -3
        lua_rawget(state, -2);                      // -3 (replaces -3)

        lua_getglobal(state, "clink");              // -2
        lua_pushliteral(state, "refilterprompt");   // -1
        lua_rawget(state, -2);                      // -1 (replaces -1)

        // The intent is to execute `clink.runonmain(clink.refilterprompt)`.
        // Calling lua_rawget only consumes one stack value, so the second
        // `clink` table must be removed to position `refilterprompt` as an
        // argument to `runonmain`.
        lua_remove(state, -2);

        if (lua_state::pcall_silent(state, 1, 0) != LUA_OK)
            assert("calling clink.runonmain(clink.refilterprompt) failed" == 0);
        return 0;
    }

    g_prompt_refilter++;
    void host_filter_prompt();
    host_filter_prompt();

    return 0;
}

//------------------------------------------------------------------------------
/// -name:  clink.refilterafterterminalresize
/// -ver:   1.4.0
/// -arg:   refilter:boolean
/// -ret:   boolean
/// Call this with <span class="arg">refilter</span> either nil or true to make
/// Clink automatically rerun prompt filters after the terminal is resized.  The
/// previous value is returned.
///
/// On Windows the terminal is resized while the console program in the terminal
/// (such as CMD) continues to run.  If a console program writes to the terminal
/// while the resize is happening, then the terminal display can become garbled.
/// So Clink waits until the terminal has stayed the same size for at least 1.5
/// seconds, and then it reruns the prompt filters.
///
/// <strong>Use this with caution:</strong>  if the prompt filters have not been
/// designed efficiently, then rerunning them after resizing the terminal could
/// cause responsiveness problems.  Also, if the terminal is resized again while
/// the prompt filters are being rerun, then the terminal display may become
/// garbled.
static int32 refilter_after_terminal_resize(lua_State* state)
{
    bool refilter = true;
    if (!lua_isnoneornil(state, 1))
        refilter = lua_toboolean(state, 1);

    set_refilter_after_resize(refilter);
    return 0;
}

//------------------------------------------------------------------------------
/// -name:  clink.parseline
/// -ver:   1.3.37
/// -arg:   line:string
/// -ret:   table
/// This parses the <span class="arg">line</span> string into a table of
/// commands, with one <a href="#line_state">line_state</a> for each command
/// parsed from the line string.
///
/// The returned table of tables has the following scheme:
/// -show:  local commands = clink.parseline("echo hello & echo world")
/// -show:  -- commands[1].line_state corresponds to "echo hello".
/// -show:  -- commands[2].line_state corresponds to "echo world".
static int32 parse_line(lua_State* state)
{
    const char* line = checkstring(state, 1);
    if (!line)
        return 0;

    // A word collector is lightweight, and there is currently no need to
    // support tokenisers for anything other than CMD.  So just create a
    // temporary one here.
    cmd_command_tokeniser command_tokeniser;
    cmd_word_tokeniser word_tokeniser;
    word_collector collector(&command_tokeniser, &word_tokeniser);

    // Collect words from the whole line.
    words tmp_words;
    commands tmp_commands;
    uint32 len = uint32(strlen(line));
    const collect_words_mode tmp_mode = collect_words_mode::whole_command;
    collector.collect_words(line, len, 0, tmp_words, tmp_mode, &tmp_commands);

    // Group words into one line_state per command.
    command_line_states command_line_states;
    command_line_states.set(line, len, 0, tmp_words, tmp_mode, tmp_commands);

    // Make a deep copy in an object allocated in the Lua heap.  Garbage
    // collection will free it.
    line_states_lua::make_new(state, command_line_states.get_linestates(line, len));
    return 1;
}

//------------------------------------------------------------------------------
/// -name:  clink.recognizecommand
/// -ver:   1.3.38
/// -arg:   [line:string]
/// -arg:   word:string
/// -arg:   [quoted:boolean]
/// -ret:   word_class:string, ready:boolean, file:string
/// This reports the input line coloring word classification to use for a
/// command word.  The return value can be passed into
/// <a href="#word_classifications:classifyword">word_classifications:classifyword()</a>
/// as its <span class="arg">word_class</span> argument.
///
/// This is intended for advanced input line coloring purposes.  For example if
/// a script uses <a href="#clink.onfilterinput">clink.onfilterinput()</a> to
/// modify the input text, then it can use this function inside a custom
/// <a href="#classifier_override_line">classifier</a> to look up the color
/// appropriate for the modified input text.
///
/// The <span class="arg">line</span> is optional and may be an empty string or
/// omitted.  When present, it is parsed to check if it would be processed as a
/// <a href="#directory-shortcuts">directory shortcut</a>.
///
/// The <span class="arg">word</span> is a string indicating the word to be
/// analyzed.
///
/// The <span class="arg">quoted</span> is optional.  When true, it indicates
/// the word is quoted and any <code>^</code> characters are taken as-is,
/// rather than treating them as the usual CMD escape character.
///
/// The possible return values for <span class="arg">word_class</span> are:
///
/// <table>
/// <tr><th>Code</th><th>Classification</th><th>Clink Color Setting</th></tr>
/// <tr><td><code>"x"</code></td><td>Executable; used for the first word when it is not a command or doskey alias, but is an executable name that exists.</td><td><code><a href="#color_executable">color.executable</a></code></td></tr>
/// <tr><td><code>"u"</code></td><td>Unrecognized; used for the first word when it is not a command, doskey alias, or recognized executable name.</td><td><code><a href="#color_unrecognized">color.unrecognized</a></code></td></tr>
/// <tr><td><code>"o"</code></td><td>Other; used for file names and words that don't fit any of the other classifications.</td><td><code><a href="#color_input">color.input</a></code></td></tr>
/// </table>
///
/// The possible return values for <span class="arg">ready</span> are:
///
/// <ul>
/// <li>True if the analysis has completed.</li>
/// <li>False if the analysis has not yet completed (and the returned word class
/// may be a temporary placeholder).</li>
/// </ul>
///
/// The return value for <span class="arg">file</span> is the fully qualified
/// path to the found executable file, if any, or nil.
///
/// <strong>Note:</strong>  This always returns immediately, and it uses a
/// background thread to analyze the <span class="arg">word</span> asynchronously.
/// When the background thread finishes analyzing the word, Clink automatically
/// redisplays the input line, giving classifiers a chance to call this function
/// again and get the final <span class="arg">word_class</span> result.
static int32 api_recognize_command(lua_State* state)
{
    int32 iword = lua_isstring(state, 2) ? 2 : 1;
    int32 iline = iword - 1;
    const char* line = (iline < 1 || lua_isnil(state, iline)) ? "" : checkstring(state, iline);
    const char* word = checkstring(state, iword);
    const bool quoted = lua_toboolean(state, iword + 1);
    if (iline > 0 && (!line || !*line))
        return 0;
    if (!word || !*word)
        return 0;

    bool ready;
    str<> file;
    const recognition recognized = recognize_command(line, word, quoted, ready, &file);

    char cl = 'o';
    if (int32(recognized) < 0)
        cl = 'u';
    else if (int32(recognized) > 0)
        cl = 'x';
    lua_pushlstring(state, &cl, 1);
    lua_pushboolean(state, ready);
    if (file.empty())
        lua_pushnil(state);
    else
        lua_pushlstring(state, file.c_str(), file.length());
    return 3;
}

//------------------------------------------------------------------------------
static int32 generate_from_history(lua_State* state)
{
    LUA_ONLYONMAIN(state, "clink._internal._generate_from_history");

    history_list* list = history_list::get();
    if (!list)
        return 0;

    cmd_command_tokeniser command_tokeniser;
    cmd_word_tokeniser word_tokeniser;
    word_collector collector(&command_tokeniser, &word_tokeniser);
    collector.init_alias_cache();

    save_stack_top ss(state);

    lua_state::push_named_function(state, "clink._internal._generate_from_historyline");

    for (auto& e : *list)
    {
        const char* buffer = list->get_line(*e, history_text::general);
        uint32 len = uint32(strlen(buffer));

        // Collect one line_state for each command in the line.
        words words;
        commands commands;
        command_line_states command_line_states;
        const collect_words_mode mode = collect_words_mode::whole_command;
        collector.collect_words(buffer, len, len/*cursor*/, words, mode, &commands);
        command_line_states.set(buffer, len, 0, words, mode, commands);

        for (const line_state& line : command_line_states.get_linestates(buffer, len))
        {
            // clink._internal._generate_from_historyline
            lua_pushvalue(state, -1);

            // line_state
            line_state_lua line_lua(line);
            line_lua.push(state);

            if (lua_state::pcall(state, 1, 0) != 0)
                break;
        }
    }

    return 0;
}

//------------------------------------------------------------------------------
#if defined(DEBUG) && defined(_MSC_VER)
#if defined(USE_MEMORY_TRACKING)
static int32 last_allocation_number(lua_State* state)
{
    lua_pushinteger(state, dbggetallocnumber());
    return 1;
}
#endif
#endif

//------------------------------------------------------------------------------
#if defined(DEBUG) && defined(_MSC_VER)
static int32 get_c_callstack(lua_State* state)
{
    str_moveable stk;
    int32 skip_frames = optnumber(state, 1, 0);
    bool new_lines = lua_isnoneornil(state, 2) ? true : lua_toboolean(state, 2);
    if (stk.reserve(16384))
        format_callstack(skip_frames, 99, stk.data(), stk.size(), new_lines);
    lua_pushlstring(state, stk.c_str(), stk.length());
    return 1;
}
#endif



//------------------------------------------------------------------------------
extern int32 set_current_dir(lua_State* state);
extern int32 get_aliases(lua_State* state);
extern int32 get_current_dir(lua_State* state);
extern int32 get_env(lua_State* state);
extern int32 get_env_names(lua_State* state);
extern int32 is_dir(lua_State* state);
extern int32 explode(lua_State* state);

//------------------------------------------------------------------------------
void clink_lua_initialise(lua_state& lua, bool lua_interpreter)
{
    struct method_def {
        bool        always;
        const char* name;
        int32       (*method)(lua_State*);
    };

    static const method_def methods[] = {
        // APIs in the "clink." namespace.
        { 1,    "lower",                  &to_lowercase },
        { 1,    "print",                  &clink_print },
        { 1,    "upper",                  &to_uppercase },
        { 1,    "popuplist",              &popup_list },
        { 1,    "getpopuplistcolors",     &get_popup_list_colors },
        { 0,    "getsession",             &get_session },
        { 1,    "getansihost",            &get_ansi_host },
        { 0,    "translateslashes",       &translate_slashes },
        { 0,    "reload",                 &reload },
        { 0,    "reclassifyline",         &reclassify_line },
        { 0,    "refilterprompt",         &refilter_prompt },
        { 0,    "refilterafterterminalresize", &refilter_after_terminal_resize },
        { 1,    "parseline",              &parse_line },
        { 0,    "recognizecommand",       &api_recognize_command },
        { 1,    "opensessionstream",      &open_session_stream },
        { 0,    "setborder",              &set_border },
        { 0,    "getborder",              &get_border },
        { 0,    "setcoloroverrides",      &set_color_overrides },
        { 0,    "getcoloroverrides",      &get_color_overrides },
        // Backward compatibility with the Clink 0.4.8 API.  Clink 1.0.0a1 had
        // moved these APIs away from "clink.", but backward compatibility
        // requires them here as well.
        { 1,    "chdir",                  &set_current_dir },
        { 1,    "execute",                &lua_execute },
        { 1,    "find_dirs",              &old_glob_dirs },
        { 1,    "find_files",             &old_glob_files },
        { 1,    "get_console_aliases",    &get_aliases },
        { 1,    "get_cwd",                &get_current_dir },
        { 1,    "get_env",                &get_env },
        { 1,    "get_env_var_names",      &get_env_names },
        { 0,    "get_host_process",       &get_host_process },
        { 0,    "get_rl_variable",        &get_rl_variable },
        { 1,    "get_screen_info",        &get_screen_info },
        { 0,    "get_setting_int",        &get_setting_int },
        { 0,    "get_setting_str",        &get_setting_str },
        { 1,    "is_dir",                 &is_dir },
        { 0,    "is_rl_variable_true",    &is_rl_variable_true },
        { 0,    "slash_translation",      &api_slash_translation },
        { 1,    "split",                  &explode },
        // UNDOCUMENTED; only in DEBUG builds.
#if defined(DEBUG) && defined(_MSC_VER)
#if defined(USE_MEMORY_TRACKING)
        { 0,    "last_allocation_number", &last_allocation_number },
#endif
        { 0,    "get_c_callstack",        &get_c_callstack },
#endif
    };

    static const method_def methods_internal[] = {
        // APIs in the "clink._internal." namespace.
        { 0,    "_generate_from_history", &generate_from_history },
    };

    clear_deprecated_argmatchers();

    lua_State* state = lua.get_state();
    assert_stack_top ast(state);

    lua_createtable(state, 0, sizeof_array(methods));

    for (const auto& method : methods)
    {
        if (method.always || !lua_interpreter)
        {
            lua_pushstring(state, method.name);
            lua_pushcfunction(state, method.method);
            lua_rawset(state, -3);
        }
    }

    lua_pushliteral(state, "version_encoded");
    lua_pushinteger(state, CLINK_VERSION_ENCODED);
    lua_rawset(state, -3);

    lua_pushliteral(state, "version_major");
    lua_pushinteger(state, CLINK_VERSION_MAJOR);
    lua_rawset(state, -3);

    lua_pushliteral(state, "version_minor");
    lua_pushinteger(state, CLINK_VERSION_MINOR);
    lua_rawset(state, -3);

    lua_pushliteral(state, "version_patch");
    lua_pushinteger(state, CLINK_VERSION_PATCH);
    lua_rawset(state, -3);

    lua_pushliteral(state, "version_commit");
    lua_pushstring(state, AS_STR(CLINK_COMMIT));
    lua_rawset(state, -3);

    if (is_test_harness())
    {
        lua_pushliteral(state, "_is_test_harness");
        lua_pushboolean(state, true);
        lua_rawset(state, -3);
    }

#ifdef DEBUG
    lua_pushliteral(state, "DEBUG");
    lua_pushboolean(state, true);
    lua_rawset(state, -3);
#endif

    lua_setglobal(state, "clink");

    // Add the clink._internal namespace.

    lua_getglobal(state, "clink");
    lua_pushliteral(state, "_internal");

    lua_createtable(state, 0, sizeof_array(methods_internal));

    for (const auto& method : methods_internal)
    {
        if (method.always || !lua_interpreter)
        {
            lua_pushstring(state, method.name);
            lua_pushcfunction(state, method.method);
            lua_rawset(state, -3);
        }
    }

    lua_rawset(state, -3);
    lua_pop(state, 1);
}
