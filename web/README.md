# AMDWoW website (Windows and Linux)

1. Install Python 3.10 or newer (on Windows from python.org).
2. Set up and start the game server once, so its databases exist.
3. Run `start.bat` (Windows) or `./start.sh` (Linux). The first time it asks for the database root password, once,
   to make the website's own database user. The website itself never logs in as root.
   This also works with the database in Docker. If pages say the database is not reachable although the game server
   runs, run it again: `.venv/bin/python db_setup.py` (Windows: `.venv\Scripts\python db_setup.py`).
4. Open http://127.0.0.1:8088.

Settings go in `.config/amdwow/web.env` in your home folder, one `NAME=value` per line, for example
`AMDWEB_REALMLIST=your.server.address` (shown to players), `AMDWEB_DB_HOST` and `AMDWEB_DB_PORT`. If the database is on
another computer, set `AMDWEB_DB_HOST` before the first start; the root account must be allowed to log in from here.

The site answers only on this computer. To open it, set the environment variable `AMDWEB_LISTEN=0.0.0.0:8088`, and
first put a reverse proxy with HTTPS in front of it: the site speaks plain HTTP, and anyone who registers gets VIP and
items free. Behind a proxy set `AMDWEB_TRUSTED_PROXY` to its address (`127.0.0.1` on the same computer), or the limits
on logins, registrations and votes count all visitors as one (300 wrong passwords then lock the login for everybody
for 15 minutes). nginx needs `proxy_set_header X-Forwarded-For $remote_addr;`, or visitors can choose their own
address; Caddy does this by itself.
