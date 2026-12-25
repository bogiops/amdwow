# Credits and third-party material

## Server software

| Part | Project | Licence |
| --- | --- | --- |
| Game server | [AzerothCore](https://www.azerothcore.org/), in the [mod-playerbots fork](https://github.com/mod-playerbots/azerothcore-wotlk), commit 020e207d73eb66a1b69abce654df262aba905259 | GPL v2 or later; some files AGPL v3 or later (listed below) |
| Player bots | [mod-playerbots](https://github.com/mod-playerbots/mod-playerbots), commit 43b4ac6485330712854280fb476ba8fbf5188350, building on ike3's and CMaNGOS playerbots | GPL v2 or later |
| Our changes | AMDWoW patches, `modules/mod-amdwow`, scripts and website code | GPL v2 or later (the copied ArcEmu routine noted below: AGPL v3) |

The files changed by our patches were modified by the AMDWoW project in December 2026.
The authors are listed in each project's `AUTHORS` / `AUTHORS.md` file and git history. AzerothCore descends from MaNGOS,
ScriptDev2, TrinityCore and SunwellCore. Third-party libraries in the core's `deps/` folder keep their own licences.

Licence texts: [GPL v2](licenses/GPL-2.0.txt), [GPL v3](licenses/GPL-3.0.txt), [AGPL v3](licenses/AGPL-3.0.txt).

### Core files under AGPL v3 or later (none of them is changed by our patches)

- `src/server/game/Entities/Creature/Trainer.cpp`
- `src/server/game/Entities/Creature/Trainer.h`
- `src/server/game/Server/Packets/NPCPackets.cpp`
- `src/server/game/Server/Packets/NPCPackets.h`
- `src/server/game/TC9Sidecar/AsyncTask.h`
- `src/server/game/TC9Sidecar/TC9GroupHooks.cpp`
- `src/server/game/TC9Sidecar/TC9GroupHooks.h`
- `src/server/game/TC9Sidecar/TC9GrpcHandler.cpp`
- `src/server/game/TC9Sidecar/TC9GrpcHandler.h`
- `src/server/game/TC9Sidecar/TC9GuildHooks.cpp`
- `src/server/game/TC9Sidecar/TC9GuildHooks.h`
- `src/server/game/TC9Sidecar/TC9Sidecar.cpp`
- `src/server/game/TC9Sidecar/TC9Sidecar.h`
- `src/server/scripts/EasternKingdoms/zone_ironforge.cpp`
- `src/server/scripts/Kalimdor/zone_teldrassil.cpp`

## ArcEmu

The original server ran [ArcEmu](https://github.com/arcemu/arcemu) (AGPL v3). Its source was read to reproduce the original's
behaviour; `modules/mod-amdwow` cites it in comments, and `ArcemuTimeString` in `amdwow_staff.cpp` is described there as a
byte-for-byte copy of ArcEmu's `ConvertTimeStampToString`.

## Website artwork and page design (not ours, not under the GPL)

The images in the website's `static/images` folder, and the colours and layout in `static/css/amdwow-v1.css`, come from
Internet Archive Wayback Machine captures of the original amdwow.com
(captures dated 2010-01-02 to 2012-11-03). Credit and thanks for them, and for the server this project recreates, go to the
original AMDWoW team. The pictures belong to their original owners. We do not own them, the GPL does not cover
them, and we grant no licence to them. Some may contain Blizzard Entertainment artwork. A rights holder can ask us to remove
them by opening an issue.

This project is not connected to the original AMDWoW team, nor to whoever owns the domain amdwow.com today. The server's
login text and announcements name that address only because it was the original's.

## blast.c

The client patch builder unpacks "imploded" data with a Python version of `blast.c` by Mark Adler (zlib `contrib/blast`),
under the zlib licence. It is an altered version, not the original.

## Blizzard Entertainment

World of Warcraft and its game data, names and artwork belong to Blizzard Entertainment. This project is not affiliated with
or endorsed by Blizzard. No Blizzard client files are distributed here: the client patch builder makes the patch on your computer from your
own client's data tables with rows added.

## Research sources

The recreation is based on footage and posts made by players of the original server. The videos belong to their uploaders.
We link to them as sources; no licence over them is claimed or given. Forum and news material comes from Wayback Machine
captures of amdwow.com.

| Video | Date | What it showed |
| --- | --- | --- |
| https://www.youtube.com/watch?v=XBFk_OsnipQ | 2010-05-27 | Stormwind hub tour, VIP shops |
| https://www.youtube.com/watch?v=KR1VQKwhjzQ | 2010-04-27 | VIP shopping center vendor pages |
| https://www.youtube.com/watch?v=iZcW_-0s3uc | 2011-11-03 | Vault of Archavon and shop tooltips |
| https://www.youtube.com/watch?v=f3_bkBj-54k | 2012-05-05 | Blackbox gear and tooltips |
| https://www.youtube.com/watch?v=YjZK_GkoIlQ | 2012-05 | City Battle, Vault of Archavon, chat |
| https://www.youtube.com/watch?v=wrUny5ofbcE | 2010 | Death knight fights |
| https://www.youtube.com/watch?v=ttoxNfLo7tA | 2012-05-05 | VIP update and VIP Gear Preview pages |
| https://www.youtube.com/watch?v=24b3Dc_xWlw | 2012 | VIP update vendor tooltips, Christmas and Easter gear |
| https://www.youtube.com/watch?v=hqIE0W_S1YU | 2010-10 | Arathi Basin boss loot, Luxury weapons |
| https://www.youtube.com/watch?v=xbLsOim7x2Y | 2012-05 | Arathi Basin bosses, Gold % weapons |
| https://www.youtube.com/watch?v=uliYuXj2MhQ | 2010-01 | Gold % God bow tooltip |
| https://www.youtube.com/watch?v=5Bfi5E6rk10 | 2011-10 | Gold % Sword tooltip |
| https://www.youtube.com/watch?v=x_MjKVF6tZA | 2011-09 | Durotar, zodiac bosses |
| https://www.youtube.com/watch?v=0MupWsjy0nA | 2010-10 | Vault of Archavon NO.x bosses |
| https://www.youtube.com/watch?v=YvYslwCPcXg | 2011-01-09 | Vault of Archavon NO.6 and NO.7 |
| https://www.youtube.com/watch?v=WhGd1ekhk9Y | 2012-05 | Vault of Archavon, kill feeds |
| https://www.youtube.com/watch?v=9KtUPPLnAIg | 2010-01 | Arathi Basin Christmas bosses |
| https://www.youtube.com/watch?v=H1-Rbg5BwDY | 2013-05 | Arathi Basin bosses, Headless Horseman |
| https://www.youtube.com/watch?v=XjayCTrDshA | 2010-11 | Arathi Basin, quest tracker |
| https://www.youtube.com/watch?v=Th5QzZn6QYw | 2012-01 | Gurubashi Arena fight |
| https://www.youtube.com/watch?v=6N_r4Rst1_U | 2010-01 | Gurubashi jungle |
| https://www.youtube.com/watch?v=YQcT7qgm3SI | 2010-07-25 | Doflamingo |
| https://www.youtube.com/watch?v=2Jw7MtsM7Ts | 2012-07-23 | kill feeds |
| https://www.youtube.com/watch?v=ayTK1oMSr0I | 2011-10 | kill feeds |
| https://www.youtube.com/watch?v=eA8Kal7j_ys | 2010-02-07 | VIP2 armor and weapons, Magic Stone |
| https://www.youtube.com/watch?v=rcYZZ5hLoMU | 2010-03-31 | Shattrath mall, dodge cap sheet, Walkman magic stone |
| https://www.youtube.com/watch?v=BptlExVIbVQ | 2012-05-13 | Guide to AmdWoW |
| https://www.youtube.com/watch?v=Xs37c6Yn6zI | 2012 | City Battle contested banner |
| https://www.youtube.com/watch?v=S-_uXikmnPI | 2010 | GM Island contested territory |
| https://www.youtube.com/watch?v=gY6AHPODV6g | 2011-05 | Durotar hub Christmas scenery |
| https://www.youtube.com/watch?v=ecKMsbujA5Q | 2012-05 | Death knight PvP, character sheets |
| https://www.youtube.com/watch?v=xQ4l1UoQQz8 | 2011-10-27 | Priest heals in City Battle |
| https://www.youtube.com/watch?v=aknFUkqVwEE | 2010-03 | Mage spell damage |
| https://www.youtube.com/watch?v=v4Se3HkgqGE | 2011-12 | Christmas, druid spell damage |
| https://www.youtube.com/watch?v=KwQinnKANBs | unknown | Magic rise Shirt in a bag (date unknown) |

Also used:

- https://www.youtube.com/watch?v=A7lJTzIPCpw

Other recorded sources (not YouTube):

- 2a4a32 (2010-05): Death knight combat log
- 2a4ada (2010-05): Icecrown Citadel NO.1-NO.3 BOSS
