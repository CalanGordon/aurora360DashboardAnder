-- Tests for the stage 3 Aurora scripts, against the pretend Aurora in
-- fake_aurora.lua. Run from the repository's top folder:
--
--   lua tests/lua/run.lua
--
-- Plain Lua, 5.1 to 5.4. Ends with status 1 if any check fails.

local real_print = print
local MONITOR = "release/stage3-scripts/part-A/SystemMonitor"
local BOOT = "release/stage3-scripts/part-B/Main.lua"
local FIXTURES = "tests/lua/fixtures"
package.path = "tests/lua/?.lua;" .. MONITOR .. "/?.lua;" .. package.path

local Fake = require("fake_aurora")
local BACK = Fake.BACK
local BASE = Fake.BASE
local REC = "Hdd1:\\Nightsilk\\"
local SIDE = "Hdd1:\\PeerPressure\\SideLoading\\"
local STRIP = "Game:\\Plugins\\WebRoot\\nightsilk.xml"
local STOCK_FEED = "https://www.realmodscene.com/index.php?/forum/5-scene-news.xml"

local function slurp(path)
    local f = assert(io.open(path, "rb"), "cannot open " .. path)
    local text = f:read("*a")
    f:close()
    return text
end

local LIB_SOURCE = slurp(MONITOR .. "/NightsilkLib.lua")
local MAIN_SOURCE = slurp(MONITOR .. "/main.lua")
local BOOT_SOURCE = slurp(BOOT)
local REAL = {}
for _, name in ipairs({ "boot.txt", "log.txt", "sens.txt", "games.txt", "now.txt" }) do
    REAL[name] = slurp(FIXTURES .. "/" .. name)
end
local HAND_INI = slurp("release/sideload-stage2/57473336.ini")

-- now.txt as the recorder that keeps the last ten minutes writes it (70
-- lines of 80 bytes): the console's own nine lines, then `count` points,
-- the newest at the reading's own time. `bare`: nothing could be read.
local function now_with_points(count, bare)
    local out = { string.sub(REAL["now.txt"], 1, 720),
        string.format("%-78s\r\n", string.format("hist points=%02d step=10 s oldest first", count)) }
    for i = 1, 60 do
        local line = ""
        if i <= count and bare then
            line = string.format("h|%06d|---.-|---.-|---.-|---.-|----|------.-|------.-", 1440 - (count - i) * 10)
        elseif i <= count then
            line = string.format("h|%06d|%03d.%d|%03d.%d|%03d.%d|%03d.%d|%04d|%06d.%d|%06d.%d", 1440 - (count - i) * 10,
                70 + i % 5, i % 10, 68 + i % 4, 0, 60 + i % 7, 5, 45, 1, 400 + i, 100 + i, 2, 20, 4)
        end
        out[#out + 1] = string.format("%-78s\r\n", line)
    end
    return table.concat(out)
end

---------------------------------------------------------------------------
-- Counting
---------------------------------------------------------------------------

local passed, failed, section = 0, 0, "start"

local function check(ok, what)
    if ok then
        passed = passed + 1
    else
        failed = failed + 1
        if failed <= 60 then real_print("FAIL [" .. section .. "] " .. tostring(what)) end
    end
    return ok
end

local function show(v)
    if type(v) == "string" then return string.format("%q", v) end
    return tostring(v)
end

local function eq(got, want, what)
    return check(got == want, tostring(what) .. ": got " .. show(got) .. ", wanted " .. show(want))
end

local function has(text, part, what)
    return check(type(text) == "string" and string.find(text, part, 1, true) ~= nil,
        tostring(what) .. ": " .. show(text) .. " does not contain " .. show(part))
end

local function begin(name) section = name end

---------------------------------------------------------------------------
-- The console as it stood on 27 December 2026, and ways to run the scripts
---------------------------------------------------------------------------

-- Aurora's list as read from the console's content.db.
local function rows()
    return {
        { Id = 4, TitleId = 1481851979, TitleName = "x360-app-template", Directory = "\\apps\\x360-app-template", Executable = "default.xex" },
        { Id = 5, TitleId = "1464283958", TitleName = "WeatherGuru 360", Directory = "\\apps\\weatherguru360", Executable = "default.xex" },
        { Id = 8, TitleId = 1481851979, TitleName = "Health Coach", Directory = "\\apps\\healthcoachkinect360", Executable = "default.xex" },
        { Id = 9, TitleId = 485304593, TitleName = "PCSXR360 2.1.1b", Directory = "\\emulators\\pcsxr-360\\pcsxr360 2.1.1b", Executable = "default.xex" },
        { Id = 10, TitleId = 1212233266, TitleName = "Harissa64", Directory = "\\emulators\\harissa64", Executable = "default.xex" },
        { Id = 11, TitleId = 1129857585, TitleName = "HarissaCube", Directory = "\\emulators\\harissacube", Executable = "default.xex" },
        { Id = 12, TitleId = 1481855827, TitleName = "SwanStation", Directory = "\\emulators\\swanstation", Executable = "swanstation.xex" },
    }
end

local PROTECTED = {
    SIDE .. "NightsilkStats.xex", SIDE .. "AuroraFixer.xex", SIDE .. "SideLoad.ini", SIDE .. "57473336.ini",
    REC .. "log.txt", REC .. "sens.txt", REC .. "games.txt", REC .. "now.txt",
    "Game:\\Plugins\\WebRoot\\index.html", "Game:\\Aurora.xex", "Game:\\User\\Scripts\\Main.lua",
    BASE .. "main.lua", BASE .. "NightsilkLib.lua", BASE .. "icon.png",
}

local function console()
    local env = Fake.new()
    for name, text in pairs(REAL) do env.put(REC .. name, text) end
    env.put(SIDE .. "NightsilkStats.xex", "XEX2 the recorder")
    env.put(SIDE .. "AuroraFixer.xex", "XEX2 PeerPressure's own")
    env.put(SIDE .. "SideLoad.ini", "; PeerPressure's own settings\r\n")
    env.put(SIDE .. "57473336.ini", HAND_INI)
    env.put("Game:\\Plugins\\WebRoot\\index.html", "<html></html>")
    env.put("Game:\\Aurora.xex", "XEX2 Aurora")
    env.put("Game:\\User\\Scripts\\Main.lua", BOOT_SOURCE)
    env.put(BASE .. "main.lua", MAIN_SOURCE)
    env.put(BASE .. "NightsilkLib.lua", LIB_SOURCE)
    env.put(BASE .. "icon.png", "PNG")
    env.rows = rows()
    env.feeds = { { Id = 1, Url = STOCK_FEED, Enabled = 1 } }
    env.snapshot = {}
    for _, path in ipairs(PROTECTED) do env.snapshot[path] = env.get(path) end
    return env
end

local loaders = { loadstring or load }

-- A fresh copy of the shared file, as the scripts get it.
local function lib()
    local NS = assert(loaders[1](LIB_SOURCE, "NightsilkLib"))()
    NS.dir = BASE
    return NS
end

-- Opens System Monitor and plays the answers; true if it ended without error.
local function open_monitor(env)
    package.loaded["NightsilkLib"] = nil
    main = nil
    local ok, err = pcall(dofile, MONITOR .. "/main.lua")
    if ok then ok, err = pcall(main) end
    env.error = not ok and tostring(err) or nil
    return ok
end

-- Starts Aurora with Run Main.lua On Boot ticked.
local function start_aurora(env)
    package.loaded["Enums"] = true
    local ok, err = pcall(dofile, BOOT)
    env.error = not ok and tostring(err) or nil
    return ok
end

local function L(pick) return { kind = "list", pick = pick } end
local function B(pick) return { kind = "box", pick = pick } end

local function last_box(env, title)
    for i = #env.dialogs, 1, -1 do
        local d = env.dialogs[i]
        if d.kind == "box" and (title == nil or d.title == title) then return d end
    end
    return { text = "", buttons = {}, title = "" }
end

local function last_list(env, title)
    for i = #env.dialogs, 1, -1 do
        local d = env.dialogs[i]
        if d.kind == "list" and (title == nil or d.title == title) then return d end
    end
    return { lines = {}, title = "" }
end

---------------------------------------------------------------------------
-- The rules every scenario is held to
---------------------------------------------------------------------------

local OWN = { ["settings.txt"] = true, ["names.txt"] = true, ["seen.txt"] = true, ["probe.txt"] = true,
    ["old_ticker.txt"] = true, ["starting.txt"] = true }
local MARK = "; Nightsilk Stats: made by the System Monitor script."

local function rules(env, what)
    local base, rec, side = string.lower(BASE), string.lower(REC), string.lower(SIDE)
    local bad = nil
    for _, e in ipairs(env.log) do
        local k = e.key
        if e.op == "sql" then
            if not string.find(k, "^UPDATE RSSFeeds SET Url = ") then bad = bad or ("database change: " .. k) end
        elseif e.op == "mkdir" then
            if k ~= "hdd1:\\nightsilk" then bad = bad or ("folder made: " .. e.path) end
        elseif string.sub(k, 1, #base) == base then
            if not OWN[string.sub(k, #base + 1)] then bad = bad or (e.op .. " in its own folder: " .. e.path) end
        elseif k == rec .. "off.txt" then
            -- its own switch
        elseif k == rec .. "boot.txt" then
            if e.op ~= "write" then bad = bad or "boot.txt deleted" end
        elseif string.sub(k, 1, #side) == side then
            local name = string.sub(k, #side + 1)
            if not string.find(name, "^%x%x%x%x%x%x%x%x%.ini$") then
                bad = bad or (e.op .. " in SideLoading: " .. e.path)
            elseif e.op == "write" and e.existed then
                bad = bad or ("wrote over a settings file that was there: " .. e.path)
            elseif e.op == "delete" and e.existed and string.sub(e.before, 1, #MARK) ~= MARK and not e.ours then
                bad = bad or ("deleted a settings file it did not make: " .. e.path)
            end
        elseif k == string.lower(STRIP) then
            -- the ticker's text
        else
            bad = bad or (e.op .. " outside its places: " .. e.path)
        end
    end
    check(bad == nil, what .. ": " .. tostring(bad))
    for path, text in pairs(env.snapshot) do
        check(env.get(path) == text, what .. ": " .. path .. " was changed")
    end
    check(env.error == nil, what .. ": the script stopped with an error: " .. tostring(env.error))
end

-- A file the script wrote where there was none is its own from then on,
-- even if the write went wrong: marks what comes after such a write.
local function settle(env)
    local written = {}
    for _, e in ipairs(env.log) do
        if e.op == "write" and not e.existed then written[e.key] = true end
        if written[e.key] then e.ours = true end
    end
end

local function hold(env, what)
    settle(env)
    rules(env, what)
end

---------------------------------------------------------------------------
-- Writing the recorder's files, the way the recorder does
---------------------------------------------------------------------------

local function game_line(s)
    local body = string.format("G1|%06d|%s|%04d-%02d-%02d %02d:%02d:%02d|%06d|R|", s.number, s.title,
        s.year, s.month, s.day, s.hour, s.minute, s.second, s.seconds)
    for i = 1, 4 do body = body .. string.format("%03d %03d|", s.temps[i][1], s.temps[i][2]) end
    body = body .. string.format("%04d %04d|%09d|%09d|", s.mem_peak, s.mem_total, s.down, s.up) .. s.image
    return body .. string.rep(" ", 158 - #body) .. "\r\n"
end

local BLANK = string.rep(" ", 158) .. "\r\n"

local function games_file(sessions)
    local slots = {}
    for i = 1, 200 do slots[i] = BLANK end
    for _, s in ipairs(sessions) do slots[s.number % 200 + 1] = game_line(s) end
    return table.concat(slots)
end

local function session(number, over)
    local s = { number = number, title = "57473336", year = 2026, month = 12, day = 27, hour = 0, minute = 19, second = 56,
        seconds = 1560, temps = { { 75, 75 }, { 72, 73 }, { 66, 67 }, { 45, 45 } }, mem_peak = 463, mem_total = 512,
        down = 900165, up = 30093, image = "disk0\\Partition1\\apps\\weatherguru360\\default.xex" }
    for k, v in pairs(over or {}) do s[k] = v end
    return s
end

local seed = 20261227
local function rnd(n)
    -- A small generator of its own (Park and Miller's), so every Lua
    -- version makes the same runs. Its products stay below 2^53.
    seed = (seed * 16807) % 2147483647
    return seed % n + 1
end

---------------------------------------------------------------------------
-- 0. Aurora listing its scripts. It runs each script's file once in a bare
-- Lua to read its title. On the console that Lua had no maths library
-- (27 December 2026: "attempt to index a nil value (global 'math')", and
-- the script was left off the list). Here it has no library at all and
-- none of Aurora's own functions, only require, print and enum.
---------------------------------------------------------------------------

begin("listing")
do
    local keep = {}
    local gone = { "math", "string", "table", "os", "io", "coroutine", "debug", "utf8", "bit32",
        "FileSystem", "Script", "Sql", "Http", "Aurora", "Kernel", "Content", "IniFile",
        "pcall", "error", "tonumber", "tostring", "type", "pairs", "ipairs", "select", "next",
        "setmetatable", "getmetatable", "rawget", "rawset", "load", "loadstring", "assert", "unpack" }
    console()
    local run, protect, each, loaders_first = dofile, pcall, pairs, loaders[1]
    local function bare(f)
        for _, name in ipairs(gone) do keep[name] = _G[name]; _G[name] = nil end
        local ok, err = protect(f)
        for name, value in each(keep) do _G[name] = value end
        return ok, err
    end
    package.loaded["NightsilkLib"] = nil
    main, scriptTitle, scriptPermissions, scriptIcon, scriptDescription = nil, nil, nil, nil, nil
    local ok, err = bare(function() run(MONITOR .. "/main.lua") end)
    check(ok, "System Monitor's file loads in a bare Lua: " .. tostring(err))
    eq(scriptTitle, "System Monitor", "its title can be read")
    eq(type(scriptPermissions), "table", "its permissions can be read")
    eq(scriptIcon, "icon.png", "its icon can be read")
    eq(type(main), "function", "its main is there")
    eq(package.loaded["NightsilkLib"], nil, "the shared file is not loaded just to list the script")
    local chunk = loaders_first(LIB_SOURCE, "NightsilkLib")
    local made
    ok, err = bare(function() made = chunk() end)
    check(ok, "the shared file loads in a bare Lua: " .. tostring(err))
    eq(type(made), "table", "and gives its table")
    check(not string.find(LIB_SOURCE, "math%."), "the shared file never names the maths library")
    check(not string.find(MAIN_SOURCE, "math%."), "System Monitor never names the maths library")
    check(not string.find(BOOT_SOURCE, "math%."), "Main.lua never names the maths library")
end

---------------------------------------------------------------------------
-- 1. The shared file on the console's real files
---------------------------------------------------------------------------

begin("real files")
do
    local env = console()
    local NS = lib()
    local list = NS.parse_games(REAL["games.txt"])
    eq(#list, 1, "sessions in the console's games.txt")
    local s = list[1] or {}
    eq(s.number, 1, "number")
    eq(s.title, "57473336", "title")
    eq(s.stamp, "2026-12-27 00:19:56", "date")
    eq(s.seconds, 1560, "seconds")
    eq(s.temps and s.temps[1].average, 75, "cpu average")
    eq(s.temps and s.temps[2].peak, 73, "gpu peak")
    eq(s.temps and s.temps[3].average, 66, "ram average")
    eq(s.temps and s.temps[4].peak, 45, "case peak")
    eq(s.mem_peak, 463, "memory peak")
    eq(s.mem_total, 512, "memory total")
    eq(s.down_kb, 900165, "kB down")
    eq(s.up_kb, 30093, "kB up")
    eq(s.image, "disk0\\Partition1\\apps\\weatherguru360\\default.xex", "image")

    local content = NS.content_from_rows(rows())
    eq(#content, 7, "games in Aurora's list")
    eq(NS.name_of(s.title, s.image, content), "WeatherGuru 360", "name")
    eq(NS.when_text(s, 600), "27 Dec, 10:19 AM", "local time")
    eq(NS.when_text(s, nil), "27 Dec, 00:19 UTC", "UTC time")
    eq(NS.when_text(s, -330, true), "26 Dec 2026, 6:49 PM", "time behind UTC")
    eq(NS.session_line(s, "WeatherGuru 360"),
        "WeatherGuru 360, 26 min: CPU 75 C and GPU 73 C at the most, memory 463 of 512 MB, 879 MB down", "one line")
    eq(NS.session_detail(s, 600), "27 Dec 2026, 10:19 AM, played 26 min\n\n" ..
        "CPU: 75 C on average, 75 C at the most\nGPU: 72 C on average, 73 C at the most\n" ..
        "RAM: 66 C on average, 67 C at the most\nCase: 45 C on average, 45 C at the most\n\n" ..
        "Memory: 463 of 512 MB at the most\nNetwork: 879 MB down, 29 MB up\n\n" ..
        "Title ID 57473336. The length can be up to two minutes short.", "detail")

    local n = NS.parse_now(REAL["now.txt"]) or {}
    eq(n.run, 1440, "now: run")
    eq(n.title, "57473336", "now: title")
    eq(n.session, 1, "now: session")
    eq(n.temps and string.format("%.1f %.1f %.1f %.1f", n.temps[1], n.temps[2], n.temps[3], n.temps[4]), "74.5 71.8 66.1 45.1", "now: temperatures")
    eq(n.mem_used, 435, "now: memory used")
    eq(n.mem_total, 512, "now: memory total")
    eq(n.down and string.format("%.1f %.1f", n.down, n.up), "832.0 24.4", "now: speed")
    eq(n.image, "Harddisk0\\Partition1\\apps\\weatherguru360\\default.xex", "now: image")
    has(NS.now_detail(n, "WeatherGuru 360", 600), "Taken 27 Dec 2026, 10:43 AM, 24 min into WeatherGuru 360", "now: heading")
    has(NS.now_detail(n, "WeatherGuru 360", 600), "CPU: 74.5 C\nGPU: 71.8 C\nRAM: 66.1 C\nCase: 45.1 C", "now: temperatures shown")
    has(NS.now_detail(n, "WeatherGuru 360", 600), "Memory used: 435 of 512 MB", "now: memory shown")
    check(not string.find(NS.now_detail(n, "x", 600), "fan", 1, true), "the fan number is not shown")
    eq(#n.points, 0, "now: the console's file is from before the ten minutes were kept")

    -- The newer recorder's now.txt: the same nine lines, then the last ten minutes.
    n = NS.parse_now(now_with_points(60)) or {}
    eq(n.run, 1440, "ten minutes: the reading is still read")
    eq(#(n.points or {}), 60, "ten minutes: 60 points")
    local first, last = (n.points or {})[1] or {}, (n.points or {})[60] or {}
    eq(first.seconds, 850, "ten minutes: oldest point")
    eq(last.seconds, 1440, "ten minutes: newest point")
    eq(last.temps and string.format("%.1f %.1f %.1f %.1f", last.temps[1], last.temps[2], last.temps[3], last.temps[4]), "70.0 68.0 64.5 45.1", "ten minutes: newest temperatures")
    eq(last.mem, 460, "ten minutes: newest memory")
    eq(last.down and string.format("%.1f %.1f", last.down, last.up), "160.2 20.4", "ten minutes: newest speed")
    local lines = NS.history_lines(n, "WeatherGuru 360", 600)
    eq(lines[1], "Up to 27 Dec 2026, 10:43 AM, 24 min into WeatherGuru 360", "ten minutes: heading")
    eq(lines[2], "60 readings, one every 10 seconds", "ten minutes: count")
    eq(lines[3], "CPU: 70.0 C now, lowest 70.0, highest 74.9", "ten minutes: CPU")
    eq(lines[4], "GPU: 68.0 C now, lowest 68.0, highest 71.0", "ten minutes: GPU")
    eq(lines[6], "Case: 45.1 C now, lowest 45.1, highest 45.1", "ten minutes: case")
    eq(lines[7], "Memory used: 460 MB now, lowest 401, highest 460", "ten minutes: memory")
    eq(lines[8], "Network down: 160.2 kB a second now, highest 160.2", "ten minutes: down")
    eq(lines[9], "Network up: 20.4 kB a second now, highest 20.4", "ten minutes: up")
    -- Each minute's average, worked out here another way: six points a minute.
    local want = {}
    for minute = 1, 10 do
        local sum = 0
        for i = (minute - 1) * 6 + 1, minute * 6 do sum = sum + 70 + i % 5 + (i % 10) / 10 end
        want[minute] = string.format("%d", math.floor(sum / 6 + 0.5))
    end
    eq(lines[10], "CPU each minute, oldest first: " .. table.concat(want, " "), "ten minutes: CPU by the minute")
    eq(lines[13], "Case each minute, oldest first: 45 45 45 45 45 45 45 45 45 45", "ten minutes: case by the minute")
    eq(lines[14], "Every 10 seconds, newest first: CPU, GPU, RAM, Case, memory, network down / up", "ten minutes: heading of the points")
    eq(lines[15], "0:00 ago  70.0  68.0  64.5  45.1 C  460 MB  160.2 / 20.4 kB/s", "ten minutes: newest line")
    eq(lines[16], "0:10 ago  74.9  71.0  63.5  45.1 C  459 MB  159.2 / 20.4 kB/s", "ten minutes: the one before")
    eq(lines[74], "9:50 ago  71.1  69.0  61.5  45.1 C  401 MB  101.2 / 20.4 kB/s", "ten minutes: oldest line")
    eq(#lines, 74, "ten minutes: 14 lines and 60 points")
    for _, line in ipairs(lines) do
        check(#line <= 90 and not string.find(line, "[^\32-\126]"), "ten minutes: a plain line that fits: " .. line)
    end

    -- Four minutes into a game there are 21 points; values the recorder could not read are dashes.
    n = NS.parse_now(now_with_points(21, true)) or {}
    eq(#(n.points or {}), 21, "a short history: 21 points")
    lines = NS.history_lines(n, "x", nil)
    eq(lines[2], "21 readings, one every 10 seconds", "a short history: count")
    eq(lines[3], "CPU: not read", "no temperatures: CPU")
    eq(lines[7], "Memory used: not read", "no memory")
    eq(lines[8], "Network down: not read", "no network")
    eq(lines[10], "Every 10 seconds, newest first: CPU, GPU, RAM, Case, memory, network down / up", "nothing by the minute without temperatures")
    eq(lines[11], "0:00 ago  no temperatures  no memory  no network", "a point with nothing read")
    eq(#lines, 10 + 21, "a short history: lines")
    eq(#(NS.parse_now(now_with_points(0)) or { points = { 1 } }).points, 0, "a new file with no points yet")
    eq(#NS.parse_now(now_with_points(60) .. "\nh|999999|070.0|070.0|070.0|070.0|0400|000001.0|000001.0").points, 60, "never more than 60 points")

    local boot = NS.parse_boot(REAL["boot.txt"]) or {}
    eq(boot.fails, 0, "boot: fails")
    eq(boot.boots, 4, "boot: boots")
    eq(NS.boot_text(0, 4), REAL["boot.txt"], "boot.txt written back byte for byte")
    eq(#NS.boot_text(9, 999999), 32, "boot.txt is 32 bytes")
    local sens = NS.parse_sens(REAL["sens.txt"]) or {}
    eq(sens.off and #sens.off, 0, "sensors off")
    local last = NS.parse_log(REAL["log.txt"]) or {}
    eq(last.number, 4, "log: newest start")
    eq(NS.when_text(last, 600), "27 Dec, 10:20 AM", "log: when")
    eq(NS.name_of("", last.image or "", content), "WeatherGuru 360", "log: name from the path alone")
    hold(env, "reading the real files")
end

---------------------------------------------------------------------------
-- 2. Small pieces
---------------------------------------------------------------------------

begin("pieces")
do
    console()
    local NS = lib()
    eq(NS.hex8(1464283958), "57473336", "hex")
    eq(NS.hex8(0), "00000000", "hex 0")
    eq(NS.hex8(4294967295), "FFFFFFFF", "hex top")
    eq(NS.hex8(-1), "FFFFFFFF", "hex of a negative")
    eq(NS.hex8(-2147483648), "80000000", "hex of the lowest")
    eq(NS.length_text(0), "0 min", "length 0")
    eq(NS.length_text(179), "2 min", "length 179 s")
    eq(NS.length_text(3599), "59 min", "length 3599 s")
    eq(NS.length_text(3600), "1 h 00 min", "length 1 h")
    eq(NS.length_text(999999), "277 h 46 min", "length top")
    eq(NS.size_text(0), "0 kB", "size 0")
    eq(NS.size_text(1023), "1023 kB", "size kB")
    eq(NS.size_text(1024), "1 MB", "size MB")
    eq(NS.size_text(1048576), "1.0 GB", "size GB")
    eq(NS.size_text(999999999), "953.7 GB", "size top")
    eq(NS.offset_text(600), "UTC+10:00", "offset +10")
    eq(NS.offset_text(-210), "UTC-3:30", "offset -3:30")
    eq(NS.offset_text(0), "UTC+0:00", "offset 0")
    eq(NS.guess_offset(10, 47, 0, 47), 600, "guess +10")
    eq(NS.guess_offset(22, 1, 0, 1), -120, "guess across midnight")
    eq(NS.guess_offset(23, 59, 0, 1), 0, "two minutes apart is no offset")
    eq(NS.guess_offset(0, 30, 19, 0), 330, "guess +5:30")
    eq(NS.guess_offset(nil, 30, 19, 0), nil, "no guess without a clock")

    -- Every day from 1970 to 2100 there and back, against a count kept by hand.
    local days_in = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }
    local count, wrong = 0, 0
    for y = 1970, 2100 do
        local leap = (y % 4 == 0 and y % 100 ~= 0) or y % 400 == 0
        for m = 1, 12 do
            local len = days_in[m] + ((m == 2 and leap) and 1 or 0)
            for d = 1, len do
                local y2, m2, d2 = NS.civil(count)
                if NS.days(y, m, d) ~= count or y2 ~= y or m2 ~= m or d2 ~= d then wrong = wrong + 1 end
                count = count + 1
            end
        end
    end
    eq(wrong, 0, "days wrong between 1970 and 2100")
    eq(count, 47847, "days between 1970 and 2100")
    local t = { year = 2026, month = 12, day = 31, hour = 23, minute = 30 }
    eq(NS.when_text(t, 60, true), "1 Jan 2027, 12:30 AM", "into the next year")
    eq(NS.when_text({ year = 2028, month = 3, day = 1, hour = 0, minute = 5 }, -60, true), "29 Feb 2028, 11:05 PM", "back into a leap day")
    eq(NS.when_text({ year = 2026, month = 6, day = 1, hour = 12, minute = 0 }, 0), "1 Jun, 12:00 PM", "noon")
    eq(NS.when_text({ year = 2026, month = 6, day = 1, hour = 0, minute = 0 }, 0), "1 Jun, 12:00 AM", "midnight")
    eq(NS.when_text({ year = 0, month = 0, day = 0, hour = 0, minute = 0 }, 600), "date unknown", "no date")

    -- Names
    local content = NS.content_from_rows(rows())
    eq(NS.name_of("5853444B", "disk0\\Partition1\\apps\\healthcoachkinect360\\default.xex", content), "Health Coach", "two games with one title ID, told apart by path")
    eq(NS.name_of("5853444B", "isk0\\Partition1\\apps\\x360-app-template\\default.xex", content), "x360-app-template", "the other one")
    eq(NS.name_of("5853444B", "disk0\\Partition1\\apps\\somewhere-else\\default.xex", content), "somewhere-else", "one title ID, neither path")
    eq(NS.name_of("58535353", "rddisk0\\Partition1\\emulators\\swanstation\\swanstation.xex", content), "SwanStation", "by title")
    eq(NS.name_of("12345678", "Harddisk0\\Partition1\\games\\some game\\default.xex", content), "some game", "not in the list: the folder")
    eq(NS.name_of("12345678", "Harddisk0\\Partition1\\games\\thing\\thing.xex", content), "thing", "not in the list: the file")
    eq(NS.name_of("12345678", "Cdrom0\\default.xex", content), "Title 12345678", "a disc")
    eq(NS.name_of("12345678", "", content), "Title 12345678", "no path at all")
    eq(NS.name_of("57473336", "", {}), "Title 57473336", "no list at all")
    eq(NS.name_of("57473336", "x", nil), "Title 57473336", "no list given")

    -- The settings file for PeerPressure
    local ini = NS.ini_text("48413632")
    local hand_lines, ours = {}, {}
    for line in string.gmatch(HAND_INI, "[^\r\n]+") do hand_lines[#hand_lines + 1] = line end
    for line in string.gmatch(ini, "[^\r\n]+") do ours[#ours + 1] = line end
    eq(#ours, 8, "settings file: lines")
    eq(ours[1], MARK, "settings file: first line")
    eq(ours[3], hand_lines[3], "settings file: comment 3 as in the file that worked")
    eq(ours[4], hand_lines[4], "settings file: comment 4 as in the file that worked")
    eq(ours[5], hand_lines[5], "settings file: section as in the file that worked")
    eq(ours[6], "TitleID = 0x48413632", "settings file: title")
    eq(ours[7], hand_lines[7], "settings file: version as in the file that worked")
    eq(ours[8], hand_lines[8], "settings file: file name as in the file that worked")
    eq(NS.ini_text("57473336"), MARK .. "\r\n" .. ours[2] .. "\r\n" .. table.concat(hand_lines, "\r\n", 3) .. "\r\n",
        "settings file for the tested game: the working file but for its first two lines")
    local longest = 0
    for _, line in ipairs(ours) do if #line > longest then longest = #line end end
    local hand_longest = 0
    for _, line in ipairs(hand_lines) do if #line > hand_longest then hand_longest = #line end end
    check(longest <= hand_longest, "settings file: no line longer than the longest in the file that worked (" .. longest .. " against " .. hand_longest .. ")")
    check(not string.find(string.gsub(ini, "\r\n", ""), "[\r\n]"), "settings file: every line ends with both bytes")
    eq(NS.ini_path("4841AB32"), SIDE .. "4841ab32.ini", "settings file: its name")
    eq(NS.ini_state(nil), "off", "no file")
    eq(NS.ini_state(ini), "on", "its own file")
    eq(NS.ini_state(HAND_INI), "hand", "the file made by hand")
    eq(NS.ini_state("[DllConfig]\r\nTitleID = 0x1\r\nFileName = \"Other.xex\"\r\n"), "other", "another add-on's file")
    eq(NS.ini_state("; mentions NightsilkStats.xex only in a comment\r\n[DllConfig]\r\nFileName = \"Other.xex\"\r\n"), "other", "a comment does not count")
    eq(NS.ini_state(""), "other", "an empty file is not its own")

    local function no(title, tail, name, what)
        local ok = NS.can_record(title, tail, name)
        check(ok == false, "must not be recorded: " .. what)
    end
    no("00000000", "\\apps\\x\\default.xex", "X", "no title ID")
    no("FFFFFFFF", "\\apps\\x\\default.xex", "X", "title ID of all ones")
    no("FFFE07D1", "\\apps\\x\\default.xex", "X", "the console's dashboard")
    no("FFFE0000", "\\apps\\x\\default.xex", "X", "any system title")
    no("12345678", "\\peerpressure\\dashboard\\aurora.xex", "X", "Aurora by path")
    no("12345678", "\\apps\\aurora 0.7b\\default.xex", "X", "Aurora by folder")
    no("12345678", "\\apps\\x\\default.xex", "Aurora", "Aurora by name")
    no("12345678", "\\apps\\x\\default.xex", "Some Dashboard", "a dashboard by name")
    no("1234", "\\apps\\x\\default.xex", "X", "a short title ID")
    check(NS.can_record("57473336", "\\apps\\weatherguru360\\default.xex", "WeatherGuru 360") == true, "an ordinary game may be recorded")

    local games = NS.game_list(content)
    eq(#games, 6, "seven games, six title IDs")
    local joined = {}
    for i, g in ipairs(games) do joined[i] = g.title .. "=" .. g.name end
    has(table.concat(joined, ";"), "5853444B=Health Coach / x360-app-template", "two games with one title ID are one entry")

    -- The ticker's text
    local xml = NS.ticker_xml(NS.parse_games(REAL["games.txt"]), content, 600)
    has(xml, "<description>NIGHTSILK-OK</description>", "ticker: its mark")
    has(xml, "<title>Last game, 27 Dec, 10:19 AM: WeatherGuru 360, 26 min: CPU 75 C and GPU 73 C at the most, memory 463 of 512 MB, 879 MB down</title>", "ticker: the game")
    has(NS.ticker_xml({}, content, 600), "<title>No games recorded yet</title>", "ticker: nothing yet")
    local odd = NS.parse_games(games_file({ session(7, { image = "Harddisk0\\Partition1\\g\\a<b>&c\\default.xex", title = "0BADF00D" }) }))
    local odd_xml = NS.ticker_xml(odd, {}, nil)
    has(odd_xml, "a&lt;b&gt;&amp;c, 26 min", "ticker: signs made safe")
    check(not string.find(string.gsub(string.gsub(odd_xml, "<%?xml[^>]*>", ""), "</?%a+[^<>]*>", ""), "[<>]"), "ticker: no stray angle brackets")
end

---------------------------------------------------------------------------
-- 3. games.txt in every state
---------------------------------------------------------------------------

begin("games.txt")
do
    console()
    local NS = lib()
    -- A full ring: sessions 251 to 450 are on file, newest first.
    local all = {}
    for n = 1, 450 do
        all[#all + 1] = session(n, { seconds = 180 + n, hour = n % 24, title = string.format("%08X", n * 7919) })
    end
    local list = NS.parse_games(games_file(all))
    eq(#list, 200, "a full file")
    eq(list[1] and list[1].number, 450, "newest first")
    eq(list[200] and list[200].number, 251, "oldest last")
    eq(list[1] and list[1].title, string.format("%08X", 450 * 7919), "its title")
    eq(#NS.parse_games(string.rep(BLANK, 200)), 0, "a blank file")
    eq(#NS.parse_games(""), 0, "an empty file")
    eq(#NS.parse_games(nil), 0, "no file")
    eq(#NS.parse_games(string.gsub(REAL["games.txt"], "\r\n", "\n")), 1, "line ends of one byte")

    -- Every field at its limits
    local top = session(999999, { title = "FFFFFFFF", year = 2099, month = 12, day = 31, hour = 23, minute = 59, second = 59,
        seconds = 999999, temps = { { 999, 999 }, { 0, 0 }, { 1, 2 }, { 100, 120 } }, mem_peak = 9999, mem_total = 9999,
        down = 999999999, up = 999999999, image = string.rep("x", 48) })
    local got = NS.parse_games(games_file({ top }))[1] or {}
    eq(got.number, 999999, "limits: number")
    eq(got.seconds, 999999, "limits: seconds")
    eq(got.down_kb, 999999999, "limits: kB")
    eq(got.image, string.rep("x", 48), "limits: a name that fills its field")
    eq(#game_line(top), 160, "the test's own line is 160 bytes")
    local none = NS.parse_games(games_file({ session(3, { temps = { { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } }, mem_peak = 0, mem_total = 0, down = 0, up = 0,
        year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0 }) }))[1]
    check(none ~= nil, "a line with no sensors and no date is still a session")
    if none ~= nil then
        has(NS.session_detail(none, 600), "date unknown, played 26 min", "no date")
        has(NS.session_detail(none, 600), "Temperatures were not recorded.", "no temperatures")
        has(NS.session_detail(none, 600), "Memory was not recorded.", "no memory")
        eq(NS.session_line(none, "A game"), "A game, 26 min", "one line with no sensors")
    end

    -- Damage: any bytes at all must give a list and no error
    local good = games_file({ session(1), session(2, { title = "ABCDEF01" }), session(3) })
    local errors, sane = 0, 0
    for round = 1, 1500 do
        local text = good
        for _ = 1, rnd(6) do
            local at, kind = rnd(#text), rnd(5)
            if kind == 1 then
                text = string.sub(text, 1, at - 1) .. string.char(rnd(256) - 1) .. string.sub(text, at + 1)
            elseif kind == 2 then
                text = string.sub(text, 1, at)
            elseif kind == 3 then
                text = string.sub(text, 1, at) .. string.sub(text, at + rnd(300))
            elseif kind == 4 then
                text = string.sub(text, 1, at) .. string.rep(string.char(rnd(256) - 1), rnd(40)) .. string.sub(text, at + 1)
            else
                text = string.sub(text, at) .. string.sub(text, 1, at)
            end
        end
        local ok, out = pcall(NS.parse_games, text)
        if not ok then
            errors = errors + 1
        else
            local fine = type(out) == "table"
            for _, s in ipairs(fine and out or {}) do
                if s.number < 1 or s.number > 999999 or #s.title ~= 8 or s.month > 12 or s.hour > 23 or #s.temps ~= 4 then fine = false end
                if not pcall(NS.session_detail, s, 600) or not pcall(NS.session_line, s, "x") then fine = false end
            end
            if fine then sane = sane + 1 end
        end
        for _, f in ipairs({ NS.parse_now, NS.parse_boot, NS.parse_sens, NS.parse_log }) do
            if not pcall(f, text) then errors = errors + 1 end
        end
    end
    eq(errors, 0, "errors from 1,500 damaged files")
    eq(sane, 1500, "damaged files that gave only sane sessions")
    for round = 1, 300 do
        local text = REAL["now.txt"]
        local at = rnd(#text)
        text = string.sub(text, 1, at - 1) .. string.char(rnd(256) - 1) .. string.sub(text, at + rnd(3))
        local ok, n = pcall(NS.parse_now, text)
        check(ok and (n == nil or pcall(NS.now_detail, n, "x", 600)), "a damaged now.txt, round " .. round)
    end
    for round = 1, 600 do
        local text = now_with_points(1 + rnd(60), rnd(4) == 1)
        local at = rnd(#text)
        text = string.sub(text, 1, at - 1) .. string.char(rnd(256) - 1) .. string.sub(text, at + rnd(3))
        local ok, n = pcall(NS.parse_now, text)
        local fine = ok and (n == nil or (#n.points <= 60 and pcall(NS.now_detail, n, "x", 600)))
        if fine and n ~= nil and #n.points > 0 then
            local ok2, lines = pcall(NS.history_lines, n, "x", 600)
            fine = ok2 and #lines >= 10 + #n.points
        end
        check(fine, "a damaged now.txt with points, round " .. round)
    end
    eq(NS.parse_now(""), nil, "an empty now.txt")
    eq(NS.parse_now(nil), nil, "no now.txt")
    eq(NS.parse_boot("NSBOOT1 fails=2 boots=000017  \r\n").fails, 2, "boot: two fails")
    eq(NS.parse_boot("garbage"), nil, "boot: garbage")
    eq(table.concat(NS.parse_sens("NSSENS1 try=0 off=5 ok=A      \r\n").off, ","), "temperatures,wired network", "sensors off by bit")
    eq(table.concat(NS.parse_sens("NSSENS1 try=2 off=F ok=0      \r\n").off, ","), "temperatures,memory,wired network,wireless network", "all sensors off")
end

---------------------------------------------------------------------------
-- 4. System Monitor: past games and the clock
---------------------------------------------------------------------------

begin("past games")
do
    local env = console()
    env.time = { Hour = 10, Minute = 47 }
    -- os.date gives this computer's UTC, so whatever the script guesses is
    -- turned down here and the clock is chosen by hand.
    local asked = false
    env.auto = function(kind, title, items)
        if title == "System Monitor" then
            if asked then return BACK end
            asked = true
            return "Past games"
        end
        if title == "Clock" then
            for _, b in ipairs(items) do
                if b == "Choose another" then return "Choose another" end
            end
            return "Choose"
        end
        if title == "How far ahead of UTC is your clock?" then return "UTC+10:00" end
        if title == "Past games" then
            if env.seen_list then return BACK end
            env.seen_list = true
            return 1
        end
        return 1
    end
    check(open_monitor(env), "the script ran: " .. tostring(env.error))
    local list = last_list(env, "Past games")
    eq(#list.lines, 1, "one game listed")
    eq(list.lines[1], "27 Dec, 10:19 AM  WeatherGuru 360, 26 min", "its line")
    local box = last_box(env, "WeatherGuru 360")
    has(box.text, "27 Dec 2026, 10:19 AM, played 26 min", "its detail")
    has(box.text, "GPU: 72 C on average, 73 C at the most", "its temperatures")
    has(env.get(BASE .. "settings.txt") or "", "offset=600", "the clock was saved")
    has(env.get(BASE .. "names.txt") or "", "57473336|\\apps\\weatherguru360\\default.xex|WeatherGuru 360", "names kept for Main.lua")
    hold(env, "past games")

    -- A second visit does not ask about the clock again.
    env.dialogs, env.log, env.seen_list, asked = {}, {}, nil, false
    check(open_monitor(env), "second visit ran")
    local asked_clock = false
    for _, d in ipairs(env.dialogs) do
        if d.title == "Clock" then asked_clock = true end
    end
    check(not asked_clock, "the clock is asked about once only")
    eq(last_list(env, "Past games").lines[1], "27 Dec, 10:19 AM  WeatherGuru 360, 26 min", "same line")
    hold(env, "past games again")

    -- "Show UTC" is respected and nothing is saved.
    env = console()
    env.answer(L("Past games"), B("Show UTC"), L(1), B("OK"), BACK, BACK)
    check(open_monitor(env), "UTC run")
    eq(last_list(env, "Past games").lines[1], "27 Dec, 00:19 UTC  WeatherGuru 360, 26 min", "times in UTC")
    eq(env.get(BASE .. "settings.txt"), nil, "no clock saved")
    eq(#env.answers, 0, "every answer was used")
    hold(env, "past games in UTC")

    -- No recorder files at all.
    env = console()
    for name in pairs(REAL) do env.files[string.lower(REC .. name)] = nil end
    env.snapshot[REC .. "log.txt"], env.snapshot[REC .. "sens.txt"], env.snapshot[REC .. "games.txt"], env.snapshot[REC .. "now.txt"] = nil, nil, nil, nil
    env.answer(L("Past games"), L("Last 10 minutes of the last game"), B("OK"), L("Recorder status"), B("Close"), BACK)
    check(open_monitor(env), "run with no recorder files: " .. tostring(env.error))
    has(last_list(env, "Past games").empty, "No games recorded yet.", "nothing to list")
    has(last_box(env, "Last 10 minutes of the last game").text, "Nothing saved yet.", "no reading")
    has(last_box(env, "Recorder status").text, "The recorder has not run yet.", "status says so")
    eq(#env.answers, 0, "every answer was used")
    hold(env, "no recorder files")

    -- The database gives nothing: names come from the file kept last time, then from paths.
    env = console()
    env.put(BASE .. "settings.txt", "toast=1\r\noffset=600\r\n")
    env.put(BASE .. "names.txt", "57473336|\\apps\\weatherguru360\\default.xex|WeatherGuru 360\r\n")
    env.sql_broken = true
    env.answer(L("Past games"), BACK, BACK)
    check(open_monitor(env), "run without the database")
    eq(last_list(env, "Past games").lines[1], "27 Dec, 10:19 AM  WeatherGuru 360, 26 min", "name from names.txt")
    hold(env, "no database, names kept")
    env = console()
    env.put(BASE .. "settings.txt", "toast=1\r\noffset=600\r\n")
    env.sql_broken = "error"
    env.answer(L("Past games"), BACK, L("Choose games to record"), BACK)
    check(open_monitor(env), "run with a database that fails")
    eq(last_list(env, "Past games").lines[1], "27 Dec, 10:19 AM  weatherguru360, 26 min", "name from the path")
    has(last_list(env, "Choose games to record").empty, "no games", "no games to choose from")
    hold(env, "database failing")

    -- Right now and the last reading
    env = console()
    env.put(BASE .. "settings.txt", "toast=1\r\noffset=600\r\n")
    env.answer(L("Right now"), B("Refresh"), B("Close"), L("Last 10 minutes of the last game"), B("OK"), BACK)
    check(open_monitor(env), "right now")
    has(last_box(env, "Right now").text, "CPU: 41.5 C\nGPU: 43.2 C\nRAM: 40.0 C\nCase: 33.8 C", "live temperatures")
    has(last_box(env, "Right now").text, "Memory used by the dashboard: 180 of 512 MB", "live memory")
    has(last_box(env, "Last 10 minutes of the last game").text, "Taken 27 Dec 2026, 10:43 AM, 24 min into WeatherGuru 360", "last reading")
    eq(#env.answers, 0, "every answer was used")
    has(last_box(env, "Last 10 minutes of the last game").text, "has no ten minutes with it", "an older file says so")
    hold(env, "right now")

    -- The newer recorder's file: the last ten minutes as a list that scrolls.
    env = console()
    env.put(BASE .. "settings.txt", "toast=1\r\noffset=600\r\n")
    env.put(REC .. "now.txt", now_with_points(60))
    env.snapshot[REC .. "now.txt"] = now_with_points(60)
    env.answer(L("Last 10 minutes of the last game"), L(3), L(40), BACK, BACK)
    check(open_monitor(env), "the last ten minutes: " .. tostring(env.error))
    local list = last_list(env, "Last 10 minutes of the last game")
    eq(#list.lines, 74, "the last ten minutes: 74 lines")
    eq(list.lines[1], "Up to 27 Dec 2026, 10:43 AM, 24 min into WeatherGuru 360", "the last ten minutes: heading")
    eq(list.lines[15], "0:00 ago  70.0  68.0  64.5  45.1 C  460 MB  160.2 / 20.4 kB/s", "the last ten minutes: newest point")
    eq(#env.answers, 0, "every answer was used")
    hold(env, "the last ten minutes")
end

---------------------------------------------------------------------------
-- 5. System Monitor: choosing games
---------------------------------------------------------------------------

begin("choose games")
do
    local env = console()
    env.answer(L("Choose games to record"), L("Harissa64"), B("Turn on"), BACK, BACK)
    check(open_monitor(env), "ran: " .. tostring(env.error))
    local first = env.dialogs[2] or { lines = {} }
    eq(table.concat(first.lines, ";"), "[off]  Harissa64;[off]  HarissaCube;[off]  Health Coach / x360-app-template;" ..
        "[off]  PCSXR360 2.1.1b;[off]  SwanStation;[on, set up by hand]  WeatherGuru 360", "the list at first")
    eq(env.get(SIDE .. "48413632.ini"), lib().ini_text("48413632"), "Harissa64's settings file")
    has(last_list(env, "Choose games to record").lines[1], "[on]  Harissa64", "now shown as on")
    eq(#env.answers, 0, "every answer was used")
    hold(env, "turning a game on")

    -- Off again: the file is gone, and nothing else is.
    env.dialogs, env.log = {}, {}
    env.answer(L("Choose games to record"), L("Harissa64"), BACK, BACK)
    check(open_monitor(env), "ran")
    eq(env.get(SIDE .. "48413632.ini"), nil, "the settings file is gone")
    has(last_list(env, "Choose games to record").lines[1], "[off]  Harissa64", "shown as off")
    hold(env, "turning a game off")

    -- Cancel changes nothing.
    env = console()
    env.answer(L("Choose games to record"), L("SwanStation"), B("Cancel"), L("SwanStation"), BACK, BACK, BACK)
    check(open_monitor(env), "ran")
    eq(env.get(SIDE .. "58535353.ini"), nil, "nothing written on Cancel or Back")
    local changes = 0
    for _, e in ipairs(env.log) do
        if string.find(e.key, "sideloading", 1, true) then changes = changes + 1 end
    end
    eq(changes, 0, "SideLoading was not touched")
    hold(env, "cancelling")

    -- The file made by hand is explained and left alone.
    env = console()
    env.answer(L("Choose games to record"), L("WeatherGuru 360"), B("OK"), BACK, BACK)
    check(open_monitor(env), "ran")
    has(last_box(env, "WeatherGuru 360").text, "this script didn't make", "explained")
    eq(env.get(SIDE .. "57473336.ini"), HAND_INI, "left alone")
    hold(env, "the file made by hand")

    -- Another add-on's file is left alone too.
    env = console()
    local other = "[DllConfig]\r\nTitleID = 0x48413632\r\nModuleVersion = \"*.*.*.*\"\r\nFileName = \"FPSCounter.xex\"\r\n"
    env.put(SIDE .. "48413632.ini", other)
    env.answer(L("Choose games to record"), L("Harissa64"), B("OK"), BACK, BACK)
    check(open_monitor(env), "ran")
    has(env.dialogs[2].lines[1], "[other add-on]  Harissa64", "shown as another add-on's")
    eq(env.get(SIDE .. "48413632.ini"), other, "left alone")
    hold(env, "another add-on's file")

    -- No recorder in the folder: nothing is written.
    env = console()
    env.files[string.lower(SIDE .. "NightsilkStats.xex")] = nil
    env.snapshot[SIDE .. "NightsilkStats.xex"] = nil
    env.answer(L("Choose games to record"), L("Harissa64"), B("OK"), BACK, BACK)
    check(open_monitor(env), "ran")
    has(last_box(env, "Not turned on").text, "Copy it there first. Nothing was changed.", "says the recorder is missing")
    eq(env.get(SIDE .. "48413632.ini"), nil, "nothing written")
    hold(env, "recorder missing")

    -- A write that goes wrong leaves nothing behind, whichever way it goes wrong.
    for _, how in ipairs({ "refuse", "garbage", "empty" }) do
        env = console()
        env.write_fails[string.lower(SIDE .. "48413632.ini")] = how
        env.answer(L("Choose games to record"), L("Harissa64"), B("Turn on"), B("OK"), BACK, BACK)
        check(open_monitor(env), "ran")
        eq(env.get(SIDE .. "48413632.ini"), nil, "write went wrong (" .. how .. "): nothing left behind")
        has(last_box(env, "Not turned on").text, "not left behind", "write went wrong (" .. how .. "): said so")
        eq(#env.answers, 0, "every answer was used")
        hold(env, "a write that went wrong: " .. how)
    end
    -- ...and if the bad file can't be deleted either, the user is told where it is.
    env = console()
    env.write_fails[string.lower(SIDE .. "48413632.ini")] = "garbage"
    env.delete_fails[string.lower(SIDE .. "48413632.ini")] = true
    env.answer(L("Choose games to record"), L("Harissa64"), B("Turn on"), B("OK"), BACK, BACK)
    check(open_monitor(env), "ran")
    has(last_box(env, "Not turned on").text, "Please delete it yourself:\n" .. SIDE .. "48413632.ini", "told where the bad file is")
    hold(env, "a bad file that can't be deleted")

    -- Aurora turning line ends into two bytes itself: the file on disk is the same.
    env = console()
    env.text_mode = true
    env.answer(L("Choose games to record"), L("Harissa64"), B("Turn on"), BACK, BACK)
    check(open_monitor(env), "ran")
    eq(env.get(SIDE .. "48413632.ini"), lib().ini_text("48413632"), "same bytes on disk when Aurora adds the second byte itself")
    eq(env.get(BASE .. "probe.txt"), nil, "the four-byte test file is gone")
    hold(env, "line ends added by Aurora")
    -- No way to ask a file's size: still written and checked by reading back.
    env = console()
    env.no_sizes = true
    env.answer(L("Choose games to record"), L("Harissa64"), B("Turn on"), BACK, BACK)
    check(open_monitor(env), "ran")
    eq(env.get(SIDE .. "48413632.ini"), lib().ini_text("48413632"), "written without file sizes")
    hold(env, "no file sizes")
    env = console()
    env.bad_sizes = true
    env.answer(L("Choose games to record"), L("Harissa64"), B("Turn on"), BACK, BACK)
    check(open_monitor(env), "ran")
    eq(env.get(SIDE .. "48413632.ini"), lib().ini_text("48413632"), "written when Aurora gives a size of 0 for everything")
    hold(env, "file sizes that mean nothing")
    -- The four-byte test file can't be written, and Aurora adds the second byte itself:
    -- the size shows the file is wrong, so it is not left behind.
    env = console()
    env.text_mode = true
    env.write_fails[string.lower(BASE .. "probe.txt")] = "refuse"
    env.answer(L("Choose games to record"), L("Harissa64"), B("Turn on"), B("OK"), BACK, BACK)
    check(open_monitor(env), "ran")
    eq(env.get(SIDE .. "48413632.ini"), nil, "a file with doubled line ends is not left behind")
    hold(env, "line ends that can't be found out")

    -- Programs that must never get a settings file.
    env = console()
    env.rows = {
        { Id = 1, TitleId = 0, TitleName = "Homebrew", Directory = "\\apps\\homebrew", Executable = "default.xex" },
        { Id = 2, TitleId = -131067, TitleName = "Xbox Dashboard", Directory = "\\x", Executable = "dash.xex" },
        { Id = 3, TitleId = 305419896, TitleName = "Aurora", Directory = "\\apps\\aurora", Executable = "aurora.xex" },
        { Id = 4, TitleId = 4294967295, TitleName = "Odd", Directory = "\\apps\\odd", Executable = "default.xex" },
        { Id = 5, TitleId = 305419897, TitleName = "", Directory = "\\games\\fine game", Executable = "default.xex" },
    }
    env.auto = function(kind, title, items)
        env.count = (env.count or 0) + 1
        if env.count > 40 then return BACK end
        if title == "System Monitor" then return "Choose games to record" end
        if title == "Choose games to record" then
            env.turn = (env.turn or 0) + 1
            if env.turn > #items then env.count = 100 return BACK end
            return env.turn
        end
        return 1
    end
    check(open_monitor(env), "ran: " .. tostring(env.error))
    local made = {}
    for key in pairs(env.files) do
        if string.find(key, "sideloading", 1, true) and string.find(key, "%.ini$") then made[#made + 1] = key end
    end
    table.sort(made)
    eq(table.concat(made, ";"), string.lower(SIDE .. "12345679.ini;" .. SIDE .. "57473336.ini;" .. SIDE .. "sideload.ini"),
        "only the ordinary game got a settings file")
    has(table.concat(last_list(env, "Choose games to record").lines, ";"), "[on]  fine game", "a game with no name is shown by its folder")
    hold(env, "programs that can't be recorded")
end

---------------------------------------------------------------------------
-- 6. System Monitor: status, pause, the guard, settings
---------------------------------------------------------------------------

begin("status")
do
    local env = console()
    env.put(BASE .. "settings.txt", "toast=1\r\noffset=600\r\n")
    env.answer(L("Recorder status"), B("Close"), BACK)
    check(open_monitor(env), "ran: " .. tostring(env.error))
    eq(last_box(env, "Recorder status").text, "Recorder file: in place\nGames set to be recorded: 1\nRecording: on\n" ..
        "Times loaded into a game: 4. Last: 27 Dec, 10:20 AM, WeatherGuru 360\nGames on file: 1\nSensors: all four answer", "the status")
    eq(last_box(env, "Recorder status").buttons[1], "Pause", "the switch offered")
    hold(env, "status")

    -- Pause, then resume.
    env.dialogs, env.log = {}, {}
    env.answer(L("Recorder status"), B("Pause"), B("Close"), BACK)
    check(open_monitor(env), "ran")
    check(env.get(REC .. "off.txt") ~= nil, "pausing makes off.txt")
    has(last_box(env, "Recorder status").text, "Recording: paused here", "shown as paused")
    hold(env, "pause")
    env.dialogs, env.log = {}, {}
    env.answer(L("Recorder status"), B("Resume"), B("Close"), BACK)
    check(open_monitor(env), "ran")
    eq(env.get(REC .. "off.txt"), nil, "resuming deletes off.txt")
    has(last_box(env, "Recorder status").text, "Recording: on", "shown as on")
    hold(env, "resume")

    -- The guard has tripped: explained, and switched back on with the count kept.
    env = console()
    env.put(REC .. "boot.txt", "NSBOOT1 fails=2 boots=000017  \r\n")
    env.answer(L("Recorder status"), B("Switch back on"), B("Close"), BACK)
    check(open_monitor(env), "ran")
    has(env.dialogs[2].text, "Recording: switched itself off.", "the guard is explained")
    eq(env.get(REC .. "boot.txt"), "NSBOOT1 fails=0 boots=000017  \r\n", "boot.txt after switching back on")
    has(last_box(env, "Recorder status").text, "Recording: on", "shown as on")
    hold(env, "guard reset")
    env = console()
    env.put(REC .. "boot.txt", "NSBOOT1 fails=2 boots=000017  \r\n")
    env.write_fails[string.lower(REC .. "boot.txt")] = "refuse"
    env.answer(L("Recorder status"), B("Switch back on"), B("OK"), B("Close"), BACK)
    check(open_monitor(env), "ran")
    eq(env.get(REC .. "boot.txt"), "NSBOOT1 fails=2 boots=000017  \r\n", "boot.txt untouched when the write is refused")
    eq(#env.answers, 0, "the failure was reported")
    hold(env, "guard reset refused")

    -- Sensors switched off, and a missing recorder.
    env = console()
    env.put(REC .. "sens.txt", "NSSENS1 try=0 off=9 ok=6      \r\n")
    env.snapshot[REC .. "sens.txt"] = env.get(REC .. "sens.txt")
    env.files[string.lower(SIDE .. "NightsilkStats.xex")] = nil
    env.snapshot[SIDE .. "NightsilkStats.xex"] = nil
    env.answer(L("Recorder status"), B("Close"), BACK)
    check(open_monitor(env), "ran")
    has(last_box(env, "Recorder status").text, "Sensors switched off after a freeze: temperatures, wireless network", "sensors named")
    has(last_box(env, "Recorder status").text, "NightsilkStats.xex is missing", "missing recorder named")
    hold(env, "sensors off")

    -- Settings: the summary switch and the clock.
    env = console()
    env.answer(L("Settings"), L("Summary"), L("Clock"), L("UTC+9:30"), BACK, BACK)
    check(open_monitor(env), "ran")
    eq(env.get(BASE .. "settings.txt"), "toast=0\r\noffset=570\r\n", "settings saved")
    has(last_list(env, "Settings").lines[1], "Clock: UTC+9:30", "clock shown")
    has(last_list(env, "Settings").lines[2], "Summary when you come back from a game: off", "summary shown as off")
    hold(env, "settings")
    env = console()
    env.put(BASE .. "starting.txt", "left behind")
    env.answer(L("Settings"), L("Summary"), B("Switch back on"), BACK, BACK)
    check(open_monitor(env), "ran")
    has(env.dialogs[2].lines[2], "switched itself off", "the start-up part is shown as switched off")
    eq(env.get(BASE .. "starting.txt"), nil, "switching back on deletes starting.txt")
    hold(env, "start-up part switched back on")
end

---------------------------------------------------------------------------
-- 7. System Monitor: the ticker, with its backup and undo
---------------------------------------------------------------------------

begin("ticker")
do
    -- This console: no web server, so nothing may change.
    local env = console()
    env.answer(L("Show past games along the bottom"), B("OK"), BACK)
    check(open_monitor(env), "ran: " .. tostring(env.error))
    has(last_box(env, "Bottom strip").text, "nothing was changed", "says nothing was changed")
    eq(env.get(STRIP), nil, "no ticker file left behind")
    eq(env.get(BASE .. "old_ticker.txt"), nil, "no backup made")
    eq(env.feeds[1].Url, STOCK_FEED, "Aurora's ticker address untouched")
    eq(#env.http, 2, "both addresses were tried")
    eq(env.restarted, 0, "no restart")
    hold(env, "ticker without a web server")

    -- A console where NOVA's web server answers.
    env = console()
    env.web = true
    env.put(BASE .. "settings.txt", "toast=1\r\noffset=600\r\n")
    env.answer(L("Show past games along the bottom"), B("Later"), BACK)
    check(open_monitor(env), "ran")
    eq(env.feeds[1].Url, "http://127.0.0.1:9999/nightsilk.xml", "ticker address changed")
    eq(env.get(BASE .. "old_ticker.txt"), "1|" .. STOCK_FEED, "the old address was kept")
    has(env.get(STRIP) or "", "Last game, 27 Dec, 10:19 AM: WeatherGuru 360, 26 min", "the ticker's text")
    hold(env, "ticker on")
    -- On twice: the backup still holds the original.
    env.dialogs, env.log = {}, {}
    env.answer(L("Show past games along the bottom"), B("Restart"), BACK)
    check(open_monitor(env), "ran")
    eq(env.get(BASE .. "old_ticker.txt"), "1|" .. STOCK_FEED, "the backup is still the original")
    eq(env.restarted, 1, "restart when asked")
    hold(env, "ticker on twice")
    -- Undo: exactly as before.
    env.dialogs, env.log = {}, {}
    env.answer(L("Put Aurora's own ticker back"), B("Later"), BACK)
    check(open_monitor(env), "ran")
    eq(env.feeds[1].Url, STOCK_FEED, "the original address is back")
    eq(env.get(BASE .. "old_ticker.txt"), nil, "the backup is gone")
    eq(env.get(STRIP), nil, "the ticker file is gone")
    hold(env, "ticker off")
    -- Undo with nothing to undo.
    env.dialogs, env.log = {}, {}
    env.answer(L("Put Aurora's own ticker back"), B("OK"), BACK)
    check(open_monitor(env), "ran")
    has(last_box(env, "Ticker").text, "hasn't been changed by this script", "nothing to undo")
    eq(#env.log, 0, "nothing touched")
    hold(env, "ticker off with nothing to undo")

    -- An address with a quote in it survives on and off.
    env = console()
    env.web = true
    env.feeds[1].Url = "http://example.com/it's.xml"
    env.answer(L("Show past games along the bottom"), B("Later"), L("Put Aurora's own ticker back"), B("Later"), BACK)
    check(open_monitor(env), "ran")
    eq(env.feeds[1].Url, "http://example.com/it's.xml", "an address with a quote comes back whole")
    hold(env, "ticker with a quote")

    -- No ticker in Aurora's settings; a backup that can't be written.
    env = console()
    env.web = true
    env.feeds = {}
    env.answer(L("Show past games along the bottom"), B("OK"), BACK)
    check(open_monitor(env), "ran")
    eq(env.get(STRIP), nil, "no ticker set up: nothing written")
    hold(env, "no ticker set up")
    env = console()
    env.web = true
    env.write_fails[string.lower(BASE .. "old_ticker.txt")] = "refuse"
    env.answer(L("Show past games along the bottom"), B("OK"), BACK)
    check(open_monitor(env), "ran")
    eq(env.feeds[1].Url, STOCK_FEED, "no backup, so no change")
    eq(env.get(STRIP), nil, "no backup, so no ticker file")
    hold(env, "backup can't be written")
end

---------------------------------------------------------------------------
-- 8. Main.lua, when Aurora starts
---------------------------------------------------------------------------

begin("Main.lua")
do
    -- Back from the recorded game: one notification, once.
    local env = console()
    env.put(BASE .. "names.txt", "57473336|\\apps\\weatherguru360\\default.xex|WeatherGuru 360\r\n")
    env.on_note = function()
        check(env.get(BASE .. "starting.txt") ~= nil, "starting.txt is there while the notification is shown")
        check(env.get(BASE .. "seen.txt") ~= nil, "the game is marked as told before the notification is shown")
    end
    check(start_aurora(env), "Aurora started: " .. tostring(env.error))
    eq(#env.notes, 1, "one notification")
    eq(env.notes[1], "WeatherGuru 360, 26 min: CPU 75 C and GPU 73 C at the most, memory 463 of 512 MB, 879 MB down", "what it says")
    eq(env.get(BASE .. "starting.txt"), nil, "starting.txt is gone afterwards")
    eq(env.get(STRIP), nil, "the ticker file is never made here")
    has(table.concat(env.printed, "\n"), "Nightsilk stats: told about game 1", "Aurora's log line")
    has(table.concat(env.printed, "\n"), "Main.lua done!", "the rest of Main.lua ran")
    hold(env, "first start")
    env.log, env.notes, env.printed = {}, {}, {}
    check(start_aurora(env), "second start")
    eq(#env.notes, 0, "no second notification for the same game")
    has(table.concat(env.printed, "\n"), "Nightsilk stats: nothing new", "says nothing new")
    local writes = 0
    for _, e in ipairs(env.log) do
        if e.key ~= string.lower(BASE .. "starting.txt") and e.key ~= string.lower(BASE .. "probe.txt") then writes = writes + 1 end
    end
    eq(writes, 0, "a start with nothing new writes nothing but its guard")
    hold(env, "second start")
    -- A longer line for the same game (it was still running) and then a new game.
    env.put(REC .. "games.txt", games_file({ session(1, { seconds = 1620 }), session(2, { title = "48413632", hour = 3, image = "disk0\\Partition1\\emulators\\harissa64\\default.xex" }) }))
    env.snapshot[REC .. "games.txt"] = env.get(REC .. "games.txt")
    env.log, env.notes = {}, {}
    check(start_aurora(env), "third start")
    eq(#env.notes, 1, "a new game is told")
    has(env.notes[1] or "", "harissa64, 26 min", "named from its path when the list doesn't have it")
    hold(env, "new game")

    -- A start-up Lua with no maths library, like the one that lists scripts.
    env = console()
    local maths = math
    math = nil
    local started = start_aurora(env)
    math = maths
    check(started, "started with no maths library")
    eq(#env.notes, 1, "the notification still comes with no maths library")
    has(table.concat(env.printed, "\n"), "Nightsilk stats: told about game 1", "and its log line")
    hold(env, "no maths library at start")

    -- Without names.txt the folder name is used.
    env = console()
    check(start_aurora(env), "started")
    has(env.notes[1] or "", "weatherguru360, 26 min", "the folder's name")
    hold(env, "no names kept")

    -- Switched off in Settings: silent.
    env = console()
    env.put(BASE .. "settings.txt", "toast=0\r\n")
    check(start_aurora(env), "started")
    eq(#env.notes, 0, "no notification when switched off")
    eq(env.get(BASE .. "seen.txt"), nil, "nothing kept")
    hold(env, "summary off")

    -- The ticker file exists: brought up to date. It doesn't: never made.
    env = console()
    env.put(STRIP, "old text")
    env.put(BASE .. "settings.txt", "toast=0\r\noffset=600\r\n")
    check(start_aurora(env), "started")
    has(env.get(STRIP) or "", "Last game, 27 Dec, 10:19 AM: weatherguru360, 26 min", "the ticker's text was updated")
    has(table.concat(env.printed, "\n"), "ticker updated", "said so")
    hold(env, "ticker updated at start")

    -- The guard: starting.txt left behind means do nothing at all.
    env = console()
    env.put(BASE .. "starting.txt", "left behind")
    env.put(STRIP, "old text")
    check(start_aurora(env), "started")
    eq(#env.notes, 0, "nothing shown")
    eq(#env.log, 0, "nothing written")
    eq(env.get(STRIP), "old text", "ticker untouched")
    has(table.concat(env.printed, "\n"), "switched off, because an earlier start did not finish", "says why")
    has(table.concat(env.printed, "\n"), "Main.lua done!", "the rest of Main.lua ran")
    hold(env, "guard set")

    -- Not installed, a broken shared file, a folder that can't be written, no file functions.
    env = console()
    env.files[string.lower(BASE .. "NightsilkLib.lua")] = nil
    env.snapshot[BASE .. "NightsilkLib.lua"] = nil
    check(start_aurora(env), "started without System Monitor")
    eq(#env.log, 0, "nothing written")
    has(table.concat(env.printed, "\n"), "System Monitor is not installed", "says so")
    env = console()
    env.put(BASE .. "NightsilkLib.lua", "this is not Lua (")
    env.snapshot[BASE .. "NightsilkLib.lua"] = env.get(BASE .. "NightsilkLib.lua")
    check(start_aurora(env), "started with a broken shared file")
    eq(#env.notes, 0, "nothing shown")
    eq(env.get(BASE .. "starting.txt"), nil, "starting.txt removed after a Lua error")
    has(table.concat(env.printed, "\n"), "Nightsilk stats: stopped:", "the error is in Aurora's log")
    has(table.concat(env.printed, "\n"), "Main.lua done!", "the rest of Main.lua ran")
    hold(env, "broken shared file")
    env = console()
    env.write_fails[string.lower(BASE .. "starting.txt")] = "refuse"
    check(start_aurora(env), "started with a folder that can't be written")
    eq(#env.notes, 0, "nothing shown")
    has(table.concat(env.printed, "\n"), "could not write in its folder, so did nothing", "says so")
    env = console()
    FileSystem = nil
    check(start_aurora(env), "started with no file functions")
    has(table.concat(env.printed, "\n"), "no file functions here", "says so")
    has(table.concat(env.printed, "\n"), "Main.lua done!", "the rest of Main.lua ran")

    -- A notification that throws, and one that isn't there.
    env = console()
    rawset(Script, "ShowNotification", function() error("no notifications yet") end)
    check(start_aurora(env), "started with a notification that throws")
    eq(env.get(BASE .. "starting.txt"), nil, "starting.txt removed")
    has(table.concat(env.printed, "\n"), "Main.lua done!", "the rest of Main.lua ran")
    hold(env, "notification throws")
    env = console()
    Script = nil
    check(start_aurora(env), "started with no Script functions")
    eq(env.get(BASE .. "starting.txt"), nil, "starting.txt removed")

    -- The recorder's guard has tripped: said once per time it trips.
    env = console()
    env.put(REC .. "boot.txt", "NSBOOT1 fails=2 boots=000009  \r\n")
    check(start_aurora(env), "started")
    eq(#env.notes, 2, "the game and the guard")
    has(env.notes[2] or "", "switched itself off after two short runs", "the guard notice")
    env.notes, env.log = {}, {}
    check(start_aurora(env), "started again")
    eq(#env.notes, 0, "not repeated")
    env.put(REC .. "boot.txt", "NSBOOT1 fails=0 boots=000012  \r\n")
    check(start_aurora(env), "started after it was switched back on")
    env.put(REC .. "boot.txt", "NSBOOT1 fails=2 boots=000015  \r\n")
    env.notes = {}
    check(start_aurora(env), "started after it tripped again")
    eq(#env.notes, 1, "said again when it trips again")
    hold(env, "guard notice")
end

---------------------------------------------------------------------------
-- 9. Random use: many runs of both scripts on random consoles
---------------------------------------------------------------------------

begin("random use")
do
    local runs, errors = 0, 0
    local own_files = { "settings.txt", "names.txt", "seen.txt", "old_ticker.txt", "starting.txt" }
    local function junk()
        local n, out = rnd(200), {}
        for i = 1, n do out[i] = string.char(rnd(256) - 1) end
        return table.concat(out)
    end
    for round = 1, 1200 do
        local env = console()
        -- A random console
        if rnd(3) == 1 then
            local list = {}
            for i = 1, rnd(30) do
                list[i] = session(rnd(999999), { title = string.format("%08X", rnd(2147483647)), seconds = rnd(99999), hour = rnd(24) - 1, day = rnd(28) })
            end
            env.put(REC .. "games.txt", games_file(list))
        end
        for _, name in ipairs({ "boot.txt", "log.txt", "sens.txt", "games.txt", "now.txt" }) do
            local dice = rnd(12)
            if dice == 1 then env.files[string.lower(REC .. name)] = nil end
            if dice == 2 then env.put(REC .. name, junk()) end
            if dice == 3 then env.put(REC .. name, string.sub(REAL[name], 1, rnd(#REAL[name]))) end
        end
        if rnd(4) == 1 then env.put(REC .. "boot.txt", string.format("NSBOOT1 fails=%d boots=%06d  \r\n", rnd(4) - 1, rnd(999999))) end
        if rnd(6) == 1 then env.put(REC .. "off.txt", "x") end
        for _, name in ipairs(own_files) do
            local dice = rnd(10)
            if dice == 1 then env.put(BASE .. name, junk()) end
            if dice == 2 and name == "settings.txt" then env.put(BASE .. name, "toast=" .. (rnd(2) - 1) .. "\r\noffset=" .. (rnd(1600) - 800) .. "\r\n") end
            if dice == 3 and name == "old_ticker.txt" then env.put(BASE .. name, "1|" .. STOCK_FEED) end
        end
        if rnd(5) == 1 then env.put(STRIP, junk()) end
        if rnd(4) == 1 then env.put(SIDE .. "48413632.ini", rnd(2) == 1 and junk() or lib().ini_text("48413632")) end
        if rnd(8) == 1 then env.files[string.lower(SIDE .. "NightsilkStats.xex")] = nil end
        env.web = rnd(3) == 1
        env.text_mode = rnd(5) == 1
        -- Without file sizes the script cannot tell which way Aurora ends lines,
        -- so that pair is left out: there it writes what it is given.
        env.no_sizes = not env.text_mode and rnd(5) == 1
        env.bad_sizes = not env.text_mode and rnd(8) == 1
        if rnd(6) == 1 then env.sql_broken = rnd(2) == 1 and true or "error" end
        if rnd(6) == 1 then env.feeds = {} end
        if rnd(6) == 1 then env.time = { Hour = rnd(24) - 1, Minute = rnd(60) - 1 } end
        if rnd(8) == 1 then
            env.rows[#env.rows + 1] = { Id = 99, TitleId = rnd(3) == 1 and 0 or -rnd(2147483647), TitleName = junk(), Directory = junk(), Executable = junk() }
        end
        -- Writes and deletes that go wrong, anywhere
        local places = { BASE .. "settings.txt", BASE .. "names.txt", BASE .. "seen.txt", BASE .. "old_ticker.txt", BASE .. "starting.txt",
            BASE .. "probe.txt", REC .. "off.txt", REC .. "boot.txt", STRIP, SIDE .. "48413632.ini", SIDE .. "58535353.ini", SIDE .. "1ced2911.ini" }
        for _, place in ipairs(places) do
            local dice = rnd(14)
            if dice <= 3 then env.write_fails[string.lower(place)] = ({ "refuse", "garbage", "empty" })[dice] end
            if rnd(14) == 1 then env.delete_fails[string.lower(place)] = true end
        end
        env.snapshot = {}
        for _, path in ipairs(PROTECTED) do env.snapshot[path] = env.get(path) end
        local before = {}
        for key, text in pairs(env.files) do
            if string.find(key, "sideloading", 1, true) then before[key] = text end
        end

        -- Random use
        local shown = 0
        env.auto = function(kind, title, items)
            shown = shown + 1
            if shown > 60 or rnd(7) == 1 then return BACK end
            return rnd(#items)
        end
        local ok
        if round % 3 == 0 then
            ok = start_aurora(env)
            check(#env.notes <= 2, "at most two notifications at a start")
            for _, e in ipairs(env.log) do
                local name = string.sub(e.key, #BASE + 1)
                check(e.key == string.lower(STRIP) or (string.sub(e.key, 1, #BASE) == string.lower(BASE) and
                    (name == "seen.txt" or name == "starting.txt" or name == "probe.txt")), "Main.lua wrote only its own three files and the ticker: " .. e.path)
                if e.key == string.lower(STRIP) then check(e.existed, "Main.lua never makes the ticker file") end
            end
        else
            ok = open_monitor(env)
        end
        runs = runs + 1
        if not ok then
            errors = errors + 1
            if errors <= 5 then real_print("round " .. round .. ": " .. tostring(env.error)) end
        end
        hold(env, "random round " .. round)
        -- Whatever happened: a settings file that was there is as it was unless it was the script's own,
        -- and one that is new is exactly the script's own file, unless the user was told to delete it.
        local told = false
        for _, d in ipairs(env.dialogs) do
            if d.kind == "box" and string.find(d.text, "Please delete it yourself", 1, true) then told = true end
        end
        local NS = lib()
        for key, text in pairs(env.files) do
            if string.find(key, "sideloading", 1, true) and before[key] == nil then
                local title = string.upper(string.match(key, "(%x%x%x%x%x%x%x%x)%.ini$") or "")
                check(told or text == NS.ini_text(title), "round " .. round .. ": a new settings file is exactly the script's own: " .. key)
            end
        end
        for key, text in pairs(before) do
            local now = env.files[key]
            check(told or now == text or (now == nil and string.sub(text, 1, #MARK) == MARK),
                "round " .. round .. ": a settings file that was there is untouched, or was the script's own and is gone: " .. key)
        end
    end
    eq(errors, 0, "errors in " .. runs .. " random runs")
end

real_print(string.format("%s: %d passed, %d failed", _VERSION, passed, failed))
os.exit(failed == 0 and 0 or 1)
