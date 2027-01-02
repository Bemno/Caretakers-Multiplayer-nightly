-- The two swinging doors of the large cargo containers (BP_Inventory_Container_Large_C).
-- They are physics parts of the container itself, hung on a hinge component each, not
-- BP_DoorBase_C. Pulled by player 2 they were carried as the whole container: the other
-- game switched off its collision and then let it loose with physics, and the door stayed
-- where it was (_paxi_ 2027-01-01, bench 2027-01-02). Now only the angle on the hinge is
-- sent, by the player who moves the door, and props.lua leaves the doors alone.
local M = {}

local CLASS = "BP_Inventory_Container_Large_C"
local PERSIST = "/Script/Voyage.VoyagePersistentActorComponent"
local GRAB = "/Script/Voyage.PhysicsGrabComponent"
local KML = "/Script/Engine.Default__KismetMathLibrary"
local FIELDS = { "BP_PhysicalDoorComponent_Hinge", "BP_PhysicalDoorComponent_Hinge1" }
local SCAN_EVERY, NEAR_EVERY, SEND_EVERY = 5, 0.5, 0.06
local NEAR = 600          -- cm from the container: this player may be the one moving its doors
local QUIET = 0.6         -- s after the other's last angle before this game's own counts again
local EPS = 0.5           -- degrees
local STRAY = 50          -- cm off its hinge

local alive = require("alive")
local props = require("props")
local net, log, localPC
local doors = {}          -- "id|n" -> { a, hinge, door, sent, near }
local pending = {}        -- "id|n" -> angle, for containers not loaded here yet
local scanAt, nearAt = -100, -100

local function now() return os.clock() end
local function norm(v) return (v + 180) % 360 - 180 end

function M.init(netModule, logFn, localPCFn)
    net, log, localPC = netModule, logFn, localPCFn
end

-- Is this grabbed part one of the swinging doors? (props.lua)
function M.isDoor(comp, owner)
    if owner:GetClass():GetFName():ToString() ~= CLASS then return false end
    for _, f in ipairs(FIELDS) do
        local h = owner[f]
        if alive.of(h) and alive.of(h.PhysicalDoor) and h.PhysicalDoor:GetAddress() == comp:GetAddress() then return true end
    end
    return false
end

local function usable(d)
    return alive.of(d.a) and not props.hasEnded(d.a) and alive.of(d.hinge) and alive.of(d.door)
end

local function angleOf(d)
    local kml = StaticFindObject(KML)
    return norm(kml:Quat_Rotator(kml:MakeRelativeTransform(d.door:K2_GetComponentToWorld(), d.hinge:K2_GetComponentToWorld()).Rotation).Yaw)
end

local function put(d, angle)
    local kml = StaticFindObject(KML)
    local r = kml:TransformRotation(d.hinge:K2_GetComponentToWorld(), { pitch = 0, Pitch = 0, Yaw = angle, Roll = 0 })
    d.door:K2_SetWorldLocationAndRotation(d.hinge:K2_GetComponentLocation(), r, false, {}, true)
    local zero = { X = 0, Y = 0, Z = 0 }
    d.door:SetPhysicsLinearVelocity(zero, false, FName("None"))
    d.door:SetPhysicsAngularVelocityInDegrees(zero, false, FName("None"))
end

local function offHinge(d)
    local a, b = d.door:K2_GetComponentLocation(), d.hinge:K2_GetComponentLocation()
    return math.sqrt((a.X - b.X) ^ 2 + (a.Y - b.Y) ^ 2 + (a.Z - b.Z) ^ 2)
end

local function scan(t)
    scanAt = t
    local seen = {}
    for _, a in ipairs(FindAllOf(CLASS) or {}) do
        pcall(function()
            if not alive.of(a) or props.hasEnded(a) or a:GetFullName():find("Default__", 1, true) then return end
            local pc = a:GetComponentByClass(StaticFindObject(PERSIST))
            local id = alive.of(pc) and props.saveId(pc)
            if not id then return end
            for n, f in ipairs(FIELDS) do
                local h = a[f]
                if alive.of(h) and alive.of(h.PhysicalDoor) then
                    local key = props.wire(id) .. "|" .. n
                    seen[key] = true
                    local d = doors[key]
                    if not (d and usable(d) and d.door:GetAddress() == h.PhysicalDoor:GetAddress()) then
                        d = { key = key, a = a, hinge = h, door = h.PhysicalDoor, quiet = 0, next = 0 }
                        doors[key] = d
                        d.sent = angleOf(d)
                    end
                    -- Saved far off its hinge a door is gone from sight until something wakes
                    -- the container: 1.3 km away in both games (bench 2027-01-02).
                    local off = offHinge(d)
                    if off > STRAY then
                        put(d, 0)
                        d.sent = 0
                        log("containerdörr %s låg %.0f m från gångjärnet, satt tillbaka", key, off / 100)
                    end
                    if pending[key] then
                        d.target, d.quiet = pending[key], t + QUIET
                        pending[key] = nil
                    end
                end
            end
        end)
    end
    for key in pairs(doors) do if not seen[key] then doors[key] = nil end end
end

local function heldAddress()
    local pawn = localPC().Pawn
    if not alive.of(pawn) then return nil end
    local g = pawn:GetComponentByClass(StaticFindObject(GRAB))
    if not alive.of(g) then return nil end
    local ok, c = pcall(function() return g.GrabbedComponent:Get() end)
    return ok and alive.of(c) and c:GetAddress() or nil
end

local function step(d, t, held)
    if d.target and held == d.door:GetAddress() then d.target = nil d.quiet = 0 end
    local angle = angleOf(d)
    if d.target then
        if t >= d.quiet then d.target = nil
        else
            local diff = norm(d.target - angle)
            put(d, math.abs(diff) < 1 and d.target or angle + diff * 0.45)
        end
        d.sent = angleOf(d)
        return
    end
    if d.near and math.abs(norm(angle - d.sent)) > EPS and t >= d.next then
        d.sent, d.next = angle, t + SEND_EVERY
        net.send("cdoor", d.key, string.format("%.1f", angle))
        if t - (d.logAt or -100) > 3 then log("containerdörr %s rörs här: %.0f grader", d.key, angle) end
        d.logAt = t
    end
end

function M.tick()
    local t = now()
    if t - scanAt >= SCAN_EVERY then scan(t) end
    if not next(doors) then return end
    if t - nearAt >= NEAR_EVERY then
        nearAt = t
        local pawn = localPC().Pawn
        if not alive.of(pawn) then return end
        local p = pawn:K2_GetActorLocation()
        for key, d in pairs(doors) do
            if not usable(d) then doors[key] = nil else
                local l = d.hinge:K2_GetComponentLocation()
                d.near = (l.X - p.X) ^ 2 + (l.Y - p.Y) ^ 2 + (l.Z - p.Z) ^ 2 < NEAR * NEAR
            end
        end
    end
    local held
    for key, d in pairs(doors) do
        if d.near or d.target then
            held = held or heldAddress() or 0
            local ok, err = pcall(function() if usable(d) then step(d, t, held) else doors[key] = nil end end)
            if not ok then doors[key] = nil log("containerdörrfel %s: %s", key, tostring(err)) end
        end
    end
end

function M.handle(msg)
    if msg[1] ~= "cdoor" then return false end
    -- The key has its own separator: id and door number arrive as two fields.
    local key, angle = msg[3] .. "|" .. tostring(msg[4]), tonumber(msg[5])
    if not angle then return true end
    local d = doors[key]
    if not d then pending[key] = angle return true end
    if now() - (d.gotAt or -100) > 3 then log("containerdörr %s rörs av den andra: %.0f grader", key, angle) end
    d.gotAt = now()
    d.target, d.quiet = angle, now() + QUIET
    return true
end

function M.reset()
    doors, pending, scanAt, nearAt = {}, {}, -100, -100
end

return M
