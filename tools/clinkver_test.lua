-- Copyright (c) 2026 Christopher Antos
-- License: http://opensource.org/licenses/MIT

--------------------------------------------------------------------------------
-- Tests for clinkver.lua.  Run with "clink lua clinkver_test.lua".
--------------------------------------------------------------------------------

local script_dir = arg[0]:match("^(.*[/\\])") or ""
local clinkver = assert(loadfile(script_dir.."clinkver.lua"))("--module")

local DOC_LUA = [[
--- -name:  clink.argmatcher
--- -ver:   1.0.0
--- -ret:   <a href="#_argmatcher">_argmatcher</a>

--- -name:  _argmatcher:addarg
--- -ver:   1.0.0
--- -ret:   self
--- Text.
--- -show:  foo

--- -name:  _argmatcher:addflags
--- -ver:   1.3.9
--- -ret:   self

--- -name:  _argmatcher:reset
--- -ver:   1.3.10
--- -ret:   self

--- -name:  clink.get_cwd
--- -deprecated: os.getcwd

--- -name:  clink.addcoroutine
--- -deprecated: clink.setcoroutineinterval
--- -ver:   1.2.10

--- -name:  clink.match_display_filter
--- -deprecated: clink.ondisplaymatches
--- -var:   function

--- -name:  clink.prompt.register_filter
--- -deprecated: clink.promptfilter
]]

local DOC_CPP = [[
/// -name:  clink.popuplist
/// -ver:   1.2.17
/// -ret:   string, boolean, integer
static int32 popuplist(lua_State* state) {}

/// -name:  os.getcwd
/// -ver:   1.0.0
/// -ret:   string

/// -name:  string.explode
/// -ver:   1.1.20
/// -ret:   table

/// -name:  line_state:getcursor
/// -ver:   1.0.0

/// -name:  rl_buffer:getcursor
/// -ver:   1.1.20

/// -name:  builder:addmatch
/// -ver:   1.0.0

/// -name:  settings.get
/// -ver:   1.0.0

/// -name:  pause
/// -ver:   1.2.5
]]

local passed, failed = 0, 0

local function check(name, actual, expected)
    if actual == expected then
        passed = passed + 1
    else
        failed = failed + 1
        print("FAILED: "..name.."\n--- expected\n"..expected.."\n--- actual\n"..actual.."\n")
    end
end

local built, build_errors = clinkver.build_data({
    { name="a.lua", text=DOC_LUA:gsub("\n", "\r\n") },
    { name="b.cpp", text=DOC_CPP },
})
check("doc tags have no errors", table.concat(build_errors, "\n"), "")

built.version = clinkver.read_clink_version([[
#define CLINK_VERSION_MAJOR     1
#define CLINK_VERSION_MINOR     99
#define CLINK_VERSION_PATCH     7
]])
built.commit = "abc123"
built.repo = "c:\\new repo\\clink"

-- Round trip through the data file format.
local data = clinkver.prepare_data(assert(load(clinkver.format_data(built)))())

local function scan(text)
    return clinkver.scan_files({ { name="t.lua", text=text } }, data)
end

-- Lists "line:name" in line order; "?" means likely and "!" means unknown.
local function summarize(results)
    local out = {}
    local function add(list, suffix)
        for _, use in ipairs(list) do
            table.insert(out, { use.line, use.line..":"..use.name..(use.likely and "?" or suffix) })
        end
    end
    add(results.uses, "")
    add(results.unknown, "!")
    table.sort(out, function(a, b)
        if a[1] ~= b[1] then
            return a[1] < b[1]
        end
        return a[2] < b[2]
    end)
    for i, entry in ipairs(out) do
        out[i] = entry[2]
    end
    for _, err in ipairs(results.errors) do
        table.insert(out, "error "..err)
    end
    return table.concat(out, " ")
end

local function test(name, text, expected)
    check(name, summarize(scan(text)), expected)
end

--------------------------------------------------------------------------------
-- Update mode.

check("deprecated means 0.4.9", data.apis["clink.get_cwd"].ver, "0.4.9")
check("explicit version wins over deprecated", data.apis["clink.addcoroutine"].ver, "1.2.10")
check("source", clinkver.format_source(data),
    "Clink version:  1.99.7 (commit abc123)\nClink repo:     c:\\new repo\\clink\n")
check("source is missing", clinkver.format_source({}),
    "Clink version:  unknown (commit unknown)\nClink repo:     unknown\n")
check("version is missing", tostring(clinkver.read_clink_version("#define CLINK_VERSION_MAJOR 1")), "nil")
do
    local _, errors = clinkver.build_data({ { name="x.lua", text=[[
--- -name: a.none
--- Text.

--- -name: a.bad
--- -ver: 1.x

--- -name: a.dup
--- -ver: 1.0.0

--- -name: a.dup
--- -ver: 1.0.1
]] } })
    check("update errors", table.concat(errors, "\n"),
        "x.lua:1: a.none: has neither -ver nor -deprecated.\n"..
        "x.lua:4: a.bad: malformed version '1.x'.\n"..
        "x.lua:10: a.dup: has version 1.0.1 but another entry has version 1.0.0.")
end

--------------------------------------------------------------------------------
-- Names, aliases, and scopes.

test("direct", "clink.popuplist('x', {})\nlocal d = os.getcwd()", "1:clink.popuplist 2:os.getcwd")
test("standard names", "os.time() io.open('x') string.format('x')", "")
test("comments and strings", [==[
-- clink.popuplist()
--[[ clink.popuplist()
]] local a = "clink.popuplist()" .. [[
clink.popuplist() ]]
os.getcwd()]==], "5:os.getcwd")
test("string escapes", "local a = 'it\\'s \\\\'\nlocal b = 'x\\\ny'\nlocal c = '\\z\n\n  z'\nos.getcwd()", "7:os.getcwd")
test("CRLF, BOM, and shebang", "\239\187\191#!lua\r\nlocal a = 'x\\\r\ny'\r\nos.getcwd()\r\n", "4:os.getcwd")
test("namespace alias", "local c = clink\nc.popuplist()", "2:clink.popuplist")
test("namespace alias with or", "local c = clink or {}\nc.popuplist()", "2:clink.popuplist")
test("nested namespace alias", "local p = clink.prompt\np.register_filter()", "2:clink.prompt.register_filter")
test("API alias", "local cwd = os.getcwd\ncwd()", "1:os.getcwd 2:os.getcwd")
test("API alias with or", "local cwd = os.getcwd or x\ncwd()", "1:os.getcwd")
test("multiple assignment", "local a, c = 1, clink\nc.popuplist()", "2:clink.popuplist")
test("shadowed by local", "local settings = {}\nsettings.get()", "")
test("shadowed by parameter", "local function f(settings) settings.get() end\nsettings.get()", "2:settings.get")
test("shadowed in block", "do local clink = {} clink.popuplist() end\nclink.popuplist()", "2:clink.popuplist")
test("shadowed by loop", "for _, clink in ipairs(x) do clink.popuplist() end", "")
test("local sees outer in initializer", "local clink = clink\nclink.popuplist()", "2:clink.popuplist")
test("alias reassigned", "local c = clink\nc = {}\nc.popuplist()", "")
test("repeat scope", "repeat local clink = {} until clink.popuplist()", "")
test("top level API", "pause()\nfunction pause() end\npause()", "1:pause")
test("dynamic names are ignored", "clink['popuplist']()\nclink[x]()", "")
test("field of other table", "foo.clink.popuplist()", "")
test("unknown", "clink.foo()\nos.bar()\nclink.foo.bar()", "1:clink.foo! 2:os.bar! 3:clink.foo!")
test("defined by script", "function clink.foo() end\nclink.foo()\nos.bar = 1\nos.bar()", "")
test("defining isn't using", "clink.popuplist = clink.popuplist or function() end", "1:clink.popuplist")
test("assigning a variable API is using", "clink.match_display_filter = nil", "1:clink.match_display_filter")

--------------------------------------------------------------------------------
-- Methods.

test("chain", "clink.argmatcher('x')\n:addarg('y')\n:addflags('z')",
    "1:clink.argmatcher 2:_argmatcher:addarg 3:_argmatcher:addflags")
test("chain on local", "local p = clink.argmatcher()\np:addarg():reset()",
    "1:clink.argmatcher 2:_argmatcher:addarg 2:_argmatcher:reset")
test("assigned later", "local p\np = clink.argmatcher()\np:reset()", "2:clink.argmatcher 3:_argmatcher:reset")
test("global variable", "p = clink.argmatcher()\np:reset()", "1:clink.argmatcher 2:_argmatcher:reset")
test("unknown object", "x:reset()", "1:_argmatcher:reset?")
test("script's own method", "function x:reset() end\ny:reset()", "")
test("unknown method", "clink.argmatcher():foo()", "1:_argmatcher:foo! 1:clink.argmatcher")
check("unknown method defined in another file", summarize(clinkver.scan_files({
    { name="a.lua", text="clink.argmatcher():foo()" },
    { name="b.lua", text="x.foo = function() end" },
}, data)), "1:clink.argmatcher")
test("ambiguous", "x:getcursor()", "1:line_state:getcursor or rl_buffer:getcursor?")
test("conventional parameter", "function f(rl_buffer) rl_buffer:getcursor() end", "1:rl_buffer:getcursor")
test("callback parameters", "function g:generate(a, b)\na:getcursor()\nb:addmatch('x')\nend",
    "2:line_state:getcursor 3:builder:addmatch")
test("callback parameters with self", "g.generate = function(self, a, b)\nb:addmatch('x')\nend", "2:builder:addmatch")
test("callback parameters in table", "x = { generate = function(self, a, b)\nb:addmatch('x')\nend }", "2:builder:addmatch")
test("conventional field", "commands[1].line_state:getcursor()", "1:line_state:getcursor")
test("string methods", "('x'):explode()\nos.getcwd():explode()\nx:explode()\nx:gsub()",
    "1:string.explode 2:os.getcwd 2:string.explode 3:string.explode?")

--------------------------------------------------------------------------------
-- Syntax.

test("syntax error", [[
goto done
while a do break end
for i = 1, 10, 2 do local x< end
]], "error t.lua:3: '(' expected near '<'")
test("statements", [[
local a, b = 0x1p4, 3.5e-2, .5, 1..2
if not a then elseif #b == -2 ^ 3 then else end
for k, v in pairs({ 1, x = 2, ["y"] = 3; f = function(...) return ... end, }) do goto continue ::continue:: end
local function r() return end
a.b["c"].d, b = f{1}.x, f"s"
function a.b.c:d(...) return (os.getcwd()), a == b, a ~= b, a <= b and a .. b or a % b end;
return clink.popuplist
]], "6:os.getcwd 7:clink.popuplist")
test("error line", "\n\nlocal = 1", "error t.lua:3: 'name' expected near '='")
test("missing end", "if x then\nfoo()", "error t.lua:2: 'end' expected near '<eof>'")

--------------------------------------------------------------------------------
-- Output.

check("output", clinkver.format_results(scan([[
clink.argmatcher():reset()
clink.argmatcher():addflags()
clink.get_cwd()
x:reset()
clink.foo()]]), data), [[
Minimum Clink version: 1.3.10

1.3.10    _argmatcher:reset                           t.lua:1
1.3.10    _argmatcher:reset  (likely)                 t.lua:4
1.3.9     _argmatcher:addflags                        t.lua:2
1.0.0     clink.argmatcher                            t.lua:1
0.4.9     clink.get_cwd  (deprecated; see os.getcwd)  t.lua:3

Unknown names (undocumented, or newer than the data file):
  clink.foo  t.lua:5
]])
do
    local results = clinkver.scan_files({
        { name="b.lua", text="os.getcwd()\nx:reset()\nos.getcwd()\nx:reset()\nclink.foo()\nclink.foo()" },
        { name="a.lua", text="\nos.getcwd()\nos.getcwd()" },
    }, data)
    check("only first use in each file", clinkver.format_results(results, data), [[
Minimum Clink version: 1.0.0
Minimum Clink version if the likely matches are correct: 1.3.10

1.3.10    _argmatcher:reset  (likely)  b.lua:2
1.0.0     os.getcwd                    a.lua:2
1.0.0     os.getcwd                    b.lua:1

Unknown names (undocumented, or newer than the data file):
  clink.foo  b.lua:5
]])
    check("verbose lists every use", clinkver.format_results(results, data, true), [[
Minimum Clink version: 1.0.0
Minimum Clink version if the likely matches are correct: 1.3.10

1.3.10    _argmatcher:reset  (likely)  b.lua:2
1.3.10    _argmatcher:reset  (likely)  b.lua:4
1.0.0     os.getcwd                    a.lua:2
1.0.0     os.getcwd                    a.lua:3
1.0.0     os.getcwd                    b.lua:1
1.0.0     os.getcwd                    b.lua:3

Unknown names (undocumented, or newer than the data file):
  clink.foo  b.lua:5
  clink.foo  b.lua:6
]])
end
check("likely minimum", clinkver.format_results(scan("os.getcwd()\nx:reset()"), data):match("^(.-)\n\n"),
    "Minimum Clink version: 1.0.0\nMinimum Clink version if the likely matches are correct: 1.3.10")
check("no APIs", clinkver.format_results(scan("print('x')"), data), "No Clink APIs found.\n")

print(passed.." passed, "..failed.." failed")
if failed > 0 then
    error("tests failed", 0)
end
