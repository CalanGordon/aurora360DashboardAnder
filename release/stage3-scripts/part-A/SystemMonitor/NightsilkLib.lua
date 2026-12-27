-- Nightsilk Stats: what the System Monitor script and Main.lua share.
--
-- The recorder (NightsilkStats.xex) runs inside games and keeps small text
-- files in Hdd1:\Nightsilk\. It never runs while Aurora is on screen, so
-- everything Aurora shows is read from those files here.
--
-- This file changes nothing when it is loaded. Its functions write only:
--   - files in this script's own folder,
--   - off.txt and boot.txt in Hdd1:\Nightsilk\,
--   - <title id>.ini files in Hdd1:\PeerPressure\SideLoading\ that it made
--     itself (they begin with NS.MARK),
--   - Game:\Plugins\WebRoot\nightsilk.xml, the ticker's text.
-- Plain Lua only, so it runs the same on Lua 5.1 to 5.4.
--
-- Nothing here uses Lua's maths library, and no library at all is touched
-- while the file loads. Aurora reads each script once in a bare Lua to
-- list it, and that Lua has no maths library: a script that touches one
-- while loading is left off the list.

local NS = {}

NS.REC = "Hdd1:\\Nightsilk\\"
NS.SIDE = "Hdd1:\\PeerPressure\\SideLoading\\"
NS.DLL = "NightsilkStats.xex"
NS.STRIP = "Game:\\Plugins\\WebRoot\\nightsilk.xml"
NS.MARK = "; Nightsilk Stats: made by the System Monitor script."

local function floor(x) return x - x % 1 end
local function least(a, b) if a < b then return a end return b end
NS.floor = floor

---------------------------------------------------------------------------
-- Files. Every call is wrapped: an error from Aurora means "didn't work".
---------------------------------------------------------------------------

function NS.exists(path)
    local ok, r = pcall(FileSystem.FileExists, path)
    return ok and r == true
end

function NS.read(path)
    if not NS.exists(path) then return nil end
    local ok, text = pcall(FileSystem.ReadFile, path)
    if not ok or type(text) ~= "string" or #text == 0 then return nil end
    return text
end

local function size_of(path)
    if type(FileSystem.GetFileSize) ~= "function" then return nil end
    local ok, n = pcall(FileSystem.GetFileSize, path)
    if ok and type(n) == "number" then return n end
    return nil
end

-- Whether Aurora writes text as it is given ("binary") or turns each line
-- end into two bytes itself ("text"). Found out once, with a four-byte
-- file in the script's own folder (NS.dir), so that every file this
-- script writes ends its lines the way the recorder and PeerPressure
-- wrote theirs. The second answer is whether file sizes can be believed:
-- not when Aurora gives no size, or a size the test file cannot have.
local mode, sizes = nil, true

function NS.line_mode()
    if mode ~= nil then return mode, sizes end
    if NS.dir == nil then return "unknown", true end
    local path = NS.dir .. "probe.txt"
    local found, believe = "unknown", true
    local ok, r = pcall(FileSystem.WriteFile, path, "a\r\nb")
    local back = NS.read(path)
    if ok and r ~= false and back ~= nil and string.gsub(back, "\r", "") == "a\nb" then
        local n = size_of(path)
        if n == 4 then found = "binary" elseif n == 5 then found = "text" else believe = false end
        -- Remembered only when the test file was written and reads back
        -- right: then the answer will not change.
        mode, sizes = found, believe
    end
    pcall(FileSystem.DeleteFile, path)
    return found, believe
end

local function plain(text)
    return (string.gsub(text, "\r", ""))
end

-- Writes, then checks: true only when the file reads back as the text
-- and, where its size can be believed, has exactly as many bytes.
function NS.write(path, text)
    local how, believe = NS.line_mode()
    local data = how == "text" and plain(text) or text
    local ok, r = pcall(FileSystem.WriteFile, path, data)
    if not ok or r == false then return false end
    local back = NS.read(path)
    if back == nil or plain(back) ~= plain(text) then return false end
    local n = size_of(path)
    if believe and n ~= nil and n ~= #text then return false end
    return true
end

function NS.delete(path)
    if not NS.exists(path) then return true end
    pcall(FileSystem.DeleteFile, path)
    return not NS.exists(path)
end

---------------------------------------------------------------------------
-- Small helpers
---------------------------------------------------------------------------

local function int(text)
    if text == nil then return 0 end
    return floor(tonumber(text, 10) or 0)
end

local function trim(text)
    return (string.gsub(string.gsub(text, "^%s+", ""), "%s+$", ""))
end

-- A whole number as text, whatever kind of number Lua holds it as.
local function whole(n)
    return string.format("%d", floor((tonumber(n) or 0) + 0.5))
end
NS.whole = whole

function NS.hex8(n)
    local digits, out = "0123456789ABCDEF", ""
    n = floor(tonumber(n) or 0)
    if n < 0 then n = n + 4294967296 end
    for _ = 1, 8 do
        local d = floor(n % 16)
        out = string.sub(digits, d + 1, d + 1) .. out
        n = floor(n / 16)
    end
    return out
end

function NS.length_text(seconds)
    local minutes = floor((tonumber(seconds) or 0) / 60)
    if minutes < 60 then return whole(minutes) .. " min" end
    return whole(floor(minutes / 60)) .. " h " .. string.format("%02d", floor(minutes % 60)) .. " min"
end

function NS.size_text(kb)
    kb = tonumber(kb) or 0
    if kb < 1024 then return whole(kb) .. " kB" end
    if kb < 1024 * 1024 then return whole(kb / 1024) .. " MB" end
    return string.format("%.1f", kb / (1024 * 1024)) .. " GB"
end

---------------------------------------------------------------------------
-- Dates. The recorder stores UTC; offset is minutes ahead of UTC, or nil
-- when it isn't known, and then times are shown as UTC and say so.
---------------------------------------------------------------------------

-- Days since 1 January 1970.
function NS.days(y, m, d)
    if m <= 2 then y = y - 1 end
    local era = floor(y / 400)
    local yoe = y - era * 400
    local mp = (m + 9) % 12
    local doy = floor((153 * mp + 2) / 5) + d - 1
    local doe = yoe * 365 + floor(yoe / 4) - floor(yoe / 100) + doy
    return era * 146097 + doe - 719468
end

function NS.civil(z)
    z = z + 719468
    local era = floor(z / 146097)
    local doe = z - era * 146097
    local yoe = floor((doe - floor(doe / 1460) + floor(doe / 36524) - floor(doe / 146096)) / 365)
    local y = yoe + era * 400
    local doy = doe - (365 * yoe + floor(yoe / 4) - floor(yoe / 100))
    local mp = floor((5 * doy + 2) / 153)
    local d = doy - floor((153 * mp + 2) / 5) + 1
    local m = mp < 10 and mp + 3 or mp - 9
    if m <= 2 then y = y + 1 end
    return y, m, d
end

-- t has year, month, day, hour, minute. Returns the same, moved by minutes.
function NS.shift(t, minutes)
    local total = NS.days(t.year, t.month, t.day) * 1440 + t.hour * 60 + t.minute + (minutes or 0)
    local day = floor(total / 1440)
    local rest = total - day * 1440
    local y, m, d = NS.civil(day)
    return { year = y, month = m, day = d, hour = floor(rest / 60), minute = floor(rest % 60) }
end

local MONTHS = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" }

-- "27 Dec, 10:19 AM", or "27 Dec, 00:19 UTC" when the offset isn't known.
function NS.when_text(t, offset, with_year)
    if t == nil or t.year == 0 then return "date unknown" end
    local l = NS.shift(t, offset or 0)
    local day = whole(l.day) .. " " .. (MONTHS[l.month] or "?")
    if with_year then day = day .. " " .. whole(l.year) end
    if offset == nil then
        return day .. ", " .. string.format("%02d:%02d", l.hour, l.minute) .. " UTC"
    end
    return day .. ", " .. whole((l.hour + 11) % 12 + 1) .. ":" .. string.format("%02d", l.minute) .. (l.hour < 12 and " AM" or " PM")
end

function NS.offset_text(offset)
    if offset == nil then return "not set (times shown in UTC)" end
    local a = offset < 0 and -offset or offset
    return "UTC" .. (offset < 0 and "-" or "+") .. whole(floor(a / 60)) .. ":" .. string.format("%02d", floor(a % 60))
end

-- Every offset in use, in minutes.
NS.OFFSETS = { -720, -660, -600, -570, -540, -480, -420, -360, -300, -240, -210, -180, -120, -60, 0,
    60, 120, 180, 210, 240, 270, 300, 330, 345, 360, 390, 420, 480, 525, 540, 570, 600, 630, 660, 720, 765, 780, 840 }

-- A guess at the offset from two clock readings (hour and minute each):
-- the console's own time and UTC. nil when either is missing.
function NS.guess_offset(local_hour, local_minute, utc_hour, utc_minute)
    local lh, lm, uh, um = tonumber(local_hour), tonumber(local_minute), tonumber(utc_hour), tonumber(utc_minute)
    if lh == nil or lm == nil or uh == nil or um == nil then return nil end
    local diff = (lh * 60 + lm) - (uh * 60 + um)
    diff = floor((diff + 7) / 15) * 15
    while diff > 720 do diff = diff - 1440 end
    while diff <= -720 do diff = diff + 1440 end
    return diff
end

---------------------------------------------------------------------------
-- The recorder's files
---------------------------------------------------------------------------

local GAME = "^G1|(%d%d%d%d%d%d)|(%x%x%x%x%x%x%x%x)|(%d%d%d%d)%-(%d%d)%-(%d%d) (%d%d):(%d%d):(%d%d)|(%d%d%d%d%d%d)|%u|" ..
    "(%d%d%d) (%d%d%d)|(%d%d%d) (%d%d%d)|(%d%d%d) (%d%d%d)|(%d%d%d) (%d%d%d)|" ..
    "(%d%d%d%d) (%d%d%d%d)|(%d%d%d%d%d%d%d%d%d)|(%d%d%d%d%d%d%d%d%d)|(.*)$"

local function good_date(t)
    if t.year == 0 and t.month == 0 and t.day == 0 then return true end
    return t.year >= 1970 and t.month >= 1 and t.month <= 12 and t.day >= 1 and t.day <= 31 and
        t.hour <= 23 and t.minute <= 59
end

-- One line of games.txt, or nil when it isn't a session's line.
function NS.parse_game_line(line)
    local c = { string.match(line, GAME) }
    if #c ~= 22 then return nil end
    local s = {
        number = int(c[1]), title = string.upper(c[2]),
        year = int(c[3]), month = int(c[4]), day = int(c[5]), hour = int(c[6]), minute = int(c[7]), second = int(c[8]),
        seconds = int(c[9]),
        temps = {},
        mem_peak = int(c[18]), mem_total = int(c[19]),
        down_kb = int(c[20]), up_kb = int(c[21]),
        image = trim(c[22]),
    }
    if s.number == 0 or not good_date(s) then return nil end
    for i = 0, 3 do
        s.temps[i + 1] = { average = int(c[10 + i * 2]), peak = int(c[11 + i * 2]) }
    end
    s.stamp = string.format("%s-%s-%s %s:%s:%s", c[3], c[4], c[5], c[6], c[7], c[8])
    return s
end

-- All of games.txt: the sessions, newest first.
function NS.parse_games(text)
    local by_number, list = {}, {}
    for line in string.gmatch(text or "", "[^\r\n]+") do
        local s = NS.parse_game_line(line)
        if s ~= nil then
            local old = by_number[s.number]
            if old == nil or s.seconds > old.seconds then by_number[s.number] = s end
        end
    end
    for _, s in pairs(by_number) do list[#list + 1] = s end
    table.sort(list, function(a, b) return a.number > b.number end)
    return list
end

-- now.txt: the last reading taken in a game, or nil.
-- One point of the last ten minutes, from its line of now.txt without the
-- leading "h|": SSSSSS|CCC.C|GGG.G|RRR.R|BBB.B|MMMM|DDDDDD.D|UUUUUU.U.
-- A value the recorder could not read is dashes and is left out here.
local function point_of(line)
    local f = {}
    for part in string.gmatch(line .. "|", "([^|]*)|") do f[#f + 1] = trim(part) end
    if #f ~= 8 or not string.match(f[1], "^%d%d%d%d%d%d$") then return nil end
    local p = { seconds = int(f[1]) }
    local t, all = {}, true
    for i = 1, 4 do
        local a, b = string.match(f[i + 1], "^(%d%d%d)%.(%d)$")
        if a ~= nil then t[i] = int(a) + int(b) / 10 else all = false end
    end
    if all then p.temps = t end
    if string.match(f[6], "^%d%d%d%d$") then p.mem = int(f[6]) end
    local d1, d2 = string.match(f[7], "^(%d%d%d%d%d%d)%.(%d)$")
    local u1, u2 = string.match(f[8], "^(%d%d%d%d%d%d)%.(%d)$")
    if d1 ~= nil and u1 ~= nil then p.down, p.up = int(d1) + int(d2) / 10, int(u1) + int(u2) / 10 end
    return p
end

-- now.txt: the latest reading taken in a game and, from the recorder that
-- keeps them, the points of the ten minutes before it (oldest first).
function NS.parse_now(text)
    text = text or ""
    local boots, y, mo, d, h, mi, se, run = string.match(text, "^NSNOW1 #(%d+) (%d%d%d%d)%-(%d%d)%-(%d%d) (%d%d):(%d%d):(%d%d)Z run=(%d+) s")
    if boots == nil then return nil end
    local n = { year = int(y), month = int(mo), day = int(d), hour = int(h), minute = int(mi), second = int(se), run = int(run) }
    if not good_date(n) then return nil end
    local title, record, session = string.match(text, "\ntitle=(%x%x%x%x%x%x%x%x) record=(%d) session=(%d+)")
    n.title, n.record, n.session = string.upper(title or "00000000"), int(record), int(session)
    n.image = trim(string.match(text, "\nimg=([^\r\n]*)") or "")
    if string.sub(n.image, 1, 8) == "\\Device\\" then n.image = string.sub(n.image, 9) end
    local a1, a2, b1, b2, c1, c2, d1, d2 = string.match(text, "\ntemp cpu=(%d+)%.(%d) gpu=(%d+)%.(%d) ram=(%d+)%.(%d) case=(%d+)%.(%d)")
    if a1 ~= nil then
        n.temps = { int(a1) + int(a2) / 10, int(b1) + int(b2) / 10, int(c1) + int(c2) / 10, int(d1) + int(d2) / 10 }
    end
    local used, total = string.match(text, "\nmem used=(%d+) total=(%d+) MB")
    if used ~= nil then n.mem_used, n.mem_total = int(used), int(total) end
    local s1, s2, s3, s4 = string.match(text, "\nspeed down=(%d+)%.(%d) up=(%d+)%.(%d) kB/s")
    if s1 ~= nil then n.down, n.up = int(s1) + int(s2) / 10, int(s3) + int(s4) / 10 end
    n.points = {}
    for line in string.gmatch(text, "\nh|([^\r\n]*)") do
        local p = point_of(line)
        local before = n.points[#n.points]
        -- Points run forward in time; anything else is damage and ends the list.
        if p == nil or #n.points >= 60 or (before ~= nil and p.seconds <= before.seconds) then break end
        n.points[#n.points + 1] = p
    end
    return n
end

-- boot.txt: failed starts in a row and starts in all, or nil.
function NS.parse_boot(text)
    local fails, boots = string.match(text or "", "^NSBOOT1 fails=(%d) boots=(%d%d%d%d%d%d)")
    if fails == nil then return nil end
    return { fails = int(fails), boots = int(boots) }
end

-- The 32 bytes of boot.txt, exactly as the recorder writes them.
function NS.boot_text(fails, boots)
    return string.format("NSBOOT1 fails=%d boots=%06d  \r\n", floor(fails), floor(boots))
end

local SENSORS = { "temperatures", "memory", "wired network", "wireless network" }

-- sens.txt: the names of the sensors that are switched off, or nil.
function NS.parse_sens(text)
    local trying, off = string.match(text or "", "^NSSENS1 try=(%d) off=(%x) ok=%x")
    if trying == nil then return nil end
    local bits, names = tonumber(off, 16), {}
    for i = 1, 4 do
        if floor(bits / 2 ^ (i - 1)) % 2 == 1 then names[#names + 1] = SENSORS[i] end
    end
    return { off = names, trying = int(trying) }
end

-- log.txt: the newest start, or nil.
function NS.parse_log(text)
    local best = nil
    for number, y, mo, d, h, mi, rest in string.gmatch(text or "", "#(%d%d%d%d%d%d) (%d%d%d%d)%-(%d%d)%-(%d%d) (%d%d):(%d%d):%d%dZ NS stage%d ok([^\r\n]*)") do
        local e = { number = int(number), year = int(y), month = int(mo), day = int(d), hour = int(h), minute = int(mi) }
        if good_date(e) and (best == nil or e.number > best.number) then
            e.image = trim(string.match(rest, "img=(.*)$") or "")
            if string.sub(e.image, 1, 8) == "\\Device\\" then e.image = string.sub(e.image, 9) end
            best = e
        end
    end
    return best
end

---------------------------------------------------------------------------
-- Game names, from Aurora's own list
---------------------------------------------------------------------------

-- rows: what Sql.ExecuteFetchRows gives for ContentItems.
function NS.content_from_rows(rows)
    local list = {}
    if type(rows) ~= "table" then return list end
    for _, row in pairs(rows) do
        if type(row) == "table" and tonumber(row.TitleId) ~= nil then
            local dir, exe = tostring(row.Directory or ""), tostring(row.Executable or "")
            list[#list + 1] = {
                title = NS.hex8(tonumber(row.TitleId)),
                name = trim(tostring(row.TitleName or "")),
                tail = string.lower(dir .. "\\" .. exe),
                id = tonumber(row.Id) or 0,
            }
        end
    end
    table.sort(list, function(a, b)
        if a.name ~= b.name then return string.lower(a.name) < string.lower(b.name) end
        return a.id < b.id
    end)
    return list
end

-- A name from the path alone: the game's folder, or its file.
local function path_name(title, image)
    local parts = {}
    for part in string.gmatch(image or "", "[^\\]+") do parts[#parts + 1] = part end
    local file = parts[#parts]
    if file ~= nil and #parts >= 2 then
        local stem = string.gsub(file, "%.[Xx][Ee][Xx]$", "")
        if string.lower(stem) ~= "default" and stem ~= "" then return stem end
        local folder = parts[#parts - 1]
        local low = string.lower(folder)
        if #parts >= 3 and not string.find(low, "^partition%d") and not string.find(low, "^cdrom") and not string.find(low, "^harddisk") then
            return folder
        end
    end
    return "Title " .. title
end

-- The name Aurora shows for a recorded program. image is the end of its
-- path as the recorder kept it (48 characters at most).
function NS.name_of(title, image, content)
    local low = string.lower(image or "")
    local same = {}
    local function fits(c)
        local n = least(#low, #c.tail)
        return n >= 5 and string.sub(low, -n) == string.sub(c.tail, -n)
    end
    for _, c in ipairs(content or {}) do
        if c.title == title and c.name ~= "" then same[#same + 1] = c end
    end
    for _, c in ipairs(same) do
        if fits(c) then return c.name end
    end
    if #same == 1 then return same[1].name end
    -- No title to go by: a game whose whole path is the end of this one.
    if #same == 0 then
        for _, c in ipairs(content or {}) do
            if c.name ~= "" and #c.tail <= #low and fits(c) then return c.name end
        end
    end
    return path_name(title, image)
end

-- names.txt in the script's folder: Aurora's list, kept so Main.lua can
-- name games without asking the database.
function NS.save_names(dir, content)
    local lines = {}
    for _, c in ipairs(content) do
        local name = string.gsub(c.name, "[|\r\n]", "/")
        local tail = string.gsub(c.tail, "[|\r\n]", "/")
        lines[#lines + 1] = c.title .. "|" .. tail .. "|" .. name
    end
    return NS.write(dir .. "names.txt", table.concat(lines, "\r\n") .. "\r\n")
end

function NS.load_names(dir)
    local list = {}
    for title, tail, name in string.gmatch(NS.read(dir .. "names.txt") or "", "(%x%x%x%x%x%x%x%x)|([^|\r\n]*)|([^\r\n]*)") do
        list[#list + 1] = { title = string.upper(title), tail = tail, name = name, id = #list + 1 }
    end
    return list
end

---------------------------------------------------------------------------
-- Text for people
---------------------------------------------------------------------------

local PARTS = { "CPU", "GPU", "RAM", "Case" }

local function has_temps(s)
    for i = 1, 4 do
        if s.temps[i].peak > 0 then return true end
    end
    return false
end

-- One line about a session, for the ticker and the notification.
function NS.session_line(s, name)
    local text = name .. ", " .. NS.length_text(s.seconds)
    if has_temps(s) then
        text = text .. ": CPU " .. whole(s.temps[1].peak) .. " C and GPU " .. whole(s.temps[2].peak) .. " C at the most"
    end
    if s.mem_total > 0 then
        text = text .. ", memory " .. whole(s.mem_peak) .. " of " .. whole(s.mem_total) .. " MB"
    end
    if s.down_kb > 0 then text = text .. ", " .. NS.size_text(s.down_kb) .. " down" end
    return text
end

-- Everything about a session, for its own message box.
function NS.session_detail(s, offset)
    local lines = { NS.when_text(s, offset, true) .. ", played " .. NS.length_text(s.seconds), "" }
    if has_temps(s) then
        for i = 1, 4 do
            lines[#lines + 1] = PARTS[i] .. ": " .. whole(s.temps[i].average) .. " C on average, " .. whole(s.temps[i].peak) .. " C at the most"
        end
    else
        lines[#lines + 1] = "Temperatures were not recorded."
    end
    lines[#lines + 1] = ""
    if s.mem_total > 0 then
        lines[#lines + 1] = "Memory: " .. whole(s.mem_peak) .. " of " .. whole(s.mem_total) .. " MB at the most"
    else
        lines[#lines + 1] = "Memory was not recorded."
    end
    lines[#lines + 1] = "Network: " .. NS.size_text(s.down_kb) .. " down, " .. NS.size_text(s.up_kb) .. " up"
    lines[#lines + 1] = ""
    lines[#lines + 1] = "Title ID " .. s.title .. ". The length can be up to two minutes short."
    return table.concat(lines, "\n")
end

function NS.now_detail(n, name, offset)
    local lines = { "Taken " .. NS.when_text(n, offset, true) .. ", " .. NS.length_text(n.run) .. " into " .. name, "" }
    if n.temps ~= nil then
        for i = 1, 4 do
            lines[#lines + 1] = PARTS[i] .. ": " .. string.format("%.1f", n.temps[i]) .. " C"
        end
    else
        lines[#lines + 1] = "Temperatures were not read."
    end
    lines[#lines + 1] = ""
    if n.mem_used ~= nil then
        lines[#lines + 1] = "Memory used: " .. whole(n.mem_used) .. " of " .. whole(n.mem_total) .. " MB"
    end
    if n.down ~= nil then
        lines[#lines + 1] = "Network just then: " .. string.format("%.1f", n.down) .. " kB a second down, " .. string.format("%.1f", n.up) .. " up"
    end
    lines[#lines + 1] = ""
    lines[#lines + 1] = "The recorder saves this four minutes into a game and every second minute after. It is not a live reading."
    return table.concat(lines, "\n")
end

-- The lowest, highest and latest of one value over the points, or nil.
local function span(points, get)
    local low, high, last
    for _, p in ipairs(points) do
        local v = get(p)
        if v ~= nil then
            if low == nil or v < low then low = v end
            if high == nil or v > high then high = v end
            last = v
        end
    end
    return low, high, last
end

-- One whole number for each of the last ten minutes, oldest first: the
-- average of that minute's points. A minute with nothing read is "-".
local function by_minute(points, get)
    local newest = points[#points].seconds
    local sum, count = {}, {}
    for _, p in ipairs(points) do
        local v = get(p)
        local m = floor((newest - p.seconds) / 60)
        if v ~= nil and m >= 0 and m < 10 then
            sum[m] = (sum[m] or 0) + v
            count[m] = (count[m] or 0) + 1
        end
    end
    local out = {}
    for m = 9, 0, -1 do
        if count[m] ~= nil then
            out[#out + 1] = whole(sum[m] / count[m])
        elseif #out > 0 then
            out[#out + 1] = "-"
        end
    end
    return table.concat(out, " ")
end

local function one(v) return string.format("%.1f", v) end

-- The last ten minutes of a game as lines for a list: a summary, each
-- minute's averages, then every point, newest first. `n` is a parsed
-- now.txt with at least one point.
function NS.history_lines(n, name, offset)
    local points = n.points
    local newest = points[#points].seconds
    local lines = {
        "Up to " .. NS.when_text(n, offset, true) .. ", " .. NS.length_text(n.run) .. " into " .. name,
        whole(#points) .. " readings, one every 10 seconds",
    }
    for i = 1, 4 do
        local low, high, last = span(points, function(p) return p.temps and p.temps[i] end)
        if low ~= nil then
            lines[#lines + 1] = PARTS[i] .. ": " .. one(last) .. " C now, lowest " .. one(low) .. ", highest " .. one(high)
        else
            lines[#lines + 1] = PARTS[i] .. ": not read"
        end
    end
    local low, high, last = span(points, function(p) return p.mem end)
    if low ~= nil then
        lines[#lines + 1] = "Memory used: " .. whole(last) .. " MB now, lowest " .. whole(low) .. ", highest " .. whole(high)
    else
        lines[#lines + 1] = "Memory used: not read"
    end
    for _, way in ipairs({ { "down", "Network down" }, { "up", "Network up" } }) do
        low, high, last = span(points, function(p) return p[way[1]] end)
        if low ~= nil then
            lines[#lines + 1] = way[2] .. ": " .. one(last) .. " kB a second now, highest " .. one(high)
        else
            lines[#lines + 1] = way[2] .. ": not read"
        end
    end
    for i = 1, 4 do
        local row = by_minute(points, function(p) return p.temps and p.temps[i] end)
        if row ~= "" then lines[#lines + 1] = PARTS[i] .. " each minute, oldest first: " .. row end
    end
    lines[#lines + 1] = "Every 10 seconds, newest first: CPU, GPU, RAM, Case, memory, network down / up"
    for i = #points, 1, -1 do
        local p = points[i]
        local age = newest - p.seconds
        local text = whole(floor(age / 60)) .. ":" .. string.format("%02d", floor(age % 60)) .. " ago  "
        if p.temps ~= nil then
            text = text .. one(p.temps[1]) .. "  " .. one(p.temps[2]) .. "  " .. one(p.temps[3]) .. "  " .. one(p.temps[4]) .. " C"
        else
            text = text .. "no temperatures"
        end
        text = text .. "  " .. (p.mem ~= nil and (whole(p.mem) .. " MB") or "no memory")
        text = text .. "  " .. (p.down ~= nil and (one(p.down) .. " / " .. one(p.up) .. " kB/s") or "no network")
        lines[#lines + 1] = text
    end
    return lines
end

local function xml(text)
    text = string.gsub(text, "[^\32-\126]", "?")
    text = string.gsub(text, "&", "&amp;")
    text = string.gsub(text, "<", "&lt;")
    text = string.gsub(text, ">", "&gt;")
    return text
end

-- The ticker's text: the last three games. NIGHTSILK-OK is how the script
-- recognises its own file when it reads it back through Aurora.
function NS.ticker_xml(sessions, content, offset)
    local items = {}
    for i = 1, least(3, #sessions) do
        local s = sessions[i]
        local text = (i == 1 and "Last game, " or "Before that, ") .. NS.when_text(s, offset) .. ": " ..
            NS.session_line(s, NS.name_of(s.title, s.image, content))
        items[#items + 1] = text
    end
    if #items == 0 then items[1] = "No games recorded yet" end
    local out = { '<?xml version="1.0" encoding="UTF-8"?>\r\n<rss version="2.0"><channel><title>Xbox stats</title>' ..
        "<link>http://127.0.0.1/</link><description>NIGHTSILK-OK</description>" }
    for _, text in ipairs(items) do
        out[#out + 1] = "<item><title>" .. xml(text) .. "</title><link>http://127.0.0.1/</link><description>" .. xml(text) .. "</description></item>"
    end
    out[#out + 1] = "</channel></rss>\r\n"
    return table.concat(out)
end

---------------------------------------------------------------------------
-- Per-game settings files for PeerPressure
---------------------------------------------------------------------------

function NS.ini_path(title)
    return NS.SIDE .. string.lower(title) .. ".ini"
end

-- The last three comment-free lines and the two comments above them are
-- the file that loaded the recorder on the console; only the first two
-- lines are new.
function NS.ini_text(title)
    return NS.MARK .. "\r\n" ..
        "; Loads " .. NS.DLL .. " (in this same folder) into one game.\r\n" ..
        "; ModuleVersion is needed: without it PeerPressure never matches the entry.\r\n" ..
        "; Delete this file to stop it loading.\r\n" ..
        "[DllConfig]\r\n" ..
        "TitleID = 0x" .. string.upper(title) .. "\r\n" ..
        'ModuleVersion = "*.*.*.*"\r\n' ..
        'FileName = "' .. NS.DLL .. '"\r\n'
end

-- What a game's settings file is: "off" (there is none), "on" (this script
-- made it), "hand" (someone else's, loading the recorder) or "other"
-- (someone else's, loading something else).
function NS.ini_state(text)
    if text == nil then return "off" end
    if string.sub(text, 1, #NS.MARK) == NS.MARK then return "on" end
    local want = string.lower(NS.DLL)
    for line in string.gmatch(text, "[^\r\n]+") do
        if not string.find(line, "^%s*;") and string.find(string.lower(line), want, 1, true) then return "hand" end
    end
    return "other"
end

-- Whether the recorder may be pointed at a program at all.
function NS.can_record(title, tail, name)
    local low = string.lower((tail or "") .. " " .. (name or ""))
    if not string.find(title, "^%x%x%x%x%x%x%x%x$") then return false, "It has no title ID." end
    if title == "00000000" or title == "FFFFFFFF" then return false, "It has no title ID, and PeerPressure finds a game's settings by that number." end
    if string.sub(title, 1, 4) == "FFFE" then return false, "It is part of the console's own software." end
    if string.find(low, "aurora", 1, true) or string.find(low, "\\peerpressure\\", 1, true) or string.find(low, "dashboard", 1, true) then
        return false, "It is a dashboard. The console starts into it, so the recorder is never loaded there."
    end
    return true
end

-- Aurora's list as one entry per title ID, since PeerPressure goes by that.
function NS.game_list(content)
    local by_title, list = {}, {}
    for _, c in ipairs(content or {}) do
        local g = by_title[c.title]
        if g == nil then
            g = { title = c.title, names = {}, ok = true }
            by_title[c.title] = g
            list[#list + 1] = g
        end
        g.names[#g.names + 1] = c.name ~= "" and c.name or path_name(c.title, c.tail)
        local ok, why = NS.can_record(c.title, c.tail, c.name)
        if not ok then g.ok, g.why = false, why end
    end
    for _, g in ipairs(list) do g.name = table.concat(g.names, " / ") end
    table.sort(list, function(a, b)
        if a.name ~= b.name then return string.lower(a.name) < string.lower(b.name) end
        return a.title < b.title
    end)
    return list
end

---------------------------------------------------------------------------
-- The script's own small files
---------------------------------------------------------------------------

-- settings.txt: offset (minutes ahead of UTC, or absent) and toast (0/1).
function NS.load_settings(dir)
    local text = NS.read(dir .. "settings.txt") or ""
    local offset = tonumber(string.match(text, "offset=(%-?%d+)"))
    if offset ~= nil and (offset < -720 or offset > 840) then offset = nil end
    return { offset = offset, toast = string.match(text, "toast=(%d)") ~= "0" }
end

function NS.save_settings(dir, settings)
    local text = "toast=" .. (settings.toast and "1" or "0") .. "\r\n"
    if settings.offset ~= nil then text = text .. "offset=" .. whole(settings.offset) .. "\r\n" end
    return NS.write(dir .. "settings.txt", text)
end

---------------------------------------------------------------------------
-- What Main.lua does when Aurora starts, which is also each time a game
-- is left. Returns a line for Aurora's log.
---------------------------------------------------------------------------

local function notify(text)
    if type(Script) == "table" and type(Script.ShowNotification) == "function" then
        pcall(Script.ShowNotification, text)
    end
end

function NS.at_start(dir)
    local did = {}
    local settings = NS.load_settings(dir)
    local sessions = NS.parse_games(NS.read(NS.REC .. "games.txt") or "")
    local content = NS.load_names(dir)

    -- The ticker's text: updated if the file is there, never created here.
    if NS.exists(NS.STRIP) then
        local ok = NS.write(NS.STRIP, NS.ticker_xml(sessions, content, settings.offset))
        did[#did + 1] = ok and "ticker updated" or "ticker not updated"
    end

    if settings.toast then
        local seen = NS.read(dir .. "seen.txt") or ""
        local seen_session = string.match(seen, "session=([^\r\n]*)") or ""
        local seen_guard = string.match(seen, "guard=([^\r\n]*)") or ""
        local newest = sessions[1]
        local key = newest and (whole(newest.number) .. " " .. newest.stamp) or seen_session
        local boot = NS.parse_boot(NS.read(NS.REC .. "boot.txt"))
        local tripped = boot ~= nil and boot.fails >= 2
        local guard = tripped and whole(boot.boots) or ""
        local tell_session = newest ~= nil and key ~= seen_session
        local tell_guard = tripped and guard ~= seen_guard
        -- Saved first, so a start that goes wrong here is not repeated.
        if (tell_session or tell_guard or guard ~= seen_guard) and
            NS.write(dir .. "seen.txt", "session=" .. key .. "\r\nguard=" .. guard .. "\r\n") then
            if tell_session then
                notify(NS.session_line(newest, NS.name_of(newest.title, newest.image, content)))
                did[#did + 1] = "told about game " .. whole(newest.number)
            end
            if tell_guard then
                notify("Nightsilk recorder switched itself off after two short runs. System Monitor can switch it back on.")
                did[#did + 1] = "told about the guard"
            end
        end
    end
    if #did == 0 then return "nothing new" end
    return table.concat(did, ", ")
end

return NS
