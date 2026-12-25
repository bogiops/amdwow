-- The window: side bar, search over every function, item, teleport and boss, favorites, the home page and the minimap button.
local _, ns = ...
local D = ns.Data

-- the side bar: one entry per group, with the client's own icons; the pages of a group are tabs above the page
local GROUPS = {
    { "Home", "Home", "INV_Misc_Rune_01" }, { "Players", "Players", "INV_Misc_GroupLooking" },
    { "Characters", "Characters", "INV_Chest_Chain_07" }, { "World", "World", "INV_Misc_Map_01" },
    { "Bots", "Bots", "INV_Gizmo_02" }, { "Server", "Server", "Trade_Engineering" }, { "Settings", "Settings", "INV_Misc_Gear_01" },
}
local lastTab = {}   -- the tab last open in each group
local pages, byId = {}, {}

-- A page of the window, a tab of its group. build(page) is called the first time it is shown; the page is 690 by 470.
function ns.AddPage(id, group, label, build)
    local page = { id = id, group = group, label = label, build = build }
    pages[#pages + 1], byId[id] = page, page
end

local ORDER = { events = 1, teleports = 2, places = 3, hub = 4, ready = 1, give = 2, training = 3, auras = 4 }   -- tabs, where the files' order is not it

-- Hides what the server does not have (ns.Probe): the duel page, "Report a bug", and "Cheat status" once every switch is read.
function ns.Offer()
    if byId.duels then byId.duels.off = ns.server.duel == false end
    if ns.oddButton then
        if ns.server.odd == false then ns.oddButton:Hide() else ns.oddButton:Show() end
    end
    if ns.cheatButton then
        if ns.server.state then ns.cheatButton:Hide() else ns.cheatButton:Show() end
    end
    local open = byId[ns.db.page or ""]
    if open and ns.frame:IsShown() then ns.Show(open.id) end
end

function ns.Show(id)
    local page = byId[id] or byId.home
    if page.off then page = byId.bots end
    if not page.frame then
        local f = CreateFrame("Frame", nil, ns.frame)
        local tabbed = page.tab ~= nil   -- a page without tabs starts where the tabs would be
        f:SetPoint("TOPLEFT", 176, tabbed and -80 or -48)
        f:SetWidth(690)
        f:SetHeight(tabbed and 470 or 502)
        f:Hide()
        page.build(f)
        page.frame = f
    end
    for _, p in ipairs(pages) do
        if p ~= page and p.frame then p.frame:Hide() end
        if p.tab then
            if p.group == page.group and not p.off then p.tab:Show() else p.tab:Hide() end
            p.tab:Select(p == page)
        end
    end
    for _, g in ipairs(GROUPS) do
        if g.button then g.button:Select(g[1] == page.group) end
    end
    -- what the line at the bottom says belongs to the page it was asked on
    if ns.status and ns.db.page ~= page.id and not ns.Busy() then ns.status:SetText("|cff808088Ready.|r") end
    lastTab[page.group] = page.id
    page.frame:Show()
    ns.db.page = page.id
end

-- ---- favorites: { kind = "item" | "tele" | "page", key, label }
local favoritesChanged

function ns.ToggleFavorite(kind, key, label)
    local list = ns.db.favorites
    for i, f in ipairs(list) do
        if f.kind == kind and f.key == key then
            table.remove(list, i)
            ns.Print(label .. ": no longer a favorite.")
            if favoritesChanged then favoritesChanged() end
            return
        end
    end
    if #list >= 12 then ns.Print("Twelve favorites is the most. Right-click one to remove it first.") return end
    list[#list + 1] = { kind = kind, key = key, label = label }
    ns.Print(label .. ": added to your favorites on the home page.")
    if favoritesChanged then favoritesChanged() end
end

-- the profile of a character, already read
function ns.OpenProfile(name)
    ns.Person(name)
    ns.Show("profile")
    ns.ShowProfile()
end

local function open(entry)
    if entry.kind == "item" then
        ns.Show("give")
        ns.PickItem(entry.key, entry.label)
    elseif entry.kind == "tele" then
        ns.Run(".tele " .. entry.key)
    elseif entry.kind == "place" then
        ns.GoPlace(entry.key)
    elseif entry.kind == "boss" then
        ns.Run(".go creature id " .. entry.key)
    elseif entry.kind == "person" then
        ns.OpenProfile(entry.key)
    else
        ns.Show(entry.key)
    end
end

-- ---- search
local FEATURES = {   -- words a search finds, and the page that has them
    { "Profile of a character", "profile", "info gear talents gold vip wp alts rank gm promote demote" },
    { "Set or remove GM rank", "profile", "gm rank promote demote administrator moderator gamemaster" },
    { "Tickets", "tickets", "ticket help request answer" },
    { "Kick", "moderation", "kick" }, { "Deleted characters", "moderation", "restore deleted character" },
    { "Find a spell or quest number", "training", "lookup spell quest number id" }, { "Deserter and instance locks", "training", "deserter unbind instance" }, { "Learn spells and skills", "training", "learn spell skill maxskill talents language craft" },
    { "Quests", "training", "quest add complete reward remove" }, { "Set level, reset stats or honor", "training", "level reset stats honor" },
    { "Send gold by mail", "training", "money gold mail" }, { "Guilds", "social", "guild invite rank disband" },
    { "Groups and raids", "social", "group raid party summon leader" }, { "Mute or unmute", "moderation", "mute silence" },
    { "Ban or unban", "moderation", "ban account banlist" }, { "Freeze", "profile", "freeze stuck" },
    { "Set VIP level", "vip", "vip donation package grant" }, { "Add WP points", "vip", "wp points wppoint" },
    { "Honor and arena points", "vip", "honor arena" }, { "Make a character ready", "ready", "vip kit talents glyphs gems spells level" },
    { "Auras and glows", "auras", "aura glow visual effect shadowmourne hearts ghost flame look" },
    { "Give or mail items", "give", "item additem mail weapon armor gem" }, { "City Battle", "events", "cb flag" },
    { "Christmas, Easter and other events", "events", "christmas easter winter halloween noblegarden" },
    { "Bot raids", "events", "raid hub boss den" }, { "Teleports", "teleports", "tele go summon group" },
    { "Places and bosses", "places", "boss place hub gurubashi" }, { "Hub builder", "hub", "npc object spawn move remove" },
    { "Bots", "bots", "bot talents state watch personality party hire" }, { "Duel a bot", "duels", "spar duel" },
    { "Announce", "announce", "announce broadcast message notify" }, { "Restart the server", "health", "restart shutdown countdown" },
    { "Reload tables", "health", "reload loot damage config" }, { "Server info", "health", "uptime online motd" },
    { "Fly, god mode, speed", "gm", "fly god speed invisible cooldown revive" },
}

local function plain(text) return (text:lower():gsub("[^%w%$@%%]", "")) end

local function find(text)
    local words, out = plain(text), {}
    if words == "" then return out end
    local function add(entry)
        out[#out + 1] = { entry.shown or entry.label, entry, nil, nil, entry.kind == "item" and { id = entry.key, name = entry.label } or nil }
    end
    for _, f in ipairs(FEATURES) do
        if not (byId[f[2]] and byId[f[2]].off) and plain(f[1] .. " " .. f[3]):find(words, 1, true) then add({ kind = "page", key = f[2], label = f[1] }) end
    end
    if text:match("^%a+$") and #text >= 2 then
        add({ kind = "person", key = text, label = "Profile of " .. text })
    end
    if #words < 3 then return out end
    for _, p in ipairs(D.places) do
        if ns.OpenPlace(p) and plain(p[1]):find(words, 1, true) then add({ kind = "place", key = p[1], label = p[1], shown = "Our place: " .. p[1] }) end
    end
    for _, name in ipairs(D.teleports) do
        if plain(name):find(words, 1, true) then add({ kind = "tele", key = name, label = name, shown = "Teleport: " .. ns.Pretty(name) }) end
    end
    for _, b in ipairs(D.bosses) do
        if plain(b[1]):find(words, 1, true) then add({ kind = "boss", key = b[2], label = b[1], shown = "Boss: " .. b[1] }) end
    end
    local items = 0
    for _, category in ipairs(D.items) do
        for _, item in ipairs(category[2]) do
            if items >= 100 then break end
            if plain(item[2]):find(words, 1, true) then
                items = items + 1
                add({ kind = "item", key = item[1], label = item[2], shown = "Item: " .. item[2] })
            end
        end
    end
    return out
end

local function searchBox(f)
    local box = ns.Edit(f, 176, -14, 520, "", "Search functions, items, teleports, bosses, or type a character name. Right-click keeps a result.")
    local drop = CreateFrame("Frame", nil, f)
    drop:SetPoint("TOPLEFT", 176, -38)
    drop:SetWidth(520)
    drop:SetHeight(226)
    drop:SetFrameStrata("DIALOG")
    ns.Skin(drop, ns.color.box, ns.color.buttonEdge)
    drop:EnableMouse(true)
    drop:Hide()
    local results = {}
    local list = ns.List(drop, 6, -5, 508, 12, function() return results end, function(entry)
        drop:Hide()
        box:SetText("")
        box:ClearFocus()
        open(entry)
    end, function(entry)
        if entry.kind == "item" or entry.kind == "tele" or entry.kind == "page" then
            ns.ToggleFavorite(entry.kind, entry.key, entry.label)
        end
    end)
    box:SetScript("OnTextChanged", function()
        results = find(box:GetText())
        if #results > 0 then drop:Show(); list:Top() else drop:Hide() end
    end)
    ns.Hint(box, "Search functions, items, places, characters")
    ns.search = box
end

-- ---- home
local TILES = {
    { "Make ready", "INV_Chest_Chain_07", "ready" }, { "Give items", "INV_Box_02", "give" },
    { "Profile", "INV_Misc_GroupLooking", "profile" }, { "Teleports", "INV_Misc_Map_01", "teleports" },
    { "Tickets", "INV_Letter_15", "tickets" }, { "Announce", "Ability_Warrior_BattleShout", "announce" },
    { "Kick, mute, ban", "Spell_Holy_Silence", "moderation" }, { "City Battle: start", "INV_Banner_02" },
}

local function home(page)
    local everyday = ns.Panel(page, "Daily", 0, 0, 690, 170)
    for i, d in ipairs(TILES) do
        local b = ns.Button(everyday, d[1], 10 + (i - 1) % 4 * 169, -28 - math.floor((i - 1) / 4) * 70, 161, function()
            if d[3] then ns.Show(d[3]) else ns.Confirm("Start a City Battle for everyone?", function() ns.Run(".cb start") end) end
        end)
        b:SetHeight(64)
        local icon = b:CreateTexture(nil, "ARTWORK")
        icon:SetTexture("Interface\\Icons\\" .. d[2])
        icon:SetTexCoord(0.08, 0.92, 0.08, 0.92)
        icon:SetWidth(30)
        icon:SetHeight(30)
        icon:SetPoint("LEFT", 9, 0)
        local words = b:GetFontString()
        words:ClearAllPoints()
        words:SetPoint("LEFT", 46, 0)
        words:SetJustifyH("LEFT")
        words:SetWidth(112)
    end

    -- "You": these would go to a selected player instead, so they are refused then
    local function mine(command) return function() if ns.Recipient("me") then ns.Run(command) end end end
    local own = ns.Panel(page, "You", 0, -178, 690, 62)
    local switches = { ns.ModeSwitch(own, "fly", 10, -28, 161), ns.ModeSwitch(own, "god", 179, -28, 161) }
    ns.More(own, "Quick actions", 348, -28, 180, {
        { "10,000 gold", mine(".modify money 100000000") },
        { "Repair", mine(".gear repair") },
        { "Revive", mine(".revive") },
    })

    local favorites = ns.Panel(page, "Favorites (right-click one to remove it)", 0, -378, 690, 60)
    local buttons = {}
    for i = 1, 12 do
        local b = ns.Button(favorites, "-", 10 + (i - 1) % 4 * 169, -28 - math.floor((i - 1) / 4) * 26, 161, function(self, which)
            local f = ns.db.favorites[i]
            if not f then return end
            if which == "RightButton" then ns.ToggleFavorite(f.kind, f.key, f.label)
            elseif not (f.kind == "item" and ns.ItemClick({ id = f.key, name = f.label })) then open(f) end
        end)
        b:RegisterForClicks("LeftButtonUp", "RightButtonUp")
        local enter = b:GetScript("OnEnter")
        b:SetScript("OnEnter", function(self)
            enter(self)
            local f = ns.db.favorites[i]
            if f and f.kind == "item" then ns.ItemTooltip(self, { id = f.key, name = f.label }) end
        end)
        buttons[i] = b
    end
    local none = ns.Label(favorites, "None yet: right-click an item, a teleport or a search result.", 10, -32)
    favoritesChanged = function()
        for i, b in ipairs(buttons) do
            local f = ns.db.favorites[i]
            if f then b:SetText(f.kind == "tele" and ns.Pretty(f.label) or f.label); b:Show() else b:Hide() end
        end
        if #ns.db.favorites == 0 then none:Show() else none:Hide() end
        favorites:SetHeight(34 + 26 * math.max(1, math.ceil(#ns.db.favorites / 4)))
    end
    favoritesChanged()

    local about = ns.Panel(page, "Server", 0, -248, 340, 122)
    local server = ns.Lines(about, 8, -28, 324, 5, "Press Refresh to ask the server.")
    ns.Button(about, "Refresh", 250, -4, 80, function()
        ns.Ask(".server info", function(lines)
            local out = {}
            for _, line in ipairs(lines) do
                local players, here = line:match("^Connected players: (%d+)%. Characters in world: (%d+)")
                local diff, average = line:match("^Update time diff: (%d+)ms, average: (%d+)ms")
                if players then
                    out[#out + 1] = "Players online: " .. players .. " (in the world: " .. here .. ")"
                elseif diff then
                    out[#out + 1] = "Server delay: " .. diff .. " ms (average " .. average .. " ms)"
                elseif not line:find("^AzerothCore rev") then
                    out[#out + 1] = (line:gsub("^Server uptime:", "Running for:"):gsub("^Connection peak:", "Most at once:"):gsub("%.$", ""))
                end
            end
            server(out)
        end)
    end)

    local who = ns.Panel(page, "Selected", 350, -248, 340, 122)
    local selected = ns.Label(who, "", 10, -32, "GameFontHighlightSmall", 320)
    local function target()
        local name = UnitExists("target") and UnitIsPlayer("target") and UnitName("target")
        selected:SetText(name and (name .. ", level " .. UnitLevel("target") .. " " .. (UnitClass("target"))) or "Nobody selected.")
        for _, s in ipairs(switches) do s:Refresh() end
    end
    ns.Button(who, "Open profile", 10, -90, 140, function()
        local name = ns.NeedTarget(true)
        if name then ns.OpenProfile(name) end
    end)
    page:SetScript("OnShow", target)
    page:RegisterEvent("PLAYER_TARGET_CHANGED")
    page:SetScript("OnEvent", target)
    target()
end

local function windowTab(page)
    local box = ns.Panel(page, "Window", 0, 0, 690, 92)
    ns.Label(box, "Size", 10, -32)
    ns.Dropdown(box, 100, -28, 120, { { 0.8, "80%" }, { 0.9, "90%" }, { 1, "100%" }, { 1.1, "110%" }, { 1.15, "115%" } },
        function() return math.min(ns.db.scale or 1, 1.15) end, function(v) ns.db.scale = v; ns.frame:SetScale(v) end)
    ns.Label(box, "Drag the window by any empty spot to move it. Esc closes it. /amd stop cancels commands still waiting to be sent.", 10, -64,
        "GameFontHighlightSmall", 670)
end

ns.windowTab = windowTab

local function minimapButton()
    local b = CreateFrame("Button", "AMDToolsMinimap", Minimap)
    b:SetWidth(31)
    b:SetHeight(31)
    b:SetFrameStrata("MEDIUM")
    b:SetPoint("TOPLEFT", Minimap, "TOPLEFT", -8, -8)
    local icon = b:CreateTexture(nil, "BACKGROUND")
    -- the server's Dragon Ball, as a round picture; a plain orb if the client doesn't know the item
    local picture = GetItemIcon(920002) or "Interface\\Icons\\INV_Misc_Orb_05"
    if not pcall(SetPortraitToTexture, icon, picture) then icon:SetTexture(picture) end
    icon:SetWidth(20)
    icon:SetHeight(20)
    icon:SetPoint("CENTER", -1, 1)
    local ring = b:CreateTexture(nil, "OVERLAY")
    ring:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")
    ring:SetWidth(53)
    ring:SetHeight(53)
    ring:SetPoint("TOPLEFT")
    b:SetScript("OnClick", AMDTools_Toggle)
end

function ns.Build()
    ns.db.favorites = ns.db.favorites or {}
    ns.db.texts = ns.db.texts or {}
    local f = CreateFrame("Frame", "AMDToolsFrame", UIParent)
    ns.frame = f
    f:Hide()
    f:SetWidth(880)
    f:SetHeight(596)
    f:SetScale(math.min(ns.db.scale or 1, 1.15))   -- a larger one saved earlier would not fit the screen
    f:SetFrameStrata("HIGH")
    ns.Skin(f, ns.color.window, ns.color.windowEdge)   -- nearly solid: names and the world behind made it hard to read
    local at = ns.db.at
    if at then f:SetPoint(at[1], UIParent, at[1], at[2], at[3]) else f:SetPoint("CENTER") end
    f:SetMovable(true)
    f:EnableMouse(true)
    f:SetClampedToScreen(true)
    f:RegisterForDrag("LeftButton")
    f:SetScript("OnDragStart", f.StartMoving)
    f:SetScript("OnDragStop", function(self)
        self:StopMovingOrSizing()
        local point, _, _, x, y = self:GetPoint()
        ns.db.at = { point, x, y }
    end)
    table.insert(UISpecialFrames, "AMDToolsFrame")   -- Esc closes it

    local badge = f:CreateTexture(nil, "ARTWORK")
    badge:SetTexture("Interface\\ChatFrame\\UI-ChatIcon-Blizz")   -- the client's own game master badge
    badge:SetWidth(28)
    badge:SetHeight(14)
    badge:SetPoint("TOPLEFT", 14, -18)
    ns.Label(f, "AMDWoW Tools", 48, -19, "GameFontNormal")
    ns.Button(f, "X", 844, -14, 22, function() f:Hide() end, "Close (Esc)")

    searchBox(f)
    -- "Report a bug": one button, which opens a small box for a few words
    local note = ns.Panel(f, nil, 560, -40, 306, 60)
    note:SetFrameStrata("DIALOG")
    note:EnableMouse(true)
    note:SetBackdropBorderColor(unpack(ns.color.hoverEdge))
    note:Hide()
    local odd = ns.Edit(note, 8, -8, 290, "", "What looks wrong? A few words, or leave it empty.")
    ns.Hint(odd, "What looks wrong? (may stay empty)")
    ns.Button(note, "Save it", 208, -34, 90, function()
        ns.Odd(odd:GetText())
        odd:SetText("")
        odd:ClearFocus()
        note:Hide()
    end, "Saves what happened around you in the last minute.")
    ns.oddButton = ns.Button(f, "Report a bug", 708, -14, 128, function()
        if note:IsShown() then note:Hide() else note:Show() end
    end, "Note that something looks wrong. Also a key binding.")

    -- one status line; the whole log opens on a click
    local history = ns.Panel(f, nil, 176, -338, 690, 214)
    history:SetFrameStrata("DIALOG")
    history:EnableMouse(true)
    history:SetBackdropBorderColor(unpack(ns.color.boxEdge))
    history:Hide()
    local log = CreateFrame("ScrollingMessageFrame", nil, history)
    log:SetPoint("TOPLEFT", 8, -8)
    log:SetWidth(674)
    log:SetHeight(198)
    log:SetFontObject("GameFontHighlightSmall")
    log:SetJustifyH("LEFT")
    log:SetFading(false)
    log:SetMaxLines(200)
    log:EnableMouseWheel(true)
    log:SetScript("OnMouseWheel", function(self, delta)
        if delta > 0 then self:ScrollUp() else self:ScrollDown() end
    end)
    ns.log = log

    local bar = ns.Button(f, "", 176, -558, 690, function()
        if history:IsShown() then history:Hide() else history:Show() end
    end, "All messages (the mouse wheel scrolls). Click again to close.")
    bar:SetHeight(28)
    bar.fill, bar.edge = ns.color.panel, ns.color.panel
    bar:SetBackdropColor(unpack(bar.fill))
    bar:SetBackdropBorderColor(unpack(bar.edge))
    local line = ns.Label(bar, "Ready.", 10, -8, "GameFontHighlightSmall", 560)
    line:SetHeight(12)
    local open = ns.Label(bar, "Messages", 620, -8)
    open:SetHeight(12)
    local age = 0
    bar:SetScript("OnUpdate", function(_, elapsed)   -- an old message steps back
        age = age + elapsed
        if age > 8 then line:SetAlpha(math.max(0.4, 1 - (age - 8) / 2)) end
    end)
    ns.status = { SetText = function(_, text) line:SetText(text); line:SetAlpha(1); age = 0 end }

    local y = -52
    for _, group in ipairs(GROUPS) do
        local first, tabs = nil, {}
        for _, page in ipairs(pages) do
            if page.group == group[1] then
                first = first or page.id
                tabs[#tabs + 1] = page
            end
        end
        table.sort(tabs, function(a, b) return (ORDER[a.id] or 10) < (ORDER[b.id] or 10) end)
        first = tabs[1] and tabs[1].id
        if #tabs > 1 then
            local width = math.floor(690 / math.max(#tabs, 5))
            for i, page in ipairs(tabs) do
                page.tab = ns.Tab(f, page.label, 176 + (i - 1) * width, -48, width - 4, function() ns.Show(page.id) end)
                page.tab:Hide()
            end
        end
        group.button = ns.Nav(f, group[2], 10, y, 156, function() ns.Show(lastTab[group[1]] or first) end)
        group.button:SetHeight(36)
        group.button:GetFontString():ClearAllPoints()
        group.button:GetFontString():SetPoint("LEFT", 42, 0)
        group.button:GetFontString():SetWidth(108)
        local icon = group.button:CreateTexture(nil, "ARTWORK")
        icon:SetTexture("Interface\\Icons\\" .. group[3])
        icon:SetTexCoord(0.08, 0.92, 0.08, 0.92)
        icon:SetWidth(24)
        icon:SetHeight(24)
        icon:SetPoint("LEFT", 8, 0)
        y = y - 42
    end
    ns.Show(ns.db.page or "home")
    minimapButton()
    f:SetScript("OnShow", ns.LearnMyRank)
end

ns.AddPage("home", "Home", "Home", home)
