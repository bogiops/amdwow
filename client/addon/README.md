# AMDWoW Tools (optional, for game masters)

A window in the game for the 3.3.5a client. Every button types a chat command for you, so the server decides what you may
do. Normal players do not need it and get nothing from it.

## Install

1. Get the `AMDTools` folder: it is here, and in `amdwow-addon.zip` on the release page.
2. Copy it into your game's `Interface/AddOns/` folder, so that `Interface/AddOns/AMDTools/AMDTools.toc` exists.
3. Restart the game. Log in with a game master account and click the icon on the minimap, or type `/amd`.

To make an account a game master, see "Create an account and make it GM" in INSTALL.md.

## Good to know

- Anything that bans, resets, restarts or changes someone's rank asks first and says what it will do.
- `/amd stop` stops a running batch of commands.
- What your account may do depends on its GM rank: 1 moderates, 2 also gives items, teleports and changes characters,
  3 also restarts the server and changes ranks.
- The **Duels** page and the **Report a bug** button stay hidden on this server, and `/amd odd` only says that the
  command is missing: this server does not have the commands they use.
- The profile page on a server without `.gmprofile` shows IP address and e-mail: keep that out of screenshots.

Licence: GNU GPL version 2 or later (`AMDTools/LICENSE`). Not affiliated with or endorsed by Blizzard Entertainment.
