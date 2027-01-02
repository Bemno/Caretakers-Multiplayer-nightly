-- DataFreight (Update 8): modules that move items by themselves over data cables. The
-- converter takes in what lies at its mouth, the filter passes items on, the stock
-- controller orders from fabricators. Both games ran their own copy of each, against the
-- same shared boxes: of 10 frames the guest threw into a converter 3 were lost (bench
-- 2027-01-02, fraktbana.lua), and the last item in a box could be moved twice. Now the
-- host's game alone runs them; the guest's copies rest, except when the guest is far from
-- the host (alone.lua). The requester is not among them: what a player orders is queued in
-- that player's game only, which takes it from the shared box and drops it on the ground
-- as a drop of its own. Its contents must not be shared (boxes.lua): both games' requesters
-- then dropped the same things, 10 ordered gave 14 (bench 2027-01-02).
local M = {}

local native = require("native")
local alive = require("alive")
local props = require("props")

local CONVERTER = "VoyageVacuumModuleActor"
local REQUESTER = "VoyageItemRequestModuleActor"
local CLASSES = { CONVERTER, "VoyageItemFilterModuleActor", "VoyageItemStockControllerModuleActor" }
local TRANSFERS = { "TransferComponent", "InputTransferComponent", "OutputTransferComponent" }
local LIST_EVERY = 1
local MOUTH2 = 400 ^ 2
local DROPPED2 = 600 ^ 2   -- they roll some 3 m

local log, isGuest
local list, listAt = {}, -100
local radius            -- a converter's own CaptureRadius
local said = {}
local failed = false

function M.init(logFn, isGuestFn) log, isGuest = logFn, isGuestFn end

-- The game wakes a module each time its power comes back, so this is looked at every tick;
-- a converter that wakes in between has no mouth to take anything with.
local function setRunning(a, on)
    local mouth = a:IsA(StaticFindObject("/Script/Voyage." .. CONVERTER))
    if mouth and not on and a.CaptureRadius ~= 0 then radius, a.CaptureRadius = a.CaptureRadius, 0 end
    if mouth and on and a.CaptureRadius == 0 and radius then a.CaptureRadius = radius end
    if a:IsActorTickEnabled() == on then return end
    a:SetActorTickEnabled(on)
    for _, n in ipairs(TRANSFERS) do
        local ok, c = pcall(function() return a[n] end)
        if ok and alive.of(c) then c:SetComponentTickEnabled(on) end
    end
    local name = a:GetFName():ToString()
    if said[name] ~= on then
        said[name] = on
        log("frakt: %s %s", name, on and "körs här" or "vilar här, värden kör den")
    end
end

function M.tick(t)
    if not isGuest() then return end
    if t - listAt > LIST_EVERY or t < listAt then
        listAt, list = t, {}
        for _, class in ipairs(CLASSES) do
            for _, a in ipairs(native.all(class, 0x10) or {}) do list[#list + 1] = native.hold(a) end
        end
    end
    if #list == 0 then return end
    local on = require("alone").on()
    for _, h in ipairs(list) do
        local ok, err = pcall(function()
            local a = native.held(h)
            if alive.of(a) and not props.hasEnded(a) then setRunning(a, on) end
        end)
        if not ok and not failed then failed = true log("frakt-fel: %s", tostring(err)) end
    end
end

-- A converter that cannot send a thing on spits it out as a new one and takes it in again a
-- moment later, before the other game was told of it. Sent as gone, it took the nearest
-- thing of the same kind there instead.
local function near(class, loc, r2)
    for _, a in ipairs(native.all(class, 0x10) or {}) do
        local ok, hit = pcall(function()
            if not a:IsValid() or props.hasEnded(a) then return false end
            local l = a:K2_GetActorLocation()
            return (l.X - loc.X) ^ 2 + (l.Y - loc.Y) ^ 2 + (l.Z - loc.Z) ^ 2 < r2
        end)
        if ok and hit then return true end
    end
    return false
end
function M.nearConverter(loc) return near(CONVERTER, loc, MOUTH2) end

-- What the requester drops belongs to the player who ordered, wherever that player stands:
-- nothing sent it, and 5 of 5 the guest had ordered from 3 m away were removed there as
-- things the host does not have (bench 2027-01-02).
function M.nearRequester(loc) return near(REQUESTER, loc, DROPPED2) end

function M.reset() list, listAt, said, failed = {}, -100, {}, false end

return M
