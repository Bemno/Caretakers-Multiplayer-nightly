-- What the companion bear (bear.lua) wears and has in its backpack. Both players can open
-- it, so the side that changed it last sends all of it (bearbag) and the other game sets its
-- bear to that. A bear first seen here is asked for (bearbagq) from the game it runs in.
-- Clothes are put on and taken off with the game's own Wear and TakeOff.
local M = {}

local POLL_EVERY, ASK_AGAIN, LATE_WRITE, CROSS = 0.5, 5, 1, 1

local net, log, now, isHost, boxes, bag
local known = {}        -- bear key -> { sum, asked, sentAt } (sum nil until the other answered)
local late = {}         -- { key, states, at }: written again (peerinv.lua, LATE_WRITE)
local lastPoll = -100

local function item(slot) return slot.AssetName:ToString() end

local function worn(a)
    local out = {}
    a.EquipmentComponent.Items:ForEach(function(k, v)
        local s = v:get()
        out[#out + 1] = { slot = k:get(), name = item(s) }
    end)
    table.sort(out, function(x, y) return x.slot < y.slot end)
    return out
end

local function sumOf(a)
    local parts = { bag.fingerprint(a.WeightInventory), bag.fingerprint(a.OutputInventory) }
    for _, w in ipairs(worn(a)) do parts[#parts + 1] = w.slot .. "=" .. w.name end
    return table.concat(parts, " ")
end

local function send(key, a, k)
    k.sum, k.sentAt = sumOf(a), now()
    local paths = {}
    for p in pairs(boxes.counts(a.EquipmentComponent)) do paths[p:match("[^%.]+$")] = p end
    local states, clothes = bag.slotStates(a.EquipmentComponent), {}
    for _, w in ipairs(worn(a)) do
        local p = paths[w.name:match("[^%.:]+$")]
        if p then clothes[#clothes + 1] = w.slot .. "=" .. p .. "=" .. ((states[w.name] or {})[1] or "") end
    end
    net.send("bearbag", key, boxes.encode(boxes.counts(a.WeightInventory)), bag.encodeStates(bag.slotStates(a.WeightInventory)),
        boxes.encode(boxes.counts(a.OutputInventory)), bag.encodeStates(bag.slotStates(a.OutputInventory)), table.concat(clothes, ";"))
end

local function keysOf(inv)
    local set = {}
    inv.Items:ForEach(function(k) set[k:get()] = true end)
    return set
end

local function dress(a, clothes)
    local want, bagInv = {}, a.WeightInventory
    for slot, path, state in clothes:gmatch("(%d+)=([^=;]+)=([^;]*)") do want[tonumber(slot)] = { path = path, state = state } end
    for _, w in ipairs(worn(a)) do
        local t = want[w.slot]
        if t and t.path:match("[^%.]+$") == w.name:match("[^%.:]+$") then want[w.slot] = nil
        else a:TakeOff(w.slot, bagInv) end
    end
    for _, t in pairs(want) do
        local it = boxes.loadItem(t.path)
        local before = keysOf(bagInv)
        if it and (bagInv:AddItems({ [it] = 1 }, true, true, 0) or 0) > 0 then
            local fresh = {}
            for k in pairs(keysOf(bagInv)) do if not before[k] then fresh[k] = true end end
            local at = next(fresh)
            if at then
                if t.state ~= "" then
                    local name
                    bagInv.Items:ForEach(function(k, v) if k:get() == at then name = item(v:get()) end end)
                    pcall(bag.writeStates, bagInv, { [name] = { t.state } }, fresh)
                end
                if not a:Wear(bagInv, at) then log("björn: %s gick inte att ta på", t.path) end
            end
        end
    end
end

local function fill(inv, counts, states)
    boxes.apply(inv, (boxes.diff(boxes.counts(inv), boxes.decode(counts))))
    pcall(bag.writeStates, inv, bag.decodeStates(states), nil)
end

local function set(key, a, k, msg)
    -- Clothes first: what is taken off lands in the backpack, which is then set.
    dress(a, msg[8] or "")
    fill(a.WeightInventory, msg[4], msg[5])
    fill(a.OutputInventory, msg[6], msg[7])
    k.sum = sumOf(a)
    late[#late + 1] = { key = key, w = msg[5], o = msg[7], at = now() + LATE_WRITE }
    log("björn: %s ryggsäck och kläder från den andra: %s", key, k.sum)
end

local function writeLate(t)
    for i = #late, 1, -1 do
        local w = late[i]
        if t >= w.at then
            table.remove(late, i)
            local a = require("bear").actor(w.key)
            if a then
                pcall(bag.writeStates, a.WeightInventory, bag.decodeStates(w.w), nil)
                pcall(bag.writeStates, a.OutputInventory, bag.decodeStates(w.o), nil)
            end
        end
    end
end

function M.tick()
    local t = now()
    if t - lastPoll < POLL_EVERY then return end
    lastPoll = t
    writeLate(t)
    local there = {}
    require("bear").each(function(key, a, runsHere)
        there[key] = true
        local k = known[key]
        if not k then
            k = {}
            known[key] = k
            if runsHere then k.sum = sumOf(a) end
        end
        if not k.sum then
            if t - (k.asked or -100) >= ASK_AGAIN then k.asked = t net.send("bearbagq", key) end
            return
        end
        if sumOf(a) ~= k.sum then
            send(key, a, k)
            log("björn: %s ryggsäck eller kläder ändrade här: %s", key, k.sum)
        end
    end)
    for key in pairs(known) do if not there[key] then known[key] = nil end end
end

function M.handle(msg)
    if msg[1] ~= "bearbag" and msg[1] ~= "bearbagq" then return false end
    local key = msg[3]
    local a = require("bear").actor(key)
    if not a then return true end
    local k = known[key] or {}
    known[key] = k
    if msg[1] == "bearbagq" or (isHost and k.sentAt and now() - k.sentAt < CROSS) then
        -- Changed in both games at once: the host's stands.
        send(key, a, k)
    else
        set(key, a, k, msg)
    end
    return true
end

function M.reset() known, late, lastPoll = {}, {}, -100 end

function M.init(netModule, logFn, nowFn, host, boxesModule, bagModule)
    net, log, now, isHost, boxes, bag = netModule, logFn, nowFn, host, boxesModule, bagModule
end

return M
