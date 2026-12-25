-- Events, duels, places, bots, hub builder, give items and game master pages.
local _, ns = ...
local D = ns.Data

local function send(cmd) return function() ns.Run(cmd) end end
local function confirmSend(question, cmd) return function() ns.Confirm(question, send(cmd)) end end

-- A grid of { label, command or function, confirm question, tooltip }.
local function grid(tab, x, y, columns, width, list)
    for i, entry in ipairs(list) do
        local label, action, question, tooltip = entry[1], entry[2], entry[3], entry[4]
        local click = action
        if type(action) == "string" then click = question and confirmSend(question, action) or send(action) end
        local b = ns.Button(tab, label, x + (i - 1) % columns * (width + 8), y - math.floor((i - 1) / columns) * 26, width, click, tooltip)
        if entry.style then ns.Style(b, entry.style) end
    end
end

local SPAR = {
    { "warrior", "Arms", "Fury", "Protection" }, { "paladin", "Holy", "Protection", "Retribution" },
    { "hunter", "Beast", "Marksmanship", "Survival" }, { "rogue", "Assassination", "Combat", "Subtlety" },
    { "priest", "Discipline", "Holy", "Shadow" }, { "dk", "Blood", "Frost", "Unholy" },
    { "shaman", "Elemental", "Enhancement", "Restoration" }, { "mage", "Arcane", "Fire", "Frost" },
    { "warlock", "Affliction", "Demonology", "Destruction" }, { "druid", "Balance", "Feral", "Restoration" },
}

local function eventsTab(tab)
    local battle = ns.Panel(tab, "City Battle", 0, 0, 690, 60)
    grid(battle, 10, -28, 4, 161, {
        { "Start (1 minute)", ".cb start", "Start a City Battle for everyone?", style = "primary" },
        { "End now", ".cb end", "End the City Battle now? Whoever holds the flag wins.", style = "danger" },
        { "Status", ".cb", nil, "Whether a City Battle is running and who holds the flag." },
        { "Move flag here", ".cb flaghere", "Move the City Battle flag to where you stand? This is saved." },
    })

    local raids = ns.Panel(tab, "Bot raids", 0, -68, 690, 88)
    grid(raids, 10, -28, 4, 161, {
        { "Horde hub raid", ".worldpvp raid horde", "Send a Horde raid?" },
        { "Alliance hub raid", ".worldpvp raid alliance", "Send an Alliance raid?" },
        { "Stop hub raid", ".worldpvp stop" },
        { "Raid status", ".worldpvp" },
        { "Boss raid", ".botplay raid spawn", "Start a bot boss raid?" },
        { "Dragon's Den", ".botplay den", "Send a bot group into the Dragon's Den?" },
        { "Stop boss raids", ".botplay stop" },
        { "Raid groups", ".botplay" },
    })
end

local function seasonal(tab)
    local box = ns.Panel(tab, "Seasonal events (click one, then Start or Stop)", 0, -164, 690, 306)
    local event, name = D.events[1][1], D.events[1][2]
    local list
    list = ns.List(box, 8, -28, 400, 15, function()
        local out = {}
        for i, e in ipairs(D.events) do out[i] = { (e[1] == event and "|cffffcc33" or "") .. e[2] .. (e[1] == event and "|r" or ""), e } end
        return out
    end, function(e) event, name = e[1], e[2]; list:Refresh() end)
    ns.Button(box, "Start", 420, -28, 125, function()
        local id, what = event, name
        ns.Confirm("Start " .. what .. " for everyone?", function() ns.Run(".event start " .. id) end)
    end)
    ns.Button(box, "Stop", 553, -28, 125, function()
        local id, what = event, name
        ns.Confirm("Stop " .. what .. "?", function() ns.Run(".event stop " .. id) end)
    end)
    local setLines
    ns.Button(box, "Which are running", 420, -56, 258, function() ns.Ask(".event activelist", setLines) end)
    setLines = ns.Lines(box, 420, -88, 262, 11)
end

local function duelsTab(tab)
    local box = ns.Panel(tab, "Duel a bot (test server only)", 0, 0, 690, 116)
    local class, spec, vip = 8, 3, 5
    local classes = {}
    for i, c in ipairs(SPAR) do classes[i] = { i, c[1] == "dk" and "Death Knight" or (c[1]:gsub("^%l", string.upper)) } end
    local function specs() return { { 1, SPAR[class][2] }, { 2, SPAR[class][3] }, { 3, SPAR[class][4] } } end
    local specDrop
    ns.Dropdown(box, 10, -28, 140, classes, function() return class end, function(v) class = v; specDrop:Refresh() end)
    specDrop = ns.Dropdown(box, 180, -28, 140, specs, function() return spec end, function(v) spec = v end)
    ns.Dropdown(box, 350, -28, 90, { { 0, "No VIP" }, { 1, "VIP1" }, { 2, "VIP2" }, { 3, "VIP3" }, { 4, "VIP4" }, { 5, "VIP5" }, { 6, "VIP6" } },
        function() return vip end, function(v) vip = v end)
    ns.Style(ns.Button(box, "Duel", 490, -28, 120, function()
        ns.Run(".spar " .. SPAR[class][1] .. " " .. SPAR[class][spec + 1]:lower() .. " " .. (vip == 0 and "novip" or "vip" .. vip))
    end, "Takes you to the duel field. Level 80, alone, not in combat."), "primary")
    grid(box, 10, -68, 4, 161, {
        { "Open duel field", ".duellab start spar=1", "Turn on duels against bots? This borrows bots from the world until you close it." },
        { "Close duel field", ".duellab stop", "Close the duel field and send the bots back?" },
        { "Field status", ".duellab status" },
    })
end

local function placesTab(tab)
    local places = ns.Panel(tab, "Places", 0, 0, 230, 310)
    for i, p in ipairs(D.places) do
        ns.Button(places, p[1], 10, -28 - (i - 1) * 27, 210,
            send(string.format(".go xyz %s %s %s %s", p[2], p[3], p[4], p[5])), "Takes you there: " .. p[1] .. "." .. (ns.OpenPlace(p) and "" or " Only works while you are in that battle."))
    end
    ns.Button(places, "Back to where I was", 10, -276, 210, send(".recall"), "Returns you to where you were before the last teleport.")

    local bosses = ns.Panel(tab, "Bosses", 240, 0, 450, 470)
    ns.Label(bosses, "Search", 10, -32)
    ns.Label(bosses, "Click to go there.", 300, -32, "GameFontDisableSmall", 140)
    local filter = ns.Edit(bosses, 70, -28, 220, "", "Type part of a boss or group name.")
    local list = ns.List(bosses, 8, -56, 434, 22, function()
        local words, out = filter:GetText():lower(), {}
        for _, b in ipairs(D.bosses) do
            if words == "" or (b[1] .. " " .. b[3]):lower():find(words, 1, true) then
                out[#out + 1] = { b[1] .. "  |cff888888" .. b[3] .. "|r", b[2] }
            end
        end
        return out
    end, function(entry) ns.Run(".go creature id " .. entry) end)
    filter:SetScript("OnTextChanged", function() list:Top() end)
end

-- a bot place's name as people say it: "ab_alliance" -> "Arathi Basin, Alliance"
function ns.PlaceName(key)
    local function titled(words) return (words:gsub("(%a)([%w']*)", function(a, b) return a:upper() .. b end)) end
    local spot = key:match("^wpvp_(.+)")
    if spot then return "Open fights, " .. (titled((spot:gsub("_", " "))):gsub("^Gm ", "GM ")) end
    return (titled((key:gsub("^ab_", "Arathi Basin, "):gsub("_", " "))))
end

local function botsTab(tab)
    local one = ns.Panel(tab, "Selected bot", 0, 0, 690, 90)
    local function onTarget(make)
        return function()
            local name = ns.NeedTarget(true)
            if name then ns.Run(make(name)) end
        end
    end
    grid(one, 10, -28, 4, 161, {
        { "Show build", onTarget(function(n) return ".talvar show " .. n end), nil, "Which build the bot plays." },
        { "Doing what?", onTarget(function(n) return ".botpvp who " .. n end), nil, "What the bot is doing right now." },
        { "Go to it", onTarget(function(n) return ".appear " .. n end), nil, "Takes you to the bot." },
        { "Bring it here", onTarget(function(n) return ".summon " .. n end), nil, "Brings the bot to you." },
    })
    ns.More(one, "More for this bot", 514, -58, 166, {
        { "Dress again", onTarget(function() return ".botworld gear" end), "Gives a world bot its VIP kit again." },
        { "Watch 60 s", onTarget(function(n) return ".botpvp watch " .. n .. " 60" end), "Records its decisions. Then press Show record." },
        { "Show record", send(".botpvp log 30"), "What the watched bot decided." },
    })
    local personality = "pvp"
    local kinds = { { "pvp", "PvP" }, { "collector", "Collector" }, { "helper", "Helper" }, { "chatty", "Chatty" }, { "silent", "Silent" } }
    ns.Label(one, "Personality", 10, -62)
    local chosen = ns.Label(one, "", 110, -10, "GameFontHighlightSmall", 560)
    local function who()
        local bot = UnitExists("target") and UnitIsPlayer("target") and not UnitIsUnit("target", "player") and UnitName("target")
        chosen:SetText(bot or "|cff808088nobody yet: click a bot in the world|r")
    end
    tab:RegisterEvent("PLAYER_TARGET_CHANGED")
    tab:SetScript("OnEvent", who)
    tab:SetScript("OnShow", who)
    who()
    ns.Dropdown(one, 110, -58, 130, kinds, function() return personality end, function(v) personality = v end)
    ns.Button(one, "Set personality", 290, -58, 120, function()
        if ns.NeedTarget(true) then ns.Run(".botlife personality " .. personality) end
    end)

    local all = ns.Panel(tab, "All bots", 0, -98, 690, 62)
    grid(all, 10, -28, 4, 161, {
        { "Where they are", ".botworld", nil, "How many bots are in which place." }, { "Bot social life", ".botlife", nil, "Guilds, chat and trading." },
        { "Gear stages", ".botprogress", nil, "How far the bots' gear is." },
    })
    ns.More(all, "More for all bots", 517, -28, 163, {
        { "Talent builds", send(".talvar"), "Which builds the bots play." }, { "Arena teams", send(".arenacomps"), "The bots' arena teams." },
        { "Reload places", send(".botworld reload"), "Reads the bot places again." },
        { "Reload fighting", send(".botpvp reload"), "Reads the fighting rules again." },
        { "Reload talents", send(".talvar reload"), "Reads the talent builds again." },
    })
end

local function botPlaces(tab)
    local party = ns.Panel(tab, "Your group", 0, -168, 690, 148)
    for i, c in ipairs({ "warrior", "paladin", "hunter", "rogue", "priest", "dk", "shaman", "mage", "warlock", "druid" }) do
        ns.Button(party, c == "dk" and "Death Knight" or (c:gsub("^%l", string.upper)), 10 + (i - 1) % 5 * 135,
            -28 - math.floor((i - 1) / 5) * 26, 127, send(".playerbots bot addclass " .. c), "Hire a party bot of this class.")
    end
    ns.Label(party, "Your own character or a named bot", 10, -90)
    local name = ns.Edit(party, 10, -112, 200, "", "Character name.")
    local function change(verb)
        local who = strtrim(name:GetText())
        if who == "" or who:find("%s") then ns.Print("Type one character name.") return end
        ns.Run(".playerbots bot " .. verb .. " " .. who)
    end
    ns.Button(party, "Add", 226, -112, 90, function() change("add") end, "Puts that character or bot into your group.")
    ns.Button(party, "Remove", 324, -112, 90, function() change("remove") end, "Sends that character or bot away from your group.")

    local places = ns.Panel(tab, "Bot places", 0, -324, 690, 62)
    local spot = D.spots[1]
    local list = {}
    for i, n in ipairs(D.spots) do list[i] = { n, ns.PlaceName(n) } end
    ns.Dropdown(places, 10, -28, 240, list, function() return spot end, function(v) spot = v end)
    ns.Button(places, "Bots go there", 290, -28, 110, function() ns.Run(".botworld spot " .. spot .. " on") end)
    ns.Button(places, "Stop going there", 408, -28, 130, function()
        local n = spot
        ns.Confirm("Switch off " .. ns.PlaceName(n) .. "? Bots stop going there.", function() ns.Run(".botworld spot " .. n .. " off") end)
    end)
end

local function buildTab(tab)
    local numbers = ns.Panel(tab, "Numbers the buttons below use", 0, 0, 690, 60)
    ns.Label(numbers, "Creature or object id", 10, -32)
    local id = ns.Edit(numbers, 140, -28, 100, "", "For \"Place by id\": a creature id for NPCs, an object id for objects.")
    ns.Label(numbers, "Value", 280, -32)
    local value = ns.Edit(numbers, 330, -28, 80, "1", "Scale, wander yards, step in yards, or search radius.")
    local function withId(cmd)
        return function()
            local n = tonumber(id:GetText())
            if n then ns.Run(cmd .. " " .. n) else ns.Print("Type an id first (.lookup creature <name>).") end
        end
    end
    local function withValue(format)
        return function()
            local n = tonumber(value:GetText())
            if n then ns.Run(string.format(format, n)) else ns.Print("Type a number in Value first.") end
        end
    end
    local function selected(cmd, question)
        return function()
            local name = ns.NeedTarget(false)
            if not name then return end
            if question then
                ns.Confirm(string.format(question, name), function()
                    if UnitName("target") == name then ns.Run(cmd) else ns.Print("Your target changed; nothing sent.") end
                end)
            else
                ns.Run(cmd)
            end
        end
    end

    local npc = ns.Panel(tab, "NPC (click it first)", 0, -68, 690, 90)
    grid(npc, 10, -28, 5, 127, {
        { "Place by id", withId(".hub npc spawn") },
        { "Copy", selected(".hub npc copy") },
        { "Move to me", selected(".hub npc here") },
        { "Face me", selected(".hub npc faceme") },
        { "Info", selected(".hub npc info") },
        { "Turn left", selected(".hub npc turn 15") },
        { "Turn right", selected(".hub npc turn -15") },
        { "Set size", withValue(".hub npc scale %s") },
        { "Set wander", withValue(".hub npc wander %s") },
        { "Remove", selected(".hub npc remove", "Remove %s from the world? Undo brings it back."), nil, "Removes the NPC you clicked. Asks first.", style = "danger" },
    })

    local object = ns.Panel(tab, "Object (Pick nearest first)", 0, -166, 690, 116)
    grid(object, 10, -28, 5, 127, {
        { "Pick nearest", withValue(".hub obj near %s"), nil, "Value is the search radius." },
        { "Place by id", withId(".hub obj spawn") },
        { "Move to me", ".hub obj here" },
        { "Turn left", ".hub obj turn 15" },
        { "Turn right", ".hub obj turn -15" },
        { "Forward", withValue(".hub obj nudge %s") },
        { "Back", withValue(".hub obj nudge -%s") },
        { "Up", withValue(".hub obj nudge 0 0 %s") },
        { "Down", withValue(".hub obj nudge 0 0 -%s") },
        { "Remove", ".hub obj remove", "Remove the picked object? Undo brings it back.", "Removes the picked object. Asks first.", style = "danger" },
        { "Set size", withValue(".hub obj scale %s") },
    })

    local notes = ns.Panel(tab, "Notes and undo", 0, -290, 690, 90)
    ns.Label(notes, "Note", 10, -32)
    local note = ns.Edit(notes, 60, -28, 480, "", "A note for the hub log, about this spot.")
    ns.Button(notes, "Save note", 554, -28, 126, function()
        if note:GetText() ~= "" then ns.Run(".hub mark " .. note:GetText()); note:SetText("") end
    end)
    grid(notes, 10, -56, 5, 127, {
        { "Undo", ".hub undo", "Undo your last hub change?" },
        { "Log", ".hub log" },
        { "Help", ".hub help" },
    })
end

local function gmTab(tab)
    local you = ns.Panel(tab, "You", 0, 0, 690, 114)
    local switches = {}
    for i, key in ipairs({ "gm", "visible", "fly", "god", "cooldown" }) do
        switches[i] = ns.ModeSwitch(you, key, 10 + (i - 1) % 3 * 226, -28 - math.floor((i - 1) / 3) * 28, 218)
    end
    local speeds = ns.SpeedChoice(you, 10, -84)
    tab:SetScript("OnShow", function()
        for _, s in ipairs(switches) do s:Refresh() end
        for _, s in ipairs(speeds) do s:Refresh() end
        if not ns.Busy() then ns.ReadStates() end
    end)
    ns.cheatButton = ns.Button(you, "Cheat status", 462, -56, 218, function() ns.Run(".cheat status") end)
    ns.Offer()
    local other = ns.Panel(tab, "Selected, or yourself", 0, -122, 690, 62)
    grid(other, 10, -28, 4, 161, {
        { "Revive", ".revive" }, { "Stop combat", ".combatstop" }, { "Back to hub (you)", ".st" },
        { "Kill selected", style = "danger", [2] = function()
            local name = ns.NeedTarget(false)
            if name and not UnitIsUnit("target", "player") then
                ns.Confirm("Kill " .. name .. "?", function()
                    if UnitName("target") == name then ns.Run(".die") end
                end)
            end
        end },
    })
end

-- Give items: every item line of the server, to yourself or the selected player, into the bags or by mail.
local function plain(text) return (text:lower():gsub("[^%w%$@%%]", "")) end

local function giveTab(tab)
    local state = { category = 1, picked = nil, who = "me", count = 1 }
    local list, pickedLabel, search, countBox

    local found = {}   -- the last search, so the wheel does not go through every name again
    local function rows()
        local words = plain(search:GetText())
        if found.words == words and words ~= "" then return found.rows end
        local out = {}
        if words == "" then
            for i, item in ipairs(D.items[state.category][2]) do out[i] = { item[2], item, nil, nil, { id = item[1], name = item[2] } } end
            return out
        end
        for _, category in ipairs(D.items) do   -- a search looks through every line, by name or item number
            for _, item in ipairs(category[2]) do
                if plain(item[2]):find(words, 1, true) or tostring(item[1]) == words then
                    out[#out + 1] = { item[2], item, nil, nil, { id = item[1], name = item[2] } }
                end
            end
        end
        if #out == 0 and words:match("^%d+$") then   -- a number that is on no list can still be given
            out[1] = { "Item number " .. words, { tonumber(words), "item " .. words } }
        end
        found.words, found.rows = words, out
        return out
    end
    local function describe()
        pickedLabel:SetText(state.picked and (state.picked[2] .. "  (" .. state.picked[1] .. ")") or "Click an item in the list.")
    end

    local lines = ns.Panel(tab, "Item lines", 0, 0, 220, 470)
    local items = ns.Panel(tab, "Items", 230, 0, 460, 360)
    local hand = ns.Panel(tab, nil, 230, -368, 460, 102)
    local categories = {}
    for i, c in ipairs(D.items) do categories[i] = { c[1], i } end
    ns.List(lines, 6, -28, 208, 24, function() return categories end, function(i)
        state.category = i
        search:SetText("")
        search:ClearFocus()
        list:Top()
    end)

    ns.Label(items, "Search all", 10, -32)
    search = ns.Edit(items, 90, -28, 260, "", "Part of a name, or an item number. Looks through every line.")
    list = ns.List(items, 8, -56, 444, 15, rows, function(item) state.picked = item; describe() end,
        function(item) ns.ToggleFavorite("item", item[1], item[2]) end)
    search:SetScript("OnTextChanged", function() if list then list:Top() end end)
    ns.Label(items, "Right-click an item to keep it on the home page.", 10, -336, "GameFontHighlightSmall")
    pickedLabel = ns.Label(hand, "", 10, -10, "GameFontHighlightSmall", 440)

    ns.Label(hand, "To", 10, -46)
    ns.Dropdown(hand, 40, -42, 110, { { "me", "Me" }, { "target", "My target" } },
        function() return state.who end, function(v) state.who = v end)
    ns.Label(hand, "How many", 190, -46)
    countBox = ns.Edit(hand, 270, -42, 60, "1")

    -- Asks, then sends one command. For another player it first asks the server whose account that is, so a bot is named as one.
    local function give(byMail)
        if not state.picked then ns.Print("Pick an item first.") return end
        local count = tonumber(countBox:GetText())
        if not count or count < 1 or count > 1000000 or count ~= math.floor(count) then
            ns.Print("How many must be a whole number, 1 or more.")
            return
        end
        local who, item = state.who, state.picked
        local name = ns.Recipient(who)
        if not name then return end
        local what = count .. " x " .. item[2]
        local command = byMail and string.format('.send items %s "AMDWoW" "An item from a game master." %d:%d', name, item[1], count)
            or ns.AddItem(name, item[1], count)
        local function ask(warning)
            ns.Confirm((byMail and "Mail " or "Give ") .. what .. " to " .. name .. "?" .. warning, function()
                ns.RunFor(who, name, { command })
            end)
        end
        if who == "me" then ask("") return end
        if ns.Busy() then ns.Print("Still working on the last one. Wait, or type /amd stop.") return end
        ns.accountOf = nil
        ns.RunFor(who, name, { ".pinfo " .. name, 1.5, function()
            if not ns.accountOf then
                ask("\n\nI could not check whether this is a bot.")
            elseif ns.accountOf:find("^rndbot") then
                ask("\n\n|cffff4040" .. name .. " is a BOT.|r It may sell, swap or lose what you give it.")
            else
                ask("\n\n(A real account: " .. ns.accountOf .. ")")
            end
        end })
    end
    ns.Style(ns.Button(hand, "Give", 10, -72, 140, function() give(false) end,
        "Into the bags. What doesn't fit is not sent, and the game tells you."), "primary")
    ns.Button(hand, "Send by mail", 158, -72, 140, function() give(true) end,
        "For full bags. Up to 12 stacks in one mail.")
    function ns.PickItem(id, label) state.picked = { id, label }; describe() end
    describe()
end


-- Auras: looks a game master puts on with ".aura". Every one was checked in the client's spell data: a dummy effect only (no
-- stats, damage, speed or triggers), a look that stays on a character, no time limit. "d" survives death, "m" falls off on a
-- change of map. One entry per set of effect models: spells that differ only in a colour number looked the same in the game.
local AURAS = {
    { "Shadowmourne and dark flames", {
        {72523,"Shadowmourne souls, strong"}, {72521,"Shadowmourne souls, light"}, {52952,"Dark flame shield"}, {43870,"Purple flame shield","d"}, {46804,"Red flame shield"}, {36006,"Fel fire around you"}, {39839,"Green burning","d"}, {56572,"Shadow in your hands"} } },
    { "Hearts and fun", {
        {20372,"Hearts over your head"}, {62011,"Looking for love"}, {55474,"Sleeping, Zzz"}, {42145,"Pumpkin","d"}, {62192,"Ribbon trail"}, {58042,"Treasure sparkle"}, {25824,"Spotlight"}, {48044,"Red power orb"} } },
    { "Snow and frost", {
        {54717,"Snow storm"}, {26000,"Snowball cloud"}, {31802,"Snow spray at your feet"}, {70504,"Blue banish bubble"}, {58837,"Icebound Fortitude look"} } },
    { "Light, fire and arcane", {
        {70788,"Golden holy aura"}, {45457,"Fire form"}, {55928,"Ball of fire"}, {45832,"Arcane form"}, {37816,"Shadow form"}, {32368,"Arcane power"}, {44347,"Arcane breath"}, {22518,"Casting glow"} } },
    { "Ghosts and spirits", {
        {35838,"Ghost"}, {37509,"Pale ghost"}, {18951,"Green spirit mist"}, {28126,"Purple spirit mist"}, {31309,"Red spirit mist","m"}  } },
}

local function aurasTab(tab)
    local state = { group = 1, last = nil }
    local list, search, goesOn, lastLabel, number

    local function other() return UnitExists("target") and not UnitIsUnit("target", "player") end
    local function onName() return other() and UnitName("target") or UnitName("player") end
    local function added(name)
        ns.db.auras = ns.db.auras or {}
        ns.db.auras[name] = ns.db.auras[name] or {}
        return ns.db.auras[name]
    end
    local function nameOf(id)
        for _, g in ipairs(AURAS) do
            for _, a in ipairs(g[2]) do if a[1] == id then return a[2] end end
        end
        return "Spell " .. id
    end
    local function refresh()
        goesOn:SetText(other() and ("Goes on: " .. UnitName("target") .. " (your target)")
            or "Goes on: yourself")
        lastLabel:SetText(state.last and ("Last: " .. nameOf(state.last)) or "Click a look to put it on.")
        list:Refresh()
    end
    -- ".aura" acts on the selected one, or yourself: the same checks as every such command
    local function send(steps)
        local who = other() and "target" or "me"
        local name = ns.Recipient(who)
        if not name then return nil end
        if not ns.RunFor(who, name, steps(name)) then return nil end
        return name
    end
    -- bots know their own buffs by name: these two would make a bot priest or death knight skip the real one
    local OWN = { [37816] = "PRIEST", [58837] = "DEATHKNIGHT" }
    local function put(id)
        if other() and OWN[id] and select(2, UnitClass("target")) == OWN[id] then
            ns.Print(nameOf(id) .. " has the name of this class's own spell, and a bot would then never use the real one. Not on them.")
            return
        end
        local name = send(function() return { ".aura " .. id } end)
        if not name then return end
        added(name)[id], state.last = true, id
        refresh()
    end
    local function take(id)
        local name = send(function() return { ".unaura " .. id } end)
        if not name then return end
        added(name)[id] = nil
        refresh()
    end

    local groups = ns.Panel(tab, "Kinds", 0, 0, 220, 360)
    local looks = ns.Panel(tab, "Looks", 230, 0, 460, 360)
    local hand = ns.Panel(tab, nil, 230, -368, 460, 102)
    local own = ns.Panel(tab, "By number", 0, -368, 220, 102)

    local kinds
    kinds = ns.List(groups, 6, -28, 208, 12, function()
        local out = {}
        for i, g in ipairs(AURAS) do out[i] = { (i == state.group and "|cffffcc33" or "") .. g[1], i } end
        return out
    end, function(i)
        state.group = i
        search:SetText("")
        search:ClearFocus()
        kinds:Refresh()
        list:Top()
    end)

    ns.Label(looks, "Search all", 10, -32)
    search = ns.Edit(looks, 90, -28, 260, "", "Part of a name. Looks through every kind.")
    local function rows()
        local words, out = strtrim(search:GetText()):lower(), {}
        local worn = ns.db.auras and ns.db.auras[onName()] or {}
        for i, g in ipairs(AURAS) do
            if words ~= "" or i == state.group then
                for _, a in ipairs(g[2]) do
                    if words == "" or a[2]:lower():find(words, 1, true) then
                        local tip = { a[2], "Only a look. Left-click puts it on, right-click takes it off." }
                        tip[#tip + 1] = (a[3] and a[3]:find("d")) and "Stays through death and logging out."
                            or "Stays after logging out. Goes away on death."
                        if a[3] and a[3]:find("m") then tip[#tip + 1] = "Falls off when changing map (continent or instance)." end
                        tip[#tip + 1] = "Spell " .. a[1]
                        out[#out + 1] = { (worn[a[1]] and "|cff40ff40on|r  " or "") .. a[2], a[1], tip }
                    end
                end
            end
        end
        return out
    end
    list = ns.List(looks, 8, -56, 444, 16, rows, put, take)
    search:SetScript("OnTextChanged", function() if list then list:Top() end end)

    goesOn = ns.Label(hand, "", 10, -10, "GameFontNormal", 440)
    lastLabel = ns.Label(hand, "", 10, -30, "GameFontHighlightSmall", 440)
    ns.Label(hand, "For someone else, select them first. For yourself, press Esc.", 10, -48, "GameFontHighlightSmall", 440)
    ns.Button(hand, "Take off the last one", 10, -72, 160, function()
        if not state.last then ns.Print("Nothing picked yet.") return end
        take(state.last)
    end, "Takes off the one you clicked last, from yourself or the selected player.")
    ns.Button(hand, "Take off all I added", 178, -72, 160, function()
        local name, ids = onName(), {}
        for id in pairs(added(name)) do ids[#ids + 1] = id end
        if #ids == 0 then ns.Print("No auras added to " .. name .. " from here.") return end
        table.sort(ids)
        local sent = send(function()
            local steps = {}
            for _, id in ipairs(ids) do steps[#steps + 1] = ".unaura " .. id end
            return steps
        end)
        if not sent then return end
        wipe(added(sent))
        refresh()
    end, "Only the ones put on from this page. Buffs stay.")

    number = ns.Edit(own, 10, -30, 196, "", "Any spell number. Nothing is checked: it does whatever that spell does.")
    local function typed(act)
        local id = tonumber(strtrim(number:GetText()))
        if not id or id < 1 or id ~= math.floor(id) then ns.Print("Type a spell number first.") return end
        act(id)
    end
    ns.Button(own, "Put on", 10, -60, 94, function()
        typed(function(id)
            if not other() then put(id) return end
            local target = UnitName("target")
            ns.Confirm("Put spell " .. id .. " on " .. target .. "? Nothing about it is checked.", function()
                if UnitName("target") ~= target then ns.Print("Your target changed; nothing sent.") return end
                put(id)
            end)
        end)
    end, "Not checked: it may do more than look.")
    ns.Button(own, "Take off", 112, -60, 94, function() typed(take) end, "Takes that spell number off.")

    tab:RegisterEvent("PLAYER_TARGET_CHANGED")
    tab:SetScript("OnEvent", refresh)
    tab:SetScript("OnShow", refresh)
    refresh()
end

ns.AddPage("give", "Characters", "Give items", giveTab)
ns.AddPage("auras", "Characters", "Auras", aurasTab)
ns.AddPage("places", "World", "Places and bosses", placesTab)
ns.AddPage("events", "World", "Events", function(page) eventsTab(page); seasonal(page) end)
ns.AddPage("hub", "World", "Hub builder", buildTab)
ns.AddPage("bots", "Bots", "Bots", function(page) botsTab(page); botPlaces(page) end)
ns.AddPage("duels", "Bots", "Duels", duelsTab)
ns.AddPage("gm", "Settings", "My GM modes", gmTab)
ns.AddPage("window", "Settings", "Window", ns.windowTab)
