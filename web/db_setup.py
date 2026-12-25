#!/usr/bin/env python3
"""Makes the website's own database user, with only the rights app.py needs and a random password.

Run once on the computer with the database, after the server has started at least once (the tables must exist):
    python db_setup.py                      asks for the database root password
The password of the new user is kept in data/db_password, where the website reads it. Running it again keeps the
password and sets the rights afresh. Docker runs this by itself (service amdwow-web-db).
"""
import argparse
import getpass
import os
import secrets
import sys
import time
from pathlib import Path

import pymysql

USER = "amdwow_web"
# (rights, table): everything web/app.py reads and writes, nothing else
GRANTS = [
    ("SELECT (id, username, salt, verifier, locked), INSERT (username, salt, verifier, email, reg_mail, joindate, "
     "last_ip, expansion), UPDATE (salt, verifier)", "{auth}.account"),
    ("SELECT", "{auth}.account_banned"),
    ("SELECT", "{auth}.realmlist"),
    ("SELECT, UPDATE (map, zone, position_x, position_y, position_z, instance_id, transguid, trans_x, trans_y, "
     "trans_z, trans_o, taxi_path)", "{chars}.characters"),
    ("SELECT", "{chars}.character_homebind"),
    ("SELECT", "{chars}.amdwow_vip"),
    ("SELECT", "{chars}.amdwow_vip_char"),
    ("SELECT", "{chars}.amdwow_vip_package_char"),
    ("SELECT", "{chars}.amdwow_kill_rank"),
    ("SELECT, INSERT", "{chars}.amdwow_grant"),
    ("SELECT", "{world}.item_template"),
]


def password(path, mode):
    """The password to set, and the file it is in for now. A new one stays in <name>.new until the database has it: the
    website and the start scripts only look at <name>, so a failed run (wrong root password, database off) is tried again."""
    if path.exists() and path.read_text().strip():
        os.chmod(path, mode)
        return path.read_text().strip(), path
    path.parent.mkdir(parents=True, exist_ok=True)
    new = path.with_name(path.name + ".new")
    if not new.exists() or not new.read_text().strip():
        new.touch(mode=0o600)
        new.write_text(secrets.token_hex(24))
    os.chmod(new, mode)
    return new.read_text().strip(), new


LOOPBACK = ("localhost", "127.0.0.1", "::1")


def user_hosts(cursor, host):
    """Where the new user may log in from. For a database on this computer: from this computer only, unless the database
    does not see it that way (a database in Docker or behind NAT sees another address, which can change at a restart)."""
    if host in LOOPBACK:
        cursor.execute("SELECT SUBSTRING_INDEX(USER(), '@', -1)")   # where the database sees this login coming from
        if cursor.fetchone()[0] in LOOPBACK:
            return list(LOOPBACK)
    return ["%"]


def apply(a, pw):
    db = pymysql.connect(host=a.host, port=a.port, user=a.admin, password=a.admin_password, connect_timeout=5, autocommit=True)
    with db, db.cursor() as c:
        for host in user_hosts(c, a.host):
            who = (USER, host)
            c.execute("CREATE USER IF NOT EXISTS %s@%s IDENTIFIED BY %s", (*who, pw))
            c.execute("ALTER USER %s@%s IDENTIFIED BY %s", (*who, pw))
            c.execute("REVOKE ALL PRIVILEGES, GRANT OPTION FROM %s@%s", who)
            for rights, table in GRANTS:
                table = table.format(auth=a.auth_db, chars=a.char_db, world=a.world_db)
                c.execute(f"GRANT {rights} ON {table} TO %s@%s", who)


def settings():
    """The website's own settings (web.env, then the environment), so both look for the same database."""
    env = {}
    f = Path(os.environ.get("AMDWEB_ENV", "~/.config/amdwow/web.env")).expanduser()
    if f.exists():
        for line in f.read_text().splitlines():
            if "=" in line and not line.lstrip().startswith("#"):
                k, v = line.split("=", 1)
                env[k.strip()] = v.strip()
    env.update(os.environ)
    return env


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = settings()
    p.add_argument("--host", default=s.get("AMDWEB_DB_HOST", "127.0.0.1"))
    p.add_argument("--port", type=int, default=int(s.get("AMDWEB_DB_PORT", "3306")))
    p.add_argument("--admin", default="root", help="database account that may create users (default root)")
    p.add_argument("--password-file", type=Path, default=Path(__file__).resolve().parent / "data" / "db_password")
    p.add_argument("--file-mode", type=lambda s: int(s, 8), default=0o600)
    p.add_argument("--wait", type=int, default=0, help="keep trying for this many seconds")
    p.add_argument("--auth-db", default=s.get("AMDWEB_AUTH_DB", "acore_auth"))
    p.add_argument("--char-db", default=s.get("AMDWEB_CHAR_DB", "acore_characters"))
    p.add_argument("--world-db", default=s.get("AMDWEB_WORLD_DB", "acore_world"))
    a = p.parse_args()
    a.admin_password = os.environ.get("AMDWEB_ADMIN_PASS") or getpass.getpass(f"Database password of {a.admin}: ")
    pw, held_in = password(a.password_file, a.file_mode)
    end = time.time() + a.wait
    while True:
        try:
            apply(a, pw)
            break
        except pymysql.err.MySQLError as e:
            if time.time() >= end:
                sys.exit(f"Could not make the website's database user: {e}")
            time.sleep(5)
    if held_in != a.password_file:
        held_in.replace(a.password_file)
    print("The website's database user is ready.")


if __name__ == "__main__":
    main()
