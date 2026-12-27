-- Require additional lua scripts
require("Enums")

-- Set some global settings that we can access later
ScriptVersion = 1.0

-- Nightsilk stats. Aurora starts again each time you leave a game, and this runs then, once.
-- If the last game was recorded it shows one notification about it, and if the bottom strip's
-- text file exists it brings that up to date. It reads small text files and writes at most
-- three. No loop, nothing stays running.
--
-- Its guard: it leaves a file called starting.txt while it works. If Aurora ever fails to
-- finish starting during that time, the file is still there at the next start and this part
-- does nothing from then on, until System Monitor > Settings switches it back on.
scriptPermissions = { "FileSystem" }

local function NightsilkAtStart()
    if type(FileSystem) ~= "table" or type(FileSystem.FileExists) ~= "function" then return "no file functions here" end
    local dir = "Game:\\User\\Scripts\\Utility\\SystemMonitor\\"
    local lib, lock = dir .. "NightsilkLib.lua", dir .. "starting.txt"
    if not FileSystem.FileExists(lib) then return "System Monitor is not installed" end
    if FileSystem.FileExists(lock) then return "switched off, because an earlier start did not finish" end
    FileSystem.WriteFile(lock, "Main.lua's Nightsilk part is working. If this file stays, that part switches itself off.\r\n")
    if not FileSystem.FileExists(lock) then return "could not write in its folder, so did nothing" end
    local ok, msg = pcall(function()
        local make = (loadstring or load)(FileSystem.ReadFile(lib), "NightsilkLib")
        local NS = make()
        NS.dir = dir
        return NS.at_start(dir)
    end)
    FileSystem.DeleteFile(lock)
    return (ok and "" or "stopped: ") .. tostring(msg)
end

local nightsilkOk, nightsilkMsg = pcall(NightsilkAtStart)
print("Nightsilk stats: " .. tostring(nightsilkMsg))

-- Let us know we are all done (Not needed..)
print(_VERSION)
print("Main.lua done!")
