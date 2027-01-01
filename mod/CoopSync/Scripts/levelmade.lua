-- What the level itself makes, once per world: the cables that lie ready
-- wired in a room (BP_CableBuilder, BP_CableBuilder_OverrideConstructor) and
-- whatever else a level actor with a VoyagePersistentRuntimeActorComponent
-- brings. The level actor (the builder) is the same in every game, the thing
-- it makes is not: each game makes its own the first time the place loads
-- there, with a save id of its own, and the builder keeps the thing's
-- PersistentUniqueIdRuntime (SpawnedId). Not PersistentUniqueId: the mod compared
-- with that one until 2027-01-01 and never named a cable (byggarid.lua).
--
-- The mod took such a cable for one its player had laid (no points and no
-- socket numbers of a save on it, power.lua NP.ofSave) and sent it: two
-- players went through a portal into a room with 16 of them, each game made
-- its 16 and a copy of each of the other's, the copies took the sockets, and
-- the game's own lay loose on the floor in that game alone (user 2026-12-20:
-- "cables lie around here that the other does not see, or I plug something in
-- and the other does not see it"; report 20261220-011746, the host's 16
-- "nil -> -|-|n" at 00:55:47 in one run of names with the 16 copies).
--
-- So such a thing goes by its builder's name in every game ("L" and the
-- builder's path, props.levelName): one thing, each game's own, like one of
-- the save. Which id belongs to which builder is told by the DLL as the game
-- makes a builder or sets its SpawnedId (native.fields, no walk and no poll);
-- without the DLL the builders are walked when something new is asked for.
local log = require("log")
local native = require("native")

local M = {}

M.CLASS = "/Script/Voyage.VoyagePersistentRuntimeActorComponent"
M.SHORT = "VoyagePersistentRuntimeActorComponent"
-- Without the DLL's watch: s between two walks over the builders, asked for by
-- a new thing no builder is known for. A walk is a FindAllOf (tens of ms); a
-- player lays a cable every few seconds at most.
M.RESCAN = 2

local names = {}        -- this game's runtime id of the thing (text) -> its name
local made = {}         -- name -> path of the cable
local taken = {}        -- name -> runtime id of the copy that stands for the cable now
local missedAt = {}     -- name -> when no cable was found for it
local goneSince = {}    -- builder's path -> first asked for without its cable
local watch             -- nil: not asked for yet; false: the DLL has none
local scanAt = -1e9
local failed = false
-- power.lua: fn(id, name) for each thing as its name becomes known.
M.onNamed = nil

-- The boat's level gets a new number each time it loads (power.lua stablePath).
local function stable(path) return (path:gsub("_LevelInstance_%d+%.", "_LevelInstance_#.")) end

-- The name of what the builder at this path makes.
function M.nameFor(path) return "L" .. stable(path) end

-- Is this wire name one of a level-made thing?
function M.isName(id) return type(id) == "string" and id:byte(1) == 76 end

-- One builder's component: the id it named anew and the builder's path, or false.
local function note(comp)
    local id = comp.SpawnedId
    if math.type(id) ~= "integer" or id == 0 then return false end
    local owner = comp:GetOwner()
    if not (owner and owner:IsValid()) then return false end
    local path = owner:GetFullName():match("%S+%s+(%S+)")
    -- Only a builder placed in the level has the same name in every game.
    if not (path and path:find("_UAID_", 1, true)) then return false end
    local raw, name = tostring(id), M.nameFor(path)
    if names[raw] == name then return false end
    names[raw] = name
    if M.onNamed then M.onNamed(raw, name) end
    return raw, path
end

local function heard(comp, quiet)
    local ok, new, path = pcall(note, comp)
    if not ok then
        if not failed then failed = true log.error("level-made: a builder could not be read: %s", tostring(new)) end
        return false
    end
    if new and not quiet then log.debug("level-made: %s is what %s made", new, path:match("[^.]+$")) end
    return new ~= false
end

-- Every builder that is loaded now.
function M.scan(t)
    scanAt = t or scanAt
    local n = 0
    for _, comp in ipairs(native.all(M.SHORT, native.LIVE_BANNED) or {}) do
        local okV, valid = pcall(function() return comp:IsValid() end)
        if okV and valid and heard(comp, true) then n = n + 1 end
    end
    if n > 0 then log.debug("level-made: %d things named by their builders", n) end
    return n
end

-- Every tick, before the cables are looked at (power.lua CS.hear).
function M.pump(t)
    if watch == nil then
        watch = native.fields and native.fields(M.CLASS, "SpawnedId") or false
        if not watch and native.fieldsOn then log.error("level-made: the DLL does not tell of builders, they are walked instead") end
        M.scan(t)
        return
    end
    if watch then native.changed(watch, function(comp) heard(comp) end) end
end

local function runtimeId(pc)
    local id = pc and pc:IsValid() and pc.PersistentUniqueIdRuntime
    return math.type(id) == "integer" and id ~= 0 and id or nil
end

local function persistOf(actor)
    return actor:GetComponentByClass(StaticFindObject("/Script/Voyage.VoyagePersistentActorComponent"))
end

-- The name of this cable (pc: its save component), or nil when no builder made it.
-- Only cables: power.lua is the one that finds the thing by its name again.
function M.nameOf(pc, actor, t)
    local id = runtimeId(pc)
    local raw = id and tostring(id)
    local n = raw and names[raw]
    if raw and not n and watch == false and t and not (t >= scanAt and t - scanAt < M.RESCAN) then
        M.scan(t)
        n = names[raw]
    end
    if not n or not actor:IsA("/Script/Voyage.ModulesConnectCable") then return nil end
    made[n] = actor:GetFullName():match("%S+%s+(%S+)")
    return n
end

-- A cable nobody knew until now: the builders are walked before it is asked for.
function M.ask(actor)
    M.scan()
    return M.nameOf(persistOf(actor), actor)
end

local function spawnedBy(builder)
    local comp = builder and builder:IsValid() and builder:GetComponentByClass(StaticFindObject(M.CLASS))
    local id = comp and comp:IsValid() and comp.SpawnedId
    return math.type(id) == "integer" and id ~= 0 and id or nil
end

-- This cable was made here in place of the one with this name (power.lua spawnCopy).
function M.take(name, actor)
    local id = runtimeId(persistOf(actor))
    if not id then return end
    names[tostring(id)], taken[name] = name, id
    made[name], missedAt[name] = actor:GetFullName():match("%S+%s+(%S+)"), nil
end

-- Asked after find() gave nothing: has this builder made its cable here, so that it
-- is removed and not just waiting to load? The builder must have stood here a while.
M.SETTLE = 5
function M.gone(builder)
    if not spawnedBy(builder) then return false end
    local path = builder:GetFullName():match("%S+%s+(%S+)")
    local t = os.clock()
    if not goneSince[path] or t - goneSince[path] > 60 then goneSince[path] = t end
    return t - goneSince[path] >= M.SETTLE
end

-- The cable with this name here, made by this builder or standing in for it.
function M.find(name, builder, t)
    local id = taken[name] or spawnedBy(builder)
    if not id then return nil end
    local a = made[name] and StaticFindObject(made[name])
    if a and a:IsValid() and runtimeId(persistOf(a)) == id then return a end
    made[name] = nil
    if missedAt[name] and t >= missedAt[name] and t - missedAt[name] < M.RESCAN then return nil end
    for _, c in ipairs(native.all("ModulesConnectCable", native.LIVE_BANNED) or {}) do
        local ok, hit = pcall(function() return c:IsValid() and runtimeId(persistOf(c)) == id end)
        if ok and hit then
            made[name], missedAt[name] = c:GetFullName():match("%S+%s+(%S+)"), nil
            return c
        end
    end
    missedAt[name] = t
    return nil
end

-- props.lua, after it forgot its names for a joiner: id, name of each.
function M.each() return pairs(names) end

function M.reset()
    taken, goneSince = {}, {}
    names, made, missedAt, watch, scanAt, failed = {}, {}, {}, nil, -1e9, false
end

return M
