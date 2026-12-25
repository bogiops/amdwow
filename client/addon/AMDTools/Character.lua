-- Ready-made characters: level, VIP status, VIP kit, jewelry, donation weapon, talents, glyphs and testing materials.
local _, ns = ...
local D = ns.Data

local MELEE_CLOAK = { WARRIOR = true, ROGUE = true, DEATHKNIGHT = true, HUNTER = true }   -- as .vip kit picks the cloak
local WAIT_FOR_ITEMS = 2

local state = { who = "me", vip = 5, jewelry = 0, weapon = 0, build = 1, train = true }

local function targetClass(who)
    local unit = who == "target" and UnitIsPlayer("target") and "target" or "player"
    return select(2, UnitClass(unit))
end

-- Some pieces bind when put on, and the client waits for a yes. It is given here, only for the piece being put on.
local wanted   -- { slot = inventory slot, or nil for "wherever it goes" }
local binder = CreateFrame("Frame")
binder:RegisterEvent("EQUIP_BIND_CONFIRM")
binder:RegisterEvent("AUTOEQUIP_BIND_CONFIRM")
binder:SetScript("OnEvent", function(self, event, slot)
    if not wanted or (wanted.slot and wanted.slot ~= slot) then return end
    EquipPendingItem(slot)
    -- the client's own question opens on this same event, perhaps after us: close it a moment later
    local popup = event == "EQUIP_BIND_CONFIRM" and "EQUIP_BIND" or "AUTOEQUIP_BIND"
    self:SetScript("OnUpdate", function()
        self:SetScript("OnUpdate", nil)
        StaticPopup_Hide(popup)
    end)
end)

local stop = ns.Stop
function ns.Stop() wanted = nil; stop() end   -- "/amd stop" also takes the armed yes back

local function equipSteps(steps, id, slot)
    steps[#steps + 1] = function() wanted = { slot = slot }; EquipItemByName(id, slot) end
    steps[#steps + 1] = 0.7   -- the server moves one item before the next is asked for
    steps[#steps + 1] = function() wanted = nil end
end

-- Adds the vipN jewelry and, on your own character, puts it on.
local function jewelrySteps(steps, level, who, name)
    local base = 921500 + level * 10
    local cloak = base + (MELEE_CLOAK[targetClass(who)] and 5 or 4)
    local worn = { { base, 2 }, { base + 1, 13 }, { base + 1, 14 }, { base + 2, 11 }, { base + 3, 12 }, { cloak, 15 } }
    for _, id in ipairs({ base, base + 2, base + 3, cloak }) do steps[#steps + 1] = ns.AddItem(name, id) end
    steps[#steps + 1] = ns.AddItem(name, base + 1, 2)
    if who == "me" then
        steps[#steps + 1] = WAIT_FOR_ITEMS
        for _, w in ipairs(worn) do
            equipSteps(steps, w[1], w[2])
        end
    end
end

-- Asks the server once whether it has ".gmready", then runs one of the two branches.
local function ifReady(yes, no)
    return function()
        if ns.hasReady then
            ns.RunNext(yes)
        else
            ns.RunNext({ ".gmready", 1.5, function() ns.RunNext(ns.hasReady and yes or no) end })
        end
    end
end

local function glyphSteps(build, name)
    local steps = {}
    for _, id in ipairs(build.glyphs) do steps[#steps + 1] = ns.AddItem(name, id) end
    return steps
end

-- Without the server command: what the client and the core's own commands can do, on your own character only.
local function trainSteps(who, name, build)
    if who ~= "me" then
        return { function()
            ns.Print("This server has no .gmready yet, so " .. name .. " gets gear and weapon skills only. Spells, talents, glyphs, gems and enchants are not done.")
        end }
    end
    local steps = {
        ".learn all my trainer", ".learn all my quest", ".learn 33388", ".learn 33391", ".learn 34090", ".learn 34091", ".learn 54197",
        ".reset talents " .. name, WAIT_FOR_ITEMS, function() ns.LearnBuild(build) end, WAIT_FOR_ITEMS,
        ".learn all my trainer",   -- the higher ranks of talent spells
    }
    for _, step in ipairs(glyphSteps(build, name)) do steps[#steps + 1] = step end
    return steps
end

local function weaponSteps(steps, id, who, name)
    steps[#steps + 1] = ns.AddItem(name, id)
    if who == "me" then
        steps[#steps + 1] = WAIT_FOR_ITEMS
        equipSteps(steps, id)
    end
end

-- ".vip kit" puts the class's first weapon on, whatever the spec. These are the main hand, off hand and ranged piece or
-- relic that the world bots of the spec wear.
local WEAPON_SLOTS = { 16, 17, 18 }
local function specPieces(class, tree, vip)
    local row = D.specWeapons[class][tree][vip]
    local out = {}
    for i, slot in ipairs(WEAPON_SLOTS) do
        if row[i] > 0 then out[#out + 1] = { id = row[i], slot = slot, name = D.pieceNames[row[i]] } end
    end
    return out
end

local function names(pieces)
    local out = {}
    for i, p in ipairs(pieces) do out[i] = p.name end
    return table.concat(out, ", ")
end

local function specWeaponSteps(steps, pieces, who, name, vip)
    local byClient = {}
    -- a server with ".gmready weapons" does it for anybody; without it the client can only dress its own character
    steps[#steps + 1] = function()
        ns.RunNext(ns.hasWeapons and { ".gmready weapons " .. vip, WAIT_FOR_ITEMS } or byClient)
    end
    steps = byClient
    if who ~= "me" then
        -- the client can put things on its own character only
        for _, p in ipairs(pieces) do steps[#steps + 1] = ns.AddItem(name, p.id) end
        return
    end
    steps[#steps + 1] = function()
        local more = {}
        for _, p in ipairs(pieces) do   -- the kit has put some of them in the bags already
            if GetItemCount(p.id) == 0 then more[#more + 1] = ns.AddItem(name, p.id) end
        end
        if #more > 0 then more[#more + 1] = WAIT_FOR_ITEMS end
        for _, p in ipairs(pieces) do
            equipSteps(more, p.id, p.slot)
        end
        more[#more + 1] = WAIT_FOR_ITEMS
        more[#more + 1] = function()
            local missing = {}
            for _, p in ipairs(pieces) do
                if GetInventoryItemID("player", p.slot) ~= p.id then missing[#missing + 1] = p end
            end
            if #missing > 0 then
                ns.missingWeapons = names(missing)
                ns.Print("Not put on: " .. ns.missingWeapons .. ". Put these on by hand, then press Gems + enchants.")
            end
        end
        ns.RunNext(more)
    end
end

-- The steps of "Make ready".
function ns.ReadySteps(who, name, opts)
    local steps = {}
    local level = UnitLevel(who == "target" and "target" or "player")
    if level < 80 then steps[#steps + 1] = ".levelup " .. (80 - level) end
    steps[#steps + 1] = ".vip setaccount " .. name .. " " .. opts.vip
    steps[#steps + 1] = WAIT_FOR_ITEMS
    local build = opts.build
    if build then
        -- weapon skills, dual wield and talents come before the gear, or weapons go to the bags
        for _, spell in ipairs(D.weaponSkills[targetClass(who)]) do steps[#steps + 1] = ".learn " .. spell end
        steps[#steps + 1] = ".maxskill"
        steps[#steps + 1] = ifReady({ ".gmready " .. build.id .. " " .. opts.vip }, trainSteps(who, name, build))
        steps[#steps + 1] = WAIT_FOR_ITEMS
    end
    if opts.vip > 0 then steps[#steps + 1] = ".vip kit " .. opts.vip end
    if opts.jewelry > 0 and opts.jewelry ~= opts.vip then
        steps[#steps + 1] = WAIT_FOR_ITEMS
        jewelrySteps(steps, opts.jewelry, who, name)
    end
    ns.missingWeapons = nil
    local pieces = build and opts.vip > 0 and opts.tree and specPieces(targetClass(who), opts.tree, opts.vip)
    if pieces then
        steps[#steps + 1] = WAIT_FOR_ITEMS
        specWeaponSteps(steps, pieces, who, name, opts.vip)
    end
    if opts.weapon > 0 then   -- a chosen weapon goes on last, over the spec's
        if pieces then steps[#steps + 1] = WAIT_FOR_ITEMS end
        weaponSteps(steps, opts.weapon, who, name)
    end
    if build then
        steps[#steps + 1] = WAIT_FOR_ITEMS
        steps[#steps + 1] = ifReady({ ".gmready gems " .. opts.vip, WAIT_FOR_ITEMS, function()
            if pieces and who ~= "me" and not ns.hasWeapons then
                ns.Print("Done except the weapons: " .. name .. " has " .. names(pieces) .. " in the bags and must put them on. Then press Gems + enchants.")
            elseif ns.missingWeapons == "the bags are full" then
                ns.Print("Done except the weapons: the bags of " .. name .. " are full. Make room and press Make ready again.")
            elseif ns.missingWeapons then
                ns.Print("Done except: " .. ns.missingWeapons .. " is not on " .. name .. " yet.")
            else
                ns.Print("Done: " .. name .. " is ready.")
            end
        end },
            { function()
                ns.Print(who == "me" and "Done, except: drag the glyphs from your bags into the glyph window, and gem and enchant by hand."
                    or "Done: gear only for " .. name .. ". Gems and enchants by hand.")
            end })
    else
        steps[#steps + 1] = function() ns.Print("Done. Spells, talents, gems and enchants were left as they are.") end
    end
    return steps
end

local function talentOrder(tab, group)
    local order = {}
    for i = 1, GetNumTalents(tab) do
        local _, _, tier, column = GetTalentInfo(tab, i, false, false, group)
        order[#order + 1] = { index = i, key = tier * 10 + column }
    end
    table.sort(order, function(a, b) return a.key < b.key end)
    return order
end

local function previewRank(tab, i, group)
    local _, _, _, _, rank, _, _, _, preview = GetTalentInfo(tab, i, false, false, group)
    return preview or rank
end

local function free(group)
    return GetUnspentTalentPoints(false, false, group) - GetGroupPreviewTalentPointsSpent(false, group)
end

-- Puts the build into the talent preview and learns it. Talents must have been reset first.
function ns.LearnBuild(build)
    local group = GetActiveTalentGroup()
    ResetGroupPreviewTalentPoints(false, group)

    local wanted = {}   -- { tab, index, ranks }, main build first, then the VIP points
    local tab = 0
    for digits in (build.link .. "-"):gmatch("(%d*)%-") do
        tab = tab + 1
        if tab > 3 then break end
        local order = talentOrder(tab, group)
        for position = 1, #digits do
            local ranks = tonumber(digits:sub(position, position))
            if ranks > 0 and order[position] then
                wanted[#wanted + 1] = { tab, order[position].index, ranks }
            end
        end
    end

    local byName = {}
    for t = 1, 3 do
        for i = 1, GetNumTalents(t) do
            byName[GetTalentInfo(t, i, false, false, group)] = { t, i }
        end
    end

    -- A talent can need another one, or more points in its tree, first: keep going round until nothing more fits.
    local function place(list)
        local moved = true
        while moved and free(group) > 0 do
            moved = false
            for _, w in ipairs(list) do
                local have = previewRank(w[1], w[2], group)
                local add = math.min(w[3] - have, free(group))
                if add > 0 then
                    AddPreviewTalentPoints(w[1], w[2], add, false, group)
                    if previewRank(w[1], w[2], group) > have then moved = true end
                end
            end
        end
    end

    place(wanted)
    local extra = {}
    for _, e in ipairs(build.extra) do
        local at = byName[GetSpellInfo(e[1]) or ""]
        if at then extra[#extra + 1] = { at[1], at[2], e[2] } end
    end
    place(extra)

    local left = free(group)
    LearnPreviewTalents(false)
    ns.Print("Talents set for " .. build.name .. (left > 0 and (". " .. left .. " points left for you to place.") or "."))
end

local function applyTalents()
    local name = ns.Recipient("me")
    if not name then return end
    if UnitLevel("player") < 80 then
        ns.Print("Talent builds are for level 80.")
        return
    end
    if state.who ~= "me" then
        ns.Print("Set For to Me first, so the Spec list shows your class.")
        return
    end
    local build = D.builds[targetClass("me")][state.build]
    ns.Confirm("Reset " .. name .. "'s talents and set the " .. build.name .. " build the bots play?", function()
        ns.RunFor("me", name, { ".reset talents " .. name, WAIT_FOR_ITEMS, function() ns.LearnBuild(build) end })
    end)
end

local MATERIALS = {
    { 920001, 8 }, { 920002, 500 }, { 49426, 500 }, { 920003, 200 }, { 920010, 6 }, { 920011, 6 }, { 920012, 6 },
    { 920013, 600 }, { 920014, 1000 }, { 920015, 1000 }, { 920020, 5 }, { 3100002, 10000 },
}

function ns.CharacterTab(tab)
    local whoList = { { "me", "Me" }, { "target", "My target" } }
    local vipList = { { 0, "No VIP" }, { 1, "VIP1" }, { 2, "VIP2" }, { 3, "VIP3" }, { 4, "VIP4" }, { 5, "VIP5" }, { 6, "VIP6" } }
    local jewelryList = { { 0, "Same as VIP" }, { 1, "vip1" }, { 2, "vip2" }, { 3, "vip3" }, { 4, "vip4" }, { 5, "vip5" }, { 6, "vip6" }, { 7, "vip7" }, { 8, "vip8" } }
    local weaponList = { { 0, "Spec's weapons" } }
    for _, w in ipairs(D.weapons) do weaponList[#weaponList + 1] = { w[1], w[2], item = w[1] } end
    local function buildList()
        local list = {}
        for i, b in ipairs(D.builds[targetClass(state.who)]) do list[i] = { i, b.name } end
        return list
    end
    local preview
    local function choice(key) return function() return state[key] end, function(v) state[key] = v; if preview then preview() end end end

    local build
    local setup = ns.Panel(tab, "Who, and as what", 0, 0, 690, 126)
    local act = ns.Panel(tab, "Make ready", 0, -134, 690, 92)
    local supplies = ns.Panel(tab, "Supplies (for you, or a selected player)", 0, -234, 690, 60)
    ns.Label(setup, "For", 10, -32)
    local plan = ns.Panel(tab, "What \"Make ready\" will do", 0, -302, 690, 168)
    local planRows = {}
    local planList = ns.List(plan, 8, -28, 674, 7, function() return planRows end)
    local function setPlan(rows)
        planRows = rows
        plan.title:SetText("What \"Make ready\" will do" .. (#rows > 7 and "  (scroll for more)" or ""))
        planList:Top()
    end
    -- one step, with its picture; an item gets its name in the quality colour and the game's own tooltip
    local function row(label, text, icon, item)
        if item then
            local _, _, quality = GetItemInfo(item.id)
            if quality then
                local _, _, _, colour = GetItemQualityColor(quality)
                text = colour .. text .. "|r"
            else
                ns.QueryItem(item.id)
            end
        end
        return { text, label, nil, { icon = item and GetItemIcon(item.id) or ("Interface\\Icons\\" .. icon), left = label }, item }
    end
    -- the same order as the steps below
    function preview()
        local out = {}
        local function add(...) out[#out + 1] = row(...) end
        local unit = state.who == "target" and "target" or "player"
        if state.who == "target" and not UnitExists("target") then
            setPlan({ row("", "Select a player or a party bot first.", "INV_Misc_QuestionMark") })
            return
        end
        if UnitLevel(unit) < 80 then add("Level", "From " .. UnitLevel(unit) .. " to 80", "Spell_Holy_InnerFire") end
        add("Account", "The whole account is set to " .. (state.vip == 0 and "no VIP" or "VIP" .. state.vip) .. " (this can also lower it)", "INV_Misc_Coin_02")
        local spec = state.train and D.builds[targetClass(state.who)][state.build]
        if spec then add("Talents", spec.name .. " talents and glyphs, weapon skills and class spells", "INV_Misc_Book_09") end
        if state.vip > 0 then add("Kit", "The VIP" .. state.vip .. " kit", "INV_Chest_Chain_07") end
        if spec and state.vip > 0 then
            local worn = state.who == "me" or ns.hasWeapons
            for _, piece in ipairs(specPieces(targetClass(state.who), state.build, state.vip)) do
                add(worn and "Wears" or "To bags", piece.name, "INV_Misc_QuestionMark", { id = piece.id, name = piece.name })
            end
            if not worn then add("", "They have to put those on themselves", "INV_Misc_QuestionMark") end
        elseif state.vip > 0 then
            add("Weapons", "Stay as the kit puts them without spells and talents: the class's first one", "INV_Sword_27")
        end
        if state.jewelry > 0 and state.jewelry ~= state.vip then add("Jewelry", "vip" .. state.jewelry .. " jewelry, put on", "INV_Jewelry_Ring_02") end
        if state.weapon > 0 then add("Weapon", "The chosen weapon, put on", "INV_Sword_27", { id = state.weapon, name = "The chosen weapon, put on" }) end
        if spec then add("Gems", "Gems and enchants on what is worn", "INV_Misc_Gem_01") end
        setPlan(out)
    end
    ns.Dropdown(setup, 80, -28, 150, whoList, function() return state.who end,
        function(v) state.who = v; build:Refresh(); preview() end)
    ns.Label(setup, "Spec", 300, -32)
    build = ns.Dropdown(setup, 370, -28, 200, buildList, choice("build"))
    ns.Label(setup, "VIP", 10, -62)
    ns.Dropdown(setup, 80, -58, 150, vipList, choice("vip"))
    ns.Label(setup, "Jewelry", 300, -62)
    ns.Dropdown(setup, 370, -58, 200, jewelryList, choice("jewelry"))
    ns.Label(setup, "Weapon", 10, -92)
    ns.Dropdown(setup, 80, -88, 260, weaponList, choice("weapon"))

    local train = ns.Check(setup, "Spells, talents, glyphs, gems", 390, -88,
        "Also teaches the class spells and weapon skills, sets the spec's talents with the VIP points and adds glyphs. Resets talents.")
    train:SetChecked(state.train)
    train:SetScript("OnClick", function(self) state.train = self:GetChecked() and true or false; preview() end)

    ns.Style(ns.Button(act, "Make ready", 10, -28, 180, function()
        local name = ns.Recipient(state.who)
        if not name then return end
        if not state.train and state.vip == 0 and state.jewelry == 0 and state.weapon == 0
            and UnitLevel(state.who == "target" and "target" or "player") >= 80 then
            ns.Print("Nothing to add: pick a VIP level, jewelry or a weapon.")
            return
        end
        local opts = { vip = state.vip, jewelry = state.jewelry, weapon = state.weapon, tree = state.build,
            build = state.train and D.builds[targetClass(state.who)][state.build] or nil }
        ns.Confirm("Make " .. name .. " ready as VIP" .. opts.vip .. "?\n\nThis sets the VIP level of their whole account (it can also go DOWN) and changes their gear.",
            function() ns.RunFor(state.who, name, ns.ReadySteps(state.who, name, opts)) end)
    end, "Level 80, VIP status, spells and talents, VIP kit, jewelry, weapon and gems in one go. For players and party bots: world bots go back to their own build and gear."), "primary")
    ns.Button(act, "Weapon only", 200, -28, 160, function()
        local name = ns.Recipient(state.who)
        if not name or state.weapon == 0 then return end
        local steps = {}
        weaponSteps(steps, state.weapon, state.who, name)
        ns.RunFor(state.who, name, steps)
    end)
    ns.Button(act, "Jewelry only", 368, -28, 160, function()
        local name = ns.Recipient(state.who)
        if not name then return end
        local level = state.jewelry > 0 and state.jewelry or state.vip
        if level == 0 then return end
        local steps = {}
        jewelrySteps(steps, level, state.who, name)
        ns.RunFor(state.who, name, steps)
    end)

    ns.Label(act, "One part only", 10, -64)
    ns.Button(act, "Talents (you)", 130, -60, 150, applyTalents, "The same build the bots of that spec play, VIP points included.")
    ns.Button(act, "Glyphs (you)", 288, -60, 150, function()
        local name = ns.Recipient("me")
        if name then ns.RunList(glyphSteps(D.builds[targetClass("me")][state.build], name)) end
    end, "Puts the spec's glyphs in your bags. Drag them into the glyph window yourself.")
    ns.Button(act, "Gems + enchants", 446, -60, 160, function()
        local name = ns.Recipient(state.who)
        if not name then return end
        ns.Confirm("Replace the gems and enchants on what " .. name .. " wears with the world bots' ones?", function()
            ns.RunFor(state.who, name, { ifReady({ ".gmready gems " .. state.vip },
                { function() ns.Print("This server has no .gmready yet: gem and enchant by hand.") end }) })
        end)
    end, "Needs the server update with .gmready.")

    ns.Button(supplies, "10,000 gold", 10, -28, 140, function() ns.Run(".modify money 100000000") end)
    ns.Button(supplies, "5,000 WP", 158, -28, 140, function()
        local name = UnitIsPlayer("target") and UnitName("target") or UnitName("player")
        ns.Run(".wppoint add " .. name .. " 5000")
    end)
    ns.Button(supplies, "Shop materials", 306, -28, 150, function()
        ns.Confirm("Add every upgrade material and shop currency to the bags?", function()
            local name = UnitIsPlayer("target") and UnitName("target") or UnitName("player")
            for _, m in ipairs(MATERIALS) do ns.Run(ns.AddItem(name, m[1], m[2])) end
        end)
    end, "Credentials, Dragon Balls, emblems, upgrade materials, coupons and Magic Coins.")
    ns.Button(supplies, "Repair", 464, -28, 120, function() ns.Run(".gear repair") end)

    tab:SetScript("OnShow", function() build:Refresh(); preview() end)
    tab:RegisterEvent("PLAYER_TARGET_CHANGED")
    tab:SetScript("OnEvent", function() build:Refresh(); preview() end)
    preview()
end

ns.AddPage("ready", "Characters", "Make ready", ns.CharacterTab)
