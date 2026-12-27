-- Copyright (c) 2026 Christopher Antos
-- License: http://opensource.org/licenses/MIT

--------------------------------------------------------------------------------
-- Finds which documented Clink APIs a Lua script uses, and which version of
-- Clink they require.  Run it with "clink lua clinkver.lua"; see usage() below.
--
-- The "update" mode reads the "-name:", "-ver:", "-deprecated:", and "-ret:"
-- doc comments in a Clink repo, and writes them to a data file.
--
-- The "scan" mode loads the data file, parses Lua scripts, and lists the APIs
-- they use.
--
-- Limitations:
--  - Runtime conditions are ignored (version checks, "if clink.foo then", etc).
--  - Simple aliases are recognized ("local c = clink"), but not clink["name"].
--  - A method call on an object whose type isn't known is matched only by the
--    method name, and is reported as "likely".  It isn't reported if the same
--    file defines a function field or method with that name.
--------------------------------------------------------------------------------

-- Deprecated APIs with no "-ver:" comment come from this version.
local DEPRECATED_VERSION = "0.4.9"

local DATA_FILE = "clinkver_data.lua"

-- Standard Lua 5.2 names in the tables that Clink extends.
local STANDARD_NAMES = {}
for namespace, names in pairs({
    io = "close flush input lines open output popen read stderr stdin stdout tmpfile type write",
    os = "clock date difftime execute exit getenv remove rename setlocale time tmpname",
    string = "byte char dump find format gmatch gsub len lower match rep reverse sub upper",
}) do
    for name in names:gmatch("%S+") do
        STANDARD_NAMES[namespace.."."..name] = true
    end
end

-- Return types that the "-ret:" comments don't identify.
local EXTRA_RETURNS = {
    ["clink.arg.new_parser"] = "_argmatcher",
}

-- Variables, parameters, and fields with these names are assumed to have the
-- corresponding type, unless the script assigns something else to them.
local CONVENTIONAL_TYPES = {
    line_state = "line_state",
    rl_buffer = "rl_buffer",
    match_builder = "builder",
    word_classifications = "word_classifications",
    classifications = "word_classifications",
}

-- Parameter types for callback functions that scripts define.
local CALLBACK_PARAMS = {
    generate = { "line_state", "builder" },
    getwordbreakinfo = { "line_state" },
    gethint = { "line_state" },
    suggest = { "line_state", "matches" },
}

--------------------------------------------------------------------------------
local function compare_versions(a, b)
    local a1, a2, a3 = a:match("^(%d+)%.(%d+)%.(%d+)$")
    local b1, b2, b3 = b:match("^(%d+)%.(%d+)%.(%d+)$")
    if a1 ~= b1 then
        return tonumber(a1) - tonumber(b1)
    elseif a2 ~= b2 then
        return tonumber(a2) - tonumber(b2)
    end
    return tonumber(a3) - tonumber(b3)
end

--------------------------------------------------------------------------------
local function sorted_keys(t)
    local keys = {}
    for k in pairs(t) do
        table.insert(keys, k)
    end
    table.sort(keys)
    return keys
end

--------------------------------------------------------------------------------
local function join_path(dir, name)
    if dir == "" or dir:find("[/\\]$") then
        return dir..name
    end
    return dir.."\\"..name
end

--------------------------------------------------------------------------------
-- Adds files under dir whose extension is in exts.  Directories whose names
-- begin with "." are skipped (.git, .history, .build, etc).
local function collect_files(dir, exts, out)
    local files = os.globfiles(join_path(dir, "*"))
    table.sort(files)
    for _, name in ipairs(files) do
        local ext = name:match("%.([^.\\/]+)$")
        if ext and exts[ext:lower()] then
            table.insert(out, join_path(dir, name))
        end
    end
    local dirs = os.globdirs(join_path(dir, "*"))
    table.sort(dirs)
    for _, name in ipairs(dirs) do
        name = name:gsub("[/\\]+$", "")
        if name:sub(1, 1) ~= "." then
            collect_files(join_path(dir, name), exts, out)
        end
    end
end

--------------------------------------------------------------------------------
-- UPDATE MODE.

--------------------------------------------------------------------------------
-- Adds the documented APIs from the text of one source file.
local function read_doc_tags(text, source, apis, errors)
    local prefix, entry

    local function fail(message)
        table.insert(errors, source..":"..entry.line..": "..entry.name..": "..message)
    end

    local function finish()
        if not entry then
            return
        end
        if entry.ver then
            if not entry.ver:find("^%d+%.%d+%.%d+$") then
                fail("malformed version '"..entry.ver.."'.")
                entry = nil
                return
            end
        elseif entry.deprecated then
            entry.ver = DEPRECATED_VERSION
        else
            fail("has neither -ver nor -deprecated.")
            entry = nil
            return
        end
        local existing = apis[entry.name]
        if existing and existing.ver ~= entry.ver then
            fail("has version "..entry.ver.." but another entry has version "..existing.ver..".")
        end
        apis[entry.name] = existing or entry
        entry = nil
    end

    local line_number = 0
    for line in (text.."\n"):gmatch("([^\n]*)\n") do
        line_number = line_number + 1
        line = line:gsub("%s+$", "")
        local p, tag, value = line:match("^%s*([-/][-/][-/])%s+%-([a-z]+):%s*(.*)$")
        if p ~= "---" and p ~= "///" then
            tag = nil
        end
        if tag == "name" then
            finish()
            prefix = p
            entry = { name=value, line=line_number }
        elseif entry then
            if line:match("^%s*(...)") ~= prefix then
                finish()
            elseif tag == "ver" then
                entry.ver = value
            elseif tag == "deprecated" then
                entry.deprecated = value
            elseif tag == "var" then
                entry.var = true
            elseif tag == "ret" then
                entry.ret = value:gsub("<[^>]*>", "")
            end
        end
    end
    finish()
end

--------------------------------------------------------------------------------
-- Converts "-ret:" text into the type of the first return value, when it's a
-- type that matters for recognizing method calls.
local function get_return_type(ret, classes)
    local first = ret and ret:match("^[^,]*") or ""
    first = first:gsub("^[%w_]+:", "")
    first = first:gsub("|nil$", "")
    if first == "self" or first == "string" or classes[first] then
        return first
    elseif classes["_"..first] then
        return "_"..first
    end
end

--------------------------------------------------------------------------------
local function build_data(sources)
    local apis, errors, classes = {}, {}, {}
    for _, source in ipairs(sources) do
        read_doc_tags(source.text, source.name, apis, errors)
    end
    for name in pairs(apis) do
        local class = name:match("^(.+):")
        if class then
            classes[class] = true
        end
    end
    for name, api in pairs(apis) do
        api.returns = EXTRA_RETURNS[name] or get_return_type(api.ret, classes)
    end
    return { apis=apis }, errors
end

--------------------------------------------------------------------------------
-- Gets the Clink version from the text of clink/app/src/version.h.
local function read_clink_version(text)
    local parts = {}
    for _, part in ipairs({ "MAJOR", "MINOR", "PATCH" }) do
        table.insert(parts, text:match("#define%s+CLINK_VERSION_"..part.."%s+(%d+)"))
    end
    return #parts == 3 and table.concat(parts, ".") or nil
end

--------------------------------------------------------------------------------
local function format_data(data)
    local out = {}
    table.insert(out, "-- Generated by \"clinkver.lua update\".  Do not edit.")
    table.insert(out, "-- luacheck: no max line length")
    table.insert(out, "return {")
    table.insert(out, string.format("    commit = %q,", data.commit or ""))
    table.insert(out, string.format("    version = %q,", data.version or ""))
    table.insert(out, string.format("    repo = %q,", data.repo or ""))
    table.insert(out, "    apis = {")
    for _, name in ipairs(sorted_keys(data.apis)) do
        local api = data.apis[name]
        local fields = { string.format("ver=%q", api.ver) }
        if api.var then
            table.insert(fields, "var=true")
        end
        if api.returns then
            table.insert(fields, string.format("returns=%q", api.returns))
        end
        if api.deprecated then
            table.insert(fields, string.format("deprecated=%q", api.deprecated))
        end
        table.insert(out, string.format("        [%q] = { %s },", name, table.concat(fields, ", ")))
    end
    table.insert(out, "    },")
    table.insert(out, "}")
    return table.concat(out, "\n").."\n"
end

--------------------------------------------------------------------------------
-- SCAN MODE:  Lexer.

local KEYWORDS = {}
for word in ("and break do else elseif end false for function goto if in local nil not or repeat return then true until while"):gmatch("%S+") do -- luacheck: no max line length
    KEYWORDS[word] = true
end

--------------------------------------------------------------------------------
-- Returns a list of tokens; each has type, text, and line fields.  The type is
-- "name", "string", "number", or "eof", or for keywords and operators it's the
-- same as the text.
local function tokenize(text)
    local tokens = {}
    local pos = 1
    local line = 1

    local function add(type, value)
        table.insert(tokens, { type=type, text=value, line=line })
    end

    local function count_lines(s)
        local _, n = s:gsub("\n", "")
        line = line + n
    end

    -- Returns the position after a long bracket that starts at pos.
    local function skip_long_bracket(start)
        local eq = text:match("^%[(=*)%[", start)
        if eq then
            local _, stop = text:find("]"..eq.."]", start, true)
            if not stop then
                error({ line=line, message="unfinished long string or comment" })
            end
            return stop + 1
        end
    end

    if text:sub(1, 3) == "\239\187\191" then
        pos = 4
    end
    if text:sub(pos, pos) == "#" then
        pos = text:find("\n", pos, true) or #text + 1
    end

    while true do
        local space = text:match("^%s+", pos)
        if space then
            count_lines(space)
            pos = pos + #space
        end
        if pos > #text then
            break
        end

        local c = text:sub(pos, pos)
        if text:find("^%-%-", pos) then
            local stop = skip_long_bracket(pos + 2)
            if stop then
                count_lines(text:sub(pos, stop - 1))
                pos = stop
            else
                pos = text:find("\n", pos, true) or #text + 1
            end
        elseif c:find("[%a_]") then
            local word = text:match("^[%w_]+", pos)
            add(KEYWORDS[word] and word or "name", word)
            pos = pos + #word
        elseif text:find("^%.?%d", pos) then
            local number = text:match("^0[xX][%x.]*[pP][+-]?%d+", pos) or
                    text:match("^0[xX][%x.]+", pos) or
                    text:match("^[%d.]+[eE][+-]?%d+", pos) or
                    text:match("^[%d.]+", pos)
            add("number", number)
            pos = pos + #number
        elseif c == '"' or c == "'" then
            local stop = pos + 1
            while true do
                stop = text:find("[\\\n"..c.."]", stop)
                local found = stop and text:sub(stop, stop)
                if not stop or found == "\n" then
                    error({ line=line, message="unfinished string" })
                elseif found == c then
                    break
                elseif text:find("^\\z", stop) then
                    stop = text:find("%S", stop + 2) or #text + 1
                elseif text:find("^\\\r\n", stop) then
                    stop = stop + 3
                else
                    stop = stop + 2
                end
            end
            add("string", text:sub(pos, stop))
            count_lines(text:sub(pos, stop))
            pos = stop + 1
        else
            local stop = skip_long_bracket(pos)
            if stop then
                add("string", text:sub(pos, stop - 1))
                count_lines(text:sub(pos, stop - 1))
                pos = stop
            else
                local op = text:match("^%.%.%.", pos) or
                        text:match("^%.%.", pos) or
                        text:match("^::", pos) or
                        text:match("^[=~<>]=", pos) or
                        text:match("^[-+*/%%^#<>=(){}%[%];:,.]", pos)
                if not op then
                    error({ line=line, message="unexpected symbol '"..c.."'" })
                end
                add(op, op)
                pos = pos + #op
            end
        end
    end

    add("eof", "<eof>")
    return tokens
end

--------------------------------------------------------------------------------
-- SCAN MODE:  Parser.
--
-- This walks the script once without building a syntax tree.  Expressions
-- evaluate to a "value" table that says what's known about the expression:
--
--      path        The global name it refers to, such as "clink" or "os.getcwd".
--      type        The type of object, such as "_argmatcher" or "string".
--      pending     An API reference that hasn't been recorded yet.  It's delayed
--                  because assigning to an API name isn't the same as using it.

local BINARY_OPERATORS = {}
for op in ("+ - * / % ^ .. < > <= >= == ~= and or"):gmatch("%S+") do
    BINARY_OPERATORS[op] = true
end

local UNARY_OPERATORS = { ["not"]=true, ["-"]=true, ["#"]=true }

local BLOCK_END = { ["eof"]=true, ["end"]=true, ["else"]=true, ["elseif"]=true, ["until"]=true }

--------------------------------------------------------------------------------
-- Adds lookup tables to the data that was loaded from the data file.
local function prepare_data(data)
    data.namespaces = {}
    data.classes = {}
    data.methods = {}
    for _, name in ipairs(sorted_keys(data.apis)) do
        local class, method = name:match("^(.+):(.+)$")
        if class then
            data.classes[class] = true
            data.methods[method] = data.methods[method] or {}
            table.insert(data.methods[method], name)
        else
            local namespace = name:match("^(.+)%.")
            while namespace do
                data.namespaces[namespace] = true
                namespace = namespace:match("^(.+)%.")
            end
            -- String functions can be called as methods on strings.
            method = name:match("^string%.(.+)$")
            if method then
                data.methods[method] = data.methods[method] or {}
                table.insert(data.methods[method], name)
            end
        end
    end
    return data
end

--------------------------------------------------------------------------------
-- Returns a list of uses; each has name, line, and ver fields, and may have
-- likely=true or unknown=true.  Also returns a set of the names of APIs that
-- the script defines, and a set of the names of methods that it defines.
local function scan_text(text, data)
    local apis = data.apis
    local tokens = tokenize(text)
    local index = 1
    local tok = tokens[1]

    local uses = {}
    local script_defs = {}
    local script_methods = {}
    local shadowed_globals = {}
    local scope

    local parse_expr, parse_block, parse_function_body

    ----------------------------------------------------------------------------
    -- Token helpers.

    local function fail(message)
        error({ line=tok.line, message=message.." near '"..tok.text.."'" })
    end

    local function advance()
        local t = tok
        index = index + 1
        tok = tokens[index] or tok
        return t
    end

    local function accept(type)
        if tok.type == type then
            return advance()
        end
    end

    local function expect(type)
        if tok.type ~= type then
            fail("'"..type.."' expected")
        end
        return advance()
    end

    ----------------------------------------------------------------------------
    -- Scopes.  Each name maps to a value table; {} means nothing is known.

    local function push_scope()
        scope = { parent=scope, names={} }
    end

    local function pop_scope()
        scope = scope.parent
    end

    local function declare(name, value)
        value = value or {}
        local type = value.type
        if not type and not value.path then
            type = CONVENTIONAL_TYPES[name]
        end
        scope.names[name] = { path=value.path, type=type }
    end

    local function find_scope(name)
        local s = scope
        while s and not s.names[name] do
            s = s.parent
        end
        return s
    end

    ----------------------------------------------------------------------------
    -- Recording what's used.

    local function add_use(name, line, likely)
        table.insert(uses, { name=name, line=line, ver=apis[name].ver, likely=likely })
    end

    local function resolve_path(path, line)
        local value = { path=path }
        if apis[path] then
            value.pending = { name=path, line=line }
        elseif not data.namespaces[path] then
            local namespace = path:match("^(.+)%.")
            value = {}
            if namespace and not STANDARD_NAMES[path] then
                value.pending = { name=path, line=line, unknown=true }
            end
        end
        return value
    end

    local function flush(value)
        local pending = value.pending
        if pending then
            value.pending = nil
            if pending.unknown then
                table.insert(uses, pending)
            else
                add_use(pending.name, pending.line)
            end
        end
        return value
    end

    local function get_name_value(name, line)
        local s = find_scope(name)
        local value = s and s.names[name] or shadowed_globals[name]
        if not value then
            if apis[name] or data.namespaces[name] then
                return resolve_path(name, line)
            end
            return { type=CONVENTIONAL_TYPES[name] }
        elseif value.path then
            return resolve_path(value.path, line)
        end
        return { type=value.type }
    end

    local function get_method_value(value, method, line)
        local type = value.type
        if type == "string" then
            local name = "string."..method
            if apis[name] then
                add_use(name, line)
                return { returns=apis[name].returns }
            end
            return {}
        elseif type then
            local name = type..":"..method
            if apis[name] then
                add_use(name, line)
                local returns = apis[name].returns
                return { returns=(returns == "self") and type or returns }
            end
            table.insert(uses, { name=name, line=line, unknown=true, method=method })
            return {}
        end

        local candidates = data.methods[method]
        if not candidates then
            return {}
        end
        local lowest = candidates[1]
        for _, name in ipairs(candidates) do
            if compare_versions(apis[name].ver, apis[lowest].ver) < 0 then
                lowest = name
            end
        end
        table.insert(uses, {
            name=table.concat(candidates, " or "),
            line=line,
            ver=apis[lowest].ver,
            deprecated=apis[lowest].deprecated,
            likely=true,
            method=method,
        })
        local returns = #candidates == 1 and apis[lowest].returns
        if returns == "self" then
            returns = lowest:match("^(.+):")
        end
        return { returns=returns or nil }
    end

    ----------------------------------------------------------------------------
    -- Expressions.

    local function parse_expr_list()
        local values = { parse_expr() }
        while accept(",") do
            table.insert(values, parse_expr())
        end
        return values
    end

    local function parse_table()
        expect("{")
        while tok.type ~= "}" do
            if tok.type == "name" and tokens[index + 1].type == "=" then
                local name = advance().text
                advance()
                if tok.type == "function" then
                    script_methods[name] = true
                end
                parse_expr(nil, name)
            elseif accept("[") then
                parse_expr()
                expect("]")
                expect("=")
                parse_expr()
            else
                parse_expr()
            end
            if not accept(",") and not accept(";") then
                break
            end
        end
        expect("}")
    end

    -- Returns the value for a call to value, and consumes the arguments.
    local function parse_args(value)
        if tok.type == "string" then
            advance()
        elseif tok.type == "{" then
            parse_table()
        else
            expect("(")
            if tok.type ~= ")" then
                parse_expr_list()
            end
            expect(")")
        end
        if value.returns then
            return { type=value.returns }
        elseif value.path and apis[value.path] then
            return { type=apis[value.path].returns }
        elseif value.type == "_argmatcher" then
            -- Calling an argmatcher adds arguments and returns the argmatcher.
            return { type=value.type }
        end
        return {}
    end

    -- The returned value may still have a pending use.
    local function parse_suffixed()
        local value
        if tok.type == "name" then
            local name = advance()
            value = get_name_value(name.text, name.line)
            value.target = name.text
        else
            expect("(")
            local inner = parse_expr()
            expect(")")
            value = { path=inner.path, type=inner.type }
        end

        while true do
            local type = tok.type
            if type == "." then
                advance()
                flush(value)
                local name = expect("name")
                if value.path and data.namespaces[value.path] then
                    value = resolve_path(value.path.."."..name.text, name.line)
                else
                    value = { type=CONVENTIONAL_TYPES[name.text] }
                end
                value.field = name.text
            elseif type == "[" then
                advance()
                flush(value)
                parse_expr()
                expect("]")
                value = {}
            elseif type == ":" then
                advance()
                flush(value)
                local name = expect("name")
                value = get_method_value(value, name.text, name.line)
                if tok.type ~= "(" and tok.type ~= "string" and tok.type ~= "{" then
                    fail("function arguments expected")
                end
                value = parse_args(value)
                value.is_call = true
            elseif type == "(" or type == "string" or type == "{" then
                flush(value)
                value = parse_args(value)
                value.is_call = true
            else
                return value
            end
        end
    end

    local function parse_simple(callback)
        local type = tok.type
        if type == "string" then
            advance()
            return { type="string" }
        elseif type == "number" or type == "nil" or type == "true" or type == "false" or type == "..." then
            advance()
            return {}
        elseif type == "{" then
            parse_table()
            return {}
        elseif type == "function" then
            advance()
            parse_function_body(callback)
            return {}
        elseif UNARY_OPERATORS[type] then
            advance()
            parse_simple()
            return {}
        end
        return flush(parse_suffixed())
    end

    -- Precedence matters only for "and" and "or", since the results of the other
    -- operators are never interesting.
    parse_expr = function(level, callback)
        level = level or "or"
        if level == "or" then
            local value = parse_expr("and", callback)
            while accept("or") do
                local right = parse_expr("and")
                local path = value.path
                if path and apis[path] then
                    -- It might not be the API, so don't treat it as an alias.
                    path = nil
                end
                value = { path=path, type=value.type or (not path and right.type or nil) }
            end
            return value
        elseif level == "and" then
            local value = parse_expr("other", callback)
            while accept("and") do
                value = parse_expr("other")
            end
            return value
        end

        local value = parse_simple(callback)
        while BINARY_OPERATORS[tok.type] and tok.type ~= "and" and tok.type ~= "or" do
            advance()
            parse_simple()
            value = {}
        end
        return value
    end

    parse_function_body = function(callback, is_method)
        local types = CALLBACK_PARAMS[callback] or {}
        push_scope()
        if is_method then
            declare("self")
        end
        expect("(")
        local position = 0
        while tok.type ~= ")" do
            if not accept("...") then
                local name = expect("name").text
                position = position + 1
                -- A callback declared as "x.generate = function(self, ...)" has
                -- an explicit self parameter.
                if position == 1 and name == "self" then
                    position = 0
                end
                declare(name, { type=types[position] })
            end
            if not accept(",") then
                break
            end
        end
        expect(")")
        parse_block()
        expect("end")
        pop_scope()
    end

    ----------------------------------------------------------------------------
    -- Statements.

    -- Handles defining or assigning something to value.
    local function assign(target, value)
        local pending = target.pending
        if target.field then
            if pending then
                if not pending.unknown and apis[pending.name].var then
                    flush(target)
                else
                    script_defs[pending.name] = true
                end
            end
        elseif target.target then
            local name = target.target
            local s = find_scope(name)
            local new_value = { path=value.path, type=value.type }
            if s then
                if not new_value.path and not new_value.type then
                    new_value.type = CONVENTIONAL_TYPES[name]
                end
                s.names[name] = new_value
            elseif not data.namespaces[name] then
                shadowed_globals[name] = new_value
            end
        end
    end

    local function parse_assignment(first)
        local targets = { first }
        while accept(",") do
            table.insert(targets, parse_suffixed())
        end
        expect("=")
        local field = #targets == 1 and first.field
        if field and tok.type == "function" then
            script_methods[field] = true
        end
        local values = { parse_expr(nil, field) }
        while accept(",") do
            table.insert(values, parse_expr())
        end
        for i, target in ipairs(targets) do
            if target.is_call then
                fail("cannot assign to a function call")
            end
            assign(target, values[i] or {})
        end
    end

    local function parse_function_statement()
        local name = expect("name")
        local target = get_name_value(name.text, name.line)
        target.target = name.text
        while accept(".") do
            local field = expect("name")
            if target.path and data.namespaces[target.path] then
                target = resolve_path(target.path.."."..field.text, field.line)
            else
                target = {}
            end
            target.field = field.text
        end
        local is_method = accept(":")
        if is_method then
            target = { field=expect("name").text }
        end
        if target.field then
            script_methods[target.field] = true
        end
        assign(target, {})
        parse_function_body(target.field, is_method)
    end

    local function parse_local()
        if accept("function") then
            declare(expect("name").text)
            parse_function_body()
            return
        end
        local names = {}
        repeat
            table.insert(names, expect("name").text)
        until not accept(",")
        local values = accept("=") and parse_expr_list() or {}
        for i, name in ipairs(names) do
            declare(name, values[i])
        end
    end

    local function parse_scoped_block()
        push_scope()
        parse_block()
        pop_scope()
    end

    local function parse_if()
        repeat
            parse_expr()
            expect("then")
            parse_scoped_block()
        until not accept("elseif")
        if accept("else") then
            parse_scoped_block()
        end
        expect("end")
    end

    local function parse_for()
        local names = { expect("name").text }
        if accept("=") then
            parse_expr_list()
        else
            while accept(",") do
                table.insert(names, expect("name").text)
            end
            expect("in")
            parse_expr_list()
        end
        expect("do")
        push_scope()
        for _, name in ipairs(names) do
            declare(name)
        end
        parse_block()
        pop_scope()
        expect("end")
    end

    local function parse_statement()
        if accept(";") or accept("break") then
            return
        elseif accept("if") then
            parse_if()
        elseif accept("while") then
            parse_expr()
            expect("do")
            parse_scoped_block()
            expect("end")
        elseif accept("do") then
            parse_scoped_block()
            expect("end")
        elseif accept("for") then
            parse_for()
        elseif accept("repeat") then
            -- The condition can see the block's local variables.
            push_scope()
            parse_block()
            expect("until")
            parse_expr()
            pop_scope()
        elseif accept("function") then
            parse_function_statement()
        elseif accept("local") then
            parse_local()
        elseif accept("goto") then
            expect("name")
        elseif accept("::") then
            expect("name")
            expect("::")
        else
            local value = parse_suffixed()
            if tok.type == "=" or tok.type == "," then
                parse_assignment(value)
            elseif value.is_call then
                flush(value)
            else
                fail("syntax error")
            end
        end
    end

    parse_block = function()
        while not BLOCK_END[tok.type] do
            if accept("return") then
                if not BLOCK_END[tok.type] and tok.type ~= ";" then
                    parse_expr_list()
                end
                accept(";")
                if not BLOCK_END[tok.type] then
                    fail("'end' expected")
                end
                return
            end
            parse_statement()
        end
    end

    push_scope()
    parse_block()
    if tok.type ~= "eof" then
        fail("'<eof>' expected")
    end

    -- When only the method name is known, assume the script's own methods aren't
    -- Clink APIs.
    local filtered = {}
    for _, use in ipairs(uses) do
        if not (use.method and script_methods[use.method]) then
            table.insert(filtered, use)
        end
    end
    return filtered, script_defs, script_methods
end

--------------------------------------------------------------------------------
-- Scans a list of files, which have name and text fields.  Returns results with
-- uses, unknown, errors, minimum, and likely_minimum fields.
local function scan_files(files, data)
    local results = { uses={}, unknown={}, errors={} }
    local script_defs = {}
    local script_methods = {}
    local unknown = {}

    for _, file in ipairs(files) do
        local ok, uses, defs, methods = pcall(scan_text, file.text, data)
        if ok then
            local seen = {}
            for _, use in ipairs(uses) do
                local key = use.name.."\n"..use.line..(use.likely and "?" or "")
                if not seen[key] then
                    seen[key] = true
                    use.file = file.name
                    table.insert(use.unknown and unknown or results.uses, use)
                end
            end
            for name in pairs(defs) do
                script_defs[name] = true
            end
            for name in pairs(methods) do
                script_methods[name] = true
            end
        else
            local err = uses
            if type(err) ~= "table" then
                error(err, 0)
            end
            table.insert(results.errors, file.name..":"..err.line..": "..err.message)
        end
    end

    for _, use in ipairs(unknown) do
        if not script_defs[use.name] and not script_methods[use.method or ""] then
            table.insert(results.unknown, use)
        end
    end

    local function by_location(a, b)
        if a.name ~= b.name then
            return a.name < b.name
        elseif a.file ~= b.file then
            return a.file < b.file
        end
        return a.line < b.line
    end

    table.sort(results.unknown, by_location)
    table.sort(results.uses, function(a, b)
        local cmp = compare_versions(a.ver, b.ver)
        if cmp ~= 0 then
            return cmp > 0
        end
        return by_location(a, b)
    end)

    for _, use in ipairs(results.uses) do
        if use.likely then
            results.likely_minimum = results.likely_minimum or use.ver
        else
            results.minimum = results.minimum or use.ver
        end
    end
    return results
end

--------------------------------------------------------------------------------
-- Describes what the data file was generated from.
local function format_source(data)
    local function known(value)
        return value and value ~= "" and value or "unknown"
    end
    return "Clink version:  "..known(data.version).." (commit "..known(data.commit)..")\n"..
           "Clink repo:     "..known(data.repo).."\n"
end

--------------------------------------------------------------------------------
-- Returns a list with only the first use of each API in each file.  The uses must
-- already be sorted by line number.
local function first_uses(uses)
    local out = {}
    local seen = {}
    for _, use in ipairs(uses) do
        local key = use.name.."\n"..use.file..(use.likely and "?" or "")
        if not seen[key] then
            seen[key] = true
            table.insert(out, use)
        end
    end
    return out
end

--------------------------------------------------------------------------------
local function format_results(results, data, verbose)
    local uses = verbose and results.uses or first_uses(results.uses)
    local unknown = verbose and results.unknown or first_uses(results.unknown)
    local out = {}

    local minimum, likely = results.minimum, results.likely_minimum
    if minimum then
        table.insert(out, "Minimum Clink version: "..minimum)
    elseif not likely then
        table.insert(out, "No Clink APIs found.")
    end
    if likely and (not minimum or compare_versions(likely, minimum) > 0) then
        table.insert(out, "Minimum Clink version if the likely matches are correct: "..likely)
    end

    local rows = {}
    local width = 0
    for _, use in ipairs(uses) do
        local api = data.apis[use.name]
        local deprecated = use.deprecated or (api and api.deprecated)
        local text = use.name
        if use.likely then
            text = text.."  (likely)"
        end
        if deprecated then
            text = text.."  (deprecated"..(deprecated ~= "" and "; see "..deprecated or "")..")"
        end
        width = math.max(width, #text)
        table.insert(rows, { ver=use.ver, text=text, where=use.file..":"..use.line })
    end
    if rows[1] then
        table.insert(out, "")
    end
    for _, row in ipairs(rows) do
        table.insert(out, string.format("%-8s  %s%s  %s", row.ver, row.text, (" "):rep(width - #row.text), row.where))
    end

    if unknown[1] then
        table.insert(out, "")
        table.insert(out, "Unknown names (undocumented, or newer than the data file):")
        for _, use in ipairs(unknown) do
            table.insert(out, "  "..use.name.."  "..use.file..":"..use.line)
        end
    end
    return table.concat(out, "\n").."\n"
end

--------------------------------------------------------------------------------
-- MAIN.

--------------------------------------------------------------------------------
local function usage()
    print([[
Usage:  clink lua clinkver.lua update [<clink_repo>] [-o <data_file>]
        clink lua clinkver.lua scan [--verbose] <file_or_dir>... [--data <data_file>]

update  Reads the API doc comments in a Clink repo and writes the data file.
        The default repo is the one that contains this script.
scan    Lists the Clink APIs used by Lua scripts, and the versions they require.
        Also shows the version, commit, and path of the Clink repo that the data
        file was generated from.
        Directories are searched for *.lua and *.clinkprompt files, except in
        subdirectories whose names begin with ".".
        Only the first use of each API in each file is listed, unless --verbose
        is used.

The default data file is ]]..DATA_FILE..[[ in the same directory as this script.]])
end

--------------------------------------------------------------------------------
local function die(message)
    -- This makes "clink lua" print the message without a stack traceback, and exit
    -- with code 1.
    error(setmetatable({}, { __tostring=function() return message end }))
end

--------------------------------------------------------------------------------
local function read_file(name)
    local file, message = io.open(name, "rb")
    if not file then
        die("Unable to read "..(message or name))
    end
    local text = file:read("*a")
    file:close()
    return text
end

--------------------------------------------------------------------------------
local function read_files(names)
    local files = {}
    for _, name in ipairs(names) do
        table.insert(files, { name=name, text=read_file(name) })
    end
    return files
end

--------------------------------------------------------------------------------
local function do_update(repo, data_file)
    -- These are the same files that docs/premake5.lua reads.
    local names = {}
    collect_files(join_path(repo, "clink"), { lua=true }, names)
    collect_files(join_path(repo, "clink\\lua"), { cpp=true }, names)

    local data, errors = build_data(read_files(names))
    if errors[1] then
        die(table.concat(errors, "\n"))
    elseif not next(data.apis) then
        die("No API doc comments found in "..repo)
    end

    data.repo = os.getfullpathname(repo):gsub("[/\\]+$", "")
    data.version = read_clink_version(read_file(join_path(repo, "clink\\app\\src\\version.h")))
    if not data.version then
        die("Unable to find the Clink version in "..repo)
    end

    local pipe = io.popen('2>nul git -C "'..repo..'" rev-parse --short HEAD')
    if pipe then
        data.commit = pipe:read("*l")
        pipe:close()
    end

    local file, message = io.open(data_file, "w")
    if not file then
        die("Unable to write "..(message or data_file))
    end
    file:write(format_data(data))
    file:close()
    io.write(format_source(data))
    print(#sorted_keys(data.apis).." APIs written to "..data_file)
end

--------------------------------------------------------------------------------
local function do_scan(paths, data_file, verbose)
    local func, message = loadfile(data_file)
    if not func then
        die("Unable to load data file; use 'update' to create it.\n"..message)
    end
    local data = prepare_data(func())

    local names = {}
    for _, path in ipairs(paths) do
        if os.isdir(path) then
            collect_files(path, { lua=true, clinkprompt=true }, names)
        else
            table.insert(names, path)
        end
    end

    local results = scan_files(read_files(names), data)
    io.write(format_source(data).."\n"..format_results(results, data, verbose))
    io.flush()
    if results.errors[1] then
        die("\nUnable to parse:\n"..table.concat(results.errors, "\n"))
    end
end

--------------------------------------------------------------------------------
local function main(script_dir, ...)
    local args = { ... }
    local mode = table.remove(args, 1)
    local data_file = join_path(script_dir, DATA_FILE)
    local data_option = (mode == "update") and "-o" or "--data"

    local paths = {}
    local verbose
    local i = 1
    while i <= #args do
        if args[i] == data_option then
            i = i + 1
            data_file = args[i] or die("Missing file name after "..data_option)
        elseif mode == "scan" and args[i] == "--verbose" then
            verbose = true
        elseif args[i]:sub(1, 1) == "-" then
            die("Unknown option "..args[i])
        else
            table.insert(paths, args[i])
        end
        i = i + 1
    end

    if mode == "update" and #paths <= 1 then
        -- This script is in the repo's "tools" directory.
        do_update(paths[1] or join_path(script_dir, ".."), data_file)
    elseif mode == "scan" and #paths > 0 then
        do_scan(paths, data_file, verbose)
    else
        usage()
    end
end

-- clinkver_test.lua loads this file as a module.
if ... == "--module" then
    return {
        build_data = build_data,
        read_clink_version = read_clink_version,
        format_data = format_data,
        prepare_data = prepare_data,
        scan_files = scan_files,
        format_source = format_source,
        format_results = format_results,
    }
end

main((arg and arg[0] or ""):match("^(.*[/\\])") or "", ...)
