# Client setup

You need your own World of Warcraft **3.3.5a (build 12340)** client in English (enUS or enGB). It is not included.

The server needs a client patch so its items, gems and weapon glows show properly. The patch is made from your own client's
files, so it is not part of the download: a small program builds it for you. It takes a few seconds and changes nothing else.

## 1. Build the patch

**Windows, the easy way**

1. Download `amdwow-patch.exe` from the release.
2. Copy it into your World of Warcraft folder (the one with `Wow.exe`).
3. Close the game and double-click it. It says `Done. Start the game.`

Windows may warn about a program it does not know: choose **More info**, then **Run anyway**. If you would rather not run
an .exe, use the next way.

**Windows with Python**

1. Install Python 3 from [python.org](https://www.python.org/downloads/) or the Microsoft Store.
2. Download `amdwow-patch-builder.zip` from the release and unpack it into your World of Warcraft folder.
3. Close the game and double-click `build-patch.bat`.

**Linux**

1. Download `amdwow-patch-builder.zip` from the release and unpack it anywhere.
2. Close the game and run, with your own game folder:

       sh build-patch.sh "/path/to/World of Warcraft"

The patch is written to `Data/enUS/patch-enUS-4.MPQ` (or `enGB`). The program also empties `Cache/WDB`, so item names and
looks refresh. If there already was a patch 4 of that name, it is kept once as `patch-...-4.MPQ.before-amdwow`.

## 2. Point the client at the server

Open `realmlist.wtf` in `Data/enUS` (or `enGB`) and set `set realmlist <server address>`.

## 3. Play

Start the game with `Wow.exe` and pick the realm **3.3.5Four-5000%ATTRIBUTES**.

Without the patch, custom items show as a red question mark. After a server update, run the program again.
