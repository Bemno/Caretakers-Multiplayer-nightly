-- Vehicles other than the boat: forklift, gyrocopter, jet ski and any other
-- VoyageVehiclePawn (the crane too if it is one). The one who handles owns
-- (arkiv.md pattern 4): whoever drives a vehicle owns it, its physics run in
-- their game and the position is sent (veh) every frame while driving and
-- until it comes to rest. The other game turns its copy's physics off and
-- places it where the owner's is, 0.1 s late and eased. A vehicle nobody has
-- driven is left to each game. Parked on a boat it is handed over in the boat's
-- frame (vrest) once it stands still there, and each game's own boat carries it.
local M = {}

local native = require("native")

local VEHICLE_CLASS = "/Script/Voyage.VoyageVehiclePawn"
-- The sled (BP_Sled_C, Update 8) is no vehicle pawn to the game: an item that lies there
-- as this pawn and is ridden by it. placed.lua makes one that was put down.
local MOUNT_CLASS = "/Script/Voyage.VoyageMountablePawn"
local BOAT_CLASS = "/Script/Voyage.VoyageBoatPawn"
local DRONE_CLASS = "/Script/Voyage.VoyageVehicleCameraDronePawn"
local PERSIST_CLASS = "/Script/Voyage.VoyagePersistentActorComponent"
local SCAN_EVERY = 5
local SEND_EVERY = 0.05
local REST_SPEED = 5        -- cm/s
local REST_SECONDS = 2
local DELAY = 0.1
local PARK_NEAR = 5         -- cm in the boat's frame: standing still there
local KML_PATH = "/Script/Engine.Default__KismetMathLibrary"

local net, log, localPC, now, boat
local vehicles = {}         -- key -> path
local owner = {}            -- key -> "me" | "peer"
local sent = {}             -- key -> { t, l, still }
local remote = {}           -- key -> { buf = { {t, l, r} } }
local physicsOff = {}       -- key -> true while this game's copy follows
local lastScan = -100
local driving               -- key of the vehicle this player drives
local peerDrives = {}       -- key -> time of the last veh saying the other player drives it
local taken = {}            -- key -> path of the copy marked taken while the other player sits in it
local parked = {}           -- key -> { b = boat key, l = place in its frame, at, sent }
local riding = {}           -- key -> boat key: standing on a followed boat, fastened to it

local function pathOf(obj)
    return obj:GetFullName():match("%S+%s+(%S+)")
end

-- By the wire name: one built this session has another save id in each game, and
-- the other player's copy stood still while its driver flew off (report 20261228-140109-3450).
local function keyOf(a)
    local pc = a:GetComponentByClass(StaticFindObject(PERSIST_CLASS))
    local id = pc and pc:IsValid() and pc.PersistentUniqueId
    if id and id ~= 0 then return "v" .. require("props").wire(tostring(id)) end
end

-- One just built gets its wire name a moment after it is first seen.
local function rename(old, new)
    log("fordon: %s heter nu %s", old, new)
    for _, t in ipairs({ owner, sent, remote, physicsOff, peerDrives, taken, riding, parked }) do
        if t[new] == nil then t[new] = t[old] end
        t[old] = nil
    end
    if driving == old then driving = new end
end

function M.isMount(a)
    local c = StaticFindObject(MOUNT_CLASS)
    return c ~= nil and c:IsValid() and a:IsA(c)
end

-- A sled this player put down slides until it lies still: theirs, as if they had ridden it.
function M.claim(a)
    local key = keyOf(a)
    if not key or owner[key] == "peer" then return end
    vehicles[key], owner[key] = pathOf(a), "me"
end

local function scan()
    lastScan = now()
    local fresh, was = {}, {}
    for key, p in pairs(vehicles) do was[p] = key end
    local boatCls, droneCls = StaticFindObject(BOAT_CLASS), StaticFindObject(DRONE_CLASS)
    local all = {}
    for _, class in ipairs({ "VoyageVehiclePawn", "VoyageMountablePawn" }) do
        local ok, found = pcall(native.all, class, 0x10)
        for _, a in ipairs((ok and found) or {}) do all[#all + 1] = a end
    end
    for _, a in ipairs(all) do
        pcall(function()
            if not a:IsValid() then return end
            local p = pathOf(a)
            if p:find("Default__", 1, true) or p:find("_GEN_VARIABLE", 1, true) then return end
            if boatCls and boatCls:IsValid() and a:IsA(boatCls) then return end
            if droneCls and droneCls:IsValid() and a:IsA(droneCls) then return end
            local key = keyOf(a)
            if key then
                if was[p] and was[p] ~= key then rename(was[p], key)
                elseif not vehicles[key] then log("fordon: %s (%s)", key, a:GetClass():GetFName():ToString()) end
                fresh[key] = p
            end
        end)
    end
    vehicles = fresh
end

local function actorOf(key)
    local p = vehicles[key]
    local a = p and StaticFindObject(p)
    if a and a:IsValid() then return a end
end

local function setPhysics(key, a, on)
    local root = a.RootComponent
    if not (root and root:IsValid()) then return end
    if on then
        if physicsOff[key] then
            pcall(function() root:SetSimulatePhysics(true) end)
            pcall(function() root:WakeAllRigidBodies() end)
            physicsOff[key] = nil
        end
    elseif not physicsOff[key] then
        local okS, sim = pcall(function() return root:IsSimulatingPhysics(FName("None")) end)
        if okS and sim then pcall(function() root:SetSimulatePhysics(false) end) end
        physicsOff[key] = true
    end
end

local function f1(v) return string.format("%.1f", v or 0) end

-- A vehicle parked on a boat this game only follows: the hull is placed every frame
-- with physics off and carries nothing, so the gyro stayed where it stood, fell off
-- when the other player drove away and was destroyed by the game (bench 2026-12-17).
-- Fastened to the boat while it follows, let go when this game moves the boat again.
local rideErr = false
local function boatKeyOf(b)
    local pc = b:GetComponentByClass(StaticFindObject(PERSIST_CLASS))
    local id = pc and pc:IsValid() and pc.PersistentUniqueId
    return id and ("id" .. tostring(id))
end

-- The boat is a vehicle pawn too: whoever steers it sends veh lines for it (the other
-- player's figure sits by them), but boat.lua alone places it.
local function isBoat(key) return boat.find("id" .. key:sub(2)) ~= nil end

local function ride(key, a)
    if isBoat(key) then return end
    local root = a.RootComponent
    if not (root and root:IsValid()) then return end
    local rk = riding[key]
    if key == driving or owner[key] == "peer" then
        if rk then
            pcall(function() a:K2_DetachFromActor(1, 1, 1) end)
            riding[key] = nil
            log("fordon %s: lossad från båten (körs)", key)
        end
        return
    end
    local b = rk and boat.find(rk)
    if not b then
        b = require("props").boatAt(a:K2_GetActorLocation())
        if not b then return end
    end
    local bk = rk or boatKeyOf(b)
    if not bk then return end
    local follows = boat.peerControls(bk)
    if follows and not rk then
        pcall(function() root:SetSimulatePhysics(false) end)
        a:K2_AttachToActor(b, FName("None"), 1, 1, 1, false)
        riding[key] = bk
        log("fordon %s: står på båten %s som följer, fäst vid den", key, bk)
    elseif not follows and rk then
        pcall(function() a:K2_DetachFromActor(1, 1, 1) end)
        if not physicsOff[key] then
            pcall(function() root:SetSimulatePhysics(true) end)
            pcall(function() root:WakeAllRigidBodies() end)
        end
        riding[key] = nil
        log("fordon %s: båten styrs här igen, lossad", key)
    end
end

-- power.lua: a vehicle other than a boat, and whether this player sits in it.
function M.isVehicle(a)
    local vc, bc = StaticFindObject(VEHICLE_CLASS), StaticFindObject(BOAT_CLASS)
    if not (vc and vc:IsValid() and a:IsA(vc)) or (bc and bc:IsValid() and a:IsA(bc)) then return false, false end
    local pawn = localPC().Pawn
    return true, pawn and pawn:IsValid() and pawn:GetAddress() == a:GetAddress() or false
end

-- props.lua: only the game that drove a vehicle sends its removal. One left behind by
-- a following boat was destroyed by the game and taken from the other player too.
function M.ownsActor(a)
    local key = keyOf(a)
    return key ~= nil and owner[key] == "me"
end

-- Its place in the frame of the boat it stands on, nil when it stands on none.
local function onBoat(a)
    local b = require("props").boatAt(a:K2_GetActorLocation())
    local bk = b and b:IsValid() and boatKeyOf(b)
    if not bk then return end
    local kml, tf = StaticFindObject(KML_PATH), b:GetTransform()
    return bk, kml:InverseTransformLocation(tf, a:K2_GetActorLocation()), kml:InverseTransformRotation(tf, a:K2_GetActorRotation())
end

-- At rest on a boat: measured in the world it either never rested (the boat rocks) or,
-- on a boat lying still, stopped sending while the other game's copy hung on the last
-- world place and was left behind when the boat sailed (bench 2026-12-30: 14 m after 12 s;
-- meigrafd's reports 20261220-210942 and -211117).
local function restOnBoat(key, a)
    if key == driving or isBoat(key) then return false end
    local bk, l, r = onBoat(a)
    local p, t = parked[key], now()
    if not bk then parked[key] = nil return false end
    if not p or p.b ~= bk or (l.X - p.l.X) ^ 2 + (l.Y - p.l.Y) ^ 2 + (l.Z - p.l.Z) ^ 2 > PARK_NEAR ^ 2 then
        parked[key] = { b = bk, l = { X = l.X, Y = l.Y, Z = l.Z }, at = t }
        return false
    end
    if p.sent then return true end
    if t - p.at < REST_SECONDS then return false end
    p.sent = true
    net.send("vrest", key, bk, f1(l.X), f1(l.Y), f1(l.Z), f1(RotP(r)), f1(r.Yaw), f1(r.Roll))
    log("fordon %s: står still på båten %s, platsen där skickad", key, bk)
    return true
end

local function applyRest(msg)
    local key, bk = msg[3], msg[4]
    if key == driving or owner[key] == "me" then return end
    local a, b = actorOf(key), boat.find(bk)
    local x, y, z = tonumber(msg[5]), tonumber(msg[6]), tonumber(msg[7])
    if not (a and b and x and y and z) then return end
    local kml, tf = StaticFindObject(KML_PATH), b:GetTransform()
    local l = kml:TransformLocation(tf, { X = x, Y = y, Z = z })
    local r = kml:TransformRotation(tf, Rot(tonumber(msg[8]) or 0, tonumber(msg[9]) or 0, tonumber(msg[10]) or 0))
    boat.moveActor(a, { X = l.X, Y = l.Y, Z = l.Z }, Rot(RotP(r), r.Yaw, r.Roll))
    remote[key], owner[key], peerDrives[key] = nil, nil, nil
    -- ride() fastens it where this game's boat only follows, and gives physics back later.
    if boat.peerControls(bk) then physicsOff[key] = nil else setPhysics(key, a, true) end
    log("fordon %s: parkerat på båten %s av den andra", key, bk)
end

local function send(key, a)
    local l, r = a:K2_GetActorLocation(), a:K2_GetActorRotation()
    local t = now()
    local s = sent[key]
    if s and t - s.t < SEND_EVERY then return end
    local still = 0
    if s then
        local d = math.sqrt((l.X - s.l.X) ^ 2 + (l.Y - s.l.Y) ^ 2 + (l.Z - s.l.Z) ^ 2)
        if d / math.max(t - s.t, 0.001) < REST_SPEED then still = s.still + (t - s.t) end
    end
    sent[key] = { t = t, l = { X = l.X, Y = l.Y, Z = l.Z }, still = still }
    net.send("veh", key, f1(l.X), f1(l.Y), f1(l.Z), f1(RotP(r)), f1(r.Yaw), f1(r.Roll), driving == key and "1" or "0",
        string.format("%.3f", t))
end

-- Condition: the gyro was "all broken" in one game only (user 2026-12-01). A vehicle's
-- condition is its module's durability. The owner (driver) sends every change (repairs
-- by the other player reach the owner through repair.lua); the other game repairs up
-- with Repair or, lower, takes ApplyDamage (bench 2026-12-02: 10 damage took 20 off the
-- gyro) and repairs any overshoot. The game then cuts the gyro's petrol to 0.8 per
-- durability, as it did in the driver's game.
local DUR_EVERY, DUR_STEP = 1, 0.5
local durSeen, durSet, durAt = {}, {}, -100

local function moduleOf(a)
    local m = a:GetComponentByClass(StaticFindObject("/Script/Voyage.VoyageModuleComponent"))
    if m and m:IsValid() then return m end
end

local function sendDurability()
    if now() - durAt < DUR_EVERY then return end
    durAt = now()
    for key in pairs(vehicles) do
        local a = actorOf(key)
        local m = a and moduleOf(a)
        if m then
            local d = m:GetDurability()
            local last = durSeen[key]
            durSeen[key] = d
            local echo = durSet[key] and math.abs(d - durSet[key]) < DUR_STEP
            if last and math.abs(d - last) >= DUR_STEP and not echo and owner[key] == "me" then
                durSet[key] = nil
                net.send("vdur", key, f1(d))
            end
        end
    end
end

local function setDurability(key, want)
    local a = actorOf(key)
    local m = a and moduleOf(a)
    if not (m and want) then return end
    local cur = m:GetDurability()
    if cur > want + DUR_STEP then
        StaticFindObject("/Script/Engine.Default__GameplayStatics"):ApplyDamage(a, cur - want, nil, nil, nil)
        cur = m:GetDurability()
    end
    if cur < want - DUR_STEP then m:Repair(want - cur) end
    durSet[key] = want
    durSeen[key] = m:GetDurability()
    log("fordon %s: skick %.1f från den andra, här nu %.1f", key, want, durSeen[key])
end

local function wrap(a) return (a + 180) % 360 - 180 end

local function lerp(a, b, k) return a + (b - a) * k end

-- Every frame: copies of vehicles the other player owns.
function M.frame()
    local t = now()
    for key, rem in pairs(remote) do
        local a = owner[key] == "peer" and actorOf(key)
        if a and #rem.buf > 0 then
            local show = t - (rem.offset or 0) - DELAY
            local p0, p1 = rem.buf[1], rem.buf[#rem.buf]
            for i = 1, #rem.buf - 1 do
                if rem.buf[i].st <= show and rem.buf[i + 1].st >= show then p0, p1 = rem.buf[i], rem.buf[i + 1] break end
            end
            local k = (p1.st > p0.st) and math.min(math.max((show - p0.st) / (p1.st - p0.st), 0), 1) or 1
            local loc = { X = lerp(p0.l.X, p1.l.X, k), Y = lerp(p0.l.Y, p1.l.Y, k), Z = lerp(p0.l.Z, p1.l.Z, k) }
            local rot = Rot(RotP(p0.r) + wrap(RotP(p1.r) - RotP(p0.r)) * k, p0.r.Yaw + wrap(p1.r.Yaw - p0.r.Yaw) * k, p0.r.Roll + wrap(p1.r.Roll - p0.r.Roll) * k)
            pcall(boat.moveActor, a, loc, rot)
        end
    end
end

-- The other player sits in a vehicle (a veh with driving set in the last second).
function M.peerSeated()
    local t = now()
    for _, at in pairs(peerDrives) do if at and t - at < 1 then return true end end
    return false
end

function M.init(netModule, logFn, localPCFn, nowFn, boatModule)
    net, log, localPC, now, boat = netModule, logFn, localPCFn, nowFn, boatModule
end

function M.reset()
    riding, parked = {}, {}
    vehicles, owner, sent, remote, physicsOff, lastScan, driving, peerDrives, taken = {}, {}, {}, {}, {}, -100, nil, {}, {}
    durSeen, durSet, durAt = {}, {}, -100
end

function M.tick()
    if now() - lastScan >= SCAN_EVERY then scan() end
    local pawn = localPC().Pawn
    local mine
    if pawn and pawn:IsValid() then
        local vc = StaticFindObject(VEHICLE_CLASS)
        if (vc and vc:IsValid() and pawn:IsA(vc)) or M.isMount(pawn) then mine = keyOf(pawn) end
        if mine and not vehicles[mine] then vehicles[mine] = pathOf(pawn) end
    end
    if mine ~= driving then
        log("fordon: %s", mine and ("jag kör " .. mine) or ("lämnade " .. tostring(driving)))
        -- One that stood still while its driver sat in it counted as at rest: nothing
        -- was sent after getting out, and it stayed taken for the other player (report 20261228-135537-924d).
        if driving then sent[driving] = nil end
        if mine and peerDrives[mine] and now() - peerDrives[mine] < 2 then log("fordon %s: jag satte mig fast den andra sitter i den", mine) end
        driving = mine
    end
    if mine and owner[mine] ~= "me" then
        owner[mine] = "me"
        remote[mine] = nil
        local a = actorOf(mine)
        if a then setPhysics(mine, a, true) end
        log("fordon %s: jag kör, jag äger", mine)
    end
    for key in pairs(vehicles) do
        local a = actorOf(key)
        if a then
            local okR, errR = pcall(ride, key, a)
            if not okR and not rideErr then rideErr = true log("fordon på båten: %s", tostring(errR)) end
        end
    end
    local okD, errD = pcall(sendDurability)
    if not okD then log("fordon-skick: %s", tostring(errD)) end
    for key, who in pairs(owner) do
        if who == "me" then
            local a = actorOf(key)
            if a then
                local s = sent[key]
                if key == driving then parked[key] = nil end
                local okP, rests = pcall(restOnBoat, key, a)
                if not okP and not rideErr then rideErr = true log("fordon på båten: %s", tostring(rests)) end
                if key == driving or not s or (s.still < REST_SECONDS and rests ~= true) then pcall(send, key, a) end
            end
        end
    end
end

function M.handle(msg)
    if msg[1] == "vdur" then
        local ok, err = pcall(setDurability, msg[3], tonumber(msg[4]))
        if not ok then log("fordon-skick: %s", tostring(err)) end
        return true
    end
    if msg[1] == "vrest" then
        local ok, err = pcall(applyRest, msg)
        if not ok then log("fordon på båten: %s", tostring(err)) end
        return true
    end
    if msg[1] ~= "veh" then return false end
    local key = msg[3]
    if isBoat(key) then peerDrives[key] = msg[10] == "1" and now() or nil return true end
    if key == driving then return true end      -- the driver keeps it
    local l = { X = tonumber(msg[4]), Y = tonumber(msg[5]), Z = tonumber(msg[6]) }
    local r = Rot(tonumber(msg[7]) or 0, tonumber(msg[8]) or 0, tonumber(msg[9]) or 0)
    if not (l.X and l.Y and l.Z) then return true end
    if owner[key] ~= "peer" then
        owner[key] = "peer"
        sent[key] = nil
        log("fordon %s: den andra %s, den andra äger", key, msg[10] == "1" and "kör" or "flyttar")
    end
    local a = actorOf(key)
    if a then setPhysics(key, a, false) end
    -- One pilot: the copy of a vehicle the other player sits in is marked taken
    -- here, so this player cannot get into the same seat (user 2026-12-01).
    -- IsPossessed alone did not stop the second player (user 2026-12-01): the
    -- copy's own interaction (enter) is switched off as well.
    local drives = msg[10] == "1"
    if a and drives ~= (taken[key] == vehicles[key]) then
        taken[key] = drives and vehicles[key] or nil
        pcall(function() a.IsPossessed = drives end)
        local okI, errI = pcall(function() a.InteractiveObject:SetInteractiveState(not drives) end)
        log("fordon %s: den andra %s, kopian upptagen %s, insteg %s", key, drives and "sitter i" or "klev ur", tostring(a.IsPossessed),
            okI and (drives and "av" or "på") or tostring(errI))
    end
    peerDrives[key] = drives and now() or nil
    local st = tonumber(msg[11]) or now()
    local rem = remote[key] or { buf = {} }
    local off = now() - st
    if not rem.offset or off < rem.offset then rem.offset = off end
    rem.buf[#rem.buf + 1] = { st = st, l = l, r = r }
    while #rem.buf > 20 do table.remove(rem.buf, 1) end
    remote[key] = rem
    return true
end

return M
