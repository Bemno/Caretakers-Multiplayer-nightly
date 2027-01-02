-- Seed vaults (BP_HumanSeedVaultUnit2_C) opened or closed by one player do the same for
-- the other (meigrafd 2027-01-01). Polled like the ladders. InteractAction toggles, so the
-- receiver presses only when its own differs. The seed is there from the world's load,
-- opening makes none (bench 2027-01-02, frovalvprov.lua).
local M = {}

local CLASS = "BP_HumanSeedVaultUnit2_C"
local CHECK_EVERY = 0.5
local LIST_EVERY = 15
local SAME_PLACE = 150

local net, log
local vaults = {}           -- path -> last seen IsOpened
local wanted = {}           -- path -> { open, x, y, z } from the other, not done here yet
local lastCheck, lastList = -100, -100

local function pathOf(a)
    return a:GetFullName():match("%S+%s+(%S+)")
end

local function each(fn)
    for _, a in ipairs(FindAllOf(CLASS) or {}) do
        pcall(function()
            if not a:IsValid() or not a.RootComponent:IsValid() then return end
            local p = pathOf(a)
            if p and not p:find("Default__", 1, true) then fn(a, p) end
        end)
    end
end

-- By path, else by place: one made while playing has its own name in each game.
local function wantFor(p, a)
    if wanted[p] then return p end
    local l
    for key, w in pairs(wanted) do
        l = l or a:K2_GetActorLocation()
        if (l.X - w.x) ^ 2 + (l.Y - w.y) ^ 2 + (l.Z - w.z) ^ 2 < SAME_PLACE ^ 2 then return key end
    end
end

local function relist(t)
    lastList = t
    each(function(a, p)
        if vaults[p] == nil then vaults[p] = a.IsOpened == true end
    end)
end

function M.init(netModule, logFn)
    net, log = netModule, logFn
end

local function check(p, a)
    if a.IsAnimating then return end
    local open = a.IsOpened == true
    local key = next(wanted) and wantFor(p, a)
    if key then
        local w = wanted[key]
        wanted[key] = nil
        if open ~= w.open then
            a:InteractAction(Coop.localPC().Pawn, FName("None"), 0)
            log("frövalv %s av den andra: %s", w.open and "öppnat" or "stängt", p:match("[^.]+$"))
        end
        vaults[p] = w.open
        return
    end
    if open == vaults[p] then return end
    vaults[p] = open
    local l = a:K2_GetActorLocation()
    net.send("seedvault", p, open and "1" or "0", string.format("%.0f", l.X), string.format("%.0f", l.Y), string.format("%.0f", l.Z))
    log("frövalv %s här, skickat: %s", open and "öppnat" or "stängt", p:match("[^.]+$"))
end

function M.tick(t)
    if t - lastList >= LIST_EVERY then relist(t) end
    if t - lastCheck < CHECK_EVERY then return end
    lastCheck = t
    for p in pairs(vaults) do
        local a = StaticFindObject(p)
        if a and a:IsValid() then
            local ok, err = pcall(check, p, a)
            if not ok then log("frövalv %s: %s", p:match("[^.]+$"), tostring(err)) end
        else
            vaults[p] = nil
        end
    end
end

function M.handle(msg)
    if msg[1] ~= "seedvault" then return false end
    wanted[msg[3]] = { open = msg[4] == "1", x = tonumber(msg[5]) or 0, y = tonumber(msg[6]) or 0, z = tonumber(msg[7]) or 0 }
    lastList = -100
    return true
end

function M.reset()
    vaults, wanted, lastCheck, lastList = {}, {}, -100, -100
end

return M
