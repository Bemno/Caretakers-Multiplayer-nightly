-- The photo drone. Flying it possesses the drone pawn while the character
-- stands where it was (main.lua keeps sending the character). The flier sends
-- the drone's meshes once (relative to the drone) and its place every frame;
-- the other game draws the same meshes on the puppet, placed in world space,
-- and takes them away when the drone has been silent a while.
local M = {}
local net, log, localPC, now

local MESH_CLASS = "/Script/Engine.MeshComponent"
local SKEL_CLASS = "/Script/Engine.SkeletalMeshComponent"
local STATIC_CLASS = "/Script/Engine.StaticMeshComponent"
local KML = "/Script/Engine.Default__KismetMathLibrary"
local PERSIST = "/Script/Voyage.VoyagePersistentActorComponent"
local props = require("props")
local LIST_KEEPALIVE, SILENT_SECONDS = 3, 0.6

local function pathOf(o) return o:GetFullName():match("%S+%s+(%S+)") end
local function f1(v) return string.format("%.1f", v or 0) end
-- Pitch as UE4SS 4 names it, whatever PITCH_FIX says (that switch guards the boat).
local function pitchOf(r) return r.pitch or r.Pitch or 0 end
local function rot(p, y, r) return { pitch = p, Pitch = p, Yaw = y, Roll = r } end

function M.init(netModule, logFn, localPCFn, nowFn)
    net, log, localPC, now = netModule, logFn, localPCFn, nowFn
end

function M.isDrone(pawn)
    return pawn:GetClass():GetFName():ToString():find("Drone", 1, true) ~= nil
end

-- Parked on the ground it is an item (DA_CameraDrone) whose actor is a pawn: drops.lua sends
-- it like any drop. Every module left it to another one, so only the player who put it down
-- saw it (report 20270101-125142-5052).
function M.is(actor)
    return actor:GetClass():GetFName():ToString() == "BP_CameraDrone_C"
end

-- Flying.
local flownId = nil
local listFor, list, listSentAt = nil, nil, -100

local function meshList(pawn)
    local kml = StaticFindObject(KML)
    local t = pawn:GetTransform()
    local out = {}
    for _, e in ipairs(pawn:K2_GetComponentsByClass(StaticFindObject(MESH_CLASS)) or {}) do
        pcall(function()
            local c = e.get and e:get() or e
            if not c:IsVisible() then return end
            local kind, asset
            if c:IsA(StaticFindObject(SKEL_CLASS)) then
                kind, asset = "K", c:GetSkinnedAsset()
            elseif c:IsA(StaticFindObject(STATIC_CLASS)) then
                kind, asset = "S", c.StaticMesh
            end
            if not (kind and asset and asset:IsValid()) then return end
            local l = kml:InverseTransformLocation(t, c:K2_GetComponentLocation())
            local r = kml:InverseTransformRotation(t, c:K2_GetComponentRotation())
            local s = c:K2_GetComponentScale()
            out[#out + 1] = table.concat({ kind, pathOf(asset), f1(l.X), f1(l.Y), f1(l.Z), f1(pitchOf(r)), f1(r.Yaw), f1(r.Roll),
                string.format("%.3f", s.X), string.format("%.3f", s.Y), string.format("%.3f", s.Z) }, ",")
        end)
    end
    return table.concat(out, ";")
end

-- Called every frame from the position sending while the own pawn is a drone.
function M.send(pawn)
    local addr = pawn:GetAddress()
    if listFor ~= addr then
        listFor, list = addr, meshList(pawn)
        local pc = pawn:GetComponentByClass(StaticFindObject(PERSIST))
        local id = pc and pc:IsValid() and props.saveId(pc)
        flownId = id and props.wire(id) or nil
        log("drönare: %s, delar %s", pawn:GetClass():GetFName():ToString(), list == "" and "-" or list:gsub("[^;]*/([^/.,]+)%.[^;]*", "%1"))
    end
    if list ~= "" and now() - listSentAt >= LIST_KEEPALIVE then
        listSentAt = now()
        net.send("dronm", list)
        if flownId then net.send("dronid", flownId) end
    end
    local l, r = pawn:K2_GetActorLocation(), pawn:K2_GetActorRotation()
    net.send("dron", f1(l.X), f1(l.Y), f1(l.Z), f1(pitchOf(r)), f1(r.Yaw), f1(r.Roll), string.format("%.3f", require("boat").prevFrameNow()))
end

function M.stopped()
    if not listFor then return end
    listFor, listSentAt = nil, -100
    -- The other game's parked copy comes down where this one does.
    if flownId then
        local pc = props.findById(flownId)
        local a = pc and pc:IsValid() and pc:GetOwner()
        -- Told first: put down later, the copy went back over the places streamed since.
        net.send("dronend", flownId)
        if a and a:IsValid() then props.watch(flownId, a.RootComponent, true) end
        flownId = nil
    end
end

-- Drawing at the other game.
local wanted, shown, shownFor = nil, {}, nil  -- shown: list of { path, rel loc, rel rot }
local target, heardAt = nil, -100
-- Set straight to the newest place, the drone went in jerks at the rate the messages came
-- (player reports 20261226-102552-571b, -102603-c506). Played back DELAY behind by the
-- flier's clock like the puppet, more when the arrival times vary.
local DELAY, DELAY_MAX, EXTRAPOLATE = 0.12, 0.4, 0.15
local buf, offset, jitter, lag, lagAt = {}, nil, 0, nil, nil

local function lerp(a, b, k) return a + (b - a) * k end
local function lerpAngle(a, b, k) return a + ((b - a + 180) % 360 - 180) * k end

local function add(p)
    local last = buf[#buf]
    if last and p.st < last.st - 1 then buf, offset, jitter, lag = {}, nil, 0, nil last = nil end
    if last and p.st <= last.st then return end
    -- A new flight: the last one's places are no way to come from.
    if last and p.st - last.st > SILENT_SECONDS then buf, lag = {}, nil end
    p.off = now() - p.st
    if not offset or p.off < offset or p.off - offset > 1 then offset = p.off end
    jitter = math.max(jitter * 0.98, p.off - offset)
    buf[#buf + 1] = p
    if #buf > 60 then table.remove(buf, 1) end
end

local function sample(t)
    local want = offset + math.min(DELAY_MAX, math.max(DELAY, jitter + 0.04))
    local dt = lagAt and math.max(0, t - lagAt) or 0
    lagAt = t
    if not lag or math.abs(want - lag) > 1 then lag = want
    elseif want > lag then lag = lag + math.min(want - lag, 0.10 * dt)
    else lag = lag - math.min(lag - want, 0.05 * dt) end
    local at, n = t - lag, #buf
    if n == 1 or at <= buf[1].st then return buf[1] end
    local i = n - 1
    while i > 1 and buf[i].st > at do i = i - 1 end
    local a, b = buf[i], buf[i + 1]
    local k = (math.min(at, b.st + EXTRAPOLATE) - a.st) / math.max(b.st - a.st, 0.001)
    local kr = math.min(k, 1)
    return { loc = { X = lerp(a.loc.X, b.loc.X, k), Y = lerp(a.loc.Y, b.loc.Y, k), Z = lerp(a.loc.Z, b.loc.Z, k) },
        rot = rot(lerpAngle(a.rot.Pitch, b.rot.Pitch, kr), lerpAngle(a.rot.Yaw, b.rot.Yaw, kr), lerpAngle(a.rot.Roll, b.rot.Roll, kr)) }
end
M.bench = { add = add, sample = sample, reset = function() buf, offset, jitter, lag, lagAt = {}, nil, 0, nil, nil end }

-- Drawn from the frame hook, where LoadAsset kills the game ("Loading is stuck, flush
-- will never finish", player report 2026-12-25): the meshes are loaded on the mod's tick
-- and the parts are made once that is done.
local ready = false

-- The parked copy of the drone the other player flies: out of sight meanwhile.
local copyId, copyAway, copyTryAt = nil, false, -100

local function copyTick()
    if not copyId then return end
    local away = now() - heardAt <= SILENT_SECONDS
    if away == copyAway or now() - copyTryAt < 1 then return end
    local pc = props.findById(copyId)
    local a = pc and pc:IsValid() and pc:GetOwner()
    if not (a and a:IsValid()) then copyTryAt = now() return end
    a.RootComponent:SetSimulatePhysics(false)
    if not away and target then
        a:K2_SetActorLocationAndRotation(target.loc, target.rot, false, {}, true)
    end
    a:SetActorHiddenInGame(away)
    a:SetActorEnableCollision(not away)
    copyAway = away
    log("drönare %s: kopian %s", copyId, away and "gömd medan den andra flyger" or "nedsatt där den andra landade")
    if not away then copyId = nil end
end

function M.load()
    copyTick()
    if ready or not wanted then return end
    for asset in wanted:gmatch("%a,([^,;]+),[^;]*") do
        local o = StaticFindObject(asset)
        if not (o and o:IsValid()) then pcall(LoadAsset, asset) end
    end
    ready = true
end

local IDENTITY = { Translation = { X = 0, Y = 0, Z = 0 }, Rotation = { X = 0, Y = 0, Z = 0, W = 1 }, Scale3D = { X = 1, Y = 1, Z = 1 } }

local function clear()
    for _, s in ipairs(shown) do
        local c = StaticFindObject(s.path)
        if c and c:IsValid() then pcall(function() c:K2_DestroyComponent(c) end) end
    end
    shown = {}
end

local function build(puppet)
    clear()
    shownFor = puppet:GetAddress()
    for entry in (wanted or ""):gmatch("[^;]+") do
        local ok, err = pcall(function()
            local kind, asset, lx, ly, lz, rp, ry, rr, sx, sy, sz = entry:match(
                "^(%a),([^,]+),([^,]+),([^,]+),([^,]+),([^,]+),([^,]+),([^,]+),([^,]+),([^,]+),([^,]+)$")
            if not kind then return end
            local mesh = StaticFindObject(asset)
            if not (mesh and mesh:IsValid()) then log("drönare: hittar inte %s", asset) return end
            local c = puppet:AddComponentByClass(StaticFindObject(kind == "K" and SKEL_CLASS or STATIC_CLASS), true, IDENTITY, false)
            if kind == "K" then c:SetSkeletalMeshAsset(mesh) else c:SetStaticMesh(mesh) end
            pcall(function() c:SetCollisionEnabled(0) end)
            c:SetAbsolute(true, true, true)
            c:SetWorldScale3D({ X = tonumber(sx), Y = tonumber(sy), Z = tonumber(sz) })
            shown[#shown + 1] = { path = pathOf(c), loc = { X = tonumber(lx), Y = tonumber(ly), Z = tonumber(lz) },
                rot = rot(tonumber(rp), tonumber(ry), tonumber(rr)) }
        end)
        if not ok then log("drönare-fel: %s", tostring(err)) end
    end
    log("drönare: %d delar på dockan", #shown)
end

function M.handle(msg)
    if msg[1] == "dronm" then
        if msg[3] ~= wanted then wanted, shownFor, ready = msg[3], nil, false end
        return true
    end
    if msg[1] == "dronid" then
        if copyId ~= msg[3] then copyId, copyAway, copyTryAt = msg[3], false, -100 end
        return true
    end
    if msg[1] == "dronend" then
        if copyId == msg[3] then heardAt, copyTryAt = -100, -100 copyTick() end
        return true
    end
    if msg[1] ~= "dron" then return false end
    local n = {}
    for i = 3, 8 do n[#n + 1] = tonumber(msg[i]) or 0 end
    target = { loc = { X = n[1], Y = n[2], Z = n[3] }, rot = rot(n[4], n[5], n[6]) }
    heardAt = now()
    -- An older version sends no time: placed at the newest, as before.
    target.st = tonumber(msg[9])
    if target.st then add(target) end
    return true
end

-- Called every frame with the puppet.
function M.frame(puppet)
    if #shown > 0 and now() - heardAt > SILENT_SECONDS then
        clear()
        shownFor = nil
        return
    end
    if not (target and wanted and puppet and puppet:IsValid()) or now() - heardAt > SILENT_SECONDS then return end
    if shownFor ~= puppet:GetAddress() then
        if not ready then return end
        build(puppet)
    end
    local kml = StaticFindObject(KML)
    local p = target.st and #buf > 0 and sample(require("boat").frameNow()) or target
    local t = kml:MakeTransform(p.loc, p.rot, { X = 1, Y = 1, Z = 1 })
    for _, s in ipairs(shown) do
        local c = StaticFindObject(s.path)
        if c and c:IsValid() then
            c:K2_SetWorldLocationAndRotation(kml:TransformLocation(t, s.loc), kml:TransformRotation(t, s.rot), false, {}, true)
        end
    end
end

function M.reset()
    clear()
    wanted, shownFor, target, heardAt, ready = nil, nil, nil, -100, false
    M.bench.reset()
    listFor, list, listSentAt, flownId = nil, nil, -100, nil
    copyId, copyAway, copyTryAt = nil, false, -100
end

return M
