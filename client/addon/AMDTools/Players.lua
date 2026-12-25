-- Pages about people: profile (with the GM rank), tickets, kick/mute/ban, VIP and points.
local _, ns = ...
local D = ns.Data

local CLASS = { "Warrior", "Paladin", "Hunter", "Rogue", "Priest", "Death Knight", "Shaman", "Mage", "Warlock", [11] = "Druid" }
local RACE = { "Human", "Orc", "Dwarf", "Night Elf", "Undead", "Tauren", "Gnome", "Troll", [10] = "Blood Elf", [11] = "Draenei" }
local SLOT = { [0] = "Head", "Neck", "Shoulders", "Shirt", "Chest", "Waist", "Legs", "Feet", "Wrists", "Hands", "Ring", "Ring",
    "Trinket", "Trinket", "Back", "Main hand", "Off hand", "Ranged", "Tabard" }
local RANK = { [0] = "Player: no GM rights.",
    [1] = "Moderator: announce, kick, mute, ban, tickets, look up players.",
    [2] = "Game master: also items, VIP, teleport, summon, revive, events, hub building; nearly all of this panel.",
    [3] = "Administrator: everything, also restart, reloads, resets, message of the day, accounts and ranks.",
    [4] = "Server console." }

-- ---- who the player pages are about
local person, nameBoxes = "", {}

function ns.Person(name)
    person = name or ""
    for _, box in ipairs(nameBoxes) do box:SetText(person) end
end

-- A name field shared by the player pages, with a button that takes the selected player.
local function nameBox(page)
    ns.Label(page, "Character", 4, -5)
    local box = ns.Edit(page, 74, 0, 170, person, "Exact character name.")
    nameBoxes[#nameBoxes + 1] = box
    box:SetScript("OnTextChanged", function(self) person = self:GetText() end)
    ns.Button(page, "Selected", 252, 0, 90, function()
        local name = ns.NeedTarget(true)
        if name then ns.Person(name) end
    end, "Takes the name of the player or bot you have selected.")
    -- opening the page with a player selected fills the name in
    box:SetScript("OnShow", function(self)
        if self:GetText() == "" and person == "" and UnitExists("target") and UnitIsPlayer("target") and not UnitIsUnit("target", "player") then
            ns.Person((UnitName("target")))
        end
    end)
    -- returns the name, or nil after saying why not
    return function()
        local name = strtrim(box:GetText())
        if name == "" or name:find('[%s"|%d]') then
            ns.Print("Type a character name first, or press Selected.")
            return nil
        end
        return name
    end
end

local function itemName(id)
    if not ns.itemNames then
        ns.itemNames = {}
        for _, category in ipairs(D.items) do
            for _, item in ipairs(category[2]) do ns.itemNames[item[1]] = item[2] end
        end
    end
    return ns.itemNames[id] or GetItemInfo(id) or ("item " .. id)
end

-- ---- my own rank and account, asked once: ".account" says the rank, ".pinfo" the account
function ns.LearnMyRank()
    if ns.myRank or ns.Busy() then return end
    ns.Ask(".account", function(lines)
        for _, line in ipairs(lines) do
            local rank = line:match("[Aa]ccount level is:%s*(%d+)")
            if rank then ns.myRank = tonumber(rank) end
        end
        if ns.myRank and ns.myRank >= 1 then
            ns.Ask(".pinfo " .. UnitName("player"), function(info)
                for _, line in ipairs(info) do
                    ns.myAccount = ns.myAccount or line:match("Account:%s*([%w_]+)")
                end
                -- both only report, and say how three of the switches stand
                ns.Quiet(".gm visible", { "^You are: " })
                ns.Quiet(".cheat status", { "^Cheat Command Status", "^Godmode", "^Casttime", "^Cooldown", "^Power:", "^Waterwalk", "^Taxinodes" })
                if ns.myRank >= 2 then ns.Probe() end
            end, nil, true)
        end
    end, nil, true)
end

local TOKENS = { "WARRIOR", "PALADIN", "HUNTER", "ROGUE", "PRIEST", "DEATHKNIGHT", "SHAMAN", "MAGE", "WARLOCK", nil, "DRUID" }

-- ---- reading what the server says about a character
local function money(copper) local gold = tostring(math.floor(copper / 10000))
    gold = gold:reverse():gsub("(%d%d%d)", "%1,"):reverse():gsub("^,", "")
    return gold .. " g " .. (math.floor(copper / 100) % 100) .. " s" end
local function duration(seconds) return string.format("%d d %d h", math.floor(seconds / 86400), math.floor(seconds / 3600) % 24) end

local function split(text)
    local out = {}
    for field in (text .. ";"):gmatch("([^;]*);") do out[#out + 1] = field end
    return out
end

-- Turns the "gmprofile:" lines of the server into what is shown. Returns nil if there are none (server without the command).
function ns.ReadProfile(lines)
    local p = { gear = {}, currency = {}, arena = {}, alts = {}, sockets = {} }
    local seen
    for _, line in ipairs(lines) do
        local key, rest = line:match("^gmprofile: (%S+) ?(.*)$")
        if key then
            local f = split(rest)
            if key == "begin" then p.name, seen = rest, true
            elseif key == "gear" then p.gear[#p.gear + 1] = f
            elseif key == "sockets" then p.sockets[tonumber(f[1]) or -1] = f
            elseif key == "currency" then p.currency[#p.currency + 1] = f
            elseif key == "arena" then p.arena[#p.arena + 1] = f
            elseif key == "alt" then p.alts[#p.alts + 1] = f
            else p[key] = f end
        end
    end
    if not (seen and p.char and p.account) then return nil end
    p.accountName, p.rank = p.account[1], tonumber(p.account[2])
    local out = {}
    local function add(text) out[#out + 1] = text end
    add(string.format("%s: level %s %s %s, %s", p.name, p.char[1], RACE[tonumber(p.char[2])] or "?",
        CLASS[tonumber(p.char[3])] or "?", p.char[4] == "1" and "|cff40ff40online|r" or "offline"))
    add(string.format("VIP %s (this character bought VIP %s)", p.account[3], p.account[4]))
    add("Account " .. p.accountName .. ", GM rank " .. p.rank)
    if p.where and p.where[1] ~= "" then add("Where: " .. p.where[1]) end
    if p.guild then add("Guild: " .. p.guild[1]) end
    if p.money then add("Gold: " .. money(tonumber(p.money[1]) or 0)) end
    if p.played then
        add("Played: " .. duration(tonumber(p.played[1]) or 0))
        local last = tonumber(p.played[2]) or 0
        if last > 0 and date then add("Last logout: " .. date("%Y-%m-%d %H:%M", last)) end
    end
    if p.points then add(string.format("WP %s, honor %s, arena points %s, kills %s", p.points[1], p.points[2], p.points[3], p.points[4])) end
    for _, c in ipairs(p.currency) do add("  " .. itemName(tonumber(c[1])) .. ": " .. c[2]) end
    for _, a in ipairs(p.arena) do add(string.format("Arena %sv%s %s: %s (own %s)", a[1], a[1], a[2], a[3], a[4])) end
    if p.talents then add(string.format("Talents: %s / %s / %s", p.talents[1], p.talents[2] or 0, p.talents[3] or 0)) end
    if p.glyphs and p.glyphs[1] ~= "" then add("Glyphs: " .. table.concat(p.glyphs, ", "):gsub("Glyph of ", "")) end
    local race, class = RACE[tonumber(p.char[2])] or "?", CLASS[tonumber(p.char[3])] or "?"
    p.token = TOKENS[tonumber(p.char[3])]
    p.about = "Level " .. p.char[1] .. " " .. race .. " " .. class
    p.vip, p.online = p.account[3], p.char[4] == "1"
    local played, last = p.played and tonumber(p.played[1]), p.played and tonumber(p.played[2]) or 0
    local points = p.points or {}
    p.facts = { p.accountName, tostring(p.rank), p.money and money(tonumber(p.money[1]) or 0) or "-", played and duration(played) or "-",
        (p.online and "now") or (last > 0 and date and date("%Y-%m-%d %H:%M", last)) or "-", p.guild and p.guild[1] or "none",
        (p.where and p.where[1] ~= "" and p.where[1]) or "-", points[1] or "-",
        points[2] and (points[2] .. " / " .. (points[3] or "-")) or "-" }
    -- the server may also send the place on the server's kill board (0: nothing to rank yet)
    local place = p.killrank and tonumber(p.killrank[1])
    p.facts[10] = points[4] and (points[4] .. ((place and place > 0) and (" / #" .. place) or "")) or "-"
    p.gearRows = {}
    -- gear has its own box: a short line per piece, enchant and gems by name on mouseover
    p.gearLines, p.gearTips = {}, {}
    for _, g in ipairs(p.gear) do
        local item = itemName(tonumber(g[2]))
        local tip, short = { item }, {}
        local gems = 0
        local shown = { id = tonumber(g[2]), name = item, gems = {}, extra = {} }   -- for the game's own tooltip
        for gem in (g[4] or ""):gmatch("%d+") do
            gems = gems + 1
            tip[#tip + 1] = "Gem: " .. itemName(tonumber(gem))
            local number = D.gemEnchant[tonumber(gem)]
            if number then shown.gems[#shown.gems + 1] = number
            else shown.extra[#shown.extra + 1] = "Gem: " .. itemName(tonumber(gem)) end
        end
        if gems > 0 then short[#short + 1] = gems .. (gems == 1 and " gem" or " gems") end
        if g[3] and g[3] ~= "" then
            table.insert(tip, 2, "Enchant: " .. g[3])
            short[#short + 1] = "ench"
            shown.enchant = D.enchantByName[strtrim(g[3])]
            if not shown.enchant then table.insert(shown.extra, 1, "Enchant: " .. g[3]) end
        end
        local numbers = p.sockets[tonumber(g[1])]
        if numbers then   -- the server may send what the link needs, every socket in its place
            shown.enchant = tonumber(numbers[2])
            shown.gems = { tonumber(numbers[3]), tonumber(numbers[4]), tonumber(numbers[5]) }
            shown.extra = {}
        end
        local i = #p.gearLines + 1
        p.gearTips[i] = tip
        p.gearRows[i] = { id = tonumber(g[2]), name = item, slot = SLOT[tonumber(g[1])] or "?", tip = tip, item = shown,
            right = table.concat(short, ", ") }
        -- the short summary comes before the name, so that a long name never cuts it off
        p.gearLines[i] = (SLOT[tonumber(g[1])] or "?")
            .. (#short > 0 and (" |cff888888(" .. table.concat(short, ", ") .. ")|r") or "") .. ": " .. item
    end
    if #p.alts > 0 then
        add("|cffffd100Other characters of the account|r")
        for _, a in ipairs(p.alts) do add("  " .. a[1] .. ": level " .. a[2] .. " " .. (CLASS[tonumber(a[3])] or "?")) end
    end
    return out, p
end

-- ---- profile
local CLASSICON = {
    WARRIOR = "INV_Sword_27", PALADIN = "Ability_ThunderBolt", HUNTER = "INV_Weapon_Bow_07", ROGUE = "INV_ThrowingKnife_04",
    PRIEST = "INV_Staff_30", DEATHKNIGHT = "Spell_Deathknight_ClassIcon", SHAMAN = "Spell_Nature_BloodLust", MAGE = "INV_Staff_13",
    WARLOCK = "Spell_Nature_Drowsy", DRUID = "Ability_Druid_Maul",
}

-- the client learns an item's quality only when it is asked to show it once
local function quality(id)
    local _, _, q = GetItemInfo(id)
    if q then return q end
    ns.QueryItem(id)
    return nil
end

-- Who of an account is on right now, from what ".lookup player account" says: the name, false if nobody, nil if it did not answer.
function ns.OnlineCharacter(lines)
    local answered
    for _, line in ipairs(lines) do
        local name, rest = line:match("^%s*(%S+) %(GUID %d+%)(.*)$")
        if name then
            answered = true
            if rest:find("[ONLINE]", 1, true) then return name end
        end
    end
    if answered then return false end
end

local function isBotAccount(account) return account:upper():find("^RNDBOT") ~= nil end

local function profile(page)
    local name = nameBox(page)
    local header = ns.Panel(page, nil, 0, -30, 690, 56)
    local character = ns.Panel(page, nil, 0, -94, 446, 116)
    local gear = ns.Panel(page, nil, 0, -218, 446, 196)
    local message = ns.Panel(page, nil, 0, -422, 446, 42)
    local actionBox = ns.Panel(page, "Actions", 454, -94, 236, 164)
    -- the header: who it is, at a glance
    local icon = header:CreateTexture(nil, "ARTWORK")
    icon:SetPoint("TOPLEFT", 8, -8)
    icon:SetWidth(40)
    icon:SetHeight(40)
    icon:SetTexCoord(0.08, 0.92, 0.08, 0.92)
    local title = ns.Label(header, "", 58, -10, "GameFontNormalLarge", 300)
    title:SetHeight(18)
    local sub = ns.Label(header, "Type a name, or press Selected, then Show.", 58, -33)
    local badge = ns.Panel(header, nil, 470, -17, 66, 22)
    badge:SetBackdropColor(unpack(ns.color.primary))
    badge:SetBackdropBorderColor(unpack(ns.color.primary))
    local vipText = ns.Label(badge, "", 12, -6, "GameFontHighlightSmall", 50)
    vipText:SetTextColor(0.08, 0.06, 0.01)
    vipText:SetShadowOffset(0, 0)
    local dot = header:CreateTexture(nil, "ARTWORK")
    dot:SetWidth(9)
    dot:SetHeight(9)
    dot:SetPoint("TOPLEFT", 546, -24)
    local online = ns.Label(header, "", 560, -23, "GameFontHighlightSmall", 126)

    -- facts in two columns: what it is in grey, the value in white
    local values = {}
    local NAMES = { "Account", "GM rank", "Gold", "Played", "Last seen", "Guild", "Where", "Web points", "Honor / Arena", "Kills / Rank" }
    for i, label in ipairs(NAMES) do
        local x, y = i <= 5 and 10 or 228, -10 - (i - 1) % 5 * 20
        ns.Label(character, label, x, y)
        local at = i <= 5 and 74 or 90   -- the longer words are in the second column
        values[i] = ns.Label(character, "-", x + at, y, "GameFontHighlightSmall", i <= 5 and 136 or 118)
        values[i]:SetHeight(12)
    end
    local kills = CreateFrame("Frame", nil, character)
    kills:SetPoint("TOPLEFT", 228, -10 - 4 * 20)
    kills:SetWidth(208)
    kills:SetHeight(14)
    kills:EnableMouse(true)
    kills:SetScript("OnEnter", function(self)
        GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
        GameTooltip:SetText("Kills / Rank", 1, 0.82, 0)
        GameTooltip:AddLine("Honorable kills, and the place on the server's kill board. The board goes by killing blows first, then "
            .. "honorable kills, so more kills can stand lower. Bots are not on it.", 1, 1, 1, true)
        GameTooltip:Show()
    end)
    kills:SetScript("OnLeave", function() GameTooltip:Hide() end)

    -- gear and everything else share one box
    local gearRows = {}
    local list = ns.List(gear, 8, -36, 430, 8, function() return gearRows end)
    local none = ns.Label(gear, "No gear to show.", 12, -40)
    -- the other tabs of that box: talents, currencies, the account's other characters, VIP and arena
    local views, tabs, view = {}, {}, "gear"
    local show   -- reads the name in the box (below)
    local current   -- the profile on screen, when the server's profile command told it
    local function box()
        local f = CreateFrame("Frame", nil, gear)
        f:SetPoint("TOPLEFT", 0, -32)
        f:SetWidth(446)
        f:SetHeight(164)
        f:Hide()
        return f
    end
    local function empty(parent, text)
        local l = ns.Label(parent, text, 12, -10, "GameFontDisableSmall", 420)
        l:Hide()
        return l
    end

    -- talents: the three trees with their points on the left, the glyphs on the right
    views.talents = box()
    local trees, glyphs = {}, {}
    for i = 1, 3 do
        local y = -6 - (i - 1) * 34
        local t = views.talents:CreateTexture(nil, "ARTWORK")
        t:SetPoint("TOPLEFT", 12, y)
        t:SetWidth(28)
        t:SetHeight(28)
        t:SetTexCoord(0.08, 0.92, 0.08, 0.92)
        trees[i] = { icon = t, name = ns.Label(views.talents, "", 50, y - 8, "GameFontHighlightSmall", 110),
            points = ns.Label(views.talents, "", 166, y - 6, "GameFontNormalLarge", 36) }
    end
    ns.Label(views.talents, "Glyphs", 226, -6, "GameFontDisableSmall")
    local noGlyphs = ns.Label(views.talents, "None set.", 226, -28, "GameFontDisableSmall")
    noGlyphs:Hide()
    for i = 1, 6 do
        local b = CreateFrame("Button", nil, views.talents)
        b:SetPoint("TOPLEFT", 222, -4 - i * 20)
        b:SetWidth(214)
        b:SetHeight(19)
        b.icon = b:CreateTexture(nil, "ARTWORK")
        b.icon:SetPoint("LEFT", 4, 0)
        b.icon:SetWidth(16)
        b.icon:SetHeight(16)
        b.text = ns.Label(b, "", 26, -4, "GameFontHighlightSmall", 184)
        b.text:SetHeight(12)
        b:SetScript("OnClick", function(self) if self.item then ns.ItemClick(self.item) end end)
        b:SetScript("OnEnter", function(self) if self.item then ns.ItemTooltip(self, self.item) end end)
        b:SetScript("OnLeave", function() GameTooltip:Hide() end)
        b:Hide()
        glyphs[i] = b
    end
    local noTalents = empty(views.talents, "No talents to show.")

    local currencyRows, altRows, otherRows = {}, {}, {}
    local function listView(rowsOf, onClick, note)
        local f = box()
        f.list = ns.List(f, 8, -4, 430, 8, function() return rowsOf end, onClick)
        f.none = empty(f, note)
        return f
    end
    views.currency = listView(currencyRows, nil, "No currencies or emblems.")
    views.alts = listView(altRows, function(who)
        if who and current then ns.OpenAlt(who) end
    end, "No other characters on this account.")
    views.other = listView(otherRows, nil, "Nothing to show.")
    local raw = box()   -- a server without the profile command: its own words
    local setRaw = ns.Lines(raw, 8, -4, 430, 8)

    local function pick(which)
        view = which
        for name, v in pairs(views) do if name == which then v:Show() else v:Hide() end end
        for name, t in pairs(tabs) do t:Select(name == which) end
        if which == "gear" then list:Show(); if #gearRows == 0 then none:Show() else none:Hide() end
        else list:Hide(); none:Hide() end
        if which == "raw" then raw:Show() else raw:Hide() end
    end
    local x = 6
    for _, t in ipairs({ { "gear", "Gear", 62 }, { "talents", "Talents", 74 }, { "currency", "Currencies", 92 }, { "alts", "Alts", 72 },
        { "other", "VIP and arena", 116 } }) do
        local which = t[1]
        tabs[which] = ns.Tab(gear, t[2], x, -4, t[3], function() pick(which) end)
        x = x + t[3] + 4
    end

    local CLASSNAMES = CLASS
    local function classColor(number)
        local c = RAID_CLASS_COLORS[TOKENS[number] or ""]
        return c and string.format("|cff%02x%02x%02x", c.r * 255, c.g * 255, c.b * 255) or ""
    end
    local function classIcon(number) return "Interface\\Icons\\" .. (CLASSICON[TOKENS[number] or ""] or "INV_Misc_QuestionMark") end

    local function paintCurrencies()
        wipe(currencyRows)
        local unknown
        for _, c in ipairs(current and current.currency or {}) do
            local id = tonumber(c[1])
            local name, q = itemName(id), quality(id)
            if q then
                local _, _, _, hex = GetItemQualityColor(q)
                name = hex .. name .. "|r"
            else
                unknown = true
            end
            currencyRows[#currencyRows + 1] = { name, id, nil, { icon = GetItemIcon(id) or "Interface\\Icons\\INV_Misc_QuestionMark", left = c[2] },
                { id = id, name = itemName(id) } }
        end
        views.currency.list:Top()
        if #currencyRows == 0 then views.currency.none:Show() else views.currency.none:Hide() end
        return unknown
    end

    local function paintViews()
        local data = current
        -- talents and glyphs
        local t = data and data.talents
        local names = data and D.trees[tonumber(data.char[3])]
        local most = 0
        for i = 1, 3 do most = math.max(most, t and tonumber(t[i]) or 0) end
        for i = 1, 3 do
            local points = t and tonumber(t[i]) or 0
            if names then
                trees[i].icon:SetTexture("Interface\\Icons\\" .. names[i][2])
                trees[i].icon:Show()
                trees[i].name:SetText(names[i][1])
                trees[i].points:SetText((points == most and most > 0 and "|cffffcc33" or "|cff808088") .. points .. "|r")
            else
                trees[i].icon:Hide()
                trees[i].name:SetText("")
                trees[i].points:SetText("")
            end
        end
        if names then noTalents:Hide() else noTalents:Show() end
        if data and names and not (data.glyphs and data.glyphs[1] and data.glyphs[1] ~= "") then noGlyphs:Show() else noGlyphs:Hide() end
        for i = 1, 6 do
            local name = data and data.glyphs and data.glyphs[i]
            local b = glyphs[i]
            if name and name ~= "" then
                local id = D.glyphItem[name]
                b.item = id and { id = id, name = name } or nil
                b.icon:SetTexture(id and GetItemIcon(id) or "Interface\\Icons\\INV_Misc_QuestionMark")
                b.text:SetText((name:gsub("^Glyph of ", "")))
                b:Show()
            else
                b:Hide()
            end
        end
        -- the account's other characters; bot accounts are shared out among bots, so theirs mean nothing
        wipe(altRows)
        local bot = data and isBotAccount(data.accountName)
        for _, a in ipairs(data and not bot and data.alts or {}) do
            local number = tonumber(a[3])
            local who = classColor(number) .. a[1] .. "|r  " .. (RACE[tonumber(a[4] or "")] and (RACE[tonumber(a[4])] .. " ") or "")
                .. (CLASSNAMES[number] or "?")
            -- the line may also say VIP, who is on and since when; without that we only see who is on
            local last = tonumber(a[7] or "")
            local on = a[6] == "1" or data.onAs == a[1]
            local seen = on and "|cff40ff40online|r" or (last and last > 0 and date and date("%Y-%m-%d", last)) or "offline"
            if tonumber(a[5] or "") and tonumber(a[5]) > 0 then who = who .. "  |cffffcc33VIP " .. a[5] .. "|r" end
            altRows[#altRows + 1] = { who, a[1], { a[1], "Click to open this character's profile." },
                { icon = classIcon(number), left = "Level " .. a[2], right = seen } }
        end
        views.alts.list:Top()
        views.alts.none:SetText(bot and "This is a bot. Bots share accounts, so the other characters have nothing to do with it."
            or "No other characters on this account.")
        if #altRows == 0 then views.alts.none:Show() else views.alts.none:Hide() end
        tabs.alts:SetText(#altRows > 0 and ("Alts " .. #altRows) or "Alts")
        -- VIP and arena teams
        wipe(otherRows)
        if data then
            otherRows[#otherRows + 1] = { "Account has VIP " .. data.account[3], 1, nil,
                { icon = "Interface\\Icons\\INV_Misc_Coin_02", left = "VIP", right = "on this character: " .. data.account[4], wide = 170 } }
            for _, a in ipairs(data.arena) do
                otherRows[#otherRows + 1] = { a[2], 1, nil, { icon = "Interface\\Icons\\Achievement_Arena_" .. a[1] .. "v" .. a[1] .. "_7",
                    left = a[1] .. "v" .. a[1], right = "team " .. a[3] .. ", own " .. a[4], wide = 170 } }
            end
        end
        views.other.list:Top()
        if #otherRows == 0 then views.other.none:Show() else views.other.none:Hide() end
        return paintCurrencies()
    end

    local icons, qualityTries, rows = {}, 0, {}
    local function paintGear()
        local unknown
        for i, r in ipairs(rows) do
            local q = quality(r.id)
            local name = r.name
            if q then
                local _, _, _, hex = GetItemQualityColor(q)
                name = hex .. name .. "|r"
            else
                unknown = true
            end
            gearRows[i] = { name, i, r.tip, { icon = GetItemIcon(r.id) or "Interface\\Icons\\INV_Misc_QuestionMark", left = r.slot, right = r.right, wide = 80 },
                r.item }
        end
        list:Top()
        return unknown
    end
    local waiting = CreateFrame("Frame", nil, gear)   -- asks again shortly, for the quality colours
    waiting:Hide()
    local since = 0
    waiting:SetScript("OnUpdate", function(self, elapsed)
        since = since + elapsed
        if since < 0.7 then return end
        since, qualityTries = 0, qualityTries + 1
        local a, b = paintGear(), paintCurrencies()
        if not (a or b) or qualityTries >= 4 then self:Hide() end
    end)

    local whisper   -- the button that says who gets the message
    -- "online", "offline" or "online as <another character of the account>", and on the button who a message goes to
    local function presence()
        local data = current
        if whisper then
            local to = data and (data.online and data.name or data.onAs)
            whisper:SetText(not data and "Whisper" or to and ("Whisper " .. to) or "Offline")
            whisper:SetAlpha((data and not to) and 0.45 or 1)   -- nobody to whisper
        end
        if not data then return end
        online:SetText(data.online and "online" or data.onAs and ("on alt " .. data.onAs) or "offline")
        if data.online then dot:SetTexture(0.25, 0.85, 0.35, 1)
        elseif data.onAs then dot:SetTexture(1, 0.75, 0.2, 1)
        else dot:SetTexture(0.45, 0.45, 0.48, 1) end
    end
    local function setProfile(data, info)
        current = data
        wipe(gearRows)
        rows = data and data.gearRows or {}
        for i = 1, #values do values[i]:SetText(data and data.facts[i] or "-") end
        if data then
            local token = data.token or "WARRIOR"
            local c = RAID_CLASS_COLORS[token]
            icon:SetTexture("Interface\\Icons\\" .. (CLASSICON[token] or "INV_Misc_QuestionMark"))
            title:SetText(data.name)
            title:SetTextColor(c.r, c.g, c.b)
            sub:SetText(data.about)
            vipText:SetText("VIP " .. data.vip)
            icon:Show() badge:Show() dot:Show()
        else
            icon:Hide() badge:Hide() dot:Hide()
            title:SetText("")
            online:SetText("")
            sub:SetText(info and "This server has no profile command: this is what it tells."
                or "Type a name, or press Selected, then Show.")
        end
        presence()
        setRaw(info or {})
        qualityTries, since = 0, 0
        local a, b = paintGear(), paintViews()
        if a or b then waiting:Show() else waiting:Hide() end
        for name, t in pairs(tabs) do if info then t:Hide() else t:Show() end end
        pick(info and "raw" or (view == "raw" and "gear" or view))
    end
    setProfile()
    local shown   -- { name, accountName, rank } of the last answer
    local history, back = {}, nil   -- the characters left through the Alts tab
    local free   -- set below
    back = ns.Button(page, "Back", 454, 0, 170, function()
        free(function()
            local who = table.remove(history)
            if not who then return end
            if #history > 0 then back:SetText("Back to " .. history[#history]) else back:Hide() end
            ns.Person(who)
            show()
        end)
    end, "To the character you came from.")
    back:Hide()

    -- GM rank, at the bottom right: only for those who may set one
    local rankBox = ns.Danger(ns.Panel(page, "GM rank", 454, -266, 236, 162))
    local rankText = ns.Label(rankBox, "", 10, -28, "GameFontHighlightSmall", 216)
    local newRank = 0
    ns.Label(rankBox, "New rank", 10, -106)
    local drop = ns.Dropdown(rankBox, 76, -102, 150, { { 0, "0: Player" }, { 1, "1: Moderator" }, { 2, "2: Game master" } },
        function() return newRank end, function(v) newRank = v; ns.Print(RANK[v]) end)

    local function update()
        if shown and ns.myRank and ns.myRank >= 3 then
            rankText:SetText("Account " .. shown.accountName .. " has rank " .. shown.rank .. ".\n" .. (RANK[shown.rank] or ""))
            rankBox:Show()
        else
            rankBox:Hide()
        end
    end

    local wanted   -- the rank just asked for, to say so if the server did not set it
    local function checkRank()
        if wanted and shown and shown.accountName == wanted[1] and shown.rank ~= wanted[2] then
            ns.Print("|cffff4040The rank was NOT changed:|r " .. wanted[1] .. " still has rank " .. shown.rank .. ".")
        end
        wanted = nil
    end

    -- While another answer is still coming (who of an account is on, say) a change of character waits for it,
    -- so the name box, the Back button and the page never say different things. The last click counts.
    local pending
    function free(act)
        if not ns.Busy() then act() return end
        pending = act
        ns.Run(function()
            local waiting = pending
            pending = nil
            if waiting then free(waiting) end
        end)
    end

    function show()
        local who = name()
        if not who then return end
        shown = nil
        update()
        ns.Ask(".gmprofile " .. who, function(lines)
            local out, data = ns.ReadProfile(lines)
            if out then
                setProfile(data)
                ns.Person(data.name)
                shown = { name = data.name, accountName = data.accountName, rank = data.rank, realm = data.realm and tonumber(data.realm[1]) }
                update()
                checkRank()
                -- offline, but perhaps on with another character
                if not data.online and not isBotAccount(data.accountName) then
                    ns.Ask(".lookup player account " .. data.accountName, function(found)
                        data.onAs = ns.OnlineCharacter(found) or nil
                        presence()
                        paintViews()
                        if ns.status then ns.status:SetText("|cff40ff40Answered:|r the character was read.") end
                    end)
                end
                return
            end
            -- a server without the command: what ".pinfo" tells
            ns.Ask(".pinfo " .. who, function(info)
                setProfile(nil, #info > 0 and info or { "No answer. Is the name right?" })
                local account, rank
                for _, line in ipairs(info) do
                    account = account or line:match("Account:%s*([%w_]+)")
                    rank = rank or line:match("GMLevel:%s*(%d+)")
                end
                if account and rank then shown = { name = who, accountName = account, rank = tonumber(rank) } end
                update()
                checkRank()
            end)
        end, 2)
    end
    function ns.ShowProfile()
        wipe(history)
        back:Hide()
        free(show)
    end
    ns.Style(ns.Button(page, "Show", 350, 0, 96, ns.ShowProfile), "primary")
    function ns.OpenAlt(who)
        free(function()
            if not current or current.name == who then return end
            history[#history + 1] = current.name
            back:SetText("Back to " .. history[#history])
            back:Show()
            ns.Person(who)
            show()
        end)
    end

    ns.Button(rankBox, "Set rank", 10, -130, 120, function()
        if not shown then return end
        local account, rank = shown.accountName, newRank
        if account == ns.myAccount or shown.name == UnitName("player") then
            ns.Print("That is your own account. Your own rank is not changed from here.")
        elseif shown.rank >= ns.myRank then
            ns.Print("That account's rank is as high as yours or higher. Only the server console can change it.")
        elseif rank < shown.rank and not shown.realm then
            -- the core refuses to lower a rank "on all realms"; only .gmprofile says which realm this is
            ns.Print("Taking a rank away needs the server's .gmprofile command. Without it, use the server console.")
        else
            local realm = rank < shown.rank and shown.realm or -1
            ns.Confirm("Set the account " .. account .. " (character " .. shown.name .. ") to\n\n" .. RANK[rank]
                .. "\n\nThis covers every character on the account and takes effect at their next login.", function()
                ns.Ask(".account set gmlevel " .. account .. " " .. rank .. " " .. realm, function(lines)
                    for _, line in ipairs(lines) do ns.Print(line) end
                    wanted = { account, rank }
                    show()
                end)
            end)
        end
    end, "Rank 3 can only be given at the server console.")
    rankBox:Hide()
    page:SetScript("OnShow", function() drop:Refresh(); update() end)

    local function act(format, question)
        return function()
            local who = name()
            if not who then return end
            local command = string.format(format, who)
            if question then ns.Confirm(string.format(question, who), function() ns.Run(command) end) else ns.Run(command) end
        end
    end
    -- the everyday ones in sight, the rest behind two menus
    local seen = {
        { "Go to", act(".appear %s") }, { "Summon", act(".summon %s") },
        { "Revive", act(".revive %s") }, { "Repair", act(".gear repair %s") },
        { "Chat", function() local who = name() if who then
            if current and current.name == who and current.onAs then who = current.onAs end
            ChatFrame_SendTell(who) end end,
            "An ordinary whisper from the chat line. For one with the game master badge use the message box." },
        { "Give item", function() local who = name() if who then
            ns.Print("Select " .. who .. " in the game, then choose My target on the Give items page.") ns.Show("give") end end },
    }
    for i, a in ipairs(seen) do
        ns.Button(actionBox, a[1], 8 + (i - 1) % 2 * 112, -28 - math.floor((i - 1) / 2) * 26, 108, a[2], a[3])
    end
    ns.More(actionBox, "More actions", 8, -108, 220, {
        { "Unstuck", act(".unstuck %s") },
        { "Freeze", act(".freeze %s", "Freeze %s where they stand?") }, { "Unfreeze", act(".unfreeze %s") },
        { "Kick, mute, ban", function() ns.Show("moderation") end }, { "VIP and points", function() ns.Show("vip") end, "Their VIP level and website points." },
        { "Tickets", function() ns.Show("tickets") end },
    })
    ns.More(actionBox, "Change the character", 8, -134, 220, {
        { "Rename", act(".character rename %s", "Make %s choose a new name at the next login?") },
        { "Customize", act(".character customize %s", "Let %s change their looks at the next login?") },
        { "Change race", act(".character changerace %s", "Let %s change race at the next login?") },
        { "Change faction", act(".character changefaction %s", "Let %s change faction at the next login?") },
        { "Reset talents", act(".reset talents %s", "Reset all talents of %s?") },
        { "Reset spells", act(".reset spells %s", "Reset the spells of %s? They learn their spells again from a trainer.") },
    }, "Rename, looks, race, faction and resets. Each one asks first.")

    local text = ns.Edit(message, 10, -10, 158, "", "A message for this character.")
    ns.Hint(text, "A message")
    text:SetMaxLetters(220)
    -- a whisper with the game master badge. It goes to whoever of the account is on, asked again at the moment of sending.
    whisper = ns.Button(message, "Whisper", 174, -10, 144, function()
        local data, words = current, strtrim((text:GetText():gsub("|", "")))
        if not data or data.name:lower() ~= (name() or ""):lower() then ns.Print("Press Show first.") return end
        if words == "" then ns.Print("Write the message first.") return end
        -- the server reads such a line as a command and the player never sees it
        if words:find("^[!%.]") then ns.Print("A whisper can't start with ! or a full stop.") return end
        if isBotAccount(data.accountName) then ns.Print(data.name .. " is a world bot; it gets no game master messages.") return end
        local shownTo = data.online and data.name or data.onAs
        ns.Ask(".lookup player account " .. data.accountName, function(found)
            local to = ns.OnlineCharacter(found)
            if to == nil then ns.Print("The server did not say who is on. Nothing was sent.") return end
            data.online = to == data.name
            data.onAs = not data.online and to or nil
            presence()
            if not to then ns.Print(data.name .. "'s account is offline. Nothing was sent; use Mail.") return end
            if to ~= shownTo then ns.Print("They are now on as " .. to .. ". Press Whisper " .. to .. " to send.") return end
            ns.Run(".gm chat on", function() SendChatMessage(words, "WHISPER", nil, to) end, ".gm chat off")
            text:SetText("")
        end)
    end, "A whisper with the game master badge, to the character the account is on right now. It also reaches the other faction. Your GM badge is off again afterwards.")
    ns.Button(message, "Pop-up", 324, -10, 54, function()
        local who = name()
        if who and current and current.name == who and current.onAs then who = current.onAs end
        if who and text:GetText() ~= "" then ns.Run(".send message " .. who .. " " .. text:GetText()); text:SetText("") end
    end, "Shows the words in the middle of their screen.")
    ns.Button(message, "Mail", 382, -10, 54, function()
        local who = name()
        local words = text:GetText():gsub('"', "'")
        if who and words ~= "" then ns.Run('.send mail ' .. who .. ' "A message from a game master" "' .. words .. '"'); text:SetText("") end
    end, "Sends the words to this character's mailbox. Works when they are offline.")
    presence()
end

-- ---- tickets
-- The server's one-line form of a ticket: "Ticket: 3. Created by: Name Last change: ... Assigned to: Other"
function ns.ReadTickets(lines)
    local out = {}
    for _, line in ipairs(lines) do
        local id, who = line:match("Ticket:%s*(%d+)%.%s*Created by:%s*([^%s|]+)")
        if id then
            local to = line:match("Assigned to:%s*([^%s|]+)")
            out[#out + 1] = { "#" .. id .. "  " .. who .. (to and ("   taken by " .. to) or ""), { id = id, name = who } }
        end
    end
    return out
end

-- what the server says about one ticket, set out: who, the player's words, then the rest. The server writes it all as one
-- line ("Ticket: 1. Created by: X ... Last change: 2h ago Ticket Message: [..] GM Comment: [..]"), broken only where the
-- player's own words break.
local TICKET_PARTS = { "Ticket Message", "GM Comment", "Ticket Response" }
function ns.TicketText(lines)
    local text = table.concat(lines, " ")
    local id, who = text:match("^Ticket:%s*(%d+)%.%s*Created by:%s*([^%s|]+)")
    if not id then return lines end
    local found, from = {}, 1
    for _, name in ipairs(TICKET_PARTS) do
        local at, last = text:find(name .. ":%s*%[", from)
        if at then found[#found + 1] = { name = name, at = at, text = last + 1 }; from = last + 1 end
    end
    local head = text:sub(1, found[1] and found[1].at - 1 or #text)
    local out = { "|cffffcc33Ticket " .. id .. " from " .. who .. "|r" }
    local changed = head:match("Last change:%s*(.-ago)")
    if changed then out[#out + 1] = "|cff808088Last change " .. changed .. "|r" end
    for i, part in ipairs(found) do
        local said = text:sub(part.text, found[i + 1] and found[i + 1].at - 1 or #text):gsub("%]%s*$", "")
        out[#out + 1] = part.name == "Ticket Message" and said or "|cff808088" .. part.name .. ": " .. said .. "|r"
    end
    return out
end

local function tickets(page)
    local found, picked, listed = {}, nil, nil
    local setText
    local queue = ns.Panel(page, "Tickets", 0, 0, 260, 334)
    local reading = ns.Panel(page, "Ticket", 268, 0, 422, 334)
    local answering = ns.Panel(page, "Answer or comment", 0, -342, 690, 122)
    local list = ns.List(queue, 8, -58, 244, 15, function() return found end, function(ticket)
        picked = ticket
        if listed == ".ticket closedlist" then
            setText({ "Ticket " .. ticket.id .. " by " .. ticket.name .. ": the server can't open closed tickets." })
            return
        end
        ns.Ask(".ticket viewid " .. ticket.id, function(lines) setText(ns.TicketText(lines)) end)
    end)
    local filters = {}
    local function refresh(command)
        for name, b in pairs(filters) do ns.Mark(b, name == command) end
        ns.Ask(command, function(lines)
            found, picked, listed = ns.ReadTickets(lines), nil, command
            list:Top()
            setText({ #found == 0 and "No tickets in this list." or "Click a ticket to read it." })
        end)
    end
    filters[".ticket list"] = ns.Button(queue, "Open", 10, -28, 76, function() refresh(".ticket list") end)
    filters[".ticket onlinelist"] = ns.Button(queue, "Online", 92, -28, 76, function() refresh(".ticket onlinelist") end, "Only those whose writer is online.")
    filters[".ticket closedlist"] = ns.Button(queue, "Closed", 174, -28, 76, function() refresh(".ticket closedlist") end)
    setText = ns.Lines(reading, 8, -28, 406, 16, "Press Open, then click a ticket.")

    local text = ns.Edit(answering, 10, -28, 670, "", "Words for the player, or a note for other game masters.")
    text:SetMaxLetters(220)

    local function on(make)
        return function()
            if not picked then ns.Print("Click a ticket first.") return end
            make(picked)
        end
    end
    ns.Style(ns.Button(answering, "Answer and finish", 10, -58, 140, on(function(t)
        local words = text:GetText()
        if words == "" then ns.Print("Write the answer first.") return end
        ns.Confirm("Send this answer to " .. t.name .. " and finish ticket " .. t.id .. "?\n\n" .. words, function()
            ns.Run(".ticket response append " .. t.id .. " " .. words, ".ticket complete " .. t.id)
            text:SetText("")
        end)
    end)), "primary")
    ns.Button(answering, "Add comment", 156, -58, 110, on(function(t)
        if text:GetText() ~= "" then ns.Run(".ticket comment " .. t.id .. " " .. text:GetText()); text:SetText("") end
    end), "Only game masters see it.")
    ns.Button(answering, "Take it", 272, -58, 76, on(function(t) ns.Run(".ticket assign " .. t.id .. " " .. UnitName("player")) end))
    ns.Button(answering, "Release", 354, -58, 76, on(function(t) ns.Run(".ticket unassign " .. t.id) end))
    ns.Button(answering, "Close", 436, -58, 76, on(function(t)
        ns.Confirm("Close ticket " .. t.id .. " of " .. t.name .. "?", function() ns.Run(".ticket close " .. t.id) end)
    end))
    ns.Button(answering, "Go to", 518, -58, 76, on(function(t) ns.Run(".appear " .. t.name) end))
    ns.Button(answering, "Profile", 600, -58, 80, on(function(t) ns.OpenProfile(t.name) end))

    -- your own saved answers, shared with the announce page
    ns.Label(answering, "Saved texts", 10, -93)
    local drop = ns.Dropdown(answering, 100, -88, 440, function()
        local out = {}
        for i, t in ipairs(ns.db.texts) do out[i] = { i, t:sub(1, 60) } end
        return out
    end, function() return nil end, function(i) text:SetText(ns.db.texts[i]) end)
    ns.Button(answering, "Save this one", 550, -88, 130, function()
        if text:GetText() ~= "" then ns.db.texts[#ns.db.texts + 1] = text:GetText(); ns.Print("Saved.") end
    end)
    page:SetScript("OnShow", function() drop:Refresh() end)
end

-- ---- kick, mute, ban
local function moderation(page)
    local name = nameBox(page)
    local action = ns.Panel(page, "Kick or mute", 0, -30, 690, 118)
    local bans = ns.Danger(ns.Panel(page, "Bans", 0, -156, 690, 88))
    local lookup = ns.Panel(page, "Look up", 0, -252, 690, 214)
    ns.Label(action, "Reason", 10, -32)
    local reason = ns.Edit(action, 100, -28, 580, "", "Shown to the player. Needed for a mute or a ban.")
    ns.Label(action, "Mute minutes", 10, -60)
    local minutes = ns.Edit(action, 100, -56, 60, "60")
    ns.Label(bans, "How long", 10, -32)
    ns.Label(bans, "30m, 2h, 7d, or -1 for good", 184, -32, "GameFontDisableSmall")
    local length = ns.Edit(bans, 100, -28, 70, "1d", "Like 30m, 2h, 7d. -1 means for good.")

    local function act(make, question, needsReason)
        return function()
            local who = name()
            if not who then return end
            local why = strtrim(reason:GetText())
            if needsReason and why == "" then ns.Print("Write a reason first.") return end
            local command = make(who, why)
            if not command then return end
            if question then ns.Confirm(question(who), function() ns.Run(command) end) else ns.Run(command) end
        end
    end
    local function minutesValue()
        local n = tonumber(minutes:GetText())
        if not n or n < 1 or n ~= math.floor(n) then ns.Print("Mute minutes must be a whole number.") return nil end
        return n
    end
    local function lengthValue()
        local v = strtrim(length:GetText())
        if not (v == "-1" or v:match("^%d+[smhd]$")) then ns.Print("Ban length is like 30m, 2h, 7d, or -1 for good.") return nil end
        return v
    end

    ns.Button(action, "Kick", 10, -86, 160, act(function(who, why) return ".kick " .. who .. (why ~= "" and (" " .. why) or "") end,
        function(who) return "Kick " .. who .. " out of the game?" end))
    ns.Button(action, "Mute", 178, -86, 160, act(function(who, why)
        local n = minutesValue()
        return n and (".mute " .. who .. " " .. n .. " " .. why)
    end, function(who) return "Mute " .. who .. " for " .. minutes:GetText() .. " minutes?" end, true))
    ns.Button(action, "Unmute", 346, -86, 160, act(function(who) return ".unmute " .. who end))

    ns.Style(ns.Button(bans, "Ban character", 10, -56, 160, act(function(who, why)
        local v = lengthValue()
        return v and (".ban character " .. who .. " " .. v .. " " .. why)
    end, function(who) return "Ban the character " .. who .. " (" .. length:GetText() .. ")?" end, true)), "danger")
    ns.Style(ns.Button(bans, "Ban whole account", 178, -56, 160, act(function(who, why)
        local v = lengthValue()
        return v and (".ban playeraccount " .. who .. " " .. v .. " " .. why)
    end, function(who) return "Ban the WHOLE ACCOUNT of " .. who .. " (" .. length:GetText() .. ")?" end, true)), "danger")
    ns.Button(bans, "Unban character", 346, -56, 160, act(function(who) return ".unban character " .. who end,
        function(who) return "Lift the ban on the character " .. who .. "?" end))
    ns.Button(bans, "Unban account", 514, -56, 166, act(function(who) return ".unban playeraccount " .. who end,
        function(who) return "Lift the ban on the account of " .. who .. "?" end))

    local setLines
    local function ask(command) ns.Ask(command, function(lines) setLines(#lines > 0 and lines or { "No answer." }) end) end
    ns.Button(lookup, "Ban history", 10, -28, 160, function() local who = name() if who then ask(".baninfo character " .. who) end end)
    ns.Button(lookup, "Banned characters", 178, -28, 160, function()
        local who = strtrim(ns.PersonText())
        ask(".banlist character " .. (who ~= "" and who or "%"))
    end, "With a name: the banned names that contain it.")
    ns.Button(lookup, "Banned accounts", 346, -28, 160, function() ask(".banlist account") end)
    ns.Button(lookup, "Player info", 514, -28, 166, function() local who = name() if who then ask(".pinfo " .. who) end end,
        "Includes a running mute or ban.")
    ns.Label(lookup, "Deleted characters", 10, -61)
    ns.Button(lookup, "List deleted", 178, -56, 160, function() ask(".character deleted list") end,
        "Only if the server keeps deleted characters (CharDelete.Method = 1).")
    -- by number only: with a name the core restores every deleted character whose name CONTAINS it
    ns.Label(lookup, "Number", 356, -61)
    local deleted = ns.Edit(lookup, 420, -56, 86, "", "The number the list shows before the deleted character.")
    ns.Button(lookup, "Restore", 514, -56, 110, function()
        local id = strtrim(deleted:GetText())
        if not id:match("^%d+$") then ns.Print("Type the number from the list of deleted characters.") return end
        ns.Confirm("Restore the deleted character number " .. id .. "?", function() ask(".character deleted restore " .. id) end)
    end, "Only works if the server keeps deleted characters (CharDelete.Method = 1). Otherwise the list stays empty.")
    setLines = ns.Lines(lookup, 8, -86, 674, 7)
end

function ns.PersonText() return person end

-- ---- VIP and points
local function vip(page)
    local name = nameBox(page)
    local level = 5
    local status = ns.Panel(page, "VIP", 0, -30, 690, 92)
    local give = ns.Panel(page, "Website points and rewards", 0, -130, 690, 120)
    local waiting = ns.Panel(page, "Waiting for the next login", 0, -258, 690, 206)
    ns.Label(status, "VIP level", 10, -32)
    ns.Dropdown(status, 100, -28, 120, { { 0, "No VIP" }, { 1, "VIP1" }, { 2, "VIP2" }, { 3, "VIP3" }, { 4, "VIP4" }, { 5, "VIP5" }, { 6, "VIP6" } },
        function() return level end, function(v) level = v end)

    local function act(make, question)
        return function()
            local who = name()
            if not who then return end
            local command = make(who)
            if not command then return end
            if question then ns.Confirm(question(who), function() ns.Run(command) end) else ns.Run(command) end
        end
    end
    local function number(box, what, negative)
        local n = tonumber(box:GetText())
        if not n or n ~= math.floor(n) or n == 0 or (n < 0 and not negative) then ns.Print(what .. " must be a whole number.") return nil end
        return n
    end
    local function needLevel()
        if level == 0 then ns.Print("Pick VIP1 to VIP6 first.") return false end
        return true
    end

    ns.Style(ns.Button(status, "Purchase for character", 10, -58, 200, act(function(who)
        return needLevel() and (".vip set " .. who .. " " .. level)
    end, function(who) return "Give " .. who .. " a VIP" .. level .. " purchase? The account rises to it and never drops." end),
        "Like a donation: the character gets that level's package from the Gem."), "primary")
    ns.Button(status, "Set account level", 218, -58, 180, act(function(who) return ".vip setaccount " .. who .. " " .. level end,
        function(who) return "Set the whole account of " .. who .. " to VIP" .. level .. "? It can also go DOWN." end))
    ns.Button(status, "Queue for next login", 406, -58, 180, act(function(who)
        return needLevel() and (".grant vip " .. who .. " " .. level)
    end), "As the website does it.")

    ns.Label(give, "WP points", 10, -32)
    local wp = ns.Edit(give, 100, -28, 90, "1000", "A negative number takes points away.")
    ns.Button(give, "Add now", 200, -28, 120, act(function(who)
        local n = number(wp, "WP", true)
        return n and (".wppoint add " .. who .. " " .. n)
    end))
    ns.Button(give, "Queue for login", 328, -28, 140, act(function(who)
        local n = number(wp, "WP")
        return n and (".grant wp " .. who .. " " .. n)
    end))

    ns.Label(give, "Item number", 10, -60)
    local item = ns.Edit(give, 100, -56, 90, "")
    ns.Label(give, "Count", 204, -60)
    local count = ns.Edit(give, 250, -56, 50, "1")
    ns.Button(give, "Queue item", 328, -56, 140, act(function(who)
        local id, n = number(item, "The item number"), number(count, "Count")
        return id and n and (".grant item " .. who .. " " .. id .. " " .. n)
    end), "Comes with the Gem's Get items online.")
    ns.Button(give, "Queue vote token", 476, -56, 150, act(function(who) return ".grant vote " .. who end))

    ns.Label(give, "Honor, arena", 10, -88)
    local points = ns.Edit(give, 100, -84, 90, "10000")
    ns.Button(give, "Add honor", 200, -84, 120, function()
        local n = number(points, "Points")
        if n then ns.Run(".honor add " .. n) end
    end, "To the selected player, or yourself.")
    ns.Button(give, "Add arena points", 328, -84, 140, function()
        local n = number(points, "Points", true)
        if n then ns.Run(".modify arenapoints " .. n) end
    end, "To the selected player, or yourself.")

    local setLines
    ns.Button(waiting, "Show what waits", 10, -28, 160, function()
        local who = name()
        if who then ns.Ask(".grant list " .. who, function(lines) setLines(#lines > 0 and lines or { "No answer." }) end) end
    end)
    setLines = ns.Lines(waiting, 8, -56, 674, 8)
end

-- ---- skills, quests, level and money
local function training(page)
    local name = nameBox(page)

    -- these act on the selected player, or yourself
    local function onSelected(command, question)
        return function()
            local who = (UnitExists("target") and not UnitIsUnit("target", "player")) and "target" or "me"
            local whom = ns.Recipient(who)
            if not whom then return end
            local cmd = type(command) == "function" and command() or command
            if not cmd then return end
            local function go() ns.RunFor(who, whom, { cmd }) end
            if question then ns.Confirm(string.format(question, whom), go) else go() end
        end
    end
    local function number(box, what)
        local n = tonumber(box:GetText())
        if not n or n < 1 or n ~= math.floor(n) then ns.Print(what .. " must be a whole number.") return nil end
        return n
    end

    local learning = ns.Panel(page, "Learn (trainer and quest spells and \"More to learn\" are for yourself)", 0, -30, 690, 90)
    local quests = ns.Panel(page, "Quests of the character above", 0, -128, 690, 62)
    local other = ns.Panel(page, "Level and money", 0, -198, 690, 90)
    local numbers = ns.Panel(page, "Find a spell or quest number", 0, -296, 690, 170)
    -- the core's ".learn all ..." teaches the game master whoever is selected, so these refuse when somebody else is
    local function onSelf(command, question)
        return function()
            local who = ns.Recipient("me")
            if not who then return end
            local function go() ns.RunFor("me", who, { command }) end
            if question then ns.Confirm(string.format(question, who), go) else go() end
        end
    end
    ns.Button(learning, "Trainer spells", 10, -28, 160, onSelf(".learn all my trainer"))
    ns.Button(learning, "Quest spells", 178, -28, 160, onSelf(".learn all my quest"))
    ns.Button(learning, "Max skills", 346, -28, 160, onSelected(".maxskill"))
    ns.More(learning, "More to learn", 514, -28, 166, {
        { "All talents", onSelf(".learn all my talents", "Teach %s EVERY talent of all three trees? Only a talent reset undoes it.") },
        { "Languages", onSelf(".learn all lang") }, { "All crafts", onSelf(".learn all crafts") } })
    ns.Label(learning, "Spell number", 10, -61)
    local spell = ns.Edit(learning, 100, -56, 90, "")
    ns.Button(learning, "Learn", 198, -56, 90, onSelected(function()
        local id = number(spell, "The spell number")
        return id and (".learn " .. id)
    end))
    ns.Button(learning, "Unlearn", 296, -56, 90, onSelected(function()
        local id = number(spell, "The spell number")
        return id and (".unlearn " .. id)
    end, "Unlearn that spell on %s?"))

    ns.Label(quests, "Quest number", 10, -33)
    local quest = ns.Edit(quests, 100, -28, 90, "")
    local function questDo(verb, x, question)
        ns.Button(quests, verb:sub(1, 1):upper() .. verb:sub(2), x, -28, 90, function()
            local who = name()
            local id = who and number(quest, "The quest number")
            if not id then return end
            local cmd = ".quest " .. verb .. " " .. id .. " " .. who
            if question then ns.Confirm(string.format(question, id, who), function() ns.Run(cmd) end) else ns.Run(cmd) end
        end, verb == "remove" and "Takes the quest away from them. Asks first." or nil)
    end
    questDo("status", 198)
    questDo("add", 294)
    questDo("complete", 390, "Complete quest %d for %s?")
    questDo("reward", 486, "Hand in quest %d for %s, with its rewards?")
    questDo("remove", 582, "Remove quest %d from %s?")

    ns.Label(other, "Level", 10, -33)
    local lvl = ns.Edit(other, 100, -28, 90, "80")
    ns.Button(other, "Set level", 198, -28, 100, function()
        local who = name()
        local n = who and number(lvl, "The level")
        if n then ns.Confirm("Set " .. who .. " to level " .. n .. "?", function() ns.Run(".character level " .. who .. " " .. n) end) end
    end)
    local function named(command, question)
        return function()
            local who = name()
            if not who then return end
            local cmd = command:format(who)
            if question then ns.Confirm(question:format(who), function() ns.Run(cmd) end) else ns.Run(cmd) end
        end
    end
    ns.More(other, "Resets and locks", 446, -28, 234, {
        { "Reset stats", named(".reset stats %s", "Reset the stats of %s?") },
        { "Reset honor", named(".reset honor %s", "Reset the honor and honor kills of %s to nothing?") },
        { "Unbind instances", onSelected(".instance unbind all", "Unbind %s from every saved instance?") },
        { "Remove battleground deserter", named(".deserter bg remove %s"), "They can queue for battlegrounds again." },
        { "Remove dungeon deserter", named(".deserter instance remove %s"), "They can queue for dungeons again." },
    }, "Resets, saved dungeons and deserter marks.")

    ns.Label(other, "Gold by mail", 10, -61)
    local gold = ns.Edit(other, 100, -56, 90, "1000")
    ns.Button(other, "Send", 198, -56, 100, function()
        local who = name()
        local n = who and number(gold, "Gold")
        if n and n > 200000 then
            ns.Print("At most 200000 gold in one mail.")
        elseif n then
            ns.Confirm("Send " .. n .. " gold to " .. who .. " by mail?", function()
                ns.Run(".send money " .. who .. ' "From the game masters" "Gold from the server staff." ' .. n .. "g")
            end)
        end
    end)

    ns.Label(numbers, "Part of a name", 10, -33)
    local search = ns.Edit(numbers, 100, -28, 260, "", "Part of a spell or quest name.")
    local setFound
    local function find(kind, x)
        ns.Button(numbers, "Find " .. kind, x, -28, 100, function()
            local words = strtrim(search:GetText())
            if words == "" then ns.Print("Type part of the name first.") return end
            ns.Ask(".lookup " .. kind .. " " .. words, function(lines)
                setFound(#lines > 0 and lines or { "No answer." })
            end, 2)
        end)
    end
    find("spell", 368)
    find("quest", 476)
    setFound = ns.Lines(numbers, 8, -56, 674, 6)
end

-- ---- guilds and groups
local function social(page)
    local name = nameBox(page)
    local guilds = ns.Panel(page, "Guild", 0, -30, 690, 118)
    local groups = ns.Panel(page, "Their group or raid", 0, -156, 690, 62)
    local answers = ns.Panel(page, "Answer", 0, -226, 690, 238)
    ns.Label(guilds, "Guild name", 10, -33)
    local guild = ns.Edit(guilds, 100, -28, 260, "")
    local function guildName()
        local g = strtrim(guild:GetText())
        if g == "" or g:find('["|]') then ns.Print("Type the guild name (no quote marks).") return nil end
        return g
    end
    local function withName(make, question)
        return function()
            local who = name()
            if not who then return end
            local cmd = make(who)
            if not cmd then return end
            if question then ns.Confirm(question(who), function() ns.Run(cmd) end) else ns.Run(cmd) end
        end
    end
    local function withGuild(make, question)
        return function()
            local g = guildName()
            if not g then return end
            local cmd = make(g)
            if not cmd then return end
            if question then ns.Confirm(question(g), function() ns.Run(cmd) end) else ns.Run(cmd) end
        end
    end

    local setLines
    ns.Button(guilds, "Guild info", 10, -56, 120, function()
        local g = guildName()
        if g then ns.Ask('.guild info "' .. g .. '"', function(lines) setLines(#lines > 0 and lines or { "No answer." }) end) end
    end)
    ns.Button(guilds, "Add to guild", 138, -56, 120, withName(function(who)
        local g = guildName()
        return g and (".guild invite " .. who .. ' "' .. g .. '"')
    end, function(who) return "Put " .. who .. " into the guild " .. guild:GetText() .. "?" end))
    ns.Button(guilds, "Take out of guild", 266, -56, 140, withName(function(who) return ".guild uninvite " .. who end,
        function(who) return "Take " .. who .. " out of their guild?" end))
    ns.Button(guilds, "Create, led by them", 414, -56, 150, withName(function(who)
        local g = guildName()
        return g and (".guild create " .. who .. ' "' .. g .. '"')
    end, function(who) return "Create the guild " .. guild:GetText() .. " with " .. who .. " as its master?" end))
    ns.Style(ns.Button(guilds, "Disband", 572, -56, 108, withGuild(function(g) return '.guild delete "' .. g .. '"' end,
        function(g) return "DISBAND the guild " .. g .. "? Every member is removed. This cannot be undone." end)), "danger")

    ns.Label(guilds, "Rank number", 10, -89)
    local rank = ns.Edit(guilds, 100, -84, 50, "1", "1 is the highest rank under the guild master, then 2 and so on down.")
    ns.Button(guilds, "Set guild rank", 158, -84, 140, withName(function(who)
        local n = tonumber(rank:GetText())
        if not n or n < 1 or n > 9 or n ~= math.floor(n) then ns.Print("Rank is 1 to 9. The guild master is not changed from here.") return nil end
        return ".guild rank " .. who .. " " .. n
    end, function(who) return "Set the guild rank of " .. who .. " to " .. rank:GetText() .. "?" end))

    ns.Button(groups, "List", 10, -28, 108, withName(function(who) return ".group list " .. who end))
    ns.Button(groups, "Summon all", 122, -28, 108, withName(function(who) return ".group summon " .. who end,
        function(who) return "Summon the whole group of " .. who .. " to you?" end))
    ns.Button(groups, "Revive all", 234, -28, 108, withName(function(who) return ".group revive " .. who end))
    ns.Button(groups, "Make leader", 346, -28, 108, withName(function(who) return ".group leader " .. who end))
    ns.Button(groups, "Remove", 458, -28, 108, withName(function(who) return ".group remove " .. who end,
        function(who) return "Remove " .. who .. " from their group?" end), "Takes them out of their group. Asks first.")
    ns.Style(ns.Button(groups, "Disband", 570, -28, 108, withName(function(who) return ".group disband " .. who end,
        function(who) return "Disband the group of " .. who .. "?" end)), "danger")
    setLines = ns.Lines(answers, 8, -28, 674, 11)
end

ns.AddPage("profile", "Players", "Profile", profile)
ns.AddPage("tickets", "Players", "Tickets", tickets)
ns.AddPage("moderation", "Players", "Moderation", moderation)
ns.AddPage("vip", "Players", "VIP", vip)
ns.AddPage("social", "Players", "Guilds", social)
ns.AddPage("training", "Characters", "Skills and quests", training)
