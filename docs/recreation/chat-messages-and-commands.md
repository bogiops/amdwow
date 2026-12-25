# Chat, messages and commands
[← Index](README.md)

| ✅ Recreated | 🔶 Very likely | ❓ Best guess | ❌ Missing | ➕ New addition |
|---|---|---|---|---|
| 1 | 2 | 1 | 0 | 3 |

## Server messages

| What | Status | Name and looks | Stats and values | How you get it | Year |
|---|---|---|---|---|---|
| [Login message](#cht-001) | ✅ Recreated | ✅ | ✅ | ✅ | mixed |
| [Patch reminder](#cht-002) | ❓ Best guess | ✅ | ❓ | ❓ | 2012 |

## Staff

| What | Status | Name and looks | Stats and values | How you get it | Year |
|---|---|---|---|---|---|
| [Staff announcements and kicks](#cht-003) | 🔶 Very likely | ✅ | ✅ | 🔶 | 2012 |

## Commands

| What | Status | Name and looks | Stats and values | How you get it | Year |
|---|---|---|---|---|---|
| [.st (back to your starting place)](#cht-004) | 🔶 Very likely | ✅ | ✅ | 🔶 | mixed |
| [.vip, .wppoint, .dps, .cb and .amdwow damage](#cht-005) | ➕ New addition | · | · | · | n/a |
| [Logs of play, off unless switched on](#cht-006) | ➕ New addition | · | · | · | n/a |
| [AMDWoW Tools, a window for game masters](#cht-007) | ➕ New addition | · | · | · | n/a |

---

## Details

### Login message
<a id="cht-001"></a>

Status: ✅ Recreated · Year: mixed · Reference: `CHT-001`

- **What the server has:** On login, word for word as filmed: '[Bread]Welcome to join us.you must down our MQP PATCH in the web `http://amdwow.com` and if you have no talent points you must find the NPC''WOW HELPER TRAINER''and chick reset talent points'.
- **Sources:** [video YjZK_GkoIlQ](https://www.youtube.com/watch?v=YjZK_GkoIlQ)<br>[video iZcW_-0s3uc](https://www.youtube.com/watch?v=iZcW_-0s3uc)

### Patch reminder
<a id="cht-002"></a>

Status: ❓ Best guess · Year: 2012 · Reference: `CHT-002`

- **What the server has:** 'new mpq patch out pls download again from amdwow.com' is announced every 15 minutes.
- **What is missing or uncertain:** The line is filmed; that it was an automatic announcement comes from a former player's memory, and the 15-minute repeat is our pick.
- **What would settle it:** Footage showing the line repeat, with times.
- **Sources:** [video WhGd1ekhk9Y at 0:36](https://www.youtube.com/watch?v=WhGd1ekhk9Y&t=36s)
- **Help:** [report evidence for CHT-002](https://github.com/bogiops/amdwow/issues/new?template=gap-report.yml&title=%5BCHT-002%5D+Patch+reminder&row=CHT-002)

### Staff announcements and kicks
<a id="cht-003"></a>

Status: 🔶 Very likely · Year: 2012 · Reference: `CHT-003`

- **What the server has:** Staff talk to everyone with '[Staff][Name]: text' lines (also in the middle of the screen), as in the original's server code and a 2012 screenshot. A kick shows 'GM: X was kicked from the server by Y. Reason: Z' to everyone. Staff names may use mixed case (like BlackZee); players' names cannot.
- **What is missing or uncertain:** The kick line comes from the original server code; no kick was filmed.
- **What would settle it:** Footage of a kick message.
- **Sources:** src ArcEmu Level1.cpp (2010-12 and 2012-04)<br>screenshot: 2012 staff announcement screenshots
- **Help:** [report evidence for CHT-003](https://github.com/bogiops/amdwow/issues/new?template=gap-report.yml&title=%5BCHT-003%5D+Staff+announcements+and+kicks&row=CHT-003)

### .st (back to your starting place)
<a id="cht-004"></a>

Status: 🔶 Very likely · Year: mixed · Reference: `CHT-004`

- **What the server has:** Type .st to go back to your faction's hub: 'Telporting &lt;name&gt; to &lt;race&gt; starting location.' It also brings you back to life if you are dead, and does not work in combat, battlegrounds or arenas. See [Teleports](teleports-wow-helper-and-magic-stone.md).
- **What is missing or uncertain:** The videos show the message, not where the player lands. That ours also revives is not filmed.
- **What would settle it:** A clip of .st that shows where the player arrives.
- **Sources:** [video YjZK_GkoIlQ at 2:16](https://www.youtube.com/watch?v=YjZK_GkoIlQ&t=136s)<br>[video BptlExVIbVQ at 4:47](https://www.youtube.com/watch?v=BptlExVIbVQ&t=287s)
- **Help:** [report evidence for CHT-004](https://github.com/bogiops/amdwow/issues/new?template=gap-report.yml&title=%5BCHT-004%5D+.st+%28back+to+your+starting+place%29&row=CHT-004)

### .vip, .wppoint, .dps, .cb and .amdwow damage
<a id="cht-005"></a>

Status: ➕ New addition · Year: n/a · Reference: `CHT-005`

- **What the server has:** Helper commands added for players: .vip shows your VIP level, .wppoint your WP.point, .dps your damage since .dps reset, .cb the City Battle's state, and .amdwow damage the damage rules in force.
- **Sources:** n/a
- **Help:** [report evidence for CHT-005](https://github.com/bogiops/amdwow/issues/new?template=gap-report.yml&title=%5BCHT-005%5D+.vip%2C+.wppoint%2C+.dps%2C+.cb+and+.amdwow+damage&row=CHT-005)

### Logs of play, off unless switched on
<a id="cht-006"></a>

Status: ➕ New addition · Year: n/a · Reference: `CHT-006`

- **What the server has:** As released, the server keeps no record of your play beyond its ordinary server log. Whoever runs it can switch on two logs, both files on the server with character names: one of arena matches (positions, health and casts) and one of fights and deaths in the open world. Neither keeps what you write in chat. If the server crashes on Linux, it also writes a crash report on the server, which can happen to hold pieces of text from its memory, such as names or chat. They are an addition: nothing like it is known from the original.
- **Sources:** n/a
- **Help:** [report evidence for CHT-006](https://github.com/bogiops/amdwow/issues/new?template=gap-report.yml&title=%5BCHT-006%5D+Logs+of+play%2C+off+unless+switched+on&row=CHT-006)

### AMDWoW Tools, a window for game masters
<a id="cht-007"></a>

Status: ➕ New addition · Year: n/a · Reference: `CHT-007`

- **What the server has:** An optional addon for game masters: its buttons type the server's commands for you, to look up a character, help a player, moderate, set VIP and finish a character's talents, gear, gems and enchants. A normal player does not need it and gets nothing from it. It is an addition: nothing like it is known from the original.
- **Sources:** n/a
- **Help:** [report evidence for CHT-007](https://github.com/bogiops/amdwow/issues/new?template=gap-report.yml&title=%5BCHT-007%5D+AMDWoW+Tools%2C+a+window+for+game+masters&row=CHT-007)

