scriptTitle = "System Monitor"
scriptAuthor = "Nightsilk"
scriptVersion = 3
scriptDescription = "Past games with their temperatures, memory and network use, as recorded by Nightsilk Stats while they ran. Also chooses which games are recorded. Runs on the Xbox only."
scriptIcon = "icon.png"
scriptPermissions = { "http", "filesystem", "sql" }

-- Nothing above or below runs anything while this file loads: Aurora reads
-- it once in a bare Lua just to list the script. The shared file is loaded
-- when the script is opened, in main().
local NS = nil

local OLD_FILE = "old_ticker.txt"      -- the ticker address that was there before
local LOCK = "starting.txt"            -- left behind when Main.lua's part did not finish

local function base() return Script.GetBasePath() end

local function say(title, text) Script.ShowMessageBox(title, text, "OK") end

-- The button pressed (1, 2, ...), or 0 when the box was backed out of.
local function ask(title, text, ...)
    local r = Script.ShowMessageBox(title, text, ...)
    if r == nil or r.Canceled then return 0 end
    return tonumber(r.Button) or 0
end

-- The line chosen (1, 2, ...), or nil when the list was backed out of.
local function pick(title, empty, lines)
    local r = Script.ShowPopupList(title, empty, lines)
    if r == nil or r.Canceled or r.Selected == nil then return nil end
    local n = tonumber(r.Selected.Key)
    if n == nil or lines[n] == nil then return nil end
    return n
end

---------------------------------------------------------------------------
-- Aurora's own list of games, for names
---------------------------------------------------------------------------

local known = nil

-- Asked for once each time the script is opened. The names are also kept
-- in names.txt, for Main.lua and for when the database gives nothing.
local function content()
    if known ~= nil then return known end
    local ok, rows = pcall(Sql.ExecuteFetchRows, "SELECT Id, TitleId, TitleName, Directory, Executable FROM ContentItems")
    known = (ok and type(rows) == "table") and NS.content_from_rows(rows) or {}
    if #known > 0 then
        NS.save_names(base(), known)
    else
        known = NS.load_names(base())
    end
    return known
end

---------------------------------------------------------------------------
-- The clock. The recorder stores UTC, so the script asks once how far
-- ahead of UTC this console is.
---------------------------------------------------------------------------

local function guess()
    local ok, t = pcall(Aurora.GetTime)
    if not ok or type(t) ~= "table" or type(os) ~= "table" or type(os.date) ~= "function" then return nil end
    local ok2, u = pcall(os.date, "!*t")
    if not ok2 or type(u) ~= "table" then return nil end
    return NS.guess_offset(t.Hour, t.Minute, u.hour, u.min)
end

local function chooseClock(settings)
    local lines, at = {}, nil
    for i, offset in ipairs(NS.OFFSETS) do
        lines[i] = NS.offset_text(offset)
        if offset == settings.offset then at = i end
    end
    if at ~= nil then lines[at] = lines[at] .. "  (now)" end
    local n = pick("How far ahead of UTC is your clock?", "", lines)
    if n == nil then return false end
    settings.offset = NS.OFFSETS[n]
    if not NS.save_settings(base(), settings) then
        say("Clock", "Couldn't save the setting, so times stay as they were.")
        return false
    end
    return true
end

-- The offset to show times with. Asks the first time; nil means UTC.
local function clock()
    local settings = NS.load_settings(base())
    if settings.offset ~= nil then return settings.offset end
    local g = guess()
    local intro = "The recorder saves times in UTC. To show them in your own time, the script needs to know how far ahead of UTC your clock is. Change it here when the clocks change.\n\n"
    if g ~= nil then
        local b = ask("Clock", intro .. "My guess from the console's clock: " .. NS.offset_text(g) .. ".", "Use that", "Choose another", "Show UTC")
        if b == 1 then
            settings.offset = g
            NS.save_settings(base(), settings)
        elseif b == 2 then
            chooseClock(settings)
        end
    else
        if ask("Clock", intro .. "I can't tell from the console's clock.", "Choose", "Show UTC") == 1 then chooseClock(settings) end
    end
    return settings.offset
end

---------------------------------------------------------------------------
-- Right now
---------------------------------------------------------------------------

local function round(v) return NS.floor((tonumber(v) or 0) + 0.5) end

local function memory()
    local ok, m = pcall(Aurora.GetMemoryInfo)
    if not ok or type(m) ~= "table" then return 0, 0 end
    local used, total = tonumber(m.Used) or 0, tonumber(m.Total) or 0
    if total > 1048576 then used, total = used / 1048576, total / 1048576 end
    return round(used), round(total)
end

local function live()
    while true do
        local ok, t = pcall(Aurora.GetTemperatures)
        if not ok or type(t) ~= "table" then t = {} end
        local used, total = memory()
        local text = string.format("CPU: %.1f C\nGPU: %.1f C\nRAM: %.1f C\nCase: %.1f C",
            tonumber(t.CPU) or 0, tonumber(t.GPU) or 0, tonumber(t.RAM) or 0, tonumber(t.BRD) or 0)
        if total > 0 then text = text .. string.format("\n\nMemory used by the dashboard: %d of %d MB", used, total) end
        local ok2, ip = pcall(Aurora.GetIPAddress)
        if ok2 and type(ip) == "string" and ip ~= "" then text = text .. "\nNetwork address: " .. ip end
        if ask("Right now", text, "Refresh", "Close") ~= 1 then return end
    end
end

---------------------------------------------------------------------------
-- Past games
---------------------------------------------------------------------------

local function pastGames()
    local sessions = NS.parse_games(NS.read(NS.REC .. "games.txt") or "")
    local offset = #sessions > 0 and clock() or nil
    local names, lines, list = content(), {}, {}
    for i, s in ipairs(sessions) do
        list[i] = NS.name_of(s.title, s.image, names)
        lines[i] = NS.when_text(s, offset) .. "  " .. list[i] .. ", " .. NS.length_text(s.seconds)
    end
    while true do
        local n = pick("Past games", "No games recorded yet. A game gets a line once it has run for three minutes with the recorder loaded. See \"Choose games to record\".", lines)
        if n == nil then return end
        say(list[n], NS.session_detail(sessions[n], offset))
    end
end

local function lastReading()
    local n = NS.parse_now(NS.read(NS.REC .. "now.txt"))
    if n == nil then
        say("Last 10 minutes of the last game", "Nothing saved yet. The recorder saves a reading four minutes into a game.")
        return
    end
    local name, offset = NS.name_of(n.title, n.image, content()), clock()
    if #n.points == 0 then
        -- A file from the recorder before it kept the ten minutes.
        say("Last 10 minutes of the last game", NS.now_detail(n, name, offset) ..
            "\n\nThis reading has no ten minutes with it. The newer NightsilkStats.xex keeps them.")
        return
    end
    -- A list, because it scrolls. Choosing a line does nothing.
    local lines = NS.history_lines(n, name, offset)
    while pick("Last 10 minutes of the last game", "", lines) ~= nil do end
end

---------------------------------------------------------------------------
-- Choose games to record: one small settings file per game, in
-- PeerPressure's SideLoading folder, made and removed here.
---------------------------------------------------------------------------

local TAGS = { on = "[on]  ", off = "[off]  ", hand = "[on, set up by hand]  ", other = "[other add-on]  " }

local function turnOn(g)
    if not NS.exists(NS.SIDE .. NS.DLL) then
        say("Not turned on", NS.DLL .. " is not in Hdd1:\\PeerPressure\\SideLoading. Copy it there first. Nothing was changed.")
        return
    end
    local b = ask("Record " .. g.name .. "?",
        "The recorder will be loaded into this game each time it starts, and takes about half a megabyte of its memory.\n\n" ..
        "It has only been tried in a few programs. If this one misbehaves afterwards, come back here and turn it off.",
        "Turn on", "Cancel")
    if b ~= 1 then return end
    local path = NS.ini_path(g.title)
    if NS.exists(path) then
        say("Not turned on", "A settings file for this game appeared in the meantime. Nothing was changed.")
        return
    end
    if not NS.write(path, NS.ini_text(g.title)) then
        -- There was no file here a moment ago, so whatever is here now is this script's.
        if NS.delete(path) then
            say("Not turned on", "The settings file could not be written properly, so it was not left behind.")
        else
            say("Not turned on", "The settings file could not be written properly and could not be deleted either. Please delete it yourself:\n" .. path)
        end
    end
end

local function turnOff(g)
    local path = NS.ini_path(g.title)
    if NS.ini_state(NS.read(path)) ~= "on" then return end
    if not NS.delete(path) then
        say("Not turned off", "The settings file could not be deleted:\n" .. path)
    end
end

local function chooseGames()
    while true do
        local games = NS.game_list(content())
        local lines, states = {}, {}
        for i, g in ipairs(games) do
            states[i] = g.ok and NS.ini_state(NS.read(NS.ini_path(g.title))) or "no"
            lines[i] = (TAGS[states[i]] or "[can't]  ") .. g.name
        end
        local n = pick("Choose games to record", "Aurora's list has no games in it yet.", lines)
        if n == nil then return end
        local g, state = games[n], states[n]
        if state == "no" then
            say(g.name, "This one can't be recorded. " .. g.why)
        elseif state == "off" then
            turnOn(g)
        elseif state == "on" then
            turnOff(g)
        elseif state == "hand" then
            say(g.name, "This game is recorded through a settings file that this script didn't make, so the script leaves it alone. To stop recording it, delete this file yourself:\n" .. NS.ini_path(g.title))
        else
            say(g.name, "This game already has a settings file that loads a different add-on. The script leaves it alone, so the recorder can't be turned on here.")
        end
    end
end

---------------------------------------------------------------------------
-- Recorder status, with its two switches
---------------------------------------------------------------------------

local function status()
    while true do
        local offset = NS.load_settings(base()).offset
        local lines = {}
        local present = NS.exists(NS.SIDE .. NS.DLL)
        lines[#lines + 1] = present and "Recorder file: in place" or ("Recorder file: " .. NS.DLL .. " is missing from Hdd1:\\PeerPressure\\SideLoading")

        local count = 0
        for _, g in ipairs(NS.game_list(content())) do
            local state = g.ok and NS.ini_state(NS.read(NS.ini_path(g.title))) or "no"
            if state == "on" or state == "hand" then count = count + 1 end
        end
        lines[#lines + 1] = "Games set to be recorded: " .. NS.whole(count)

        local paused = NS.exists(NS.REC .. "off.txt")
        local boot = NS.parse_boot(NS.read(NS.REC .. "boot.txt"))
        local tripped = boot ~= nil and boot.fails >= 2
        local action
        if paused then
            lines[#lines + 1] = "Recording: paused here"
            action = "Resume"
        elseif tripped then
            lines[#lines + 1] = "Recording: switched itself off. Twice in a row a game ended between 30 seconds and two minutes after it started. That is the recorder's guard against a game it upsets, but leaving a game quickly twice sets it off too."
            action = "Switch back on"
        else
            lines[#lines + 1] = "Recording: on"
            action = "Pause"
        end

        if boot ~= nil then
            local last = NS.parse_log(NS.read(NS.REC .. "log.txt"))
            local text = "Times loaded into a game: " .. NS.whole(boot.boots)
            if last ~= nil then text = text .. ". Last: " .. NS.when_text(last, offset) .. ", " .. NS.name_of("", last.image, content()) end
            lines[#lines + 1] = text
        else
            lines[#lines + 1] = "The recorder has not run yet."
        end
        lines[#lines + 1] = "Games on file: " .. NS.whole(#NS.parse_games(NS.read(NS.REC .. "games.txt") or ""))

        local sens = NS.parse_sens(NS.read(NS.REC .. "sens.txt"))
        if sens ~= nil then
            lines[#lines + 1] = #sens.off == 0 and "Sensors: all four answer" or ("Sensors switched off after a freeze: " .. table.concat(sens.off, ", "))
        end

        if ask("Recorder status", table.concat(lines, "\n"), action, "Close") ~= 1 then return end

        if action == "Resume" then
            if not NS.delete(NS.REC .. "off.txt") then say("Recorder status", "off.txt could not be deleted.") end
        elseif action == "Pause" then
            pcall(FileSystem.CreateDirectory, "Hdd1:\\Nightsilk")
            if not NS.write(NS.REC .. "off.txt", "Made by System Monitor. While this file exists the recorder does nothing.\r\n") then
                NS.delete(NS.REC .. "off.txt")
                say("Recorder status", "off.txt could not be written, so recording is still on.")
            end
        elseif action == "Switch back on" then
            if not NS.write(NS.REC .. "boot.txt", NS.boot_text(0, boot.boots)) then
                say("Recorder status", "boot.txt could not be written. Deleting Hdd1:\\Nightsilk\\boot.txt by hand does the same.")
            end
        end
    end
end

---------------------------------------------------------------------------
-- Settings
---------------------------------------------------------------------------

local function settingsMenu()
    while true do
        local settings = NS.load_settings(base())
        local stuck = NS.exists(base() .. LOCK)
        local summary = "Summary when you come back from a game: " .. (stuck and "switched itself off" or (settings.toast and "on" or "off"))
        local n = pick("Settings", "", { "Clock: " .. NS.offset_text(settings.offset), summary })
        if n == nil then return end
        if n == 1 then
            chooseClock(settings)
        elseif stuck then
            if ask("Summary", "Aurora did not finish starting once while Main.lua's part was running, so that part switched itself off. If Aurora has been starting normally since, it can go back on.", "Switch back on", "Leave off") == 1 then
                if not NS.delete(base() .. LOCK) then say("Summary", LOCK .. " could not be deleted.") end
            end
        else
            settings.toast = not settings.toast
            if not NS.save_settings(base(), settings) then
                say("Summary", "Couldn't save the setting.")
            elseif settings.toast then
                say("Summary", "On. It needs the Main.lua from this package, and Settings > Security > Scripts > Run Main.lua On Boot ticked.")
            end
        end
    end
end

---------------------------------------------------------------------------
-- The ticker along the bottom. It reads its address from Aurora's own
-- settings: table RSSFeeds, columns Id, Url, Enabled.
---------------------------------------------------------------------------

local function feeds()
    local ok, rows = pcall(Sql.ExecuteFetchRows, "SELECT Id, Url, Enabled FROM RSSFeeds ORDER BY Id ASC")
    local out = {}
    if ok and type(rows) == "table" then
        for _, row in pairs(rows) do
            local id = type(row) == "table" and tonumber(row.Id) or nil
            if id ~= nil then out[#out + 1] = { Id = id, Url = tostring(row.Url or "") } end
        end
    end
    table.sort(out, function(a, b) return a.Id < b.Id end)
    return out
end

local function quote(text) return "'" .. string.gsub(text, "'", "''") .. "'" end

local function restart(text)
    if ask("Ticker", text .. "\n\nAurora needs a restart for this. Restart it now?", "Restart", "Later") == 1 then Aurora.Restart() end
end

-- An address where Aurora can really read the ticker's text on this console
local function findAddress()
    local hosts = { "127.0.0.1" }
    local ok, ip = pcall(Aurora.GetIPAddress)
    if ok and type(ip) == "string" and string.find(ip, "^%d+%.%d+%.%d+%.%d+$") and ip ~= "0.0.0.0" then hosts[2] = ip end
    for _, host in ipairs(hosts) do
        local url = "http://" .. host .. ":9999/nightsilk.xml"
        Script.SetStatus("Trying " .. host)
        local done, r = pcall(Http.Get, url)
        if done and type(r) == "table" and r.Success and type(r.OutputData) == "string" and string.find(r.OutputData, "NIGHTSILK-OK", 1, true) then return url end
    end
    return nil
end

local function tickerOn()
    local f = feeds()
    if #f == 0 then
        say("Bottom strip", "Aurora has no ticker set up in its settings, so nothing was changed.")
        return
    end
    local mine = NS.exists(NS.STRIP)
    local before = mine and NS.read(NS.STRIP) or nil
    local sessions = NS.parse_games(NS.read(NS.REC .. "games.txt") or "")
    local wrote = NS.write(NS.STRIP, NS.ticker_xml(sessions, content(), NS.load_settings(base()).offset))
    local url = wrote and findAddress() or nil
    if url == nil then
        if not mine then
            NS.delete(NS.STRIP)
        elseif before ~= nil then
            NS.write(NS.STRIP, before)
        end
        say("Bottom strip", "Aurora couldn't read the stats from NOVA's web server, so nothing was changed.\n\nThe strip needs Settings > Modules > NOVA loaded, with WebUI enabled on port 9999. NOVA does not load on a console running PeerPressure, and there the strip can't work.")
        return
    end
    if f[1].Url == url then restart("The bottom strip already shows your stats.") return end
    -- Keep the first original only, so turning this on twice can't lose it
    if NS.read(base() .. OLD_FILE) == nil then
        if not NS.write(base() .. OLD_FILE, NS.whole(f[1].Id) .. "|" .. f[1].Url) then
            NS.delete(base() .. OLD_FILE)
            if not mine then NS.delete(NS.STRIP) end
            say("Bottom strip", "Couldn't save a copy of the old setting, so nothing was changed.")
            return
        end
    end
    Sql.Execute("UPDATE RSSFeeds SET Url = " .. quote(url) .. " WHERE Id = " .. NS.whole(f[1].Id))
    restart("The bottom strip now shows your last games. Also turn on B > Display > RSS Feed On Button Bar.")
end

local function tickerOff()
    local id, url = string.match(NS.read(base() .. OLD_FILE) or "", "^(%d+)|([^\r\n]*)")
    if id == nil then say("Ticker", "The ticker hasn't been changed by this script.") return end
    Sql.Execute("UPDATE RSSFeeds SET Url = " .. quote(url) .. " WHERE Id = " .. id)
    for _, row in ipairs(feeds()) do
        if row.Id == tonumber(id) and row.Url == url then
            NS.delete(base() .. OLD_FILE)
            NS.delete(NS.STRIP)
            restart("Aurora's own ticker is back.")
            return
        end
    end
    say("Ticker", "The old setting could not be put back. Try again after restarting Aurora.")
end

function main()
    NS = require("NightsilkLib")
    NS.dir = base()
    while true do
        local n = pick("System Monitor", "", {
            "Right now",
            "Past games",
            "Last 10 minutes of the last game",
            "Choose games to record",
            "Recorder status",
            "Settings",
            "Show past games along the bottom of the home screen",
            "Put Aurora's own ticker back"
        })
        if n == nil then return end
        if n == 1 then live()
        elseif n == 2 then pastGames()
        elseif n == 3 then lastReading()
        elseif n == 4 then chooseGames()
        elseif n == 5 then status()
        elseif n == 6 then settingsMenu()
        elseif n == 7 then tickerOn()
        elseif n == 8 then tickerOff() end
    end
end
