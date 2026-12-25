# The ready-made server packages

The first start of the Windows package has not been tried on a Windows PC yet. If it gives you trouble, run the server
with Docker instead: [INSTALL.md](https://github.com/bogiops/amdwow/blob/master/INSTALL.md).

## What you need

- MySQL 8.4 (server and its command line tools). MariaDB does not work.
- A MySQL user with all rights on the `acore_*` databases, for example:

      CREATE USER 'acore'@'localhost' IDENTIFIED BY 'your password';
      GRANT ALL PRIVILEGES ON `acore\_%`.* TO 'acore'@'localhost';

- The server's game data (maps and tables): make a folder `data` in the server folder and unpack into it
  the `data.zip` of [wowgaming/client-data](https://github.com/wowgaming/client-data/releases) (version 20).
- Windows: 64-bit Windows 10 or 11, and Microsoft's
  [Visual C++ Redistributable](https://aka.ms/vs/17/release/vc_redist.x64.exe) (x64).
- Linux: Ubuntu 24.04, or the libraries it has (Boost 1.83, OpenSSL 3, the MySQL client library).

## First start

1. Unpack the package into a folder of its own.
2. Run `./amdwow.sh` (Windows: `amdwow.bat`). It makes `user.env` and stops.
3. Put the database password into `user.env`, and the address players connect to into `REALM_ADDRESS`.
   On Windows also set `MYSQL_BIN` if the MySQL tools are not found, for example
   `MYSQL_BIN=C:\Program Files\MySQL\MySQL Server 8.4\bin`.
4. Run it again. It builds the database (this takes a while) and starts the server.

## Your settings

Put them in `user.env`: `AC_` and the option from the `.conf` files in capitals, with `_` between the words
(`Playerbots.MinRandomBots` is `AC_PLAYERBOTS_MIN_RANDOM_BOTS`). They win over ours (`amdwow.env`).
For 100 bots: `AC_PLAYERBOTS_MIN_RANDOM_BOTS=100` and `AC_PLAYERBOTS_MAX_RANDOM_BOTS=100`.

## Update

1. Stop the server (`server exit` in the world server window).
2. Unpack the newer package **into the same folder**, replacing files.
3. Run `./amdwow.sh` (Windows: `amdwow.bat`).

It checks the package, saves a backup of the database in `backups/`, adds the new database changes and starts.
Accounts, characters, `user.env` and your own `.conf` files stay. Don't edit `etc/modules/playerbots.conf` (Windows: `configs`):
an update replaces it, and the package check calls a changed one damaged. Set those options in `user.env`. A database password
must not contain `;`.

**If it stops halfway**, unpack the package again if it asks for that, and run it again.

**To go back**: stop the server, restore the backup the update made (the oldest `backups/before-<version>-...sql`),

    mysql -u acore -p < backups/before-...sql

delete the file `installed-version`, unpack the older package into the folder and run it. Anything played since the
backup is lost. (In PowerShell use `cmd /c "mysql -u acore -p < backups\before-....sql"`.)
