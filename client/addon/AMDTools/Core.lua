-- Command queue, safety checks, confirmation popup, saved settings. The addon only types chat commands; the server decides what a
-- game master may do, so it gives a normal player nothing extra.
local ADDON, ns = ...

local GAP = 0.3   -- seconds between two commands

local queue, waited = {}, 0
local listening = 0   -- seconds during which a system line may be the answer to what was just sent
local answered = true
local said, replies = "", 0   -- the first line of the answer, and how many there were
local silent   -- while set, the addon asks for itself
local guard   -- while set, asked before every step: false stops the whole batch
local driver = CreateFrame("Frame")

function ns.Print(text)
    DEFAULT_CHAT_FRAME:AddMessage("|cffffd100AMDWoW Tools:|r " .. text)
    if ns.status then ns.status:SetText((text:gsub("\n", " "))) end
    if ns.log then ns.log:AddMessage(text) end
end

-- A step is a command string, a function, or a number of seconds to wait.
function ns.Run(...)
    for i = 1, select("#", ...) do
        queue[#queue + 1] = (select(i, ...))
    end
end

function ns.RunList(steps)
    for _, step in ipairs(steps) do queue[#queue + 1] = step end
end

-- Puts steps before the ones already waiting (used by a step that decides what comes next).
function ns.RunNext(steps)
    for i = #steps, 1, -1 do table.insert(queue, 1, steps[i]) end
end

function ns.Busy() return #queue > 0 end

local capture   -- the reply lines being collected for ns.Ask
local ticket    -- a ticket is being read: a player wrote its text, so nothing is filtered out of it

-- questions the addon asks for itself wait in their own line: they are not "busy", and go only while nothing else waits
local hidden, asking = {}, nil
function ns.Stop() wipe(queue); wipe(hidden); guard, capture, ticket, asking, silent = nil, nil, nil, nil, nil end
local function answers(line)   -- is this line the answer to the hidden question that is out?
    if not asking then return false end
    for _, pattern in ipairs(asking.match) do
        if line:find(pattern) then return true end
    end
    return false
end

-- News the server tells everybody: never the answer to a command.
local function worldNews(line)
    return line:find("^%S+ has defeated %S+ in a duel%.?$") or line:find("^%S+ has fled from %S+ in a duel%.?$")
        or line:find("^%[.-%]team %(with amount<%d+>.-%) killed %[.-%]%.?$")
end

-- the answers that say how a switch stands
local modeLines = {
    { "visible", "^You are: (%a+)", "visible" },
    { "god", "^Godmode: (%u+)%.", "ON" }, { "god", "^Godmode is (%u+)%.", "ON" },
    { "cooldown", "^Cooldown: (%u+)%.", "ON" }, { "cooldown", "^Cooldown Cheat is (%u+)%.", "ON" },
}
function ns.ReadMode(line)
    -- ".gmready state": all six at once
    local gm, visible, fly, god, cooldown, speed = line:match("^gmstate: (%d);(%d);(%d);(%d);(%d);([%d%.]+)")
    if gm then
        local modes = ns.modes
        modes.gm, modes.visible, modes.fly, modes.god, modes.cooldown = gm == "1", visible == "1", fly == "1", god == "1", cooldown == "1"
        modes.speed = tonumber(speed)
        for _, s in ipairs(ns.switches) do s:Refresh() end
        return
    end
    for _, m in ipairs(modeLines) do
        local word = line:match(m[2])
        if word then
            ns.modes[m[1]] = word == m[3]
            for _, s in ipairs(ns.switches) do s:Refresh() end
        end
    end
end

-- Chat colour and link codes off.
function ns.Strip(text)
    return (text:gsub("|c%x%x%x%x%x%x%x%x", ""):gsub("|r", ""):gsub("|H.-|h(.-)|h", "%1"))
end

-- Sends one command and hands the server's answer, as a list of plain lines, to done().
-- own: the addon asks for itself, so the line at the bottom is left alone
function ns.Ask(command, done, wait, own)
    if ns.Busy() then
        ns.Print("Still working on the last one. Wait, or type /amd stop.")
        return false
    end
    ns.Run(function() capture, ticket, silent = {}, tostring(command):find("^%.ticket") ~= nil, own end, command, wait or 1.2, function()
        local got = capture or {}
        capture, ticket, silent = nil, nil, nil
        done(got)
    end)
    return true
end

driver:SetScript("OnUpdate", function(_, elapsed)
    listening = listening - elapsed
    if listening <= 0 and not answered then
        answered = true
        if ns.status and not silent then ns.status:SetText("Sent.") end
    end
    if asking then
        asking.left = asking.left - elapsed
        if asking.left <= 0 then
            local done, got = asking.done, asking.got
            asking = nil
            if done then done(got) end
        end
    end
    waited = waited - elapsed
    if waited > 0 then return end
    if asking then return end   -- its answer is a moment away
    if #queue == 0 then
        guard = nil
        if not capture and hidden[1] then
            asking = table.remove(hidden, 1)
            waited = GAP
            SendChatMessage(asking.command, "SAY")
        end
        return
    end
    if guard and not guard() then
        ns.Stop()
        ns.Print("Your target changed, so I stopped. Nothing further was sent.")
        return
    end
    local step = table.remove(queue, 1)
    waited = GAP
    if type(step) == "number" then
        waited = step
    elseif type(step) == "function" then
        step()
    else
        step = step:gsub("|", "")
        if ns.log then ns.log:AddMessage("|cff888888" .. step .. "|r") end
        listening = 1.5
        answered, replies = false, 0
        if ns.status and not silent then ns.status:SetText("Sent: " .. step) end
        SendChatMessage(step, "SAY")
    end
end)

StaticPopupDialogs["AMDTOOLS_CONFIRM"] = {
    text = "%s",
    button1 = YES,
    button2 = NO,
    OnAccept = function(self, data) data() end,
    timeout = 0,
    whileDead = 1,
    hideOnEscape = 1,
}

function ns.Confirm(question, action)
    local popup = StaticPopup_Show("AMDTOOLS_CONFIRM", question)
    if popup then popup.data = action end
end

-- Who a command that acts on "the selected player, or yourself" will hit. Returns the name, or nil after saying why not.
function ns.Recipient(who)
    -- for yourself nothing else may be selected, not even an NPC: ".learn" and ".maxskill" would fail on it
    local other = UnitExists("target") and not UnitIsUnit("target", "player")
    if who == "target" then
        if not (other and UnitIsPlayer("target")) then
            ns.Print("Select another player or bot first.")
            return nil
        end
        return (UnitName("target"))
    end
    if other then
        ns.Print("You have something else selected. Press Esc to clear your target, then try again.")
        return nil
    end
    return (UnitName("player"))
end

-- ".additem" with the name written out: without it the core reads a low item number as a character number.
function ns.AddItem(name, id, count)
    return ".additem " .. name .. " " .. id .. (count and (" " .. count) or "")
end

function ns.NeedTarget(playerOnly)
    if not UnitExists("target") or (playerOnly and not UnitIsPlayer("target")) then
        ns.Print(playerOnly and "Select a player or bot first." or "Select something first.")
        return nil
    end
    return (UnitName("target"))
end

-- Runs steps that act on "the selected player, or yourself": they stop as soon as that is no longer who was asked about.
-- One such batch at a time. Returns false if it was not started.
function ns.RunFor(who, name, steps)
    if ns.Busy() then
        ns.Print("Still working on the last one. Wait, or type /amd stop.")
        return false
    end
    guard = function()
        local other = UnitExists("target") and not UnitIsUnit("target", "player")
        if who == "target" then return other and UnitIsPlayer("target") and UnitName("target") == name end
        return not other
    end
    ns.RunList(steps)
    return true
end

-- Sends a command for the addon alone. Only the lines that match are its answer: they stay out of the chat and the message
-- area, and everything else the server says shows as usual. done() gets them; with none within 1.5 s it gets nothing.
function ns.Quiet(command, match, done)
    hidden[#hidden + 1] = { command = command, match = match, done = done, left = 1.5, got = {} }
end
ns.Hides = answers
if ChatFrame_AddMessageEventFilter then
    ChatFrame_AddMessageEventFilter("CHAT_MSG_SYSTEM", function(_, _, message) return answers(ns.Strip(message)) end)
end

-- What this server offers, asked once: not every server has all of these commands. nil: no answer yet, so nothing is hidden.
ns.server = {}
local PROBES = { { "odd", ".help odd" }, { "duel", ".help duellab" }, { "state", ".help gmready state" } }
-- the lines ".help" answers with: its own words, the command asked about, and the list of subcommands
local HELP = { "does not exist", "USAGE", "detailed usage", "should never occur", "ubcommand", "odd", "duellab", "gmready",
    "^|? ?[a-z]+ ?%.?%.?%.?$" }
function ns.Probe()
    for _, p in ipairs(PROBES) do
        ns.Quiet(p[2], HELP, function(got)
            if #got == 0 then return end
            ns.server[p[1]] = not table.concat(got, " "):find("does not exist", 1, true)
            ns.Offer()
            if p[1] == "state" then ns.ReadStates() end
        end)
    end
end

-- How your own switches stand, read again (".gmready state" says all of them).
function ns.ReadStates()
    if ns.server.state then ns.Quiet(".gmready state", { "^gmstate: " }) end
end

function ns.Odd(words)
    if ns.server.odd == false then ns.Print("This server has no \".odd\" command.") return end
    words = strtrim(words or "")
    ns.Run(words == "" and ".odd" or (".odd " .. words))
end

local events = CreateFrame("Frame")
events:RegisterEvent("ADDON_LOADED")
events:RegisterEvent("CHAT_MSG_SYSTEM")
events:SetScript("OnEvent", function(_, event, arg1)
    if event == "ADDON_LOADED" and arg1 == ADDON then
        AMDToolsDB = AMDToolsDB or {}
        ns.db = AMDToolsDB
        ns.Build()
    elseif event == "CHAT_MSG_SYSTEM" then
        if arg1:find("gmready:", 1, true) then ns.hasReady = true end
        if arg1:find(".gmready weapons", 1, true) then ns.hasWeapons = true end
        local missed = arg1:match("^gmready: .-: could not put on (.+)%.$") or arg1:match("^gmready: .-: (the bags are full)")
        if missed then ns.missingWeapons = missed end
        if arg1:find("gmready: refused", 1, true) and ns.Busy() then
            ns.Stop()
            ns.Print("The server refused, so I stopped. Nothing further was sent. A VIP level already set on that account stays set.")
        end
        -- the account line of ".pinfo", used before something is handed to another character
        local account = arg1:lower():match("account:%s*([%w_]+)")
        if account then ns.accountOf = account end
        if not (capture and ticket) and worldNews(ns.Strip(arg1)) then return end
        ns.ReadMode(ns.Strip(arg1))
        if answers(ns.Strip(arg1)) then
            for line in (arg1 .. "\n"):gmatch("([^\n]*)\n") do
                if line ~= "" then asking.got[#asking.got + 1] = ns.Strip(line) end
            end
            asking.left = math.min(asking.left, 0.2)   -- the rest of the answer comes with it
            return
        end
        if capture then
            for line in (arg1 .. "\n"):gmatch("([^\n]*)\n") do
                if line ~= "" then capture[#capture + 1] = ns.Strip(line) end
            end
        end
        -- the window's message area: only what answers the window's own commands
        if ns.log and (capture or listening > 0) then
            -- the profile and "make ready" lines are for the window to read, not for people
            local data = arg1:match("^gmprofile: ")
            if arg1:match("^AzerothCore rev") then return end   -- the build's number says nothing to a game master
            if not data then ns.log:AddMessage(arg1) end
            if ns.status and data then
                answered = true
                ns.status:SetText("|cff40ff40Answered:|r the character was read.")
            elseif ns.status and not silent then
                if not answered then answered, said, replies = true, ns.Strip(arg1):gsub("\n", " "), 0 end
                replies = replies + 1
                -- a page shows what it asked for; a long or technical reply is not for one line: both are under Messages
                if capture or said:find("^%s*|") or said:find("GUID") or #said > 80 then
                    ns.status:SetText("|cff40ff40Answered.|r Click Messages for the server's own words.")
                else
                    ns.status:SetText("|cff40ff40Answered:|r " .. said
                        .. (replies > 1 and ("  |cffffcc33(+" .. (replies - 1) .. " more, click)|r") or ""))
                end
            end
        end
    end
end)

BINDING_HEADER_AMDTOOLS = "AMDWoW Tools"
BINDING_NAME_AMDTOOLS_TOGGLE = "Open or close the window"
BINDING_NAME_AMDTOOLS_ODD = "Mark that something is odd"

function AMDTools_Toggle()
    if ns.frame:IsShown() then ns.frame:Hide() else ns.frame:Show() end
end

function AMDTools_Odd() ns.Odd("") end

SLASH_AMDTOOLS1 = "/amd"
SLASH_AMDTOOLS2 = "/amdtools"
SlashCmdList["AMDTOOLS"] = function(text)
    local word, rest = strsplit(" ", strtrim(text or ""), 2)
    if word == "odd" then
        ns.Odd(rest)
    elseif word == "stop" then
        ns.Stop()
        ns.Print("Stopped. Nothing more will be sent.")
    else
        AMDTools_Toggle()
    end
end
