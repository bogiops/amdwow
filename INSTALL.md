# Installing AMDWoW

These steps run the server with Docker, from a clone of this repository.

Docker on a Windows PC has not been tried yet.

## Requirements

- Docker with Docker Compose (`docker compose`).
- git and bash. On Windows, use Git Bash for every command on this page.
- A World of Warcraft 3.3.5a (build 12340) enGB client. It is not included.

### Memory and processor

With 500 bots the world server used about 4.4 GB of RAM. With 400 bots it used about 1.6 processor cores.
The database, the operating system and the first build need memory and processor time on top of that.
On Docker Desktop, check the memory limit in its settings. To use less, [lower the bot count](#fewer-bots).

### Download and disk space

| Part | Download | On disk |
| --- | --- | --- |
| Server sources | | 1 to 1.4 GB |
| Game data for the server (maps and tables) | 1.2 GB | 3.2 GB |
| Docker images (server, database) | | about 3.2 GB |

Docker also downloads build tools. The build cache takes about 19 GB (`docker builder prune` frees it, the next update then builds
from the beginning again) and the database about 2 GB. Have 35 GB free. The first build took 42 minutes on 4 processor cores.

## First start

1. In the repository folder, create the settings file:

       scripts/start.sh

2. Open `.env` and set:
   - `DOCKER_DB_ROOT_PASSWORD`: already filled with a random one. If you want your own, letters and digits only, before the first start.
   - `REALM_ADDRESS`: the address players connect to. Keep `127.0.0.1` if you play on the same computer. Use the
     computer's network address for a home network, or your public address for internet play (open TCP ports 3724 and
     8085 to this computer).

3. Start the server, with `--web` if you also want the website on port 8088:

       scripts/start.sh
       scripts/start.sh --web

The first run downloads the sources, builds the server, downloads the game data and fills the database. It takes much
longer than later starts. The bot accounts and characters are created by the server itself.

All `docker compose` commands below are run from the `build/azerothcore` folder:

    cd build/azerothcore
    docker compose ps
    docker compose logs -f ac-worldserver

The server is ready when the log shows `World Initialized`. Ctrl-C closes this log view and leaves the server running.

## Server console

    docker attach ac-worldserver

In Git Bash on Windows, type `winpty docker attach ac-worldserver`.

Type commands and press Enter. To leave the console, press **Ctrl-P, then Ctrl-Q**.

**Do not press Ctrl-C in the console: it stops the world server and disconnects everyone.**

## Create an account and make it GM

In the server console:

    account create <name> <password>
    account set gmlevel <name> 3 -1

The second line gives full GM rights on the realm. Leave it out for a normal player. Log out and in again if the
account was already online. With the website running, players can also register there.

## Set up the client

1. Build the client patch from your own game files: [client/README.md](client/README.md). On Windows, copy
   `amdwow-patch.exe` from the release into the game folder and double-click it.
2. Open `Data/enUS/realmlist.wtf` (or `enGB`) and set it to your `REALM_ADDRESS`:

       set realmlist 127.0.0.1

3. Delete the `Cache` folder, start the game and log in.

## Game master addon (optional)

`AMDTools` is a window in the game for game masters: its buttons type the chat commands for you. Players do not need it.
Copy it into your client and log in with a GM account: [client/addon/README.md](client/addon/README.md).

## Your own settings

Put them in `user.env`, in the repository folder, one per line. The first start makes the file. An update never touches it.
The name is `AC_` and the option from the server's `.conf` files in capitals, with `_` between the words:
`Playerbots.MinRandomBots` is `AC_PLAYERBOTS_MIN_RANDOM_BOTS`. What you set there wins over ours (`docker/amdwow.env`).
Apply a change with `scripts/start.sh`.

Do not edit files under `build/azerothcore/modules` or `docker/`: an update replaces them.

## Fewer bots

The server starts with 500 bots. For another number, put both lines in `user.env` and run `scripts/start.sh`:

    AC_PLAYERBOTS_MIN_RANDOM_BOTS=100
    AC_PLAYERBOTS_MAX_RANDOM_BOTS=100

To run without random bots, set `AC_PLAYERBOTS_RANDOM_BOT_AUTOLOGIN=0`.

## Back up

Run this from `build/azerothcore` while the database is running. It saves accounts, characters, the world and the bot data
into one file in the repository folder:

    docker compose stop -t 120 ac-worldserver ac-authserver
    docker compose exec -T ac-database sh -c 'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" exec mysqldump -uroot --single-transaction --routines --triggers --events --databases acore_auth acore_characters acore_world acore_playerbots' > ../../backup-$(date +%Y%m%d-%H%M).sql
    docker compose start ac-worldserver ac-authserver

Check that the file is not empty and ends with a `Dump completed` line. Keep a copy on another disk, together with your
`.env` file. The backup holds account data, so do not share it or commit it.

If you use the website, its votes and orders are not in the database. Copy them too:

    docker compose cp amdwow-web:/app/data ../../backup-web

To restore a backup, replacing what is in the database now:

    docker compose stop -t 120 ac-worldserver ac-authserver
    docker compose exec -T ac-database sh -c 'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" exec mysql -uroot' < ../../backup-YYYYMMDD-HHMM.sql
    docker compose start ac-worldserver ac-authserver

## Update

In the repository folder:

    git pull
    scripts/update.sh

`update.sh` gets the new sources and builds them while the old server keeps running. Then it stops the server, saves a
backup of the database in `backups/`, adds the new database changes and starts again. Accounts, characters, your
database password, `.env`, `user.env` and the website's data stay. Then build the client patch again with the new
release's patch builder.

`scripts/start.sh` refuses to run while the downloaded files are newer than the installed server.

**If it stops halfway** (power cut, closed window, full disk, an error), run `scripts/update.sh` again. Until it finishes
the server may be down, or still the old one. A database change that did not finish is done again from its start.

**To go back** to the version you had, restore the backup the update made, then build the old files. Take the oldest
`backups/before-update-...sql` of this update: a later one may hold a half-updated database.

    cd build/azerothcore
    docker compose --profile web stop -t 120 ac-worldserver ac-authserver amdwow-web
    docker compose exec -T ac-database sh -c 'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" exec mysql -uroot' < ../../backups/before-update-YYYYMMDD-HHMMSS.sql
    cd ../..
    git checkout v1.0.0        # the version you had
    rm build/installed
    scripts/start.sh           # add --web if you use the website

Anything played since the backup is lost. Later, `git checkout master` returns to the newest release.

Backups are not deleted for you. Each holds the whole database, several hundred MB.

## Stop and start

Type `saveall` in the server console, leave it with Ctrl-P, Ctrl-Q, then:

    cd build/azerothcore
    docker compose --profile web stop -t 120

To start again without rebuilding:

    docker compose start

If you use the website, start with `docker compose --profile web start`.

**Never run `docker compose down -v`: `-v` deletes the database, with every account and character, and the game data.**
