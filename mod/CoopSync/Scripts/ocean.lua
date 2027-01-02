-- Loot floating in the water (crates, tyres, trash: dynamic mesh actors showing
-- a DA_ItemLoot item) is spawned at random by BP_OceanTrashArea in each game.
-- The host owns it: the guest's areas are stopped (MaxToSpawnActive 0) and
-- loot the guest spawns anyway is removed; new loot in the host's game is sent
-- as a drop, which the guest recreates and links by id like any dropped item.
-- Loot from the shared save has the same save id in both games.
--
-- Since 2026-11-16 the same goes for every loose item the game makes on its
-- own away from the players: an egg sack or crate bursting, a recycler on
-- land. Each game burst its own and the loot was there twice, appearing out
-- of nowhere in the other game. The host's is sent; the guest's is removed.
local M = {}

local native = require("native")
local alive = require("alive")

local PERSIST_CLASS = "/Script/Voyage.VoyagePersistentActorComponent"
local SCAN_SECONDS = 2
local LOAD_GRACE = 60          -- loot already there or streaming in counts as the save's
local OWN_DROP_RADIUS = 500    -- drops.lua handles what a player drops
local GUEST_GRACE = 5          -- a copy of the host's loot gets linked within this

local net, log, localPC, now, props, isHost
local worldSince, lastScan = nil, -100
local known = {}               -- save id -> true: loot seen before
local suspects = {}            -- guest: save id -> first seen
local stoppedAreas = {}

-- Night water egg sacks rise from the deep on their own buoyancy. The guest's
-- copies lost it and fell kilometres under the sea while the host's floated up
-- (bench 2026-12-01), so 2an saw almost none. The host sends the place of the
-- sacks it sent once a second; the guest's copy has no physics and follows.
local SACK_SECONDS, SACK_MOVE = 1, 20
local sentSacks = {}           -- host: wire id -> actor path
local sackSent = {}            -- host: wire id -> last place sent
local sackFollow = {}          -- guest: wire id -> { comp, from, to, t0, span, junk }
local lastSacks = -100

-- The same for floating junk: the guest's copy stood frozen where it was sent while the
-- host's drifted on (bench 2026-12-22). It follows until somebody takes hold of it.
local JUNK_LOW, JUNK_HIGH = -300, 150   -- cm: at the surface, not lifted out or sunk
local junkOf = {}              -- host: wire id -> local id

-- Lootable barrels (BP_Inventory_Container_Buoy_*): each game's own areas made them, at
-- their own places, and boxes.lua only syncs what lies in both games (bench 2026-12-22).
-- The host's are sent, again every BUOY_AGAIN for a guest that joined since. A copy sinks
-- even when its buoyancy is given anew (bench 2026-12-27, bojlada.lua): it follows too.
local BUOY, BUOY_AGAIN, BUOY_GRACE = "Container_Buoy", 30, 5
local buoys = {}               -- host: local id -> { at }; saved ones false
local buoySeen = {}            -- guest: local id -> first seen; true once settled

local function f1(v) return string.format("%.1f", v or 0) end

-- Every loose item in the world is gone through: the class is looked up once
-- per scan, not per item (scans took up to 107 ms in new areas, 2026-11-21).
-- FindObjects takes 2 ms for 1700 items, the calls on each item 27 ms, every
-- 2 s a stall (2026-11-24). What an item is, is kept by address and looked at
-- again after 20-40 s, spread so the items do not all come due at once; an
-- item without loot yet is looked at again soon.
local itemCache = {}           -- address -> { untilT, id, item, sack } or { untilT, none = true }
-- The level's loose scrap has no save id (0) in either game until something moves it;
-- then the game gives it one with no zone, as if made this session. The guest took its
-- own bumped scrap for its own loot and removed it in front of the player, 76 things in
-- one session (player report 2026-12-27, c096). Seen with id 0 once, it is the world's:
-- zero, with h (native.hold) and name for zeroNear. Many get their id within half a second
-- of loading, before any scan (bench): for those the guest asks the host first (owq).
local RECHECK, RECHECK_SPREAD, RECHECK_EMPTY = 20, 20, 4
-- After loading every item is new: 1900 checks a scan took 20-38 ms for the
-- first minute. The rest wait for the next scans.
local MAX_CHECKS = 300

local function loot()
    local c0 = os.clock()
    local ok, found = pcall(native.all, "VoyageDynamicMeshActor", 0x10)
    local c1, checked = os.clock(), 0
    local list = {}
    local persistCls = StaticFindObject(PERSIST_CLASS)
    if not (persistCls and persistCls:IsValid()) then return list end
    local t, cache = now(), {}
    for _, a in ipairs((ok and found) or {}) do
        pcall(function()
            local addr = a:GetAddress()
            local c = itemCache[addr]
            local was = c
            -- Over the cap an expired entry is used once more; a new one waits.
            if not (c and c.untilT > t) and checked >= MAX_CHECKS then
                if not c then return end
            elseif not (c and c.untilT > t) then
                checked = checked + 1
                c = { untilT = t + RECHECK_EMPTY * (1 + math.random()), none = true }
                if a:IsValid() then
                    local it = a.CurrentVisualizeItem
                    local pc = it and it:IsValid() and a:GetComponentByClass(persistCls)
                    local id = pc and pc:IsValid() and pc.PersistentUniqueId
                    if was and was.zero then c.zero, c.h, c.name, c.paired = true, was.h, was.name, was.paired
                    elseif id == 0 then c.zero, c.h, c.name = true, native.hold(a), it:GetFName():ToString() end
                    if id and id ~= 0 then
                        -- Placed in the level (_UAID_): part of the map in both games. Its
                        -- id in props.lua is the path, so the guest's removal of one it
                        -- took for its own was not suppressed and the host lost the
                        -- original (477 items at Lazarus Complex, bench 2026-12-11).
                        local okZ, zone = pcall(function() return pc.LastStoredZoneId:ToString() end)
                        local placed = a:GetFName():ToString():find("_UAID_", 1, true) ~= nil
                        local z = c
                        c = { untilT = t + RECHECK + math.random() * RECHECK_SPREAD, id = tostring(id), item = it,
                            sack = a:GetClass():GetFName():ToString():find("Eggsack", 1, true) ~= nil,
                            saved = z.zero or placed or (okZ and zone ~= "None" and zone ~= ""),
                            zero = z.zero, h = z.h, name = z.name, paired = z.paired }
                        if z.zero or not c.saved then props.loose[c.id] = true end
                    end
                end
            end
            cache[addr] = c
            if (c.zero or c.id) and not (was and (was.zero or was.id)) and next(props.late) then props.lateNew(a) end
            if not c.none then list[#list + 1] = { actor = a, id = c.id, item = c.item, sack = c.sack, saved = c.saved } end
        end)
    end
    for addr, c in pairs(itemCache) do
        if c.h and not cache[addr] then native.unhold(c.h) end
    end
    itemCache = cache
    local c2 = os.clock()
    if (c2 - c0) * 1000 > 15 then
        log("hav: genomgång %.0f ms (sökning %.0f, %d av %d kontrollerade, minne %.0f MB)", (c2 - c0) * 1000, (c1 - c0) * 1000,
            checked, #((ok and found) or {}), collectgarbage("count") / 1024)
    end
    return list
end

-- The level's thing of that item nearest the place that no thing of the other game is
-- paired with yet: its cache entry and save component.
local function zeroNear(name, x, y, z, radius)
    local best, bestPc, bestD = nil, nil, radius * radius
    local cls = StaticFindObject(PERSIST_CLASS)
    for addr, c in pairs(itemCache) do
        if c.zero and c.name == name and not c.paired and not props.zeroPaired[addr] and not (c.id and props.isCopy(c.id)) then
            local a = native.held(c.h)
            local l = a and a:K2_GetActorLocation()
            local d = l and (l.X - x) ^ 2 + (l.Y - y) ^ 2 + (l.Z - z) ^ 2
            if d and d < bestD then
                local pc = a:GetComponentByClass(cls)
                if pc and pc:IsValid() then best, bestPc, bestD = c, pc, d end
            end
        end
    end
    return best, bestPc, math.sqrt(bestD)
end

local function nearOwnPawn(a)
    local ok, near = pcall(function()
        local p, l = localPC().Pawn:K2_GetActorLocation(), a:K2_GetActorLocation()
        return (p.X - l.X) ^ 2 + (p.Y - l.Y) ^ 2 + (p.Z - l.Z) ^ 2 < OWN_DROP_RADIUS ^ 2
    end)
    return ok and near
end

-- Within reach of the player drops.lua sends what is new. What it refused (made over 5 m
-- away beside a machine, "not my machine's") was then left to it here for good once the
-- player walked up: scrap, batteries and tyres that only one of the two had, and that the
-- other's game could not find when they were taken (player reports 2026-12-25). Still
-- unsent after NEAR_GRACE it is sent. Not where the other's copy of the same lies: then
-- both games made it.
local NEAR_GRACE, TWIN = 8, 300
local function settleNear(x, items)
    if x.sack then return true end
    suspects[x.id] = suspects[x.id] or now()
    if now() - suspects[x.id] < NEAR_GRACE then return false end
    suspects[x.id] = nil
    pcall(function()
        local l, item = x.actor:K2_GetActorLocation(), x.item:GetFullName()
        for _, o in ipairs(items) do
            if o.id ~= x.id and props.isCopy(o.id) and o.item:IsValid() and o.item:GetFullName() == item then
                local p = o.actor:K2_GetActorLocation()
                if (p.X - l.X) ^ 2 + (p.Y - l.Y) ^ 2 + (p.Z - l.Z) ^ 2 < TWIN ^ 2 then return end
            end
        end
        if require("drops").sendLate(x.actor, x.id) then
            log("värld: %s (id %s) vid mig hade aldrig skickats, skickat nu", x.item:GetFName():ToString(), x.id)
        end
    end)
    return true
end

-- A copy made for the other player's drop is linked to their id.
local function isLinked(id) return props.isCopy(id) end

local function stopAreas()
    local ok, found = pcall(native.all, "VoyageOceanTrashArea", 0x10)
    for _, a in ipairs((ok and found) or {}) do
        pcall(function()
            if a:IsValid() and a.MaxToSpawnActive ~= 0 then
                local name = a:GetFName():ToString()
                if not stoppedAreas[name] then log("hav: stoppar eget skräpområde %s (max %d)", name, a.MaxToSpawnActive) end
                stoppedAreas[name] = stoppedAreas[name] or a.MaxToSpawnActive
                a.MaxToSpawnActive = 0
            end
        end)
    end
end

-- A guest alone far from the host (alone.lua): its stopped areas spawn again.
local function resumeAreas()
    local ok, found = pcall(native.all, "VoyageOceanTrashArea", 0x10)
    for _, a in ipairs((ok and found) or {}) do
        pcall(function()
            local name = a:GetFName():ToString()
            local max = stoppedAreas[name]
            if a:IsValid() and type(max) == "number" and a.MaxToSpawnActive == 0 then
                a.MaxToSpawnActive = max
                stoppedAreas[name] = nil
                log("hav: startar eget skräpområde %s igen (max %d)", name, max)
            end
        end)
    end
end

-- A copy of the guest's drop shows up a moment before drops.lua links it; sent
-- as new loot in that moment, the guest's grinder scraps came back to it and
-- lay there (2026-11-24). New loot is sent once it has stayed unlinked a while.
local HOST_GRACE = 4

-- Loot from the save streams in whenever a player comes near (world partition),
-- long after the load grace: the host sent it as new, 792 items on arriving at
-- Lazarus Complex (bench 2026-12-11), and the guest, which streamed in the same
-- items from the same save, got copies on top and removed its own. An item the
-- save has stored carries the zone it was stored in; one made this session has
-- none (LastStoredZoneId None).
local function hostScan(baseline)
    local sent = 0
    local items = loot()
    for _, x in ipairs(items) do
        if x.saved and not known[x.id] then known[x.id] = true suspects[x.id] = nil end
        if not known[x.id] and props.zeroPaired[x.actor:GetAddress()] then known[x.id] = true suspects[x.id] = nil end
        -- Scrapped before HOST_GRACE was over it was sent all the same, after its "gone": the
        -- guest got a table the host did not have (report 20261227-152353-efaf).
        local ended = not known[x.id] and props.hasEnded(x.actor)
        if ended then suspects[x.id] = nil end
        if not ended and not known[x.id] and not baseline and not isLinked(x.id) and not props.sentDrops[x.id] then
            suspects[x.id] = suspects[x.id] or now()
        end
        if not ended and not known[x.id] and (baseline or isLinked(x.id) or props.sentDrops[x.id] or now() - suspects[x.id] >= HOST_GRACE) then
            local mine = not baseline and not isLinked(x.id) and not props.sentDrops[x.id]
            local near = mine and nearOwnPawn(x.actor)
            if not near or settleNear(x, items) then known[x.id] = true suspects[x.id] = nil end
            if mine and not near then
                local l, r = x.actor:K2_GetActorLocation(), x.actor:K2_GetActorRotation()
                props.markOwn(x.id)
                if x.sack then sentSacks[props.wire(x.id)] = x.actor:GetFullName():match("%S+%s+(%S+)") end
                net.send("drop", props.wire(x.id), x.item:GetFullName():match("%S+%s+(%S+)"), f1(l.X), f1(l.Y), f1(l.Z),
                    f1(RotP(r)), f1(r.Yaw), f1(r.Roll), 1, "w")
                sent = sent + 1
                props.seaJunk[x.id] = true
                if not x.sack and l.Z > JUNK_LOW and l.Z < JUNK_HIGH then
                    local w = props.wire(x.id)
                    sentSacks[w], junkOf[w] = x.actor:GetFullName():match("%S+%s+(%S+)"), x.id
                end
                log("värld: nytt föremål %s (id %s) skickat", x.item:GetFName():ToString(), x.id)
            end
        end
    end
    return sent
end

-- Egg sacks: both games hand out the same new save ids, so a guest's own sack
-- could carry the id of a host's sack elsewhere and was kept as the host's
-- (2026-11-17). Here only sacks from the save and the mod's copies stay.
local sackPaths = {}           -- guest: path -> true for sacks present at load

local function guestSacks(baseline, items)
    for _, x in ipairs(items) do
        pcall(function()
            if not x.sack then return end
            local path = x.actor:GetFullName():match("%S+%s+(%S+)")
            if baseline or x.saved then sackPaths[path] = true return end
            if sackPaths[path] or props.claimedPaths[path] then return end
            suspects[path] = suspects[path] or now()
            if now() - suspects[path] > GUEST_GRACE then
                suspects[path] = nil
                sackPaths[path] = true
                -- Removed here: the scan below goes through the same list.
                known[x.id] = true
                props.suppressGone(x.id)
                log("värld: egen äggsäck (id %s) är inte värdens, tas bort", x.id)
                x.actor:K2_DestroyActor()
            end
        end)
    end
end

-- Guest: the host is asked before a thing is removed. Physics settles the same thing up to
-- metres apart in the two games (props.lua IDENT_RADIUS_ZERO).
local ASK_WAIT, ASK_RADIUS, TAKE_RADIUS = 5, 1500, 300
-- The game makes that scrap only round its own player (none without an id was over 18 m
-- away, bench 2026-12-27): a host further off has none of it and cannot tell. "2" then.
local KNOWS_RADIUS = 1000
local asked = {}               -- wire id -> { id, at, answer }

local function askHost(x)
    props.markOwn(x.id)
    local w = props.wire(x.id)
    local l = x.actor:K2_GetActorLocation()
    asked[w] = { id = x.id, at = now() }
    net.send("owq", w, x.item:GetFName():ToString(), f1(l.X), f1(l.Y), f1(l.Z))
    return asked[w]
end

local function answerGuest(msg)
    local c, pc, d = zeroNear(msg[4], tonumber(msg[5]), tonumber(msg[6]), tonumber(msg[7]), ASK_RADIUS)
    if c then
        c.paired = true
        props.pairZero(msg[3], pc)
        log("värld: gästens %s %s är min utan sparat id (%.0f cm)", msg[4], msg[3], d)
    end
    local answer = c and "1" or "0"
    if not c then
        local l = localPC().Pawn:K2_GetActorLocation()
        local dx, dy, dz = l.X - tonumber(msg[5]), l.Y - tonumber(msg[6]), l.Z - tonumber(msg[7])
        if dx * dx + dy * dy + dz * dz > KNOWS_RADIUS ^ 2 then answer = "2" end
    end
    net.send("owr", msg[3], answer)
end

-- Guest: a copy of the host's same thing lies near: both games made it (a creature's
-- loot), and ours is the one too many.
local function hasTwin(x, items)
    local l, item = x.actor:K2_GetActorLocation(), x.item:GetFName():ToString()
    -- Dead creatures leave it, in each game at its own place; never the level.
    if item:find("^DA_Material_Bio_") then return true end
    for _, o in ipairs(items) do
        if o.id ~= x.id and props.isCopy(o.id) and o.actor:IsValid() and o.item:GetFName():ToString() == item then
            local p = o.actor:K2_GetActorLocation()
            if (p.X - l.X) ^ 2 + (p.Y - l.Y) ^ 2 + (p.Z - l.Z) ^ 2 < ASK_RADIUS ^ 2 then return true end
        end
    end
    return false
end

-- Guest: loot the host sends as new that lies here already, made by the level without an
-- id: ours is the host's, no second one is made.
function M.takeOver(msg)
    if isHost or msg[12] ~= "w" then return false end
    local x, y, z = tonumber(msg[5]), tonumber(msg[6]), tonumber(msg[7])
    local name = (msg[4] or ""):match("[^.]+$")
    if not (x and y and z and name) or name:find("EggSack", 1, true) then return false end
    local ok, done = pcall(function()
        local c, pc, d = zeroNear(name, x, y, z, TAKE_RADIUS)
        if not c then return false end
        c.paired = true
        props.pairZero(msg[3], pc)
        log("värld: värdens %s %s ligger redan här utan sparat id (%.0f cm)", name, msg[3], d)
        return true
    end)
    if not ok then log("värld: %s", tostring(done)) end
    return ok and done
end

local function guestScan(baseline)
    local items = loot()
    pcall(guestSacks, baseline, items)
    for _, x in ipairs(items) do
        if not known[x.id] then
            if baseline or x.saved or isLinked(x.id) or props.sentDrops[x.id]
                or props.zeroPaired[x.actor:GetAddress()] then
                known[x.id] = true
            elseif nearOwnPawn(x.actor) or require("freight").nearRequester(x.actor:K2_GetActorLocation()) then
                if settleNear(x, items) then known[x.id] = true end
            else
                suspects[x.id] = suspects[x.id] or now()
                local q = asked[props.wire(x.id)]
                if now() - suspects[x.id] > GUEST_GRACE and not q then q = askHost(x) end
                if q and q.answer == "2" then
                    local okT, twin = pcall(hasTwin, x, items)
                    q.answer = okT and twin and "0" or "1"
                    -- Sent later by the host after all, it is paired with this one (takeOver).
                    local c = q.answer == "1" and itemCache[x.actor:GetAddress()]
                    if c and not c.zero then c.zero, c.saved, c.h, c.name = true, true, native.hold(x.actor), x.item:GetFName():ToString() end
                end
                if q and q.answer == "1" then
                    known[x.id], suspects[x.id] = true, nil
                    log("värld: eget föremål %s (id %s) kan vara värdens utan sparat id, behålls", x.item:GetFName():ToString(), x.id)
                elseif q and (q.answer == "0" or now() - q.at > ASK_WAIT) then
                    known[x.id] = true
                    suspects[x.id] = nil
                    props.suppressGone(x.id)
                    log("värld: eget föremål %s (id %s) finns inte hos värden, tas bort", x.item:GetFName():ToString(), x.id)
                    pcall(function() x.actor:K2_DestroyActor() end)
                end
            end
        end
    end
end

local function sendSacks()
    if now() - lastSacks < SACK_SECONDS then return end
    lastSacks = now()
    local parts = {}
    for id, path in pairs(sentSacks) do
        local a = StaticFindObject(path)
        local l = a and a:IsValid() and a:K2_GetActorLocation()
        local junk = junkOf[id]
        if not l then
            if buoys[id] then net.send("buoyx", id) buoys[id] = nil end
            sentSacks[id], sackSent[id], junkOf[id] = nil, nil, nil
        elseif junk and (not props.seaJunk[junk] or l.Z < JUNK_LOW or l.Z > JUNK_HIGH or props.onBoat(l)) then
            sentSacks[id], sackSent[id], junkOf[id] = nil, nil, nil
        else
            local was = sackSent[id]
            if not was or (l.X - was.X) ^ 2 + (l.Y - was.Y) ^ 2 + (l.Z - was.Z) ^ 2 > SACK_MOVE ^ 2 then
                sackSent[id] = { X = l.X, Y = l.Y, Z = l.Z }
                parts[#parts + 1] = string.format("%s:%s:%s:%s", id, f1(l.X), f1(l.Y), f1(l.Z))
            end
        end
    end
    if #parts > 0 then net.send("sackp", table.concat(parts, ";")) end
end

-- Without physics nothing pushes it, but it pushes: a sack rising under the boat this game
-- moves lifted it 9 m with no throttle (report 20270102-074022-c19f, agglyft.lua). Query
-- only: the boat goes through, aiming still finds it.
local function pushNothing(a)
    for _, e in ipairs(a:K2_GetComponentsByClass(StaticFindObject("/Script/Engine.PrimitiveComponent")) or {}) do
        pcall(function()
            local c = e.get and e:get() or e
            if c:GetCollisionEnabled() == 3 then c:SetCollisionEnabled(1) end
        end)
    end
end

local function receiveSacks(msg)
    for id, x, y, z in (msg[3] or ""):gmatch("([^:;]+):([%d%.%-]+):([%d%.%-]+):([%d%.%-]+)") do
        pcall(function()
            local to = { X = tonumber(x), Y = tonumber(y), Z = tonumber(z) }
            local f = sackFollow[id]
            if not (f and f.comp:IsValid()) then
                local pc = props.findById(id)
                local owner = pc and pc:GetOwner()
                local root = owner and owner:IsValid() and owner.RootComponent
                if not (root and root:IsValid()) then return end
                local cls = owner:GetClass():GetFName():ToString()
                local junk = not cls:find("Eggsack", 1, true) and not cls:find(BUOY, 1, true)
                -- Junk that floats by itself, is held or carried is left alone.
                if junk and (root:IsSimulatingPhysics(FName("None")) or alive.of(root:GetAttachParent())) then return end
                root:SetSimulatePhysics(false)
                if not junk then pushNothing(owner) end
                root:K2_SetWorldLocation(to, false, {}, true)
                sackFollow[id] = { comp = root, from = to, to = to, t0 = now(), span = SACK_SECONDS, junk = junk }
                if not junk then log("%s %s följer värden", cls, id) end
                return
            end
            local t = now()
            local k = math.min(1, (t - f.t0) / f.span)
            f.from = { X = f.from.X + (f.to.X - f.from.X) * k, Y = f.from.Y + (f.to.Y - f.from.Y) * k, Z = f.from.Z + (f.to.Z - f.from.Z) * k }
            f.to, f.t0 = to, t
        end)
    end
end

local function followSacks()
    local t = now()
    for id, f in pairs(sackFollow) do
        local ok = pcall(function()
            if not f.comp:IsValid() then error("borta") end
            if f.junk then
                -- Taken hold of: its physics has no buoyancy, and thrown back it sank.
                local loose = f.comp:IsSimulatingPhysics(FName("None"))
                if loose then props.physicsOn(f.comp) end
                if loose or alive.of(f.comp:GetAttachParent()) then sackFollow[id] = nil return end
                if t - f.t0 > f.span + 0.5 then return end
            end
            local k = math.min(1, (t - f.t0) / f.span)
            f.comp:K2_SetWorldLocation({ X = f.from.X + (f.to.X - f.from.X) * k, Y = f.from.Y + (f.to.Y - f.from.Y) * k,
                Z = f.from.Z + (f.to.Z - f.from.Z) * k }, false, {}, true)
        end)
        if not ok then sackFollow[id] = nil end
    end
end

local function zoneOf(pc)
    local ok, z = pcall(function() return pc.LastStoredZoneId:ToString() end)
    return ok and z ~= "" and z ~= "None" and z or nil
end

-- The barrels among the containers boxes.lua keeps a list of: fn(local id, actor, save component).
local function eachBuoy(fn)
    local cls = StaticFindObject(PERSIST_CLASS)
    for _, cand in ipairs(require("boxes").list()) do
        if cand.path:find(BUOY, 1, true) then
            local inv = StaticFindObject(cand.path)
            local a = inv and inv:IsValid() and inv:GetOwner()
            local pc = a and a:IsValid() and a:GetComponentByClass(cls)
            if pc and pc:IsValid() then fn(cand.id, a, pc) end
        end
    end
end

local function hostBuoys()
    eachBuoy(function(id, a, pc)
        local w = props.wire(id)
        if buoys[id] == false or isLinked(id) then return end
        local b = buoys[w]
        if not b then
            if zoneOf(pc) then buoys[id] = false return end
            props.markOwn(id)
            w = props.wire(id)
            b = { at = -100 }
            buoys[w] = b
            sentSacks[w] = a:GetFullName():match("%S+%s+(%S+)")
            log("hav: ny bojlåda %s, skickas", id)
        end
        if now() - b.at < BUOY_AGAIN then return end
        b.at = now()
        local l, r = a:K2_GetActorLocation(), a:K2_GetActorRotation()
        net.send("buoy", w, a:GetClass():GetFullName():match("%S+%s+(%S+)"), f1(l.X), f1(l.Y), f1(l.Z), f1(r.Yaw),
            a.InitialLootSpawned and 1 or 0, id)
    end)
end

local function removeBuoy(id, a)
    props.suppressGone(id)
    require("persist").destroy(a)
end

-- Guest: a barrel its own areas made before they were stopped.
local function guestBuoys()
    eachBuoy(function(id, a, pc)
        if buoySeen[id] == true then return end
        if isLinked(id) or zoneOf(pc) then buoySeen[id] = true return end
        buoySeen[id] = buoySeen[id] or now()
        if now() - buoySeen[id] < BUOY_GRACE or nearOwnPawn(a) then return end
        buoySeen[id] = nil
        log("hav: egen bojlåda %s är inte värdens, tas bort", id)
        removeBuoy(id, a)
    end)
end

local function makeBuoy(msg)
    local w, path, id = msg[3], msg[4], msg[10]
    local there = props.findById(w)
    if there and there:IsValid() then return end
    -- From the save in both games: named, not made again.
    local same = id and props.findById(id)
    if same and same:IsValid() and zoneOf(same) then props.alias(w, id, same) return end
    local cls = StaticFindObject(path)
    if not (cls and cls:IsValid()) then
        pcall(LoadAsset, (path:gsub("_C$", "")))
        cls = StaticFindObject(path)
    end
    local ps = native.first("VoyagePersistentSubsystem")
    if not (cls and cls:IsValid() and ps and ps:IsValid()) then log("hav: bojlåda %s, klassen %s finns inte här", w, path) return end
    local yaw = math.rad((tonumber(msg[8]) or 0) / 2)
    local a = ps:SpawnRuntimeActorFromClass(ps:GetOuter(), cls, nil, { Rotation = { X = 0, Y = 0, Z = math.sin(yaw), W = math.cos(yaw) },
        Translation = { X = tonumber(msg[5]), Y = tonumber(msg[6]), Z = tonumber(msg[7]) }, Scale3D = { X = 1, Y = 1, Z = 1 } }, { Value = 0 }, nil, {})
    local pc = a and a:IsValid() and a:GetComponentByClass(StaticFindObject(PERSIST_CLASS))
    local mine = pc and pc:IsValid() and pc.PersistentUniqueId
    if not mine or mine == 0 then
        log("hav: bojlåda %s kunde inte göras", w)
        if a and a:IsValid() then a:K2_DestroyActor() end
        return
    end
    props.alias(w, tostring(mine), pc)
    a.InitialLootSpawned = msg[9] == "1"
    -- An empty barrel sinks and goes after about 100 s, and the copy is empty until the
    -- guest comes near (boxes.lua): it went, near the guest also at the host (report
    -- 20261230-182128-0562). The host's sinks when it is emptied, and takes this one along.
    pcall(function() a.CanSink = false end)
    stopAreas()
    a.RootComponent:SetSimulatePhysics(false)
    pushNothing(a)
    require("persist").keepOut(a)
    log("hav: värdens bojlåda %s gjord här som %s", w, tostring(mine))
end

local function dropBuoy(w)
    local pc = props.findById(w)
    local a = pc and pc:IsValid() and pc:GetOwner()
    sackFollow[w] = nil
    if not (a and a:IsValid()) then return end
    log("hav: värdens bojlåda %s är borta, tas bort här", w)
    removeBuoy(tostring(pc.PersistentUniqueId), a)
end

function M.handle(msg)
    if msg[1] == "buoy" or msg[1] == "buoyx" then
        if not isHost then
            local ok, err = pcall(msg[1] == "buoy" and makeBuoy or function(m) dropBuoy(m[3]) end, msg)
            if not ok then log("hav: bojlåda: %s", tostring(err)) end
        end
        return true
    end
    if msg[1] == "owq" then
        if isHost then
            local ok, err = pcall(answerGuest, msg)
            if not ok then log("värld: %s", tostring(err)) end
        end
        return true
    elseif msg[1] == "owr" then
        if asked[msg[3]] then asked[msg[3]].answer = msg[4] end
        return true
    end
    if msg[1] ~= "sackp" then return false end
    if not isHost then pcall(receiveSacks, msg) end
    return true
end

function M.init(netModule, logFn, localPCFn, nowFn, propsModule, host)
    net, log, localPC, now, props, isHost = netModule, logFn, localPCFn, nowFn, propsModule, host
end

function M.reset()
    worldSince, lastScan, known, suspects, stoppedAreas, sackPaths, itemCache = nil, -100, {}, {}, {}, {}, {}
    sentSacks, sackSent, sackFollow, lastSacks = {}, {}, {}, -100
    junkOf, buoys, buoySeen = {}, {}, {}
    asked = {}
end

function M.tick()
    worldSince = worldSince or now()
    if isHost then pcall(sendSacks) else followSacks() end
    if now() - lastScan < SCAN_SECONDS then return end
    lastScan = now()
    -- Alone far from the host (alone.lua): this game's own loot and sacks are
    -- kept there; back near the host, guestScan removes them as ever.
    local alone = not isHost and require("alone").on()
    if not isHost then pcall(alone and resumeAreas or stopAreas) end
    local baseline = now() - worldSince < LOAD_GRACE
    if isHost then hostScan(baseline) elseif not alone then guestScan(baseline) end
    if not alone then
        local ok, err = pcall(isHost and hostBuoys or guestBuoys)
        if not ok then log("hav: bojlådor: %s", tostring(err)) end
    end
end

return M
