-- The harpoon gun on a boat (BP_Module_Harpoon_C). The gun aims its arm only while a player
-- of its own game sits at it, so the other player saw a still arm; the line was sent as an
-- ordinary cable, whose copy got its free end at the puppet and was made and removed again
-- for every shot (reports 20270102-200632-89d2, 20270102-080818-8560; bench 2027-01-02,
-- harpunarm.lua). Now the shooter's game sends the arm's pose and where the hook is, in the
-- gun's own frame, and the other game turns its arm and draws a taut line to the hook.
-- power.lua and placed.lua leave the line and the hook alone.
local M = {}

local alive = require("alive")
local props = require("props")

local CLASS = "VoyageModuleHarpoonActor"
local KML = "/Script/Engine.Default__KismetMathLibrary"
local PERSIST = "/Script/Voyage.VoyagePersistentActorComponent"
local MESH_COMPONENT = "/Script/Engine.StaticMeshComponent"
local LINE_MESH = "/Engine/BasicShapes/Cylinder.Cylinder"
local HOOK_MESH = "/Game/AssetSets/Modules/Harpoon/Meshes/SM_harpoonSpear.SM_harpoonSpear"
local IDENTITY = { Rotation = { X = 0, Y = 0, Z = 0, W = 1 }, Translation = { X = 0, Y = 0, Z = 0 }, Scale3D = { X = 1, Y = 1, Z = 1 } }
local PARTS = { "TurretComponent", "ShoulderComponent", "ForearmComponent", "BarrelComponent" }
local ANIM = { "ShoulderPitch", "ElbowPitch", "WristPitch" }
local SCAN_EVERY, SEND_EVERY, AFTER, SILENT = 5, 0.066, 2, 1.5
local LINE_WIDTH = 3   -- cm
local REACH2 = 20000 ^ 2

local net, log, localPC
local guns = {}           -- key -> { a, sentAt, last, activeAt }
local poses = {}          -- key -> { want = {}, cur = {}, hook, hookCur, at, line, tip }
local scanAt = -100
local failed = false

local function now() return os.clock() end
local function norm(v) return (v + 180) % 360 - 180 end

function M.init(netModule, logFn, localPCFn) net, log, localPC = netModule, logFn, localPCFn end

local function keyOf(a)
    local pc = a:GetComponentByClass(StaticFindObject(PERSIST))
    local id = alive.of(pc) and props.saveId(pc)
    return id and props.wire(id)
end

local function scan(t)
    scanAt = t
    local seen = {}
    for _, a in ipairs(FindAllOf(CLASS) or {}) do
        pcall(function()
            if not alive.of(a) or props.hasEnded(a) or a:GetFullName():find("Default__", 1, true) or not alive.of(a.RootComponent) then return end
            local key = keyOf(a)
            if not key then return end
            seen[key] = true
            local g = guns[key]
            if not (g and alive.of(g.a) and g.a:GetAddress() == a:GetAddress()) then guns[key] = { a = a, sentAt = -100, activeAt = -100 } end
        end)
    end
    for key in pairs(guns) do if not seen[key] then guns[key], poses[key] = nil, nil end end
    -- Loaded here and never in M.frame: LoadAsset from an actor's tick hangs and kills the game.
    if next(seen) then
        for _, mesh in ipairs({ LINE_MESH, HOOK_MESH }) do
            if not alive.of(StaticFindObject(mesh)) then LoadAsset(mesh) end
        end
    end
end

-- The hook once it has hit something; ProjectileComponent stays where it hit even when the
-- thing moves.
local function landedHook()
    local hook
    for _, x in ipairs(FindAllOf("BP_Harpoon_Attachment_C") or {}) do
        if alive.of(x) and not props.hasEnded(x) and not x:GetFullName():find("Default__", 1, true) then hook = x end
    end
    return hook
end

-- What the hook sits in follows the line in this game: stream it, or the other player sees
-- it lie still and then jump aboard.
local function streamCatch(g, hook)
    local thing = hook and hook:GetAttachParentActor()
    if not alive.of(thing) then return end
    if not (thing:IsA(StaticFindObject("/Script/Voyage.VoyageDynamicMeshActor")) or thing:IsA(StaticFindObject("/Script/Voyage.VoyageModuleActor"))) then return end
    local pc, root = thing:GetComponentByClass(StaticFindObject(PERSIST)), thing.RootComponent
    local id = alive.of(pc) and alive.of(root) and props.saveId(pc)
    if id and root:IsSimulatingPhysics(FName("None")) then
        if g.catch ~= id then g.catch = id log("harpun: %s i kroken, läget skickas", thing:GetFName():ToString()) end
        props.keepWatch(props.wire(id), root)
    end
end

local function send(key, g, t)
    local a = g.a
    local out = a:IsHookOut()
    if a:IsOperated() or out then g.activeAt = t end
    if t - g.activeAt > AFTER then g.last, g.catch = nil, nil return end
    if t - g.sentAt < SEND_EVERY then return end
    local f = {}
    for _, p in ipairs(PARTS) do
        local r = a[p].RelativeRotation
        f[#f + 1] = string.format("%.1f,%.1f", r.Yaw, r.pitch or r.Pitch or 0)
    end
    local an = a.ArmMeshComponent:GetAnimInstance()
    for _, n in ipairs(ANIM) do f[#f + 1] = string.format("%.1f", alive.of(an) and an[n] or 0) end
    local hook = "-"
    local landed = out and not a:IsHookFlying() and landedHook()
    if landed or out and alive.of(a.ProjectileComponent) then
        local at = landed and landed:K2_GetActorLocation() or a.ProjectileComponent:K2_GetComponentLocation()
        local l = StaticFindObject(KML):InverseTransformLocation(a:GetTransform(), at)
        hook = string.format("%.0f,%.0f,%.0f", l.X, l.Y, l.Z)
    end
    f[#f + 1] = hook
    local text = table.concat(f, ";")
    if text == g.last and t - g.sentAt < 0.5 then return end
    g.sentAt, g.last = t, text
    net.send("harp", key, text)
    if landed then pcall(streamCatch, g, landed) end
end

function M.tick()
    local t = now()
    if t - scanAt > SCAN_EVERY then scan(t) end
    if not next(guns) then return end
    local p = localPC().Pawn:K2_GetActorLocation()
    for key, g in pairs(guns) do
        local ok, err = pcall(function()
            if not alive.of(g.a) or props.hasEnded(g.a) then guns[key] = nil return end
            local l = g.a:K2_GetActorLocation()
            if (l.X - p.X) ^ 2 + (l.Y - p.Y) ^ 2 < REACH2 then send(key, g, t) end
        end)
        if not ok then guns[key] = nil log("harpun-fel %s: %s", key, tostring(err)) end
    end
end

function M.handle(msg)
    if msg[1] ~= "harp" then return false end
    local v, hook = {}, nil
    local i = 0
    for part in (msg[4] or ""):gmatch("[^;]+") do
        i = i + 1
        if i <= 4 then
            local y, p = part:match("^([^,]+),([^,]+)$")
            v[#v + 1], v[#v + 2] = tonumber(y) or 0, tonumber(p) or 0
        elseif i <= 7 then v[#v + 1] = tonumber(part) or 0
        else
            local x, y, z = part:match("^([^,]+),([^,]+),([^,]+)$")
            if x then hook = { X = tonumber(x), Y = tonumber(y), Z = tonumber(z) } end
        end
    end
    if #v ~= 11 then return true end
    local s = poses[msg[3]] or {}
    if not s.hook or not hook then s.hookCur = nil end
    s.want, s.hook, s.at = v, hook, now()
    poses[msg[3]] = s
    return true
end

local function part(a, mesh, material)
    local c = a:AddComponentByClass(StaticFindObject(MESH_COMPONENT), true, IDENTITY, false)
    c:SetStaticMesh(mesh)
    c:SetCollisionEnabled(0)
    c:SetAbsolute(true, true, true)
    if alive.of(material) then c:SetMaterial(0, material) end
    return c
end

local function drop(s)
    for _, f in ipairs({ "line", "tip" }) do
        local c = s[f]
        s[f] = nil
        if alive.of(c) then pcall(function() c:K2_DestroyComponent(c) end) end
    end
end

local function draw(a, s, k)
    if not s.hook then if s.line then drop(s) end return end
    local kml = StaticFindObject(KML)
    local from = a.BarrelComponent:K2_GetComponentLocation()
    for _, c in ipairs({ "HookSocket" }) do
        local ok, h = pcall(function() return a[c] end)
        if ok and alive.of(h) then from = h:K2_GetComponentLocation() end
    end
    local h = s.hookCur or kml:InverseTransformLocation(a:GetTransform(), from)
    h = { X = h.X + (s.hook.X - h.X) * k, Y = h.Y + (s.hook.Y - h.Y) * k, Z = h.Z + (s.hook.Z - h.Z) * k }
    s.hookCur = h
    local to = kml:TransformLocation(a:GetTransform(), h)
    local d = { X = to.X - from.X, Y = to.Y - from.Y, Z = to.Z - from.Z }
    local len = math.sqrt(d.X * d.X + d.Y * d.Y + d.Z * d.Z)
    if len < 5 then return end
    if not alive.of(s.line) then
        local lineMesh, hookMesh = StaticFindObject(LINE_MESH), StaticFindObject(HOOK_MESH)
        if not (alive.of(lineMesh) and alive.of(hookMesh)) then return end
        s.line = part(a, lineMesh, a.RootComponent:GetMaterial(0))
        s.tip = part(a, hookMesh)
    end
    local r = kml:MakeRotFromZ(d)
    s.line:SetWorldScale3D({ X = LINE_WIDTH / 100, Y = LINE_WIDTH / 100, Z = len / 100 })
    s.line:K2_SetWorldLocationAndRotation({ X = from.X + d.X / 2, Y = from.Y + d.Y / 2, Z = from.Z + d.Z / 2 }, r, false, {}, true)
    s.tip:K2_SetWorldLocationAndRotation(to, r, false, {}, true)
end

-- Every frame.
function M.frame()
    if not next(poses) then return end
    local t = now()
    for key, s in pairs(poses) do
        local g = guns[key]
        if g and alive.of(g.a) and not props.hasEnded(g.a) then
            local ok, err = pcall(function()
                local a = g.a
                -- The player here sits at it: this game's own pose counts.
                if a:IsOperated() or a:IsHookOut() then drop(s) poses[key] = nil return end
                if t - s.at > SILENT then drop(s) poses[key] = nil return end
                local k = math.min(1, math.max(0.05, (t - (s.frameAt or t)) * 12))
                s.frameAt = t
                s.cur = s.cur or { table.unpack(s.want) }
                for i, v in ipairs(s.want) do s.cur[i] = s.cur[i] + norm(v - s.cur[i]) * k end
                for i, p in ipairs(PARTS) do
                    a[p]:K2_SetRelativeRotation({ pitch = s.cur[i * 2], Pitch = s.cur[i * 2], Yaw = s.cur[i * 2 - 1], Roll = 0 }, false, {}, true)
                end
                local an = a.ArmMeshComponent:GetAnimInstance()
                if alive.of(an) then
                    for i, n in ipairs(ANIM) do an[n] = s.cur[8 + i] end
                    an.bHookOut = s.hook ~= nil
                end
                draw(a, s, k)
            end)
            if not ok then
                poses[key] = nil
                if not failed then failed = true log("harpun-fel %s: %s", key, tostring(err)) end
            end
        elseif t - s.at > SILENT then
            poses[key] = nil
        end
    end
end

function M.reset() guns, poses, scanAt, failed = {}, {}, -100, false end

return M
