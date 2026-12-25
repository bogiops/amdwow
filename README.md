# AMDWoW

![The Horde hub at sunset](docs/images/horde-hub.jpg)

A tribute recreation of AMDWoW, a World of Warcraft 3.3.5a fun server with 5000% attributes (2009-2013), built on
[AzerothCore](https://www.azerothcore.org/) with [mod-playerbots](https://github.com/mod-playerbots/mod-playerbots).
The realm is **3.3.5Four-5000%ATTRIBUTES**, a PvP realm.

![The Stormwind hub on the bridge to the city](docs/images/stormwind-gate.jpg)

## What is on the server

- **A fast start.** New characters begin at level 75 with 99 gold, at the Horde hub outside Orgrimmar or the
  Alliance hub in Stormwind. The WOW HELPER (the Lich King) resets talents for free, teaches riding, weapon skills
  and professions, and teleports you to cities, instances and the server's own places.
- **Starter quests** from Fresher Mission: mounts, bags, and the LEVEL 70 TASK that takes you to 80.
- **Much bigger numbers.** Spells and weapon hits do about 8 times their normal damage, and items carry huge
  Stamina and armor.
- **Gear to chase:** free Tier 7, Extreme T7 and T9 ladders, strengthened T10, Christmas and Easter Day gear, VIP
  weapons, Zodiac, Ares, Angel and Destroy weapons, custom jewelry, cloaks, gems and enchants.
- **Custom bosses** in the Vault of Archavon, Icecrown Citadel, Dragon's Den, Durnholde Keep, the Sky Instance, the
  Dragon Wastes, Gurubashi Arena, Arathi Basin and Wintergrasp.
- **WP.point**, the server's own currency: earned for time online, from Score plates and from player kills.
- **VIP 1 to 6** for the whole account: extra talent points, more drops and honor, and a VIP package. Nothing is
  charged.
- **City Battle** every hour at Mirage Raceway in Thousand Needles: claim the flag and hold it for 10 minutes. Each
  online player of the winning side gets 1000 gold, 50 arena points and 100 honor. The losing side loses 1000 gold,
  10 arena points and 100 honor.
- **About 500 bots**, computer-controlled players who fight in world PvP, battlegrounds, arenas and the City Battle,
  join groups, trade and chat. They are new in this recreation: the original had only real players.

The [player guide](docs/recreation/PLAYER_GUIDE.md) covers your first day; the
[recreation index](docs/recreation/README.md) lists every feature and how closely it matches the original.

## Screenshots

| | |
| --- | --- |
| ![The Shattrath hub](docs/images/shattrath-hub.jpg)<br>The Shattrath hub | ![The shops on GM Island](docs/images/gm-island.jpg)<br>The shops on GM Island |
| ![A mass fight at the Mirage Raceway](docs/images/raceway-battle.jpg)<br>A mass fight at the Mirage Raceway | ![A boss fight in the Gurubashi Arena](docs/images/arena-boss.jpg)<br>A boss fight in the Gurubashi Arena |
| ![The first boss of the Vault of Archavon](docs/images/voa-boss.jpg)<br>The first boss of the Vault of Archavon | |

| <img src="docs/images/portrait-death-knight.jpg" alt="Death Knight with Ares Authority in both hands" width="160"> | <img src="docs/images/portrait-rogue.jpg" alt="Rogue with Angel daggers" width="160"> | <img src="docs/images/portrait-mage.jpg" alt="Mage with the Malygos staff" width="160"> | <img src="docs/images/portrait-warrior.jpg" alt="Warrior with a Destroy sword and shield" width="160"> | <img src="docs/images/portrait-hunter.jpg" alt="Hunter in the vip9 dream set" width="160"> |
| :---: | :---: | :---: | :---: | :---: |
| Death Knight with Ares Authority in both hands | Rogue with Angel daggers | Mage with the Malygos staff | Warrior with a Destroy sword and shield | Hunter in the vip9 dream set |

## Quick start (Docker or Podman, Linux)

    git clone https://github.com/bogiops/amdwow.git && cd amdwow
    scripts/start.sh          # first run creates .env with a random database password: set your server address in it
    scripts/start.sh          # builds and starts everything (the first build takes a long while)
    scripts/start.sh --web    # same, plus the website on http://127.0.0.1:8088

A newer release: `git pull`, then `scripts/update.sh`. It keeps accounts, characters and settings
([INSTALL.md](INSTALL.md#update)). The steps from an empty machine are in [INSTALL.md](INSTALL.md).

Create your account in the world server console (`docker attach ac-worldserver`; leave with Ctrl+P, Ctrl+Q):

    account create <name> <password>
    account set gmlevel <name> 3 -1

Players can also register on the website.

## Website

With Docker or Podman, `scripts/start.sh --web` starts it. It answers only on the computer it runs on. It uses its own
database user with just the rights it needs and a random password made at the first start, and its data (vote and order
history) is kept in the volume `amdwow-web-data`.

Without Docker: unpack `amdwow-website.zip` and run `start.bat` (Windows) or `./start.sh` (Linux); its `README.md` has
the steps. It uses the same limited database user with a random password.

To open it to other people, set `WEB_BIND=0.0.0.0` in `.env` and run `scripts/start.sh --web` again. **Before you do:**

- Put a reverse proxy with HTTPS in front of it (Caddy or nginx). The site itself speaks plain HTTP, so passwords would
  travel unencrypted. With a proxy on the same computer you can leave `WEB_BIND` as it is.
- Use a long random `DOCKER_DB_ROOT_PASSWORD`, and leave `DOCKER_DB_EXTERNAL_PORT=127.0.0.1:3306` so the database
  is not reachable from outside.
- Know that anyone who can register gets VIP and items free.
- With the proxy, set `WEB_TRUSTED_PROXY=*` in `.env` while `WEB_BIND` stays `127.0.0.1` (only the proxy can reach the
  site then). Without it the limits on logins, registrations and votes count all visitors as one. nginx needs
  `proxy_set_header X-Forwarded-For $remote_addr;`, or visitors can choose their own address (Caddy does this itself).

## Prebuilt servers

Each release has Windows and Linux server packages, the website and the client patch builder.
See [Releases](https://github.com/bogiops/amdwow/releases).
How to install and update them: [package/PACKAGE.md](package/PACKAGE.md) (also inside each package).

## Client

You need your own English 3.3.5a (build 12340) client. A small program builds the client patch from your own game files:
on Windows, put `amdwow-patch.exe` into the game folder and double-click it. See [client/README.md](client/README.md).

## Commands

Players:

| Command | What it does |
| --- | --- |
| `.st` | Back to your faction's hub, also when dead. Not in combat, battlegrounds or arenas |
| `.vip` | Shows your VIP level |
| `.wppoint` | Shows your WP.point |
| `.dps` / `.dps reset` | Your damage since the last reset / start again |
| `.cb` | The state of the City Battle |

Game masters:

| Command | What it does |
| --- | --- |
| `.vip set <character> <1-6>` | Gives the character a VIP package; raises the account's VIP level if it was lower |
| `.vip setaccount <character> <0-6>` | Sets the account's VIP level exactly |
| `.vip kit <1-6>` | Gives the VIP package items to the selected player or yourself |
| `.wppoint add <character> <amount>` | Adds WP.point (a negative amount takes some away) |
| `.grant vip <character> <1-6>` | Queues a VIP level, collected on the Gem's [Get items online] |
| `.grant item <character> <item> [count]` / `.grant wp <character> <amount>` / `.grant vote <character> [count]` | Queues items, WP.point or vote rewards the same way |
| `.grant list <character>` | Shows what is still waiting |
| `.cb start` / `.cb end` | Starts the City Battle in one minute / ends the running one |
| `.worldpvp raid horde` or `alliance` | Sends that side's bots to raid the other hub; `.worldpvp stop` ends it |
| `.announce <text>` / `.wannounce <text>` / `.gmannounce <text>` | Staff message in chat / in the middle of the screen / to staff only |
| `.kick [name] [reason]` | Kicks a player and tells everyone why |
| `.amdname <character> <NewName>` | Gives an offline character a mixed-case staff name |
| `.hub help` | Tools for placing NPCs and objects |
| `.amdwow damage reload` | Reloads the damage settings from the database |

## Game master addon

`AMDWoW Tools` is an optional addon that puts the game master commands in one window: players and profiles, items,
teleports, events, bots and the server. See [client/addon/README.md](client/addon/README.md) to install it. Some buttons
in the pictures, such as **Report a bug**, stay hidden on a server without the command behind them.

| | |
| --- | --- |
| ![Home](docs/images/addon-home.jpg)<br>Home | ![A player's profile and gear](docs/images/addon-profile.jpg)<br>A player's profile and gear |
| ![Give items](docs/images/addon-give-items.jpg)<br>Give items | ![My GM modes](docs/images/addon-gm-modes.jpg)<br>My GM modes |

## Building from source

`scripts/fetch-sources.sh` fetches AzerothCore and mod-playerbots at the commits in `versions.env`, applies
`patches/` and adds `modules/mod-amdwow`. The result in `build/azerothcore` builds like any AzerothCore server.
The workflows in `.github/workflows/` show the exact steps for Linux and Windows.

## More

[Install help](INSTALL.md) · [player guide](docs/recreation/PLAYER_GUIDE.md) · [changes](CHANGELOG.md) · [security](SECURITY.md) · [credits](CREDITS.md)

## Thanks and disclaimer

The website's pictures and page design are the work of the original AMDWoW team and belong to their original owners; our
licence does not cover them ([credits](CREDITS.md)). This project is not connected to that team, nor to whoever owns the
domain amdwow.com today. The server's messages name that address only because it was the original's.

## License

GNU GPL v2, like AzerothCore and mod-playerbots. A few core files and one routine copied from ArcEmu are under the GNU
AGPL v3 ([credits](CREDITS.md)). World of Warcraft is a trademark of Blizzard Entertainment;
this project is not affiliated with Blizzard and ships no Blizzard client files.
