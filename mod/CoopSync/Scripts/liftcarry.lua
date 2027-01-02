-- Loose things on an elevator's floor. In singleplayer a pod stands still through a ride; with
-- two games it hopped 5-20 cm, tipped and slid, differently in each (bench 2027-01-02,
-- hissresa.lua; seen by meigrafd). Each game fastens what stands on the platform while it
-- moves and lets go when it has stopped, so it stays where it was put in both.
local M = {}

local native = require("native")
local alive = require("alive")
local props = require("props")

local KML = "/Script/Engine.Default__KismetMathLibrary"
local MISC = "/Script/Voyage.Default__VoyageMiscBlueprintFunctionLibrary"
local ABOVE, BELOW, EDGE = 300, 30, 20
local KEEP_WORLD = 1
-- Loose items, and modules not built in yet (the human pod is one).
local CLASSES = { "VoyageDynamicMeshActor", "VoyageModuleActor" }

local function standsOn(comp, base, ext, floorZ)
    local l = comp:K2_GetComponentLocation()
    if l.Z > floorZ + ABOVE or l.Z < floorZ - BELOW then return false end
    local p = StaticFindObject(KML):InverseTransformLocation(base, l)
    return math.abs(p.X) <= ext.X + EDGE and math.abs(p.Y) <= ext.Y + EDGE
end

local function loose(comp)
    if not comp:IsSimulatingPhysics(FName("None")) then return false end
    local pa = comp:GetAttachParent()
    if pa and pa:IsValid() then return false end
    return not StaticFindObject(MISC):IsPrimitiveWelded(comp)
end

-- Returns what was fastened, for release().
function M.fasten(lift, log)
    local out = {}
    local floor, box = lift.Platform, lift.CollisionDetectionBottom
    local base, ext, z = box:K2_GetComponentToWorld(), box:GetUnscaledBoxExtent(), floor:K2_GetComponentLocation().Z
    local held = props.heldComp()
    local heldAddr = alive.of(held) and held:GetAddress()
    for _, class in ipairs(CLASSES) do
        for _, a in ipairs(native.all(class, 0x10) or {}) do
            pcall(function()
                if not a:IsValid() or props.hasEnded(a) then return end
                local root = a.RootComponent
                if not alive.of(root) or root:GetAddress() == heldAddr then return end
                if not standsOn(root, base, ext, z) or not loose(root) then return end
                root:SetSimulatePhysics(false)
                root:K2_AttachToComponent(floor, FName("None"), KEEP_WORLD, KEEP_WORLD, KEEP_WORLD, false)
                out[#out + 1] = native.hold(root)
            end)
        end
    end
    if #out > 0 then log("hiss %s: %d lösa saker fästa under färden", lift:GetFName():ToString(), #out) end
    return out
end

function M.release(list)
    for _, k in ipairs(list) do
        pcall(function()
            local root = native.held(k)
            if not alive.of(root) then return end
            root:K2_DetachFromComponent(KEEP_WORLD, KEEP_WORLD, KEEP_WORLD, true)
            props.physicsOn(root)
        end)
    end
end

return M
