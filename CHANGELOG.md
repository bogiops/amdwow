# Changelog

## 1.0.0

First release: a tribute recreation of the AMDWoW 3.3.5a fun server (PvP realm, 5000% attributes).

- **Start**: level 75 characters, hubs outside Orgrimmar and in Stormwind, starter quests, free Tier 7.
- **Helpers**: the WOW HELPER and the magic stones for teleports, training, talent reset, bank and WP.point.
- **Gear**: Extreme T7 and T9, Strengthen T10, Christmas and Easter gear, VIP and top-end weapons, jewelry, cloaks and gems.
- **VIP**: levels 1 to 6 with their armor, weapons and bonuses.
- **Bosses**: custom bosses in the Vault of Archavon, Icecrown Citadel, Dragon's Den, Durnholde Keep, the Sky Instance, the Dragon Wastes, Gurubashi, Arathi Basin and Wintergrasp.
- **PvP**: City Battle, hub fights, duels and gladiator set vendors.
- **Combat**: the server's own damage, class and spec rules.
- **Bots**: computer-controlled players fill the world (new in this recreation).
- **Security**: includes security fixes to the bot software.
- **Game master addon** `AMDTools` (optional): the GM commands as a window in the game.
- **Website** and **client patch builder** (enUS, enGB).

**Known issue:** rare crashes of the world server were seen on one PC during long sessions with many bots. One was traced to
that PC and not to the server, the others are still open. With Docker the server starts again by itself; with a prebuilt
server package, start it again.

**Not tested yet:** the first start of the Windows server package on a Windows PC, and Docker on a Windows PC; playing
with a real game client on a freshly installed release; running the client patch builder and the addon on Windows; and
Docker on exactly this version (it worked on an earlier one, on Linux). If the Windows package gives you trouble, run
the server with Docker instead ([INSTALL.md](INSTALL.md)).

How closely each part matches the original is listed in the [recreation index](docs/recreation/README.md). New players: see the [player guide](docs/recreation/PLAYER_GUIDE.md).
