-- What sits in a snap socket (engine cylinders, Anna's parts, the boat's diesel). The part
-- itself follows its carrier (props.lua), but the game's own link, AttachedToSocket, was made
-- and broken only in the carrier's game. Quest logic counts those links, so parts put in by
-- both players were never all there in either game (bench 2026-12-28).
--   snap|<holder key>|<component>|<index>|<part key or ->|<component>|<index>
local M = {}

M.on = true

local native = require("native")
local power = require("power")
local CLASS = "VoyagePhysicalSnapSocket"
local LIB = "/Script/Engine.Default__KismetSystemLibrary"
local LINK = "AttachedToSocket"
local SPLIT = "^(.*)|([^|]*)|([^|]*)$"
local LIST_EVERY, CHECK_EVERY, GIVE_UP = 10, 1, 600
local FAR, FAR_FOR = 200, 3

local net, log
local entries = {}      -- holder "key|component|index" -> { hold, mate, maybe, theirs, farAt }
local pending = {}      -- name -> { msg, at }
local lastList, lastCheck = -100, -100

local function valid(o) return o ~= nil and o:IsValid() end

local function describe(s)
    local comp = s.Owner
    local actor = valid(comp) and comp:GetOwner()
    if not valid(actor) or actor:GetFullName():find("Default__", 1, true) then return nil end
    local idx
    comp.Sockets:ForEach(function(i, e) if e:get():GetAddress() == s:GetAddress() then idx = i end end)
    return idx and { key = power.keyOf(actor), comp = comp:GetFName():ToString(), idx = idx }
end

local function nameOf(d) return d.key .. "|" .. d.comp .. "|" .. d.idx end

local function mateOf(s)
    local m = s[LINK]:Get()
    if not valid(m) then return "-" end
    local d = describe(m)
    return d and nameOf(d) or "-"
end

local function find(key, comp, idx)
    local actor = power.resolveKey(key)
    if not valid(actor) then return nil end
    local c = actor[comp]
    local s = valid(c) and c.Sockets[tonumber(idx)]
    return valid(s) and s or nil
end

local function relist()
    local old = entries
    entries = {}
    for _, s in ipairs(native.all(CLASS)) do
        pcall(function()
            if not s:IsValid() or s:IsPlugSocket() then return end
            local d = describe(s)
            if not d then return end
            local name = nameOf(d)
            entries[name] = { hold = native.hold(s), mate = old[name] and old[name].mate or mateOf(s),
                theirs = old[name] and old[name].theirs, farAt = old[name] and old[name].farAt }
        end)
    end
    for _, e in pairs(old) do native.unhold(e.hold) end
end

local function link(s, mate)
    StaticFindObject(LIB):SetObjectPropertyByName(s, FName(LINK), mate)
end

local function unlink(s)
    local m = s[LINK]:Get()
    s[LINK] = nil
    if valid(m) then
        m[LINK] = nil
        m.Owner:OnConnectionChanged(m)
    end
end

local function place(s)
    return StaticFindObject("/Script/Engine.Default__KismetMathLibrary"):TransformLocation(s.Owner:K2_GetComponentToWorld(), s.RelativeLocation)
end

-- A part the guest carried off stayed linked in its own game, 7 m away (bench 2026-12-28).
-- One linked on the other's word may still be on its way here.
local function dropLeft(e, s, t)
    local m = s[LINK]:Get()
    if e.theirs or not valid(m) then e.farAt = nil return end
    local a, b = place(s), place(m)
    if (a.X - b.X) ^ 2 + (a.Y - b.Y) ^ 2 + (a.Z - b.Z) ^ 2 < FAR ^ 2 then e.farAt = nil return end
    e.farAt = e.farAt or t
    if t - e.farAt < FAR_FOR then return end
    e.farAt = nil
    unlink(s)
    s.Owner:OnConnectionChanged(s)
end

-- Whether the part comp belongs to is linked to a socket, or free with a free socket in
-- reach (props.lua, on release: the game links it about 0.5 s after the hand lets go).
function M.inSocket(comp)
    local ok, hit = pcall(function()
        for _, c in ipairs(comp:GetOwner():K2_GetComponentsByClass(StaticFindObject("/Script/Voyage." .. CLASS .. "Component")) or {}) do
            local okG, sc = pcall(function() return c:get() end)
            sc = okG and sc or c
            local near = false
            sc.Sockets:ForEach(function(_, e)
                local s = e:get()
                local a, m = place(s), s[LINK]:Get()
                local function close(o)
                    local b = place(o)
                    return (a.X - b.X) ^ 2 + (a.Y - b.Y) ^ 2 + (a.Z - b.Z) ^ 2 < s.Range ^ 2
                end
                if valid(m) then near = near or close(m) return end
                if near or not s:IsPlugSocket() then return end
                for _, h in pairs(entries) do
                    local o = native.held(h.hold)
                    if o and valid(o.Owner) and not valid(o[LINK]:Get()) and o.Owner:GetOwner():GetAddress() ~= sc:GetOwner():GetAddress() and close(o) then near = true break end
                end
            end)
            if near then return true end
        end
        return false
    end)
    return ok and hit
end

-- true when done, false when the holder or the part is not loaded here.
local function apply(msg)
    local s = find(msg[3], msg[4], msg[5])
    if not s then return false end
    local name, want = msg[3] .. "|" .. msg[4] .. "|" .. msg[5], "-"
    local part
    if msg[6] ~= "-" then
        part = find(msg[6], msg[7], msg[8])
        if not part then return false end
        want = msg[6] .. "|" .. msg[7] .. "|" .. msg[8]
    end
    if mateOf(s) ~= want then
        unlink(s)
        if part then
            unlink(part)
            link(s, part)
            link(part, s)
            part.Owner:OnConnectionChanged(part)
        end
        s.Owner:OnConnectionChanged(s)
        log("snäppplats %s: %s på den andras ord, sitter nu %s", name, want, mateOf(s))
    end
    if entries[name] then entries[name].mate, entries[name].theirs = want, want ~= "-" end
    return true
end

function M.init(netModule, logFn) net, log = netModule, logFn end

function M.tick(t)
    if not M.on then return end
    if t - lastCheck < CHECK_EVERY then return end
    lastCheck = t
    if t - lastList >= LIST_EVERY then
        lastList = t
        relist()
        for name, p in pairs(pending) do
            local ok, done = pcall(apply, p.msg)
            if not ok then log("snäppplats %s: %s", name, tostring(done)) end
            p.at = p.at or t
            if not ok or done or t - p.at > GIVE_UP then pending[name] = nil end
        end
    end
    for name, e in pairs(entries) do
        local s = native.held(e.hold)
        if s then
            pcall(dropLeft, e, s, t)
            local ok, mate = pcall(mateOf, s)
            if ok and mate ~= e.mate and mate ~= e.maybe then
                e.maybe = mate
            elseif ok and mate ~= e.mate then
                -- Seen twice: a boat being unloaded loses its parts one by one, and a part
                -- that is gone here was not taken out by anyone.
                local was = e.mate
                e.mate, e.maybe, e.theirs, pending[name] = mate, nil, nil, nil
                local key, comp, idx = mate:match(SPLIT)
                if key or find(was:match(SPLIT)) then
                    local hk, hc, hi = name:match(SPLIT)
                    -- The place sent when the hand let go was on the way in, up to 40 cm off.
                    if key then
                        local okF, err = pcall(function() require("props").sendFastened(find(key, comp, idx).Owner:GetOwner()) end)
                        if not okF then log("snäppplats %s: läget skickades inte: %s", name, tostring(err)) end
                    end
                    net.send("snap", hk, hc, hi, key or "-", comp or "-", idx or "-")
                    log("snäppplats %s: %s här, skickas", name, mate)
                end
            else
                e.maybe = nil
            end
        end
    end
end

function M.handle(msg)
    if msg[1] ~= "snap" then return false end
    if not M.on then return true end
    local name = msg[3] .. "|" .. msg[4] .. "|" .. msg[5]
    local ok, done = pcall(apply, msg)
    if not ok then log("snäppplats %s: %s", name, tostring(done)) end
    pending[name] = ok and not done and { msg = msg } or nil
    return true
end

function M.reset()
    for _, e in pairs(entries) do native.unhold(e.hold) end
    entries, pending, lastList, lastCheck = {}, {}, -100, -100
end

return M
