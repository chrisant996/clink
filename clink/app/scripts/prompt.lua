-- Copyright (c) 2016 Martin Ridgers
-- License: http://opensource.org/licenses/MIT

local internal = import_internal -- luacheck: no global

--------------------------------------------------------------------------------
clink = clink or {}
local prompt_filters = {}
local prompt_filters_unsorted = false

if settings.get("lua.debug") or clink.DEBUG then
    -- Make it possible to inspect these locals in the debugger.
    clink.debug = clink.debug or {}
    clink.debug._prompt_filters = prompt_filters
end



--------------------------------------------------------------------------------
-- luacheck: push
-- luacheck: no max line length
local prompt_filter_current = nil       -- Current running prompt filter.
local prompt_filter_coroutines = {}     -- Up to one coroutine per prompt filter, with cached return value.
local active_clinkprompt = ""           -- Currently active .clinkprompt module, or "" if none.
local clinkprompt_exports = nil         -- Export table from active .clinkprompt module (may be nil).
local clinkprompt_module = ""           -- Lowercase copy of active_clinkprompt, for module comparisons.
local clinkprompt_dependson = {}        -- Index of clinkprompt module(s) the current module depends on (e.g. "flexprompt").
local has_old_borders = nil             -- Has remembered borders.
local old_border = {}                   -- Remembered borders, restored when a clinkprompt is deactivated.
local old_background_color = {}         -- Remembered background color overrides, restored when a clinkprompt is deactivated.
-- luacheck: pop

--------------------------------------------------------------------------------
local bold = "\x1b[1m"                  -- Bold (bright).
local header = "\x1b[36m"               -- Cyan.
local norm = "\x1b[m"                   -- Normal.

--------------------------------------------------------------------------------
--- -name:  clink.getclinkprompt
--- -ver:   1.7.0
--- -ret:   string, string, string, table
--- Returns four values related to the current clinkprompt module, if any:
---
--- <ul>
--- <li>A string containing the lowercase name (e.g. <code>"myprompt"</code>).
--- <li>A string containing the full path name of the current clinkprompt
--- module (e.g. <code>"C:\MyScripts\themes\MyPrompt.clinkprompt"</code>).
--- <li>Lowercase full path name of the current clinkprompt module.
--- <li>A table of other clinkprompt modules that the current module depends
--- on.  The keys are the lowercase names (not full paths) of modules, and
--- the values are all <code>true</code>.
--- </ul>
---
--- If no clinkprompt module is currently active, then the return values are
--- three empty strings and an empty table.
function clink.getclinkprompt()
    local dependson = {}
    for k,v in pairs(clinkprompt_dependson) do
        dependson[k] = v
    end
    return path.getbasename(clinkprompt_module), active_clinkprompt, clinkprompt_module, dependson
end

--------------------------------------------------------------------------------
local function set_current_prompt_filter(filter)
    prompt_filter_current = filter
    internal._set_coroutine_context(filter)
end



--------------------------------------------------------------------------------
local elapsed_this_pass = 0
local force_diag_prompts
local function log_cost(tick, filter, func_name)
    local elapsed = (os.clock() - tick) * 1000
    local tname = "cost"..func_name
    local cost = filter[tname]
    if not cost then
        cost = { last=0, total=0, num=0, peak=0 }
        filter[tname] = cost
    end

    cost.last = elapsed
    cost.total = cost.total + elapsed
    cost.num = cost.num + 1
    if cost.peak < elapsed then
        cost.peak = elapsed
    end

    elapsed_this_pass = elapsed_this_pass + elapsed
end

--------------------------------------------------------------------------------
local function ipairs_active(list)
    local i = 0
    return function()
        i = i + 1
        local value = list[i]
        while value and
                value._clinkprompt_module and
                value._clinkprompt_module ~= clinkprompt_module and
                not clinkprompt_dependson[value._clinkprompt_module] do
            i = i + 1
            value = list[i]
        end
        if value then
            return i, value
        end
    end
end

--------------------------------------------------------------------------------
local function has_ftsc(s, code)
    local pattern = "^\x1b]"..code
    for _, c in ipairs(console.explodeansi(s)) do
        if c:find(pattern) then
            return true
        end
    end
end

--------------------------------------------------------------------------------
local function _do_filter_prompt(type, prompt, rprompt, line, cursor, final)
    -- Sort by priority if required.
    if prompt_filters_unsorted then
        local lambda = function(a, b) return a._priority < b._priority end
        table.sort(prompt_filters, lambda)

        prompt_filters_unsorted = false
    end

    local transient = (type == "transient")
    local filter_func_name = type.."filter"
    local right_filter_func_name = type.."rightfilter"

    local pre = os.getenv("CLINK_PROMPT_PREFIX") or ""
    local suf = os.getenv("CLINK_PROMPT_SUFFIX") or ""
    local rpre = os.getenv("CLINK_RPROMPT_PREFIX") or ""
    local rsuf = os.getenv("CLINK_RPROMPT_SUFFIX") or ""

    -- Protected call to prompt filters.
    local impl = function(prompt, rprompt) -- luacheck: ignore 432
        local filtered, onwards
        elapsed_this_pass = 0

        for _, filter in ipairs_active(prompt_filters) do
            set_current_prompt_filter(filter)

            -- Always call :filter() to help people to write backward compatible
            -- prompt filters.  Otherwise it's too easy to write Lua code that
            -- works on "new" Clink versions but throws a Lua exception on Clink
            -- versions that don't support RPROMPT.
            local func
            func = filter[filter_func_name]
            if func or #type == 0 then
                local tick = os.clock()
                filtered, onwards = func(filter, prompt)
                log_cost(tick, filter, filter_func_name)
                if filtered ~= nil then
                    prompt = filtered
                elseif transient and onwards == false then
                    -- Transient filter can disable transient prompt by
                    -- returning nil, false.
                    return nil, nil
                end
            end

            if onwards ~= false then
                func = filter[right_filter_func_name]
                if func then
                    local tick = os.clock()
                    filtered, onwards = func(filter, rprompt)
                    log_cost(tick, filter, right_filter_func_name)
                    if filtered ~= nil then
                        rprompt = filtered
                    elseif transient and onwards == false then
                        -- Transient filter can disable transient prompt by
                        -- returning nil, false.
                        return nil, nil
                    end
                end
            end

            func = filter.surround
            if func then
                local a,b,c,d = func(filter)
                -- Earlier prompt filters take precedence
                if a then pre = pre .. a end
                if b then suf = b .. suf end
                if c then rpre = rpre .. c end
                if d then rsuf = d .. rsuf end
            end

            if onwards == false then
                break
            end
        end

        return prompt, rprompt
    end

    -- Backward compatibility shim.
    local old_rl_state = rl_state
    if line and final then
        rl_state = { line_buffer = line, point = cursor }
    else
        rl_state = nil
    end

    set_current_prompt_filter(nil)
    local ok, ret, rret = xpcall(impl, _error_handler_ret, prompt, rprompt)
    set_current_prompt_filter(nil)

    if elapsed_this_pass > 250 then
        force_diag_prompts = true
    end

    rl_state = old_rl_state

    if not ok then
        print("")
        print("prompt filter failed:")
        print(ret)

        ret = "\nERROR IN LUA PROMPT FILTER\n" .. os.getcwd() .. ">"
        rret = nil
    end

    if settings.get("debug.log_prompt") then
        local plog = prompt or ""
        local rplog = rprompt or ""
        local pnul = plog:find("\0") and ", CONTAINS <NUL> BYTE" or ""
        local rpnul = rplog:find("\0") and ", CONTAINS <NUL> BYTE" or ""
        plog = plog:gsub("\0", "<NUL>")
        rplog = rplog:gsub("\0", "<NUL>")
        log.info(string.format("PROMPT \"%s\", %d%s", plog, #plog, pnul))
        if #rplog > 0 then
            log.info(string.format("RPROMPT \"%s\", %d%s", rplog, #rplog, rpnul))
        end
    end

    -- Shell integration codes.
    -- https://learn.microsoft.com/en-us/windows/terminal/tutorials/shell-integration
    -- https://gitlab.freedesktop.org/Per_Bothner/specifications/blob/master/proposals/semantic-prompts.md
    if ret then
        if not has_ftsc(ret, "9;9") then
            pre = internal._make_ftsc("9;9") .. pre     -- Current Working Directory
        end
        local has_ftsc_A = has_ftsc(ret, "133;A")
        local has_ftsc_B = has_ftsc(ret, "133;B")
        if not has_ftsc_A then
            pre = internal._make_ftsc("133;A") .. pre   -- Beginning of Prompt
        end
        if not has_ftsc_B then
            suf = suf .. internal._make_ftsc("133;B")   -- End of Prompt
        end
        --[[
        if has_ftsc_A or has_ftsc_B then
            -- FUTURE:  Maybe disable all shell integration until the next prompt,
            -- including the 133;C and 133;D codes.
        end
        --]]
    end

    if ret then
        local leading, trailing = ret:match("^(.*\n)([^\n]+)$")
        local pieces = {
            (leading or ""),
            internal._expand_prompt_codes(pre),
            (trailing or ret),
            internal._expand_prompt_codes(suf),
        }
        ret = table.concat(pieces)
    end
    if rret and rret ~= "" then
        rret = internal._expand_prompt_codes(rpre, true) .. rret .. internal._expand_prompt_codes(rsuf, true)
    end

    return ret, rret, ok
end

--------------------------------------------------------------------------------
function clink._internal._filter_prompt(prompt, rprompt, line, cursor)
    return _do_filter_prompt("", prompt, rprompt, line, cursor)
end

--------------------------------------------------------------------------------
function clink._internal._filter_transient_prompt(prompt, rprompt, line, cursor, final)
    return _do_filter_prompt("transient", prompt, rprompt, line, cursor, final)
end

--------------------------------------------------------------------------------
function clink._internal._diag_refilter()
    local refilter,redisplay = internal.get_refilter_redisplay_count()
    if refilter > 0 or redisplay > 0 then
        clink.print("\x1b[1mprompt refilter:\x1b[m")
        print("  refilter", refilter)
        print("  redisplay", redisplay)
    end
end

--------------------------------------------------------------------------------
--- -name:  clink.promptfilter
--- -ver:   1.0.0
--- -arg:   [priority:integer]
--- -ret:   table
--- Creates and returns a new promptfilter object that is applied in increasing
--- <span class="arg">priority</span> order (low values to high values).  Define
--- on the object a <code>:filter()</code> function that takes a string argument
--- which contains the filtered prompt so far.  The function can return nil to
--- have no effect, or can return a new prompt string.  It can optionally stop
--- further prompt filtering by also returning false.  See
--- <a href="#customisingtheprompt">Customizing the Prompt</a> for more
--- information.
--- -show:  local foo_prompt = clink.promptfilter(80)
--- -show:  function foo_prompt:filter(prompt)
--- -show:  &nbsp;   -- Insert the date at the beginning of the prompt.
--- -show:  &nbsp;   return os.date("%a %H:%M").." "..prompt
--- -show:  end
function clink.promptfilter(priority)
    if priority == nil then priority = 999 end

    local ret = { _priority = priority }
    local module = internal._get_clinkprompt_wrapping_module and internal._get_clinkprompt_wrapping_module()
    if module then
        ret._clinkprompt_module = module
        ret._clinkprompt_basename = path.getbasename(module)
    end
    table.insert(prompt_filters, ret)

    prompt_filters_unsorted = true
    return ret
end

--------------------------------------------------------------------------------
--- -name:  clink.prompt.register_filter
--- -deprecated: clink.promptfilter
--- -arg:   filter_func:function
--- -arg:   [priority:integer]
--- -ret:   table
--- Registers a prompt filter function.  The capabilities are the same as before
--- but the syntax is changed.
--- -show:  -- Deprecated form:
--- -show:  function foo_prompt()
--- -show:  &nbsp; clink.prompt.value = "FOO "..clink.prompt.value.." >>"
--- -show:  &nbsp; --return true  -- Returning true stops further filtering.
--- -show:  end
--- -show:  clink.prompt.register_filter(foo_prompt, 10)
--- -show:
--- -show:  -- Replace with new form:
--- -show:  local foo_prompt = clink.promptfilter(10)
--- -show:  function foo_prompt:filter(prompt)
--- -show:  &nbsp; return "FOO "..prompt.." >>" --,false  -- Adding ,false stops further filtering.
--- -show:  end
clink.prompt = clink.prompt or {}
function clink.prompt.register_filter(filter, priority)
    local o = clink.promptfilter(priority)
    function o:filter(the_prompt) -- luacheck: no self
        clink.prompt.value = the_prompt
        local stop = filter(the_prompt)
        return clink.prompt.value, not stop
    end
    o._deprecated_filter = filter -- So collect_filter_src can get the right source reference.
end

--------------------------------------------------------------------------------
local function pad_string(s, len)
    if #s < len then
        s = s..string.rep(" ", len - #s)
    end
    return s
end

--------------------------------------------------------------------------------
local function max_len(a, b)
    a = a or b or 0
    b = b or a or 0
    return a > b and a or b
end

--------------------------------------------------------------------------------
local filtered_out
local function collect_filter_src(t, type, filter)
    local tsub = {}
    t[type] = tsub

    local any_cost
    local longest = 24
    for _,prompt in ipairs (prompt_filters) do
        local func = prompt[type]
        if prompt._deprecated_filter and type == "filter" then
            func = prompt._deprecated_filter
        end
        if func then
            local info = debug.getinfo(func, 'S')
            if not internal._is_internal_script(info.short_src) then
                local cost = prompt["cost"..type]
                if not filter or (cost and cost.peak >= 1) then
                    local src = info.short_src..":"..info.linedefined
                    table.insert(tsub, { src=src, cost=cost })
                    if longest < #src then
                        longest = #src
                    end
                    if not any_cost and cost then
                        any_cost = true
                    end
                else
                    filtered_out = filtered_out + 1
                end
            end
        end
    end
    tsub.any_cost = any_cost
    t.longest = max_len(t.longest, longest)
    return tsub[1] and true or nil
end

--------------------------------------------------------------------------------
local function print_filter_src(t, type)
    local tsub = t[type]

    if tsub[1] then
        local longest = t.longest
        if tsub.any_cost then
            clink.print(string.format("  %s           %slast    avg     peak%s",
                    pad_string(type..":", longest), header, norm))
        else
            clink.print("  "..type..":")
        end
        for _,entry in ipairs (tsub) do
            if entry.cost then
                clink.print(string.format("        %s  %4u ms %4u ms %4u ms",
                        pad_string(entry.src, longest),
                        entry.cost.last, entry.cost.total / entry.cost.num, entry.cost.peak))
            else
                clink.print(string.format("        %s", entry.src))
            end
        end
    end
end

--------------------------------------------------------------------------------
function clink._internal._diag_customprompt()
    local which
    local file = os.getenv("CLINK_CUSTOMPROMPT")
    if file and file ~= "" then
        which = "From %CLINK_CUSTOMPROMPT% environment variable"
    else
        file = settings.get("clink.customprompt")
        if file and file ~= "" then
            which = "From clink.customprompt setting"
        end
    end
    if which and file and file ~= "" then
        file = file:gsub('"', ''):gsub('%s+$', '')
        clink.print(bold.."customprompt:"..norm)
        clink.print("  "..file)
        clink.print("  "..which)
    end
end

--------------------------------------------------------------------------------
function clink._internal._diag_prompts(arg)
    if arg == 0 then
        return
    end

    arg = (arg and arg >= 1)
    if not arg and not settings.get("lua.debug") and not force_diag_prompts then
        return
    end

    local filter = not arg

    clink.print(bold.."prompt filters:"..norm)

    local t = {}
    local any = false
    filtered_out = 0
    any = collect_filter_src(t, "filter", filter) or any
    any = collect_filter_src(t, "rightfilter", filter) or any
    any = collect_filter_src(t, "transientfilter", filter) or any
    any = collect_filter_src(t, "transientrightfilter", filter) or any

    if any then
        print_filter_src(t, "filter")
        print_filter_src(t, "rightfilter")
        print_filter_src(t, "transientfilter")
        print_filter_src(t, "transientrightfilter")
    end
    if filtered_out > 0 then
        clink.print("  (filtered "..filtered_out.." with zero costs)")
    elseif not any then
        clink.print("  no prompt filters registered")
    end
end



--------------------------------------------------------------------------------
function clink._internal._activate_clinkprompt_module(module)
    local new_clinkprompt = module or ""
    new_clinkprompt = new_clinkprompt:gsub('"', ''):gsub('%s+$', '')
    if active_clinkprompt == new_clinkprompt then
        return clinkprompt_exports
    end

    local ret
    local old_clinkprompt_exports = clinkprompt_exports

    active_clinkprompt = new_clinkprompt
    clinkprompt_exports = nil
    clinkprompt_module = clink.lower(new_clinkprompt)
    clinkprompt_dependson = {}

    -- Load the new clinkprompt module.
    if new_clinkprompt ~= "" then
        local file = clink.getprompts(new_clinkprompt)
        if not file then
            return "Unable to find custom prompt '"..new_clinkprompt.."'."
        end

        local ok, err = pcall(function() ret = require(file) end)
        if not ok or type(ret) == "string" then
            local msg = err or (type(ret) == "string" and ret) or nil
            msg = msg and msg.."\n" or ""
            msg = msg.."Error while activating custom prompt '"..new_clinkprompt.."'."
            return msg
        end
    end

    -- Run ondeactivate export from the old module.
    if old_clinkprompt_exports then
        if type(old_clinkprompt_exports.ondeactivate) == "function" then
            old_clinkprompt_exports.ondeactivate()
        end
    end

    -- Restore the old borders and background color override.
    if has_old_borders then
        for _, transient in ipairs({false, true}) do
            clink.setborder(transient, old_border[transient])
            clink.setoverridebackgroundcolor(transient, old_background_color[transient])
        end
        has_old_borders = nil
    end

    -- Init new borders and background color override.
    if new_clinkprompt ~= "" then
        -- Remember the old borders and background color override, and clear
        -- the active border and background color override.
        for _, transient in ipairs({false, true}) do
            -- Remember the old border and background color override.
            old_border[transient] = clink.getborder(transient)
            old_background_color[transient] = clink.getoverridebackgroundcolor(transient)
            -- Clear border and background color override; each clinkprompt
            -- module starts fresh.
            clink.setborder(transient)
            clink.setoverridebackgroundcolor(transient)
        end
        has_old_borders = true
    end

    -- Handle dependencies and run onactivate export from the new module.
    if type(ret) == "table" then
        clinkprompt_exports = ret
        if type(ret.dependson) == "string" then
            for _,n in ipairs(string.explode(ret.dependson, ";", '"')) do
                clinkprompt_dependson[clink.lower(path.getbasename(n))] = true
            end
        end
        if type(ret.onactivate) == "function" then
            ret.onactivate()
        end
        return ret
    end
end

--------------------------------------------------------------------------------
local function clear_prompt_coroutines()
    prompt_filter_coroutines = {}
end
clink.onbeginedit(clear_prompt_coroutines)

--------------------------------------------------------------------------------
-- Refilter at most once per resume; so if N prompt coroutines finish in the
-- same pass the prompt doesn't refilter separately N times.
local function refilterprompt_after_coroutines()
    local refilter = false
    for _,entry in pairs(prompt_filter_coroutines) do
        if entry.refilter then
            refilter = true
            entry.refilter = false
        end
    end
    if refilter then
        clink.refilterprompt()
    end
end

--------------------------------------------------------------------------------
--- -name:  clink.promptcoroutine
--- -ver:   1.2.10
--- -arg:   func:function
--- -arg:   [cookie:string]
--- -ret:   [return value from func]
--- Creates a coroutine to run the <span class="arg">func</span> function in the
--- background.  Clink will automatically resume the coroutine repeatedly while
--- input line editing is idle.  When the <span class="arg">func</span> function
--- completes, Clink will automatically refresh the prompt by triggering prompt
--- filtering again.
---
--- A coroutine is only created the first time each prompt filter calls this API
--- during a given input line session.  Subsequent calls reuse the
--- already-created coroutine.  (E.g. pressing <kbd>Enter</kbd> ends an input
--- line session.)
---
--- <fieldset><legend>Compatibility Note:</legend>
--- Starting in v1.7.0, the optional <span class="arg">cookie</span> argument
--- can be included to allow a prompt filter to have multiple different
--- coroutines during a given input line session.  Subsequent calls for a given
--- <span class="arg">cookie</span> value reuse the already-created coroutine
--- associated with that cookie value.  This greatly simplifies the use of
--- <a href="#asyncpromptfiltering">Asynchronous Prompt Filtering</a>.  When
--- <span class="arg">cookie</span> is omitted, then <code>"default"</code> is
--- assumed as the cookie value.
--- </fieldset>
---
--- The API returns nil until the <span class="arg">func</span> function has
--- finished.  After that, the API returns whatever the
--- <span class="arg">func</span> function returned.  The API returns one value;
--- if multiple return values are needed, return them in a table.
---
--- If the <code><a href="#prompt_async">prompt.async</a></code> setting is
--- disabled, then the coroutine runs to completion immediately before
--- returning.  Otherwise, the coroutine runs during idle while editing the
--- input line.  The <span class="arg">func</span> function receives one
--- argument: true if it's running in the background, or false if it's running
--- immediately.
---
--- See <a href="#asyncpromptfiltering">Asynchronous Prompt Filtering</a> for
--- more information.
---
--- <strong>Note:</strong> each prompt filter can have at most one prompt
--- coroutine.
function clink.promptcoroutine(func, cookie)
    if not prompt_filter_current then
        error("clink.promptcoroutine can only be used in a prompt filter", 2)
    end

    local key = string.format("%s/%s", prompt_filter_current, (cookie or "default"))
    local entry = prompt_filter_coroutines[key]
    if entry == nil then
        local info = debug.getinfo(func, 'S')
        local src=info.short_src..":"..info.linedefined

        entry = { done=false, refilter=false, result=nil, src=src }
        prompt_filter_coroutines[key] = entry

        -- Wrap the supplied function to track completion and end result.
        coroutine.override_src(func)
        coroutine.override_isprompt()
        local c = coroutine.create(function (async)
            -- Call the supplied function.
            local o = func(async)
            -- Update the entry indicating completion.
            entry.done = true
            entry.refilter = true
            entry.result = o
        end)

        local async = settings.get("prompt.async") and not internal.istransientpromptfilter()

        if async then
            -- Add the coroutine.
            internal._after_coroutines(refilterprompt_after_coroutines)
        else
            -- Run the coroutine synchronously if async is disabled.
            local max_iter = 25
            for iteration = 1, max_iter + 1, 1 do
                -- Pass false to let it know it is not async.
                local ok, ret = coroutine.resume(c, false--[[async]])
                if ok then
                    if coroutine.status(c) == "dead" then
                        break
                    end
                else
                    if ret and type(ret) == "string" then
                        _error_handler(ret)
                        entry.error = ret
                    end
                    break
                end
                -- Cap iterations when running synchronously, in case it's
                -- poorly behaved.
                if iteration >= max_iter then
                    -- Ideally this could print an error message about the
                    -- abandoning a misbehaving coroutine, but it would mess up
                    -- the prompt and input line display.
                    break
                end
            end
            -- Update the entry indicating completion.
            entry.done = true
            clink.removecoroutine(c)
        end
    end

    -- Return the result, if any.
    return entry.result
end
