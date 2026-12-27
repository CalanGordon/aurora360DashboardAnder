-- A pretend Aurora for the stage 3 scripts: the functions the scripts may
-- call, working on files held in memory. Anything else a script calls is an
-- error, so a test fails if a script starts using a function that was never
-- seen working on the console.
--
-- Plain Lua, 5.1 to 5.4.

local Fake = {}

Fake.BASE = "Game:\\User\\Scripts\\Utility\\SystemMonitor\\"
Fake.BACK = {} -- an answer: back out of the dialog

local function strict(name, functions)
    return setmetatable(functions, {
        __index = function(_, key)
            error("the script called " .. name .. "." .. tostring(key) .. ", which the pretend Aurora does not have", 2)
        end,
    })
end

local function key_of(path)
    if type(path) ~= "string" then error("a path that is not text: " .. tostring(path), 3) end
    return string.lower(path)
end

function Fake.new()
    local env = {
        files = {},          -- lower-case path -> text
        names = {},          -- lower-case path -> path as first written
        log = {},            -- every change a script asked for
        dialogs = {},        -- every list and message box shown
        notes = {},          -- every notification
        printed = {},        -- every print
        answers = {},        -- answers waiting for the dialogs to come
        auto = nil,          -- or a function(kind, title, items) giving answers
        rows = {},           -- ContentItems
        feeds = {},          -- RSSFeeds
        sql_broken = false,  -- the database gives nothing
        web = false,         -- NOVA's web server answers
        text_mode = false,   -- Aurora turns line ends into two bytes itself
        no_sizes = false,    -- GetFileSize fails
        bad_sizes = false,   -- GetFileSize says 0 for every file
        write_fails = {},    -- lower-case path -> "refuse" | "garbage" | "empty"
        delete_fails = {},   -- lower-case path -> true
        time = nil,          -- what Aurora.GetTime gives
        ip = "192.168.1.109",
        restarted = 0,
        http = {},
    }

    function env.put(path, text)
        env.files[key_of(path)] = text
        env.names[key_of(path)] = path
    end

    function env.get(path)
        return env.files[key_of(path)]
    end

    function env.answer(...)
        local list = { ... }
        for i = 1, select("#", ...) do env.answers[#env.answers + 1] = list[i] end
    end

    local function next_answer(kind, title, items)
        if env.auto ~= nil then return env.auto(kind, title, items) end
        if #env.answers == 0 then return Fake.BACK end
        return table.remove(env.answers, 1)
    end

    local function find(items, answer, what, title)
        if type(answer) == "number" then
            if items[answer] == nil then error("test: " .. what .. " '" .. title .. "' has no entry " .. answer, 0) end
            return answer
        end
        for i, item in ipairs(items) do
            if string.find(item, answer, 1, true) then return i end
        end
        error("test: " .. what .. " '" .. title .. "' has no entry with '" .. tostring(answer) .. "': " .. table.concat(items, " ; "), 0)
    end

    local function exists(path)
        local key = key_of(path)
        if env.files[key] ~= nil then return true end
        if string.sub(key, -1) ~= "\\" then key = key .. "\\" end
        for other in pairs(env.files) do
            if string.sub(other, 1, #key) == key then return true end
        end
        return false
    end

    FileSystem = strict("FileSystem", {
        FileExists = function(path) return exists(path) end,
        ReadFile = function(path)
            local text = env.files[key_of(path)]
            if text == nil then return nil end
            if env.text_mode then text = string.gsub(text, "\r\n", "\n") end
            return text
        end,
        WriteFile = function(path, text)
            local key = key_of(path)
            if type(text) ~= "string" then error("WriteFile was given something that is not text", 2) end
            local entry = { op = "write", path = path, key = key, existed = env.files[key] ~= nil, before = env.files[key] }
            env.log[#env.log + 1] = entry
            local fail = env.write_fails[key]
            if fail == "refuse" then return false end
            if env.text_mode then text = string.gsub(text, "\n", "\r\n") end
            if fail == "garbage" then text = string.sub(text, 1, math.floor(#text / 2)) .. "\0\0?" end
            if fail == "empty" then text = "" end
            env.files[key] = text
            env.names[key] = env.names[key] or path
            entry.after = text
            return true
        end,
        DeleteFile = function(path)
            local key = key_of(path)
            env.log[#env.log + 1] = { op = "delete", path = path, key = key, existed = env.files[key] ~= nil, before = env.files[key] }
            if env.delete_fails[key] then return false end
            if env.files[key] == nil then return false end
            env.files[key] = nil
            return true
        end,
        CreateDirectory = function(path)
            env.log[#env.log + 1] = { op = "mkdir", path = path, key = key_of(path) }
            return true
        end,
    })
    rawset(FileSystem, "GetFileSize", function(path)
        if env.no_sizes then error("this Aurora cannot tell a file's size") end
        if env.bad_sizes then return 0 end
        local text = env.files[key_of(path)]
        return text and #text or 0
    end)

    Script = strict("Script", {
        GetBasePath = function() return Fake.BASE end,
        SetStatus = function(text)
            if type(text) ~= "string" then error("SetStatus was given something that is not text", 2) end
        end,
        ShowNotification = function(text)
            if type(text) ~= "string" then error("ShowNotification was given something that is not text", 2) end
            if env.on_note ~= nil then env.on_note(text) end
            env.notes[#env.notes + 1] = text
        end,
        ShowPopupList = function(title, empty, lines)
            if type(title) ~= "string" or type(empty) ~= "string" or type(lines) ~= "table" then
                error("ShowPopupList was called with the wrong kinds of argument", 2)
            end
            for i, line in ipairs(lines) do
                if type(line) ~= "string" then error("ShowPopupList line " .. i .. " is not text", 2) end
            end
            local shown = { kind = "list", title = title, empty = empty, lines = {} }
            for i, line in ipairs(lines) do shown.lines[i] = line end
            env.dialogs[#env.dialogs + 1] = shown
            -- An empty list shows its "nothing here" text and can only be backed out of.
            if #shown.lines == 0 then return { Canceled = true } end
            local answer = next_answer("list", title, shown.lines)
            if answer == Fake.BACK then return { Canceled = true } end
            if type(answer) == "table" then
                if answer.kind ~= "list" then error("test: a list '" .. title .. "' came up where a message box was expected", 0) end
                answer = answer.pick
            end
            local n = find(shown.lines, answer, "list", title)
            return { Canceled = false, Selected = { Key = n, Value = shown.lines[n] } }
        end,
        ShowMessageBox = function(title, text, ...)
            local buttons = { ... }
            if type(title) ~= "string" or type(text) ~= "string" or #buttons == 0 or #buttons > 3 then
                error("ShowMessageBox was called with the wrong arguments", 2)
            end
            for i, b in ipairs(buttons) do
                if type(b) ~= "string" then error("ShowMessageBox button " .. i .. " is not text", 2) end
            end
            env.dialogs[#env.dialogs + 1] = { kind = "box", title = title, text = text, buttons = buttons }
            local answer = next_answer("box", title, buttons)
            if answer == Fake.BACK then return { Canceled = true } end
            if type(answer) == "table" then
                if answer.kind ~= "box" then error("test: a message box '" .. title .. "' came up where a list was expected", 0) end
                answer = answer.pick
            end
            return { Canceled = false, Button = find(buttons, answer, "message box", title) }
        end,
    })

    Sql = strict("Sql", {
        ExecuteFetchRows = function(query)
            if env.sql_broken == "error" then error("the database is closed") end
            if env.sql_broken then return false end
            if string.find(query, "FROM ContentItems", 1, true) then return env.rows end
            if string.find(query, "FROM RSSFeeds", 1, true) then
                local out = {}
                for i, f in ipairs(env.feeds) do out[i] = { Id = f.Id, Url = f.Url, Enabled = f.Enabled } end
                return out
            end
            error("test: a database question the scripts were never meant to ask: " .. query, 0)
        end,
        Execute = function(query)
            env.log[#env.log + 1] = { op = "sql", path = query, key = query }
            local url, id = string.match(query, "^UPDATE RSSFeeds SET Url = '(.*)' WHERE Id = (%d+)$")
            if url == nil then error("test: a database change the scripts were never meant to make: " .. query, 0) end
            if env.sql_broken then return false end
            for _, f in ipairs(env.feeds) do
                if f.Id == tonumber(id) then f.Url = string.gsub(url, "''", "'") end
            end
            return true
        end,
    })

    Http = strict("Http", {
        Get = function(url)
            env.http[#env.http + 1] = url
            if env.web and string.find(url, "^http://[%d%.]+:9999/nightsilk%.xml$") then
                local text = env.files["game:\\plugins\\webroot\\nightsilk.xml"]
                if text ~= nil then return { Success = true, OutputData = text } end
            end
            return { Success = false }
        end,
    })

    Aurora = strict("Aurora", {
        GetTime = function() return env.time end,
        GetTemperatures = function() return { CPU = 41.5, GPU = 43.25, RAM = 40, BRD = 33.75 } end,
        GetMemoryInfo = function() return { Used = 180 * 1048576, Total = 512 * 1048576 } end,
        GetIPAddress = function() return env.ip end,
        Restart = function() env.restarted = env.restarted + 1 end,
    })

    print = function(...)
        local parts = { ... }
        for i = 1, select("#", ...) do parts[i] = tostring(parts[i]) end
        env.printed[#env.printed + 1] = table.concat(parts, "\t")
    end

    return env
end

return Fake
