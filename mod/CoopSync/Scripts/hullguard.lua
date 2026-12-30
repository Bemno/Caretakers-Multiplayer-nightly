-- A solid body fastened to the hull but not welded into it pushes the hull it hangs on:
-- the boat rose by itself at 3 m/s to 112 m the moment the host took it over (reports
-- 20261229-203714-58c7, -a163), and a box fastened like that threw the bench's boat 130 m
-- (2026-12-30, osvetsad.lua). The follower's hull is stilled every frame, so it only shows
-- when this game starts moving the boat. The game's own boat has no such part except
-- cables (skrovtryck.lua): whatever is found gets query-only collision until it leaves the
-- boat: walked on and picked up, but pushing nothing. To ignore the hull's channel alone was
-- not enough, what is welded into the hull (22) is part of the same body (bench 2026-12-30).
local M = {}

local native = require("native")

local MISC = "/Script/Voyage.Default__VoyageMiscBlueprintFunctionLibrary"
local PRIM = "/Script/Engine.PrimitiveComponent"
local PAWN, CABLE = "/Script/Engine.Pawn", "/Script/Voyage.ModulesConnectCable"
local WELDED = 22           -- collision type of what is welded into the hull
M.EVERY = 5                 -- s between the rounds
M.PER_TICK = 12             -- attached actors looked at per tick (a barge with 211: 10 ms)

local log, now
local rounds = {}           -- boat key -> { list, i, at, follows }
local quiet = {}            -- { hold, was = its collision, boat = the boat's address }

function M.init(logFn, nowFn) log, now = logFn, nowFn end

function M.reset() rounds, quiet = {}, {} end

local function look(a, boat, hull, hullType, lib)
    if not a:IsValid() or a:IsA(StaticFindObject(PAWN)) or a:IsA(StaticFindObject(CABLE)) then return end
    for _, e in ipairs(a:K2_GetComponentsByClass(StaticFindObject(PRIM)) or {}) do
        pcall(function()
            local c = e.get and e:get() or e
            local was = c:GetCollisionEnabled()
            if was < 2 or lib:IsPrimitiveWelded(c) or not (c:GetCollisionResponseToChannel(WELDED) == 2
                or c:GetCollisionResponseToChannel(hullType) == 2 and hull:GetCollisionResponseToChannel(c:GetCollisionObjectType()) == 2) then return end
            c:SetCollisionEnabled(1)
            quiet[#quiet + 1] = { hold = native.hold(c), was = was, boat = boat:GetAddress() }
            log("skrovvakt: %s/%s satt fast på båten utan svetsning och tryckte på skrovet, bara frågekollision nu",
                a:GetClass():GetFName():ToString(), c:GetFName():ToString())
        end)
    end
end

-- Taken off the boat it must meet the deck again.
local function release()
    for i = #quiet, 1, -1 do
        local q = quiet[i]
        local c = native.held(q.hold)
        local on = false
        if c then
            local p = c:GetOwner():GetAttachParentActor()
            for _ = 1, 5 do
                if not (p and p:IsValid()) then break end
                if p:GetAddress() == q.boat then on = true break end
                p = p:GetAttachParentActor()
            end
            if not on then pcall(function() if c:GetCollisionEnabled() == 1 then c:SetCollisionEnabled(q.was) end end) end
        end
        if not on then
            native.unhold(q.hold)
            table.remove(quiet, i)
        end
    end
end

function M.tick(key, boat, hull, follows)
    if M.off then return end
    release()
    local r = rounds[key]
    if follows or not hull then rounds[key] = { follows = true, at = -100 } return end
    local all = not r or r.follows
    if all or (not r.list and now() - r.at >= M.EVERY) then
        r = { list = {}, i = 0, at = now() }
        rounds[key] = r
        local found = {}
        boat:GetAttachedActors(found, true, true)
        for _, x in ipairs(found) do r.list[#r.list + 1] = native.hold(x.get and x:get() or x) end
    end
    if not r.list then return end
    local lib, hullType = StaticFindObject(MISC), hull:GetCollisionObjectType()
    for _ = 1, all and #r.list or M.PER_TICK do
        r.i = r.i + 1
        local x = r.list[r.i]
        if not x then r.list = nil break end
        local a = native.held(x)
        if a then pcall(look, a, boat, hull, hullType, lib) end
        native.unhold(x)
    end
end

return M
