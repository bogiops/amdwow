-- The panel's own widgets, drawn on plain frames: flat boxes with thin borders, one set of colours and sizes.
-- No Blizzard templates and no libraries; the only textures used are the client's plain white square and two small marks.
local _, ns = ...

local FLAT = "Interface\\Buttons\\WHITE8X8"

-- calm greys for everything that is used every day; gold for the one main action of a page; red only for ban, reset and delete
ns.color = {
    window = { 0.067, 0.067, 0.078, 0.98 }, windowEdge = { 0.24, 0.23, 0.22, 1 },
    panel = { 0.11, 0.11, 0.125, 1 },
    button = { 0.185, 0.185, 0.208, 1 }, hover = { 0.255, 0.255, 0.285, 1 }, down = { 0.14, 0.14, 0.16, 1 },
    buttonEdge = { 0.27, 0.27, 0.30, 1 }, hoverEdge = { 0.62, 0.52, 0.24, 1 },
    primary = { 0.78, 0.60, 0.13, 1 }, primaryHover = { 0.90, 0.71, 0.18, 1 },
    danger = { 0.40, 0.10, 0.09, 1 }, dangerHover = { 0.54, 0.14, 0.12, 1 },
    box = { 0.045, 0.045, 0.052, 1 }, boxEdge = { 0.24, 0.24, 0.27, 1 },
    selected = { 0.19, 0.19, 0.215, 1 }, gold = { 1, 0.80, 0.20, 1 },
    text = { 0.90, 0.89, 0.86, 1 }, muted = { 0.60, 0.59, 0.56, 1 }, heading = { 0.78, 0.71, 0.52, 1 },
}

-- a teleport's name as people write it: "GMIsland" -> "GM Island"
function ns.Pretty(name)
    return (name:gsub("(%l)(%u)", "%1 %2"):gsub("(%u)(%u%l)", "%1 %2"))
end

-- the things of your own character that can be on or off; the window remembers what was last set from it
ns.modes = {}   -- true or false once set from here or read from the server; nil is "not known"
ns.switches = {}
local MODES = {
    fly = { "Flying", ".gm fly on", ".gm fly off", "Lets you fly.", follows = true },
    god = { "God mode", ".cheat god on", ".cheat god off", "Nothing can hurt you." },
    gm = { "GM mode", ".gm on", ".gm off", "You are a game master to the world." },
    visible = { "Visible", ".gm visible on", ".gm visible off", "Whether players can see you." },
    cooldown = { "No cooldowns", ".cheat cooldown on", ".cheat cooldown off", "Spells have no waiting time." },
}
function ns.ModeSwitch(parent, key, x, y, width)
    local m = MODES[key]
    local b = ns.Switch(parent, m[1], x, y, width, function() return ns.modes[key] end, function(on)
        -- flying and speed go to a selected player, so these are refused while someone else is selected
        if m.follows and not ns.Recipient("me") then return end
        ns.modes[key] = on
        ns.Run(on and m[2] or m[3])
    end, m[4] .. " The switch shows what was last set here or read from the server. Until then a click turns it on.")
    ns.switches[#ns.switches + 1] = b
    b:SetScript("OnShow", b.Refresh)
    return b
end

-- a button that is one of several, marked while it is the chosen one
function ns.Mark(b, on)
    b.on = on
    b.fill, b.edge = on and ns.color.selected or ns.color.button, on and ns.color.gold or ns.color.buttonEdge
    b:SetBackdropColor(unpack(b.fill))
    b:SetBackdropBorderColor(unpack(b.edge))
end

-- How fast your own character moves: one button a step, the current one marked. ns.modes.speed is the rate, 1 is normal.
local SPEEDS = { 1, 2, 3, 5, 7, 9, 10 }
function ns.SpeedChoice(parent, x, y)
    ns.Label(parent, "Speed", x, y - 5, "GameFontHighlightSmall", 46)
    local other = ns.Label(parent, "", x + 52 + #SPEEDS * 50 + 6, y - 5, "GameFontDisableSmall", 90)
    local choices = {}
    for i, rate in ipairs(SPEEDS) do
        local b
        b = ns.Button(parent, "x" .. rate, x + 52 + (i - 1) * 50, y, 46, function()
            -- the server gives the speed to a selected player, so this is refused while someone else is selected
            if not ns.Recipient("me") then return end
            ns.modes.speed = rate
            for _, c in ipairs(choices) do c:Refresh() end
            ns.Run(".modify speed all " .. rate)
            ns.ReadStates()   -- a server that can tell says what really happened (it refuses in flight)
        end, (rate == 1 and "Normal speed." or "You move " .. rate .. " times as fast.") .. " Marked: your speed as last set here or read from the server.")
        function b:Refresh()
            local now = ns.modes.speed
            local on = now ~= nil and math.abs(now - rate) < 0.05
            ns.Mark(self, on)
            if i == 1 then
                local listed = false
                for _, r in ipairs(SPEEDS) do listed = listed or (now ~= nil and math.abs(now - r) < 0.05) end
                other:SetText((now == nil or listed) and "" or string.format("now x%.3g", now))
            end
        end
        b:Refresh()
        choices[i] = b
        ns.switches[#ns.switches + 1] = b
    end
    return choices
end

-- what each button does, in plain words; a button with its own explanation keeps that
ns.tips = {
    ["Make ready"] = "Level 80, VIP status, gear, talents, glyphs and gems in one go.",
    ["Give items"] = "Hand any item of this server to yourself or a player.",
    ["Profile"] = "Everything about one character.",
    ["Teleports"] = "Every saved place on the server, searchable.",
    ["Tickets"] = "What players have asked for help with.",
    ["Announce"] = "Write to everyone on the server.",
    ["Kick, mute, ban"] = "Deal with a player who breaks the rules.",
    ["Events"] = "City Battle, bot raids and seasonal events.",
    ["City Battle: start"] = "Starts a City Battle for the whole server. Asks first.",
    ["10,000 gold"] = "Adds 10,000 gold to the selected player, or to you.",
    ["5,000 WP"] = "Adds 5,000 website points to the selected player, or to you.",
    ["Repair"] = "Repairs the gear.",
    ["Revive"] = "Brings the character back to life.",
    ["Fly on"] = "Lets you fly.",
    ["Fly off"] = "Stops flying.",
    ["God on"] = "Nothing can hurt you.",
    ["God off"] = "You can be hurt again.",
    ["Selected"] = "Takes the name of the player or bot you have selected.",
    ["Show"] = "Shows everything about this character.",
    ["Refresh"] = "Asks the server again.",
    ["Open profile"] = "Shows everything about the selected player.",
    ["Go to"] = "Takes you to them.",
    ["Summon"] = "Brings them to you.",
    ["Give item"] = "Opens the items page for them.",
    ["Whisper"] = "Opens a whisper to them.",
    ["Unstuck"] = "Frees a character who is stuck.",
    ["Freeze"] = "Holds them where they stand. Asks first.",
    ["Unfreeze"] = "Lets them move again.",
    ["Reset talents"] = "Takes back every talent point. Administrator only. Asks first.",
    ["Reset spells"] = "Removes their spells until they train again. Administrator only. Asks first.",
    ["Rename"] = "They choose a new name at the next login. Asks first.",
    ["Customize"] = "They may change their looks at the next login. Asks first.",
    ["Change race"] = "They may change race at the next login. Asks first.",
    ["Change faction"] = "They may change faction at the next login. Asks first.",
    ["Set rank"] = "Gives or takes away GM rights for the whole account. Asks first.",
    ["Pop-up"] = "Shows the words in the middle of their screen.",
    ["Mail"] = "Sends the words to their mailbox.",
    ["Open"] = "Lists the open tickets.",
    ["Online"] = "Only tickets whose writer is online.",
    ["Closed"] = "Lists closed tickets.",
    ["Answer and finish"] = "Sends your answer and closes the ticket. Asks first.",
    ["Add comment"] = "A note only game masters see.",
    ["Take it"] = "Marks the ticket as yours.",
    ["Release"] = "Gives the ticket back to the others.",
    ["Close"] = "Closes the ticket without an answer. Asks first.",
    ["Save this one"] = "Keeps the words to use again.",
    ["Kick"] = "Throws them out of the game. They can log in again. Asks first.",
    ["Mute"] = "They cannot chat for the minutes given. Needs a reason. Asks first.",
    ["Unmute"] = "Lets them chat again.",
    ["Ban character"] = "That character cannot log in. Needs a reason. Asks first.",
    ["Ban whole account"] = "No character of the account can log in. Needs a reason. Asks first.",
    ["Unban character"] = "Lets the character log in again. Asks first.",
    ["Unban account"] = "Lets the account log in again. Asks first.",
    ["Ban history"] = "Past bans of this character.",
    ["Banned characters"] = "Who is banned now.",
    ["Banned accounts"] = "Which accounts are banned now.",
    ["Player info"] = "Account, mute and login facts.",
    ["List deleted"] = "Deleted characters the server still keeps.",
    ["Restore"] = "Brings a deleted character back by its number. Asks first.",
    ["Purchase for character"] = "Like a donation: the character gets that VIP package. Asks first.",
    ["Set account level"] = "Sets the VIP level of the whole account, up or down. Asks first.",
    ["Queue for next login"] = "The VIP package arrives when they next log in.",
    ["Add now"] = "Adds the website points at once.",
    ["Queue for login"] = "The points arrive at their next login.",
    ["Queue item"] = "The item waits at the VIP Gem for them.",
    ["Queue vote token"] = "A vote token waits for them.",
    ["Add honor"] = "Adds honor to the selected player, or to you.",
    ["Add arena points"] = "Adds arena points to the selected player, or to you.",
    ["Show what waits"] = "Rewards not yet collected.",
    ["Trainer spells"] = "Teaches you every spell of your class trainer.",
    ["Quest spells"] = "Teaches you the spells class quests give.",
    ["All talents"] = "Teaches you every talent. Asks first.",
    ["Languages"] = "Teaches you all languages.",
    ["All crafts"] = "Teaches you all professions.",
    ["Max skills"] = "Raises weapon and profession skills to the top.",
    ["Learn"] = "Teaches the spell with that number.",
    ["Unlearn"] = "Removes the spell with that number. Asks first.",
    ["Status"] = "How far they are with that quest.",
    ["Add"] = "Gives the quest to the character.",
    ["Complete"] = "Marks the quest done. Asks first.",
    ["Reward"] = "Hands the quest in. Asks first.",
    ["Set level"] = "Sets the character's level. Asks first.",
    ["Reset stats"] = "Recalculates the character's stats. Administrator only. Asks first.",
    ["Reset honor"] = "Sets honor and kills to zero. Administrator only. Asks first.",
    ["Send"] = "Sends it. Asks first.",
    ["Unbind instances"] = "Frees the character from saved dungeons and raids. Asks first.",
    ["Remove battleground"] = "Removes the deserter mark for battlegrounds.",
    ["Remove dungeon"] = "Removes the deserter mark for dungeons.",
    ["Find spell"] = "Looks up a spell's number by name.",
    ["Find quest"] = "Looks up a quest's number by name.",
    ["Guild info"] = "Shows the guild's members and leader.",
    ["Add to guild"] = "Puts them into the guild. Asks first.",
    ["Take out of guild"] = "Removes them from their guild. Asks first.",
    ["Create, led by them"] = "Makes a new guild with them as master. Asks first.",
    ["Set guild rank"] = "Changes their rank inside the guild. Asks first.",
    ["List"] = "Shows who is in their group.",
    ["Summon all"] = "Brings their whole group to you. Asks first.",
    ["Revive all"] = "Revives their whole group.",
    ["Make leader"] = "Makes them the group leader.",
    ["Disband"] = "Breaks it up. Asks first.",
    ["Weapon only"] = "Gives just the chosen weapon.",
    ["Jewelry only"] = "Gives just the jewelry.",
    ["Talents (you)"] = "Sets your talents to the chosen spec.",
    ["Glyphs (you)"] = "Puts the spec's glyphs in your bags.",
    ["Gems + enchants"] = "Gems and enchants everything worn. Asks first.",
    ["Shop materials"] = "Every upgrade material and shop currency. Asks first.",
    ["Give"] = "Puts the item into the bags. Asks first.",
    ["Send by mail"] = "Sends the item by mail. Asks first.",
    ["Back to where I was"] = "Returns you to where you were before the last teleport.",
    ["Save this spot"] = "Saves where you stand as a teleport.",
    ["Server info"] = "Uptime and how many are online.",
    ["Message of the day"] = "The line players see at login.",
    ["Who is a GM online"] = "Lists game masters who are online.",
    ["In 1 min"] = "Restarts the server in one minute. Asks first.",
    ["In 5 min"] = "Restarts the server in five minutes. Asks first.",
    ["In 15 min"] = "Restarts the server in fifteen minutes. Asks first.",
    ["Cancel restart"] = "Stops a planned restart.",
    ["Set"] = "Saves the value. Asks first where it matters.",
    ["Roll"] = "Counts what a loot table would drop. Nobody gets anything.",
    ["Save this text"] = "Keeps the words to use again.",
    ["Open duel field"] = "Turns on duels against bots. Asks first.",
    ["Close duel field"] = "Sends the duel bots back. Asks first.",
    ["Field status"] = "Whether the duel field is open.",
    ["Duel"] = "Takes you to the duel field against that bot.",
    ["On"] = "Bots use this place.",
    ["Off"] = "Bots stop going there. Asks first.",
    ["Stop combat"] = "Ends the fight for the selected character.",
    ["Back to hub (you)"] = "Takes you to your faction's hub.",
    ["Kill selected"] = "Kills what you have selected. Asks first.",
    ["GM mode on"] = "You are a game master to the world.",
    ["GM mode off"] = "You are a normal player again.",
    ["Visible"] = "Players can see you.",
    ["Invisible"] = "Players cannot see you.",
    ["No cooldowns"] = "Spells have no waiting time.",
    ["Cooldowns"] = "Spells wait as usual.",
    ["Cheat status"] = "Which cheats are on.",
    ["Undo"] = "Takes back your last builder change. Asks first.",
    ["Log"] = "Your builder changes.",
    ["Help"] = "What the builder can do.",
    ["Save note"] = "Writes the note into the builder log.",
    ["Place by id"] = "Places the one with that number where you stand.",
    ["Copy"] = "Places another of the selected one.",
    ["Move to me"] = "Moves it to where you stand.",
    ["Face me"] = "Turns it towards you.",
    ["Info"] = "What it is.",
    ["Turn left"] = "Turns it left.",
    ["Turn right"] = "Turns it right.",
    ["Set size"] = "Sets its size to the number in Value.",
    ["Set wander"] = "How many yards it walks around: the number in Value.",
    ["Pick nearest"] = "Picks the closest object.",
    ["Forward"] = "Nudges it forward.",
    ["Back"] = "Nudges it back.",
    ["Up"] = "Raises it.",
    ["Down"] = "Lowers it.",
    ["Start (1 minute)"] = "Starts a City Battle in one minute. Asks first.",
    ["End now"] = "Ends the City Battle now. Asks first.",
    ["Move flag here"] = "Moves the City Battle flag to where you stand. Asks first.",
    ["Horde hub raid"] = "Horde bots attack the Alliance hub. Asks first.",
    ["Alliance hub raid"] = "Alliance bots attack the Horde hub. Asks first.",
    ["Stop hub raid"] = "Calls the hub raiders back.",
    ["Raid status"] = "Whether a hub raid is running.",
    ["Boss raid"] = "A bot group goes to fight a boss. Asks first.",
    ["Dragon's Den"] = "A bot group goes into the Dragon's Den. Asks first.",
    ["Stop boss raids"] = "Calls the bot boss groups back.",
    ["Raid groups"] = "Shows the bot boss groups.",
    ["Start"] = "Starts the chosen event. Asks first.",
    ["Stop"] = "Stops the chosen event. Asks first.",
    ["Which are running"] = "Lists the events that are on now.",
    ["Set personality"] = "Gives the selected bot the personality chosen on the left.",
    ["Bots go there"] = "Switches the chosen place on for bots.",
    ["Stop going there"] = "Switches the chosen place off. Asks first.",
    ["Report a bug"] = "Saves what happened around you in the last minute.",
}

local count = 0
local function name(kind)
    count = count + 1
    return "AMDTools" .. kind .. count
end

-- one screen pixel in the window's units, so that thin borders don't vanish at other UI scales
local function pixel()
    if ns.pixel then return ns.pixel end
    local height = tonumber(string.match(GetCVar("gxResolution") or "", "%d+x(%d+)"))
    local scale = UIParent:GetEffectiveScale()
    ns.pixel = height and scale and scale > 0 and math.max(1, 768 / height / scale) or 1
    return ns.pixel
end

-- a flat box: fill and a thin border
function ns.Skin(frame, fill, edge)
    local px = pixel()
    frame:SetBackdrop({ bgFile = FLAT, edgeFile = FLAT, tile = false, edgeSize = px, insets = { left = px, right = px, top = px, bottom = px } })
    frame:SetBackdropColor(unpack(fill))
    frame:SetBackdropBorderColor(unpack(edge))
end

local function showTip(widget, text)
    GameTooltip:SetOwner(widget, "ANCHOR_RIGHT")
    GameTooltip:SetText(text, 1, 1, 1, 1, true)
    GameTooltip:Show()
end

local function tip(widget, text)
    if not text then return end
    widget:SetScript("OnEnter", function(self) showTip(self, text) end)
    widget:SetScript("OnLeave", function() GameTooltip:Hide() end)
end

-- one line, cut off at the given width instead of running over what is beside it
local function oneLine(fontString, width)
    fontString:SetWidth(width)
    fontString:SetHeight(14)
end

local function label(frame, font, justify)
    local s = frame:CreateFontString(nil, "OVERLAY", font)
    s:SetJustifyH(justify or "CENTER")
    return s
end

function ns.Button(parent, text, x, y, width, onClick, tooltip)
    tooltip = tooltip or ns.tips[text]
    local b = CreateFrame("Button", name("Button"), parent)
    b:SetWidth(width)
    b:SetHeight(22)
    b:SetPoint("TOPLEFT", x, y)
    ns.Skin(b, ns.color.button, ns.color.buttonEdge)
    local s = label(b, "GameFontHighlightSmall")
    s:SetPoint("CENTER", 0, 0)
    oneLine(s, width - 6)
    b:SetFontString(s)
    b:SetText(text)
    b:SetScript("OnClick", onClick)
    b.fill, b.over, b.edge = ns.color.button, ns.color.hover, ns.color.buttonEdge
    local function paint(self, fill, edge)
        self:SetBackdropColor(unpack(fill))
        self:SetBackdropBorderColor(unpack(edge))
    end
    b:SetScript("OnEnter", function(self)
        paint(self, self.over, ns.color.hoverEdge)
        if tooltip then showTip(self, tooltip) end
    end)
    b:SetScript("OnLeave", function(self)
        paint(self, self.fill, self.edge)
        GameTooltip:Hide()
    end)
    b:SetScript("OnMouseDown", function(self) paint(self, ns.color.down, ns.color.hoverEdge) end)
    b:SetScript("OnMouseUp", function(self) paint(self, self.over, ns.color.hoverEdge) end)
    return b
end

-- "primary": the one main action of a page. "danger": ban, reset, delete.
function ns.Style(b, style)
    if style == "primary" then
        b.fill, b.over, b.edge = ns.color.primary, ns.color.primaryHover, ns.color.primary
        b:GetFontString():SetTextColor(0.08, 0.06, 0.01)
        b:GetFontString():SetShadowOffset(0, 0)
    else
        b.fill, b.over, b.edge = ns.color.danger, ns.color.dangerHover, ns.color.danger
    end
    b.style = style
    b:SetBackdropColor(unpack(b.fill))
    b:SetBackdropBorderColor(unpack(b.edge))
    return b
end

function ns.Label(parent, text, x, y, font, width)
    local s = parent:CreateFontString(nil, "ARTWORK", font or "GameFontNormalSmall")
    s:SetPoint("TOPLEFT", x, y)
    s:SetJustifyH("LEFT")
    if width then s:SetWidth(width) end
    if not font then s:SetTextColor(unpack(ns.color.muted)) end
    s:SetText(text)
    return s
end

function ns.Edit(parent, x, y, width, text, tooltip)
    local e = CreateFrame("EditBox", name("Edit"), parent)
    e:SetWidth(width)
    e:SetHeight(22)
    e:SetPoint("TOPLEFT", x, y)
    ns.Skin(e, ns.color.box, ns.color.boxEdge)
    e:SetFontObject("GameFontHighlightSmall")
    e:SetTextInsets(6, 6, 0, 0)
    e:SetAutoFocus(false)
    e:SetText(text or "")
    e:SetScript("OnEscapePressed", e.ClearFocus)
    e:SetScript("OnEnterPressed", e.ClearFocus)
    e:SetScript("OnEditFocusGained", function(self) self:SetBackdropBorderColor(unpack(ns.color.hoverEdge)) end)
    e:SetScript("OnEditFocusLost", function(self) self:SetBackdropBorderColor(unpack(ns.color.boxEdge)) end)
    tip(e, tooltip)
    return e
end

function ns.Check(parent, text, x, y, tooltip)
    local c = CreateFrame("CheckButton", name("Check"), parent)
    c:SetWidth(18)
    c:SetHeight(18)
    c:SetPoint("TOPLEFT", x, y - 2)
    ns.Skin(c, ns.color.box, ns.color.buttonEdge)
    c:SetCheckedTexture("Interface\\Buttons\\UI-CheckBox-Check")
    c.label = label(c, "GameFontHighlightSmall", "LEFT")
    c.label:SetPoint("TOPLEFT", 24, -3)
    c.label:SetText(text)
    tip(c, tooltip)
    return c
end

-- ---- dropdowns: one menu for all of them, closed by a click anywhere else
local menu
local MENU_ROWS = 16

local function closeMenu()
    if menu then menu:Hide(); menu.shade:Hide() end
end

local function openMenu(owner)
    if not menu then
        local shade = CreateFrame("Button", nil, UIParent)
        shade:SetAllPoints(UIParent)
        shade:SetFrameStrata("FULLSCREEN")
        shade:SetScript("OnClick", closeMenu)
        menu = CreateFrame("Frame", "AMDToolsMenu", UIParent)
        menu:SetFrameStrata("FULLSCREEN_DIALOG")
        menu:SetClampedToScreen(true)
        menu:EnableMouse(true)
        menu.shade = shade
        ns.Skin(menu, ns.color.box, ns.color.buttonEdge)
    end
    local options = owner.options()
    local rows = math.min(#options, MENU_ROWS)
    local width = math.max(owner.width, 120)
    menu:SetScale(ns.frame:GetScale())
    menu:SetWidth(width)
    menu:SetHeight(rows * 18 + 8)
    menu:ClearAllPoints()
    menu:SetPoint("TOPLEFT", owner, "BOTTOMLEFT", 0, -2)
    if menu.list then menu.list:Hide() end
    owner.list = owner.list or ns.List(menu, 4, -4, width - 8, MENU_ROWS, function()
        local out = {}
        for i, o in ipairs(owner.options()) do
            out[i] = { (o[1] == owner.get() and "|cffffcc33" .. o[2] .. "|r" or o[2]), o[1], o[3] and { o[2], o[3] }, nil,
                o.item and { id = o.item, name = o[2] } }
        end
        return out
    end, function(value) owner:Pick(value) end)
    menu.list = owner.list
    menu.owner = owner
    owner.list:Show()
    owner.list:Refresh()
    menu.shade:Show()
    menu:Show()
end

-- options: list of { value, text }, or a function returning one. get() and set(value) hold the choice.
function ns.Dropdown(parent, x, y, width, options, get, set)
    local d = CreateFrame("Button", name("Drop"), parent)
    d:SetPoint("TOPLEFT", x, y)
    d:SetWidth(width)
    d:SetHeight(22)
    d.width, d.get = width, get
    d.options = function() return type(options) == "function" and options() or options end
    ns.Skin(d, ns.color.box, ns.color.boxEdge)
    local s = label(d, "GameFontHighlightSmall", "LEFT")
    s:SetPoint("LEFT", 8, 0)
    oneLine(s, width - 30)
    d:SetFontString(s)
    for row = 0, 4 do
        local piece = d:CreateTexture(nil, "OVERLAY")
        piece:SetTexture(1, 0.82, 0, 1)
        piece:SetWidth(9 - row * 2)
        piece:SetHeight(1)
        piece:SetPoint("TOP", d, "TOPRIGHT", -11, -9 - row)
    end
    function d:Refresh()
        local current, text = get(), ""
        for _, o in ipairs(self.options()) do
            if o[1] == current then text = o[2] end
        end
        if text == "" and #self.options() == 0 then text = "Nothing saved yet" end
        self:SetText(text)
    end
    function d:Pick(value)
        closeMenu()
        set(value)
        self:Refresh()
    end
    d:SetScript("OnClick", function(self)
        if menu and menu:IsShown() and menu.owner == self then closeMenu() else openMenu(self) end
    end)
    d:SetScript("OnEnter", function(self) self:SetBackdropBorderColor(unpack(ns.color.hoverEdge)) end)
    d:SetScript("OnLeave", function(self) self:SetBackdropBorderColor(unpack(ns.color.boxEdge)) end)
    d:SetScript("OnHide", closeMenu)
    d:Refresh()
    return d
end

-- ---- the game's own item tooltip, with gems and enchant in it
-- item = { id =, name =, enchant = number, gems = { numbers }, extra = { lines the link can't carry } }
local scan
function ns.QueryItem(id)   -- the client learns an item only when it is asked to show it once
    if not scan then
        scan = CreateFrame("GameTooltip", "AMDToolsScan", nil, "GameTooltipTemplate")
        scan:SetOwner(UIParent, "ANCHOR_NONE")
    end
    scan:SetHyperlink("item:" .. id)
end

local function itemString(item)
    local g = item.gems or {}
    return string.format("item:%d:%d:%d:%d:%d:%d:0:0:%d", item.id, item.enchant or 0, g[1] or 0, g[2] or 0, g[3] or 0, g[4] or 0,
        UnitLevel("player"))
end

local function fill(item)
    local known = GetItemInfo(item.id)
    if known then
        GameTooltip:SetHyperlink(itemString(item))
    else
        ns.QueryItem(item.id)
        GameTooltip:SetText(item.name, 1, 1, 1)
        GameTooltip:AddLine("Loading...", 0.6, 0.6, 0.6)
    end
    for _, line in ipairs(item.extra or {}) do GameTooltip:AddLine(line, 1, 1, 1, true) end
    if known then GameTooltip:AddLine("Shift-click: link in chat. Ctrl-click: try it on.", 0.6, 0.6, 0.6) end
    GameTooltip:Show()
    return known
end

local waiting = CreateFrame("Frame")   -- shows the item as soon as the server has told the client about it
waiting:Hide()
local asked, since, tries
waiting:SetScript("OnUpdate", function(self, elapsed)
    since = since + elapsed
    if since < 0.3 then return end
    since, tries = 0, tries + 1
    if not GameTooltip:IsOwned(asked.owner) or tries > 20 then self:Hide() return end
    if GetItemInfo(asked.item.id) then
        GameTooltip:SetOwner(asked.owner, "ANCHOR_RIGHT")
        fill(asked.item)
        self:Hide()
    end
end)

function ns.ItemTooltip(owner, item)
    GameTooltip:SetOwner(owner, "ANCHOR_RIGHT")
    if not fill(item) then
        asked, since, tries = { owner = owner, item = item }, 0, 0
        waiting:Show()
    end
end

-- Shift-click and Ctrl-click, as on any item in the game. Says whether the click was one of those.
function ns.ItemClick(item)
    local shift, control = IsShiftKeyDown(), IsControlKeyDown()
    if not (shift or control) then return false end
    local name, _, quality = GetItemInfo(item.id)
    if not name then
        ns.QueryItem(item.id)
        ns.Print("The game is still loading that item. Try again in a moment.")
        return true
    end
    local _, _, _, colour = GetItemQualityColor(quality)
    local link = colour .. "|H" .. itemString(item) .. "|h[" .. name .. "]|h|r"
    if control then DressUpItemLink(link)
    elseif not ChatEdit_InsertLink(link) then ChatFrame_OpenChat(link) end
    return true
end

-- ---- lists
-- A scrollable (mouse wheel) list of clickable rows. items() returns { { text, value, tip }, ... }; tip is a list of lines
-- shown on mouseover. A row too long for the box shows its whole text there.
function ns.List(parent, x, y, width, rows, items, onClick, onRightClick)
    local box = CreateFrame("Frame", nil, parent)
    box:SetPoint("TOPLEFT", x, y)
    box:SetWidth(width)
    box:SetHeight(rows * 18)
    box:EnableMouseWheel(true)
    local offset, buttons = 0, {}
    local thumb = box:CreateTexture(nil, "OVERLAY")   -- where in the list you are; only when there is more than fits
    thumb:SetTexture(1, 0.82, 0, 0.6)
    thumb:SetWidth(3)
    function box:Refresh()
        local all = items()
        offset = math.max(0, math.min(offset, #all - rows))
        for i, b in ipairs(buttons) do
            local item = all[i + offset]
            if item then
                b.full, b.tip = item[1], item[3]
                b.value = item[2]
                b.item = item[5]
                b:SetText(item[1])
                b:Columns(item[4])
                b:Show()
            else
                b:Hide()
            end
        end
        if #all > rows then
            local height = math.max(12, rows * 18 * rows / #all)
            thumb:SetHeight(height)
            thumb:ClearAllPoints()
            thumb:SetPoint("TOPRIGHT", box, "TOPRIGHT", 0, -(rows * 18 - height) * offset / (#all - rows))
            thumb:Show()
        else
            thumb:Hide()
        end
    end
    function box:Top() offset = 0; self:Refresh() end
    for i = 1, rows do
        local b = CreateFrame("Button", nil, box)
        b:SetPoint("TOPLEFT", 0, -(i - 1) * 18)
        b:SetWidth(width - 6)
        b:SetHeight(18)
        b:SetHighlightTexture(FLAT)
        b:GetHighlightTexture():SetVertexColor(1, 0.82, 0, 0.14)
        local s = label(b, "GameFontHighlightSmall", "LEFT")
        s:SetPoint("LEFT", 4, 0)
        oneLine(s, width - 12)
        b:SetFontString(s)
        -- a row may also have { icon =, left =, right =, wide = (room for the right column) }: a picture, a small grey column before the text and one after it
        local icon, left, right
        function b:Columns(c)
            if not c and not icon then return end
            if not icon then
                icon = self:CreateTexture(nil, "ARTWORK")
                icon:SetWidth(15)
                icon:SetHeight(15)
                icon:SetPoint("LEFT", 4, 0)
                left = label(self, "GameFontDisableSmall", "LEFT")
                left:SetPoint("LEFT", 24, 0)
                oneLine(left, 62)
                right = label(self, "GameFontDisableSmall", "RIGHT")
                right:SetPoint("RIGHT", -4, 0)
                oneLine(right, 84)
            end
            s:ClearAllPoints()
            s:SetPoint("LEFT", c and 90 or 4, 0)
            local room = c and c.wide or 84
            right:SetWidth(room)
            s:SetWidth(c and width - 102 - room or width - 12)
            if c then
                icon:SetTexture(c.icon)
                left:SetText(c.left)
                right:SetText(c.right or "")
                icon:Show() left:Show() right:Show()
            else
                icon:Hide() left:Hide() right:Hide()
            end
        end
        b:RegisterForClicks("LeftButtonUp", "RightButtonUp")
        b:SetScript("OnClick", function(self, which)
            if which ~= "RightButton" and self.item and ns.ItemClick(self.item) then return end
            if which == "RightButton" then
                if onRightClick then onRightClick(self.value) end
            elseif onClick then
                onClick(self.value)
            end
        end)
        b:SetScript("OnEnter", function(self)
            if self.item then ns.ItemTooltip(self, self.item) return end
            local text = self.full and self.full:gsub("|c%x%x%x%x%x%x%x%x", ""):gsub("|r", "")
            if not self.tip and not (text and #text * 6 > s:GetWidth()) then return end
            GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
            if self.tip then
                GameTooltip:SetText(self.tip[1], 1, 0.82, 0)
                for i = 2, #self.tip do GameTooltip:AddLine(self.tip[i], 1, 1, 1, true) end
            else
                GameTooltip:SetText(text, 1, 1, 1, 1, true)
            end
            GameTooltip:Show()
        end)
        b:SetScript("OnLeave", function() GameTooltip:Hide() end)
        buttons[i] = b
    end
    box:SetScript("OnMouseWheel", function(self, delta)
        offset = offset - delta * 3
        self:Refresh()
    end)
    box:Refresh()
    return box
end

-- a line too long for the box, broken between words (colours are dropped from a line that has to be broken)
local function wrap(text, most, out)
    local plain = text:gsub("|c%x%x%x%x%x%x%x%x", ""):gsub("|r", "")
    if #plain <= most then out[#out + 1] = text return end
    local line
    for word in plain:gmatch("%S+") do
        if line and #line + 1 + #word > most then
            out[#out + 1], line = line, word
        else
            line = line and (line .. " " .. word) or word
        end
    end
    out[#out + 1] = line
end

-- A box of text lines (mouse wheel scrolls). Returns a function that replaces the lines. `empty` is shown in grey
-- while there is nothing. A line with a tooltip stays one line; others are broken to fit.
function ns.Lines(parent, x, y, width, rows, empty)
    local lines = {}
    local box = ns.List(parent, x, y, width, rows, function() return lines end)
    local none = label(box, "GameFontDisableSmall", "LEFT")
    none:SetPoint("TOPLEFT", 4, -3)
    none:SetText(empty or "Answers show here.")
    return function(list, tips)
        wipe(lines)
        for i, text in ipairs(list) do
            if tips and tips[i] then
                lines[#lines + 1] = { text, i, tips[i] }
            else
                local parts = {}
                wrap(text, math.floor((width - 12) / 6), parts)
                for _, part in ipairs(parts) do lines[#lines + 1] = { part, i } end
            end
        end
        if #lines == 0 then none:Show() else none:Hide() end
        box:Top()
    end
end

-- grey words in an empty box that say what it is for
function ns.Hint(edit, text)
    local hint = label(edit, "GameFontDisableSmall", "LEFT")
    hint:SetPoint("LEFT", 6, 0)
    oneLine(hint, edit.hintWidth or edit:GetWidth() - 10)
    hint:SetText(text)
    local function update(self)
        if self:GetText() == "" and not self.typing then hint:Show() else hint:Hide() end
    end
    local function also(event, f)
        local old = edit:GetScript(event)
        edit:SetScript(event, function(...) if old then old(...) end f(...) end)
    end
    also("OnTextChanged", update)
    also("OnEditFocusGained", function(self) self.typing = true; update(self) end)
    also("OnEditFocusLost", function(self) self.typing = false; update(self) end)
    update(edit)
end

-- A block that groups what belongs together, set off by a slightly lighter background, no line around it. What is put
-- into it is placed from its top left corner; the first row goes at y = -28.
function ns.Panel(parent, title, x, y, width, height)
    local p = CreateFrame("Frame", nil, parent)
    p:SetPoint("TOPLEFT", x, y)
    p:SetWidth(width)
    p:SetHeight(height)
    ns.Skin(p, ns.color.panel, ns.color.panel)
    if title then
        p.title = ns.Label(p, title, 10, -10, "GameFontNormalSmall")
        p.title:SetTextColor(unpack(ns.color.heading))
    end
    return p
end

-- marks a block that holds what cannot easily be taken back: a thin red line down its left side
function ns.Danger(panel)
    local line = panel:CreateTexture(nil, "ARTWORK")
    line:SetTexture(0.62, 0.17, 0.14, 1)
    line:SetPoint("TOPLEFT", 0, 0)
    line:SetWidth(2)
    line:SetHeight(panel:GetHeight())
    return panel
end

-- A switch: what it is on the left, on or off on the right. get() says which, set(on) changes it.
function ns.Switch(parent, text, x, y, width, get, set, tooltip)
    local b = ns.Button(parent, text, x, y, width, function(self) set(not get()); self:Refresh() end, tooltip)
    b:GetFontString():ClearAllPoints()
    b:GetFontString():SetPoint("LEFT", 8, 0)
    b:GetFontString():SetJustifyH("LEFT")
    b:GetFontString():SetWidth(width - 70)
    local track = b:CreateTexture(nil, "ARTWORK")
    track:SetWidth(28)
    track:SetHeight(12)
    track:SetPoint("RIGHT", -7, 0)
    local knob = b:CreateTexture(nil, "OVERLAY")
    knob:SetWidth(10)
    knob:SetHeight(10)
    local unknown = label(b, "GameFontDisableSmall", "RIGHT")
    unknown:SetPoint("RIGHT", -7, 0)
    unknown:SetText("not known")
    function b:Refresh()
        local on = get()
        if on == nil then track:Hide() knob:Hide() unknown:Show() else track:Show() knob:Show() unknown:Hide() end
        if on then track:SetTexture(0.25, 0.62, 0.30, 1) else track:SetTexture(0.30, 0.30, 0.33, 1) end
        knob:SetTexture(0.95, 0.95, 0.95, 1)
        knob:ClearAllPoints()
        knob:SetPoint("LEFT", track, "LEFT", on and 17 or 1, 0)
        self.on = on
    end
    b:Refresh()
    return b
end

-- A row of the side bar: plain words, lit while its page is open.
function ns.Nav(parent, text, x, y, width, onClick)
    local b = CreateFrame("Button", name("Nav"), parent)
    b:SetPoint("TOPLEFT", x, y)
    b:SetWidth(width)
    b:SetHeight(21)
    b:SetHighlightTexture(FLAT)
    b:GetHighlightTexture():SetVertexColor(1, 0.82, 0, 0.14)
    local lit = b:CreateTexture(nil, "BACKGROUND")
    lit:SetTexture(unpack(ns.color.selected))
    lit:SetAllPoints(b)
    lit:Hide()
    local s = label(b, "GameFontHighlightSmall", "LEFT")
    s:SetPoint("LEFT", 8, 0)
    oneLine(s, width - 12)
    b:SetFontString(s)
    b:SetText(text)
    b:SetScript("OnClick", onClick)
    function b:Select(on)
        if on then lit:Show() else lit:Hide() end
    end
    return b
end

-- A tab over a page: words on a flat strip, the open one lit with a gold line under it.
function ns.Tab(parent, text, x, y, width, onClick)
    local b = ns.Nav(parent, text, x, y, width, onClick)
    b:SetHeight(24)
    local line = b:CreateTexture(nil, "ARTWORK")
    line:SetTexture(unpack(ns.color.gold))
    line:SetPoint("BOTTOMLEFT", 0, 0)
    line:SetWidth(width)
    line:SetHeight(2)
    line:Hide()
    local select = b.Select
    function b:Select(on)
        select(self, on)
        if on then line:Show() else line:Hide() end
    end
    local s = b:GetFontString()
    s:ClearAllPoints()
    s:SetPoint("CENTER", 0, 0)
    s:SetJustifyH("CENTER")
    return b
end

-- A button that opens a menu of further actions, so a page shows only what is used most.
-- actions: { { "Words", function, "what it does" }, ... }
function ns.More(parent, text, x, y, width, actions, tooltip)
    local options = {}
    for i, a in ipairs(actions) do options[i] = { i, a[1], a[3] or ns.tips[a[1]] } end
    local d = ns.Dropdown(parent, x, y, width, options, function() return nil end, function(i) actions[i][2]() end)
    d.more = text
    function d:Refresh() self:SetText(text) end
    d:Refresh()
    ns.Skin(d, ns.color.button, ns.color.buttonEdge)   -- it is a button, not a box holding a choice
    if not tooltip then
        local names = {}
        for i, a in ipairs(actions) do names[i] = a[1] end
        tooltip = "Also here: " .. table.concat(names, ", ") .. "."
    end
    d:SetScript("OnEnter", function(self)
        self:SetBackdropColor(unpack(ns.color.hover))
        self:SetBackdropBorderColor(unpack(ns.color.hoverEdge))
        showTip(self, tooltip)
    end)
    d:SetScript("OnLeave", function(self)
        self:SetBackdropColor(unpack(ns.color.button))
        self:SetBackdropBorderColor(unpack(ns.color.buttonEdge))
        GameTooltip:Hide()
    end)
    return d
end
