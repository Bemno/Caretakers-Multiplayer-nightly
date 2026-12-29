-- Multiplayer options (user 2026-12-07): settings the host chooses for both games.
-- Each player's own choices are saved in io/<role>/installningar.txt and used when
-- they host; the host sends its choices at every join and change (opts|0|k=v,...),
-- and a guest uses those while it plays in the host's world.
local M = {}
local T = require("text")

-- A click moves a setting to its next value. Add new settings here and read them
-- with M.get(key, role == "guest").
M.DEFS = {
    -- Minutes between the host's saves; the guest saves when the host has. 0 = never.
    { key = "autosave", values = { 5, 10, 15, 20, 30, 0 }, default = 10, text = "opt_autosave", zeroText = "opt_autosave_never",
      header = "opt_autosave_h", valueText = "opt_minutes", zeroValueText = "opt_never", help = "help_autosave" },
    -- Players hurt each other with weapons (user 2026-12-07). 0 = off.
    { key = "friendlyfire", values = { 0, 1 }, default = 0, text = "opt_ff_on", zeroText = "opt_ff_off",
      header = "opt_ff_h", valueText = "opt_on", zeroValueText = "opt_off", help = "help_ff" },
    -- What a blueprint lacks is given by the other player standing near (build.lua). 0 = only
    -- one's own (poll in Discord 2026-12-28: a host setting, chosen for each world).
    { key = "buildshare", perWorld = true, values = { 1, 0 }, default = 1, text = "opt_build_both", zeroText = "opt_build_own",
      header = "opt_build_h", valueText = "opt_both", zeroValueText = "opt_own", help = "help_build" },
    -- The other player's name above their head, through walls (user 2026-12-20).
    -- Personal: each player chooses, the host's value never applies to the guest.
    { key = "names", personal = true, values = { 1, 0 }, default = 1, text = "opt_names_on", zeroText = "opt_names_off",
      header = "opt_names_h", valueText = "opt_on", zeroValueText = "opt_off", help = "help_names" },
}

local net, log, path, worldPath
local own, host = {}, nil
local worlds = {}           -- world -> { key = value } for the settings kept per world
M.pickedWorld = nil         -- function: the world picked on the Host tab (menu.lua)

local function currentWorld()
    local lobby = require("lobby")
    if lobby.role() then return lobby.role() == "host" and lobby.home() or nil end
    return M.pickedWorld and M.pickedWorld()
end

local function def(key)
    for _, d in ipairs(M.DEFS) do if d.key == key then return d end end
end

local function valid(d, v)
    for _, x in ipairs(d.values) do if x == v then return true end end
    return false
end

local function encode(t, world)
    local out = {}
    for _, d in ipairs(M.DEFS) do
        local w = world and d.perWorld and worlds[world]
        out[#out + 1] = d.key .. "=" .. tostring(w and w[d.key] or t[d.key] or d.default)
    end
    return table.concat(out, ",")
end

local function decode(s)
    local t = {}
    for k, v in (s or ""):gmatch("([%w_]+)=([^,]*)") do
        local d = def(k)
        local n = tonumber(v)
        if d and n and valid(d, n) then t[k] = n end
    end
    return t
end

function M.init(netModule, logFn, ioName)
    net, log = netModule, logFn
    path = "ue4ss/Mods/CoopSync/io/" .. ioName .. "/installningar.txt"
    local f = io.open(path, "r")
    if f then
        own = decode(f:read("*l"))
        f:close()
    end
    worldPath = "ue4ss/Mods/CoopSync/io/" .. ioName .. "/installningar_varldar.txt"
    local fw = io.open(worldPath, "r")
    if fw then
        for line in fw:lines() do
            local w, rest = line:match("^([^\t]+)\t(.+)$")
            if w then worlds[w] = decode(rest) end
        end
        fw:close()
    end
    log("inställningar: %s", encode(own))
end

function M.get(key, asGuest)
    local d = def(key)
    if asGuest and not d.personal and host and host[key] ~= nil then return host[key] end
    local w = d.perWorld and worlds[currentWorld() or ""]
    local v = own[key]
    if w and w[key] ~= nil then v = w[key] end
    if v == nil then v = d.default end
    return v
end

function M.text(key, asGuest)
    local d, v = def(key), M.get(key, asGuest)
    if v == 0 and d.zeroText then return T(d.zeroText) end
    return T(d.text, v)
end

-- Sent by the host to a guest that has joined, and again after every change.
function M.send()
    net.send("opts", encode(own, currentWorld()))
end

-- The value alone, for the multiplayer window's list box (its header names the setting).
function M.valueText(key, v)
    local d = def(key)
    if v == 0 and d.zeroValueText then return T(d.zeroValueText) end
    return T(d.valueText, v)
end

local function saveWorlds()
    local f = io.open(worldPath, "w")
    if not f then return end
    for w, t in pairs(worlds) do
        local out = {}
        for k, v in pairs(t) do out[#out + 1] = k .. "=" .. v end
        f:write(w, "\t", table.concat(out, ","), "\n")
    end
    f:close()
end

function M.worldRenamed(old, new) if worlds[old] then worlds[new], worlds[old] = worlds[old], nil saveWorlds() end end
function M.worldDeleted(name) if worlds[name] then worlds[name] = nil saveWorlds() end end

local function store(key, v)
    local world = def(key).perWorld and currentWorld()
    if world then
        worlds[world] = worlds[world] or {}
        worlds[world][key] = v
        saveWorlds()
    else
        own[key] = v
        local f = io.open(path, "w")
        if f then f:write(encode(own)) f:close() end
    end
    log("inställning %s = %s%s", key, tostring(v), world and " i " .. world or "")
    if not def(key).personal then M.send() end
end

function M.personal(key)
    local d = def(key)
    return d ~= nil and d.personal == true
end

function M.cycle(key)
    local d = def(key)
    local cur = M.get(key)
    local i = 1
    for n, x in ipairs(d.values) do if x == cur then i = n end end
    store(key, d.values[i % #d.values + 1])
end

function M.set(key, v)
    local d = def(key)
    if d and valid(d, v) and v ~= M.get(key) then store(key, v) end
end

-- A guest leaving the host's world goes back to its own choices.
function M.forgetHost() host = nil end

function M.handle(msg)
    if msg[1] ~= "opts" then return false end
    host = decode(msg[3])
    log("värdens inställningar: %s", encode(host))
    return true
end

return M
