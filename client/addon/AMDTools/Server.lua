-- Teleports, seasonal events, announcements and the server itself.
local _, ns = ...
local D = ns.Data

local function plain(text) return (text:lower():gsub("[^%w]", "")) end

-- one of the server's own places (they have no saved teleport, so only you can be taken there)
function ns.GoPlace(label)
    for _, p in ipairs(D.places) do
        if p[1] == label then ns.Run(string.format(".go xyz %s %s %s %s", p[2], p[3], p[4], p[5])) return end
    end
end

-- a battleground's map lets nobody in from outside a battle, and the server says nothing then
function ns.OpenPlace(place) return place[5] ~= 529 end

local function teleports(page)
    local who = "me"
    local box = ns.Panel(page, "Teleports", 0, 0, 690, 434)
    ns.Label(box, "Search", 10, -32)
    local search = ns.Edit(box, 70, -28, 260, "", "Part of a place's name.")
    ns.Label(box, "Who goes", 390, -32)
    ns.Dropdown(box, 470, -28, 160, { { "me", "Me" }, { "target", "My target" }, { "group", "Target's group" } },
        function() return who end, function(v) who = v end)
    local function go(name)
        if type(name) == "table" then
            if who == "me" then ns.GoPlace(name.place)
            else ns.Print("Our own places can only take you. Go there yourself, then use Summon.") end
            return
        end
        if who == "me" then ns.Run(".tele " .. name) return end
        local target = ns.NeedTarget(true)
        if not target then return end
        local group = who == "group"
        ns.Confirm("Send " .. (group and ("the group of " .. target) or target) .. " to " .. ns.Pretty(name) .. "?", function()
            if UnitName("target") ~= target then ns.Print("Your target changed; nothing sent.") return end
            ns.Run(group and (".tele group " .. name) or (".tele name " .. target .. " " .. name))
        end)
    end
    local list = ns.List(box, 8, -58, 674, 19, function()
        local words, out = plain(search:GetText()), {}
        for _, p in ipairs(D.places) do
            if ns.OpenPlace(p) and (words == "" or plain(p[1]):find(words, 1, true)) then
                out[#out + 1] = { "|cffffcc33" .. p[1] .. "|r", { place = p[1] } }
            end
        end
        for _, name in ipairs(D.teleports) do
            if words == "" or plain(name):find(words, 1, true) then out[#out + 1] = { ns.Pretty(name), name } end
        end
        return out
    end, go, function(name)
        if type(name) == "table" then ns.ToggleFavorite("place", name.place, name.place)
        else ns.ToggleFavorite("tele", name, name) end
    end)
    search:SetScript("OnTextChanged", function() list:Top() end)
    ns.Label(box, "Our own places are on top. Click to go; right-click keeps one on the home page. The mouse wheel scrolls.", 10, -410, "GameFontHighlightSmall")
    ns.Button(page, "Back to where I was", 0, -442, 170, function() ns.Run(".recall") end)
    local new = ns.Edit(page, 370, -443, 180, "", "A name, one word, for the spot you stand on.")
    ns.Label(page, "Name for this spot", 236, -447)
    ns.Button(page, "Save this spot", 570, -442, 120, function()
        local name = strtrim(new:GetText())
        if name == "" or name:find("%s") then ns.Print("Give the spot a name of one word.") return end
        ns.Run(".tele add " .. name)
        new:SetText("")
    end, "Needs game master rank. It shows in this list after the addon's lists are made again.")
end

local function announce(page)
    local styles = {
        { ".announce", "Server announce" }, { ".wannounce", "Big on screen (staff)" }, { ".gmannounce", "To game masters" },
        { ".notify", "Pop-up for everyone" }, { ".nameannounce", "With your name" },
    }
    local style = ".announce"
    local send = ns.Panel(page, "Send to everyone", 0, 0, 690, 116)
    ns.Label(send, "Kind", 10, -32)
    local function label(v) for _, s in ipairs(styles) do if s[1] == v then return s[2] end end end
    ns.Dropdown(send, 60, -28, 190, styles, function() return style end, function(v) style = v end)
    local text = ns.Edit(send, 10, -56, 662, "", "Sent to the whole server.")
    text:SetMaxLetters(240)   -- chat cuts a message at 255
    ns.Style(ns.Button(send, "Send", 10, -84, 120, function()
        local words, command = text:GetText(), style
        if words ~= "" then
            ns.Confirm(label(command) .. ":\n\n" .. words, function() ns.Run(command .. " " .. words); text:SetText("") end)
        end
    end), "primary")
    local saved = ns.Panel(page, "Saved texts", 0, -126, 690, 344)
    local hint = ns.Label(saved, "", 10, -28, "GameFontHighlightSmall", 660)
    local found = {}
    local list
    local function refresh()
        wipe(found)
        for i, t in ipairs(ns.db.texts) do found[i] = { t, i } end
        hint:SetText(#found > 0 and "Click one to use it, right-click to delete it."
            or "Nothing saved yet. Write a text above and press \"Save this text\".")
        list:Top()
    end
    list = ns.List(saved, 8, -48, 674, 16, function() return found end, function(i) text:SetText(ns.db.texts[i]) end,
        function(i) table.remove(ns.db.texts, i); refresh() end)
    ns.Button(send, "Save this text", 140, -84, 130, function()
        if text:GetText() ~= "" then ns.db.texts[#ns.db.texts + 1] = text:GetText(); refresh() end
    end)
    page:SetScript("OnShow", refresh)
    refresh()
end

local function health(page)
    local setLines
    local function ask(command) ns.Ask(command, function(lines) setLines(#lines > 0 and lines or { "No answer." }) end) end
    local server = ns.Panel(page, "Server", 0, 0, 690, 154)
    ns.Button(server, "Server info", 10, -28, 140, function() ask(".server info") end)
    ns.Button(server, "Message of the day", 158, -28, 160, function() ask(".server motd") end)
    ns.Button(server, "Who is a GM online", 326, -28, 160, function() ask(".gm ingame") end)
    setLines = ns.Lines(server, 8, -56, 674, 5)

    local restart = ns.Panel(page, "Restart (administrator)", 0, -162, 690, 60)
    for i, seconds in ipairs({ 60, 300, 900 }) do
        ns.Style(ns.Button(restart, "In " .. seconds / 60 .. " min", 10 + (i - 1) * 118, -28, 110, function()
            ns.Confirm("Restart the server in " .. seconds / 60 .. " minutes? Everyone online is warned and then disconnected.",
                function() ns.Run(".server restart " .. seconds) end)
        end), "danger")
    end
    ns.Button(restart, "Cancel restart", 364, -28, 140, function() ns.Run(".server restart cancel") end)

    local day = ns.Panel(page, "Set the message of the day (administrator)", 0, -230, 690, 60)
    local motd = ns.Edit(day, 10, -29, 580, "", "The line every player sees at login.")
    ns.Button(day, "Set", 604, -28, 76, function()
        local words = motd:GetText()
        if words ~= "" then
            ns.Confirm("Make this the message of the day?\n\n" .. words, function() ns.Run(".server set motd enUS " .. words) end)
        end
    end)

    local reload = ns.Panel(page, "Reload after a database change (administrator)", 0, -298, 690, 90)
    local reloads = {
        { "Loot tables", { ".reload creature_loot_template", ".reload reference_loot_template", ".lootbonus reload" } },
        { "Damage table", { ".amdwow damage reload" } }, { "Config files", { ".reload config" } },
        { "Vendors", { ".reload npc_vendor" } }, { "Trainers", { ".reload trainer" } },
        { "Bot settings", { ".botpvp reload", ".botworld reload", ".botlife reload", ".talvar reload" } },
    }
    for i, r in ipairs(reloads) do
        ns.Button(reload, r[1], 10 + (i - 1) % 4 * 169, -28 - math.floor((i - 1) / 4) * 28, 160, function()
            ns.Confirm("Reload: " .. r[1] .. "?", function() for _, c in ipairs(r[2]) do ns.Run(c) end end)
        end, table.concat(r[2], ", "))
    end

    local drop = ns.Panel(page, "Drop check (counts what would drop, nobody gets anything)", 0, -396, 690, 60)
    ns.Label(drop, "Loot id", 10, -32)
    local id = ns.Edit(drop, 70, -28, 100, "926000", "A creature loot id or a reference list.")
    ns.Label(drop, "VIP", 200, -32)
    local level = ns.Edit(drop, 234, -28, 40, "0")
    ns.Label(drop, "Tries", 304, -32)
    local tries = ns.Edit(drop, 350, -28, 80, "1000")
    ns.Button(drop, "Roll", 460, -28, 90, function()
        local a, b, c = tonumber(id:GetText()), tonumber(level:GetText()), tonumber(tries:GetText())
        if a and b and c then ask(".lootbonus roll " .. a .. " " .. b .. " 1 " .. c) else ns.Print("Three numbers: loot id, VIP, tries.") end
    end)
end

ns.AddPage("teleports", "World", "Teleports", teleports)
ns.AddPage("announce", "Server", "Announce", announce)
ns.AddPage("health", "Server", "Health and restart", health)
