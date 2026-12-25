"""AMDWoW tribute website: the amdwow.com 2010-2012 look on top of the AzerothCore databases.

Real: account registration / login / password change (acore_auth.account, SRP6 salt+verifier like the authserver).
Mocked (no money, no real toplists): VIP purchase and voting. Both write characters.amdwow_grant rows that mod-amdwow
already handles: a 'vip' grant applies at the next login of a character of the account, 'vote' grants arrive as
VOTE REWARD tokens through the Gem's [Get items online]. The website's own state (vote cooldowns, order log, rate
limits) lives in a local SQLite file, so no game database schema is changed.

Run: ./start.sh or start.bat   (waitress on 127.0.0.1:8088, one process, a few threads)
"""
import hashlib
import hmac
import os
import re
import secrets
import socket
import sqlite3
import threading
import time
from contextlib import closing
from functools import wraps
from pathlib import Path

import pymysql
from flask import Flask, abort, flash, g, redirect, render_template, request, session, url_for

BASE = Path(__file__).resolve().parent


def load_env(path):
    env = {}
    p = Path(path).expanduser()
    if p.exists():
        for line in p.read_text().splitlines():
            if "=" in line and not line.lstrip().startswith("#"):
                k, v = line.split("=", 1)
                env[k.strip()] = v.strip()
    return env


CFG = {
    # The site's own database user (db_setup.py makes it, password in data/db_password); override in ~/.config/amdwow/web.env
    "AMDWEB_DB_HOST": "127.0.0.1", "AMDWEB_DB_PORT": "3306", "AMDWEB_DB_USER": "amdwow_web", "AMDWEB_DB_PASS": "",
    "AMDWEB_AUTH_DB": "acore_auth", "AMDWEB_CHAR_DB": "acore_characters", "AMDWEB_WORLD_DB": "acore_world",
    "AMDWEB_WORLD_PORT": "8085", "AMDWEB_REALMLIST": "127.0.0.1", "AMDWEB_AUTH_PORT": "3724", "AMDWEB_SECRET": "",
    "AMDWEB_WORLD_HOST": "127.0.0.1", "AMDWEB_AUTH_HOST": "127.0.0.1",   # where the status box looks for the two servers
    "AMDWEB_DB_PASS_FILE": str(BASE / "data" / "db_password"),          # read when AMDWEB_DB_PASS is empty
    "AMDWEB_SQLITE": str(BASE / "data" / "web.sqlite"),
}
CFG.update(load_env(os.environ.get("AMDWEB_ENV", "~/.config/amdwow/web.env")))
CFG.update({k: v for k, v in os.environ.items() if k.startswith("AMDWEB_")})

app = Flask(__name__)
secret_file = BASE / "data" / "secret.key"
if CFG["AMDWEB_SECRET"]:
    app.secret_key = CFG["AMDWEB_SECRET"]
else:
    secret_file.parent.mkdir(exist_ok=True)
    if not secret_file.exists():
        secret_file.write_text(secrets.token_hex(32))
        secret_file.chmod(0o600)
    app.secret_key = secret_file.read_text().strip()
app.config.update(SESSION_COOKIE_HTTPONLY=True, SESSION_COOKIE_SAMESITE="Lax", PERMANENT_SESSION_LIFETIME=7 * 24 * 3600)

AUTH, CHARS, WORLD = CFG["AMDWEB_AUTH_DB"], CFG["AMDWEB_CHAR_DB"], CFG["AMDWEB_WORLD_DB"]

# ---------------------------------------------------------------- game facts shown on the site
VIP_MAX = 6
# Prices are only shown: nothing is charged. Where each price comes from: docs/recreation/website.md.
VIP_PRICE = {1: 20, 2: 40, 3: 60, 4: 80, 5: 120, 6: 150}
# Donation weapons: chosen on the site, delivered by the Gem's [Get items online].
ITEM_LINES = [
    ("Ares", 160, [910102, 910104, 910105, 910106]),
    ("Angel", 200, [921900, 921901, 921902, 921903, 921904, 921905, 921906, 921907, 921908]),
    ("Destroy", 230, [921910, 921911, 921912, 921913, 921914, 921915, 921916, 921917]),
]
# item_template.subclass of class 2 (weapons), as the item list names them
WEAPON_TYPES = {0: "axe", 1: "axe", 2: "bow", 3: "gun", 4: "mace", 5: "mace", 6: "polearm", 7: "sword", 8: "sword", 10: "staff",
                13: "fist weapon", 15: "dagger", 18: "crossbow"}
ITEM_PRICE = {e: price for _, price, ids in ITEM_LINES for e in ids}
# vip7/vip8 jewelry sets. One set = necklace x1, Bad man card x2, two rings, one cloak by class (melee/hunter: Hopeless of
# Chilling Knight, others: Curse of Calamities Pioneer). vip1-vip6 jewelry stays earned in game.
JEWEL_PRICE = {7: 40, 8: 60}
JEWEL_MELEE = {1, 3, 4, 6}   # Warrior, Hunter, Rogue, Death Knight


def jewel_items(tier, cls):
    b = 921500 + tier * 10
    return [(b, 1), (b + 1, 2), (b + 2, 1), (b + 3, 1), (b + 5 if cls in JEWEL_MELEE else b + 4, 1)]
# What the server gives (mod-amdwow amdwow_vip.cpp TALENT_BONUS / HONOR_MULT, packages per news 6 Nov 2009).
VIP_INFO = {
    1: dict(talent=5, honor="x1", gear="vip8 set", weapon="vip4 weapon", wp=100, colour="#0080ff"),
    2: dict(talent=10, honor="x1.5", gear="vip9 set", weapon="vip5 weapon", wp=200, colour="#b48cff"),
    3: dict(talent=15, honor="x2", gear="vip10 set", weapon="Deluxe weapon", wp=300, colour="#ffa500"),
    4: dict(talent=20, honor="x3", gear="vip11 set", weapon="Need weapon", wp=400, colour="#ffa500"),
    5: dict(talent=25, honor="x4", gear="vip12 set", weapon="GOLD'S weapon", wp=500, colour="#ffa500"),
    6: dict(talent=30, honor="x5", gear="vip14 set", weapon="GOLD'S weapon", wp=600, colour="#ffa500"),
}
# The four vote buttons of the 2010-2012 home page (images/vote1-1..4.png). Mocked: no real toplist is contacted.
VOTE_SITES = {
    1: dict(name="XtremeTop100", img="vote1-1.png"),
    2: dict(name="WoW Topsites", img="vote1-2.png"),
    3: dict(name="WoW Top 100", img="vote1-3.png"),
    4: dict(name="GameSites200", img="vote1-4.png"),
}
VOTE_COOLDOWN = 12 * 3600          # "One Account At One site can only vote once Every 12Hours" (home page 2009-2012)
VOTE_TOKENS = 1                    # one VOTE REWARD (924950) per vote
RACES = {1: "Human", 2: "Orc", 3: "Dwarf", 4: "Night Elf", 5: "Undead", 6: "Tauren", 7: "Gnome", 8: "Troll", 10: "Blood Elf", 11: "Draenei"}
CLASSES = {1: "Warrior", 2: "Paladin", 3: "Hunter", 4: "Rogue", 5: "Priest", 6: "Death Knight", 7: "Shaman", 8: "Mage", 9: "Warlock", 11: "Druid"}
HORDE = {2, 5, 6, 8, 10}

# ---------------------------------------------------------------- SRP6 (same as AzerothCore's SRP6::MakeRegistrationData)
SRP_N = int("894B645E89E1535BBDAD5B8B290650530801B18EBFBF5E8FAB3C82872A3E9BB7", 16)
SRP_G = 7


def srp6_verifier(username, password, salt):
    h1 = hashlib.sha1(f"{username.upper()}:{password.upper()}".encode()).digest()
    x = int.from_bytes(hashlib.sha1(salt + h1).digest(), "little")
    return pow(SRP_G, x, SRP_N).to_bytes(32, "little")


def srp6_make(username, password):
    salt = secrets.token_bytes(32)
    return salt, srp6_verifier(username, password, salt)


# ---------------------------------------------------------------- databases
def db_password():
    if CFG["AMDWEB_DB_PASS"]:
        return CFG["AMDWEB_DB_PASS"]
    try:
        return Path(CFG["AMDWEB_DB_PASS_FILE"]).read_text().strip()
    except OSError:
        app.logger.error("No database password in %s: run db_setup.py", CFG["AMDWEB_DB_PASS_FILE"])
        raise pymysql.err.OperationalError(1045, "no database password") from None


def mysql():
    if "mysql" not in g:
        g.mysql = pymysql.connect(host=CFG["AMDWEB_DB_HOST"], port=int(CFG["AMDWEB_DB_PORT"]), user=CFG["AMDWEB_DB_USER"],
                                  password=db_password(), autocommit=True, connect_timeout=5, charset="utf8mb4",
                                  cursorclass=pymysql.cursors.DictCursor)
    return g.mysql


def q(sql, args=(), one=False):
    with mysql().cursor() as c:
        c.execute(sql, args)
        rows = c.fetchall()
    return (rows[0] if rows else None) if one else rows


def ex(sql, args=()):
    with mysql().cursor() as c:
        c.execute(sql, args)
        return c.lastrowid


def lite():
    if "lite" not in g:
        Path(CFG["AMDWEB_SQLITE"]).parent.mkdir(exist_ok=True)
        g.lite = sqlite3.connect(CFG["AMDWEB_SQLITE"], timeout=10)
        g.lite.row_factory = sqlite3.Row
        g.lite.executescript("""
            CREATE TABLE IF NOT EXISTS vote (account INTEGER, site INTEGER, ip TEXT, at INTEGER, grant_id INTEGER);
            CREATE INDEX IF NOT EXISTS vote_acc ON vote(account, site, at);
            CREATE INDEX IF NOT EXISTS vote_ip ON vote(ip, site, at);
            CREATE TABLE IF NOT EXISTS vip_order (id INTEGER PRIMARY KEY, account INTEGER, guid INTEGER, name TEXT, level INTEGER,
                                                  price INTEGER, at INTEGER, grant_id INTEGER);
            CREATE TABLE IF NOT EXISTS reg (ip TEXT, at INTEGER);
            CREATE TABLE IF NOT EXISTS used_order (nonce TEXT PRIMARY KEY);
            CREATE TABLE IF NOT EXISTS login_fail (ip TEXT, at INTEGER);
            CREATE TABLE IF NOT EXISTS captcha (id TEXT PRIMARY KEY, answer INTEGER, at INTEGER);
        """)
    return g.lite


@app.teardown_appcontext
def close_db(_):
    for k in ("mysql", "lite"):
        c = g.pop(k, None)
        if c is not None:
            try:
                c.close()
            except Exception:
                pass


def client_ip():
    return request.remote_addr or "?"


# ---------------------------------------------------------------- helpers
# Wrong passwords are counted per account and address: behind Docker's network or a proxy every visitor can have the same
# address, and one person's typing mistakes must not lock everybody out. The much higher count per address stops one
# visitor from trying a password on account after account.
FAILS_PER_ACCOUNT, FAILS_PER_ADDRESS, FAIL_WINDOW = 10, 300, 900


def fail_key(ip, account):
    return f"{ip}|{account.upper()[:32]}"


def account_as_stored(name):
    """The account's own spelling: the database matches "abc" with accents too, which must not start a fresh count."""
    r = q(f"SELECT username FROM {AUTH}.account WHERE username=%s", (name.upper(),), one=True)
    return r["username"] if r else name


def too_many_fails(db, ip, account):
    since = int(time.time()) - FAIL_WINDOW
    one = db.execute("SELECT COUNT(*) FROM login_fail WHERE ip=? AND at>?", (fail_key(ip, account), since)).fetchone()[0]
    all_ = db.execute("SELECT COUNT(*) FROM login_fail WHERE substr(ip, 1, ?)=? AND at>?", (len(ip) + 1, ip + "|", since)).fetchone()[0]
    return one >= FAILS_PER_ACCOUNT or all_ >= FAILS_PER_ADDRESS


def port_open(port, host="127.0.0.1"):
    try:
        with closing(socket.create_connection((host, int(port)), timeout=0.6)):
            return True
    except OSError:
        return False


_status_cache = {"at": 0, "data": None}


def realm_status():
    if time.time() - _status_cache["at"] < 30 and _status_cache["data"]:
        return _status_cache["data"]
    data = {"world": port_open(CFG["AMDWEB_WORLD_PORT"], CFG["AMDWEB_WORLD_HOST"]),
            "auth": port_open(CFG["AMDWEB_AUTH_PORT"], CFG["AMDWEB_AUTH_HOST"]), "realms": [], "players": 0, "bots": 0}
    try:
        data["realms"] = q(f"SELECT id, name FROM {AUTH}.realmlist ORDER BY id")
        r = q(f"""SELECT SUM(a.username NOT LIKE 'RNDBOT%%') AS players, SUM(a.username LIKE 'RNDBOT%%') AS bots
                  FROM {CHARS}.characters c JOIN {AUTH}.account a ON a.id = c.account WHERE c.online = 1""", one=True)
        data["players"], data["bots"] = int(r["players"] or 0), int(r["bots"] or 0)
    except Exception:
        pass
    _status_cache.update(at=time.time(), data=data)
    return data


@app.context_processor
def inject():
    return dict(CLASSES=CLASSES, realmlist=CFG["AMDWEB_REALMLIST"], user=session.get("user"), status=realm_status(), csrf=csrf_token(), VIP_INFO=VIP_INFO, VIP_PRICE=VIP_PRICE)


def csrf_token():
    if "csrf" not in session:
        session["csrf"] = secrets.token_hex(16)
    return session["csrf"]


def check_csrf():
    if not hmac.compare_digest(request.form.get("csrf", "").encode(), session.get("csrf", "-").encode()):
        abort(400, "Form expired, please go back and try again.")


def login_required(f):
    @wraps(f)
    def w(*a, **kw):
        if not session.get("user"):
            flash("Please log in with your game account first.", "err")
            return redirect(url_for("login", next=request.path))
        return f(*a, **kw)
    return w


def new_captcha():
    # The answer stays here: the session cookie is readable by its owner and can be sent again, so it holds only the id.
    a, b = secrets.randbelow(9) + 1, secrets.randbelow(9) + 1
    cid, db = secrets.token_hex(16), lite()
    db.execute("DELETE FROM captcha WHERE at<?", (int(time.time()) - 3600,))
    db.execute("INSERT INTO captcha VALUES (?, ?, ?)", (cid, a + b, int(time.time())))
    db.commit()
    session["captcha"] = cid
    return f"{a} + {b}"


def check_captcha():
    cid, db = session.pop("captcha", None), lite()
    if not cid:
        return False
    row_ = db.execute("SELECT answer FROM captcha WHERE id=?", (cid,)).fetchone()
    used = db.execute("DELETE FROM captcha WHERE id=?", (cid,)).rowcount   # 1 for one request only
    db.commit()
    return bool(row_) and used == 1 and request.form.get("verify", "").strip() == str(row_["answer"])


def login_stamp(verifier):
    """Changes with the password."""
    return hashlib.sha256(bytes(verifier)).hexdigest()[:24]


@app.before_request
def check_session():
    """A login ends when the password changes (here or in game), and when the account is banned or deleted."""
    user = session.get("user")
    if not user or request.endpoint == "static":
        return
    try:
        acc = q(f"SELECT verifier FROM {AUTH}.account WHERE id=%s", (user["id"],), one=True)
        banned = q(f"SELECT 1 FROM {AUTH}.account_banned WHERE id=%s AND active=1", (user["id"],), one=True)
    except pymysql.MySQLError:
        abort(503, "The game database can't be reached. Try again shortly.")
    if not acc or banned or not hmac.compare_digest(user.get("stamp", ""), login_stamp(acc["verifier"])):
        session.clear()


def plain_name(name):
    """Item name without the colour codes and the stray backslashes of the item table."""
    return re.sub(r"\\+'", "'", re.sub(r"\|c[0-9a-fA-F]{8}|\|r", "", name))


def item_names(entries):
    if not entries:
        return {}
    rows = q(f"SELECT entry, name FROM {WORLD}.item_template WHERE entry IN ({','.join(['%s'] * len(entries))})", list(entries))
    return {r["entry"]: plain_name(r["name"]) for r in rows}


def account_chars(account_id):
    rows = q(f"""SELECT guid, name, race, class, level, online FROM {CHARS}.characters
                 WHERE account=%s AND deleteInfos_Account IS NULL ORDER BY guid""", (account_id,))
    vip = {r["guid"]: r["level"] for r in q(f"SELECT v.guid, v.level FROM {CHARS}.amdwow_vip_char v JOIN {CHARS}.characters c ON c.guid=v.guid WHERE c.account=%s", (account_id,))}
    for r in rows:
        r["race_name"], r["class_name"] = RACES.get(r["race"], "?"), CLASSES.get(r["class"], "?")
        r["horde"], r["vip"] = r["race"] in HORDE, vip.get(r["guid"], 0)
    return rows


def account_vip(account_id):
    r = q(f"SELECT level FROM {CHARS}.amdwow_vip WHERE account=%s", (account_id,), one=True)
    return int(r["level"]) if r else 0


def pending_grants(account_id):
    """What still waits in game: open grants (not those of a deleted character), with the name of the character they are for."""
    return q(f"""SELECT g.kind, g.value, g.count, g.created_at, c.name AS char_name FROM {CHARS}.amdwow_grant g
                 LEFT JOIN {CHARS}.characters c ON c.guid=g.guid AND c.account=g.account AND c.deleteInfos_Account IS NULL
                 WHERE g.account=%s AND g.collected_at IS NULL AND (g.guid IS NULL OR c.guid IS NOT NULL) ORDER BY g.id""", (account_id,))


def pending_packages(account_id):
    """VIP turned on at login, but the package not yet fetched with the Gem."""
    return q(f"""SELECT c.name, v.level FROM {CHARS}.amdwow_vip_char v
                 JOIN {CHARS}.characters c ON c.guid=v.guid
                 LEFT JOIN {CHARS}.amdwow_vip_package_char p ON p.guid=v.guid AND p.level=v.level
                 WHERE c.account=%s AND c.deleteInfos_Account IS NULL AND v.level>0 AND p.guid IS NULL""", (account_id,))


def char_vip_bought(account_id, guid):
    """Highest VIP this character has or already waits for: buying that level or a lower one again gives it nothing."""
    r = q(f"""SELECT GREATEST(
                  IFNULL((SELECT level FROM {CHARS}.amdwow_vip_char WHERE guid=%s), 0),
                  IFNULL((SELECT MAX(value) FROM {CHARS}.amdwow_grant WHERE account=%s AND guid=%s AND kind='vip' AND collected_at IS NULL), 0)) AS v""",
          (guid, account_id, guid), one=True)
    return int(r["v"])


NAME_RE = re.compile(r"^[A-Za-z0-9]{3,16}$")
PASS_RE = re.compile(r"^[\x21-\x7e]{4,16}$")   # authserver limit: 16 characters
LOCAL_PATH_RE = re.compile(r"/(?![/\\])[A-Za-z0-9_\-./#?=&]*")
MAIL_RE = re.compile(r"^[^@\s]{1,64}@[^@\s]{1,190}\.[A-Za-z]{2,}$")


# ---------------------------------------------------------------- pages
@app.route("/")
def index():
    return render_template("index.html", page="main")


@app.route("/rules")
def rules():
    return render_template("rules.html", page="rules")


@app.route("/faq")
def faq():
    return render_template("faq.html", page="faq")


@app.route("/download")
def download():
    return render_template("download.html", page="download")


@app.route("/news")
def news():
    return render_template("news.html", page="news")


@app.route("/register", methods=["GET", "POST"])
def register():
    form = {}
    if request.method == "POST":
        check_csrf()
        form = {k: request.form.get(k, "").strip() for k in ("account", "email")}
        pw, pw2 = request.form.get("password", ""), request.form.get("password2", "")
        name = form["account"]
        err = None
        if request.form.get("website"):                       # honeypot
            err = "Registration failed."
        elif not check_captcha():
            err = "The verify code was wrong."
        elif not NAME_RE.fullmatch(name):
            err = "Account name: 3-16 letters or numbers."
        elif name.upper().startswith("RNDBOT"):
            # playerbots' random-bot accounts are RNDBOT<n>; the server treats every such account as a bot (no VIP gear check)
            err = "That account name is taken."
        elif not PASS_RE.fullmatch(pw):
            err = "Password: 4-16 characters, no spaces."
        elif pw != pw2:
            err = "The two passwords are not the same."
        elif pw.upper() == name.upper():
            err = "The password must not be the account name."
        elif form["email"] and (len(form["email"]) > 254 or not MAIL_RE.fullmatch(form["email"])):
            err = "That e-mail address does not look right."
        else:
            now = int(time.time())
            db = lite()
            if db.execute("SELECT COUNT(*) FROM reg WHERE ip=? AND at>?", (client_ip(), now - 3600)).fetchone()[0] >= 5:
                err = "Too many accounts from your address this hour. Try again later."
            elif q(f"SELECT id FROM {AUTH}.account WHERE username=%s", (name.upper(),), one=True):
                err = "That account name is taken."
            else:
                salt, ver = srp6_make(name, pw)
                try:
                    ex(f"""INSERT INTO {AUTH}.account (username, salt, verifier, email, reg_mail, joindate, last_ip, expansion)
                           VALUES (%s, %s, %s, %s, %s, NOW(), %s, 2)""",
                       (name.upper(), salt, ver, form["email"], form["email"], client_ip()[:15]))
                except pymysql.err.IntegrityError:
                    err = "That account name is taken."
                else:
                    db.execute("INSERT INTO reg VALUES (?, ?)", (client_ip(), now))
                    db.commit()
                    acc = q(f"SELECT id, username FROM {AUTH}.account WHERE username=%s", (name.upper(),), one=True)
                    session.clear()
                    session["user"] = {"id": acc["id"], "name": acc["username"], "stamp": login_stamp(ver)}
                    session.permanent = True
                    flash(f"Account {acc['username']} created! Set your realmlist and log in to the game with it.", "ok")
                    return redirect(url_for("account"))
        if err:
            flash(err, "err")
    return render_template("register.html", page="register", form=form, captcha=new_captcha())


def verify_login(name, pw):
    acc = q(f"SELECT id, username, salt, verifier, locked FROM {AUTH}.account WHERE username=%s", (name.upper(),), one=True)
    if not acc or not hmac.compare_digest(srp6_verifier(acc["username"], pw, bytes(acc["salt"])), bytes(acc["verifier"])):
        return None
    return acc


@app.route("/login", methods=["GET", "POST"])
def login():
    if request.method == "POST":
        check_csrf()
        now, ip = int(time.time()), client_ip()
        db = lite()
        account_name = account_as_stored(request.form.get("account", "").strip())
        if too_many_fails(db, ip, account_name):
            flash("Too many wrong logins. Wait 15 minutes.", "err")
        else:
            acc = verify_login(account_name, request.form.get("password", ""))
            if not acc:
                db.execute("INSERT INTO login_fail VALUES (?, ?)", (fail_key(ip, account_name), now))
                db.commit()
                flash("Wrong account name or password.", "err")
            elif q(f"SELECT 1 FROM {AUTH}.account_banned WHERE id=%s AND active=1", (acc["id"],), one=True):
                flash("This account is banned.", "err")
            else:
                session.clear()
                session["user"] = {"id": acc["id"], "name": acc["username"], "stamp": login_stamp(acc["verifier"])}
                session.permanent = True
                nxt = request.args.get("next", "")
                return redirect(nxt if LOCAL_PATH_RE.fullmatch(nxt) else url_for("account"))
    return render_template("login.html", page="login")


@app.route("/logout", methods=["POST"])
def logout():
    check_csrf()
    session.clear()
    return redirect(url_for("index"))


@app.route("/account")
@login_required
def account():
    uid = session["user"]["id"]
    grants = pending_grants(uid)
    return render_template("account.html", page="account", chars=account_chars(uid), vip=account_vip(uid), grants=grants,
                           packages=pending_packages(uid), item_names=item_names({g_["value"] for g_ in grants if g_["kind"] == "item"}))


@app.route("/account/password", methods=["GET", "POST"])
@login_required
def change_password():
    if request.method == "POST":
        check_csrf()
        name = session["user"]["name"]
        old, new, new2 = request.form.get("old", ""), request.form.get("new", ""), request.form.get("new2", "")
        now, ip = int(time.time()), client_ip()
        db = lite()
        # same limit as the login form, or a borrowed session could guess the old password without end
        if too_many_fails(db, ip, name):
            flash("Too many wrong logins. Wait 15 minutes.", "err")
        elif not verify_login(name, old):
            db.execute("INSERT INTO login_fail VALUES (?, ?)", (fail_key(ip, name), now))
            db.commit()
            flash("Your current password is wrong.", "err")
        elif not PASS_RE.fullmatch(new):
            flash("New password: 4-16 characters, no spaces.", "err")
        elif new != new2:
            flash("The two new passwords are not the same.", "err")
        elif new.upper() == name.upper():
            flash("The password must not be the account name.", "err")
        else:
            salt, ver = srp6_make(name, new)
            ex(f"UPDATE {AUTH}.account SET salt=%s, verifier=%s WHERE id=%s", (salt, ver, session["user"]["id"]))
            session["user"] = dict(session["user"], stamp=login_stamp(ver))
            flash("Password changed. Use the new one in the game.", "ok")
            return redirect(url_for("account"))
    return render_template("password.html", page="account")


# ---- BUY ITEMS & VIP (mock checkout)
@app.route("/donate")
def donate():
    chars, vip = [], 0
    if session.get("user"):
        uid = session["user"]["id"]
        chars, vip = account_chars(uid), account_vip(uid)
    return render_template("donate.html", page="donate", chars=chars, vip=vip, lines=shop_items(), jewel=JEWEL_PRICE)


# ---- the shop: everything is sold on /donate
@app.route("/shop")
@app.route("/shop/<path:_rest>")
def shop(_rest=None):
    return redirect(url_for("donate"))


_items_cache = {"at": 0, "rows": None}


def shop_items():
    """The ITEM_LINES with names/slots read from the world DB (cached 10 min)."""
    if _items_cache["rows"] is None or time.time() - _items_cache["at"] > 600:
        ids = list(ITEM_PRICE)
        found = {r["entry"]: r for r in q(f"SELECT entry, name, subclass, InventoryType FROM {WORLD}.item_template "
                                            f"WHERE entry IN ({','.join(['%s'] * len(ids))})", ids)}
        slot = {13: "One-Hand", 17: "Two-Hand", 15: "Ranged", 21: "Main Hand", 22: "Off Hand", 26: "Ranged"}
        rows = []
        for line, price, entries in ITEM_LINES:
            items = [dict(entry=e, name=plain_name(found[e]["name"]), slot=slot.get(found[e]["InventoryType"], ""),
                          kind=weapon_kind(found[e]["InventoryType"], found[e]["subclass"]), price=price) for e in entries if e in found]
            rows.append(dict(line=line, price=price, weapons=items))
        _items_cache.update(at=time.time(), rows=rows)
    return _items_cache["rows"]


def weapon_kind(inventory_type, subclass):
    """"one-hand sword", "two-hand staff", "dagger", "bow"..."""
    name = WEAPON_TYPES.get(subclass, "weapon")
    if inventory_type in (13, 21, 22) and name != "dagger":
        return f"one-hand {name}"
    return f"two-hand {name}" if inventory_type == 17 else name


def item_name(entry):
    return next((i["name"] for l in shop_items() for i in l["weapons"] if i["entry"] == entry), str(entry))


def _own_char(guid):
    return q(f"SELECT guid, name, level, online FROM {CHARS}.characters WHERE guid=%s AND account=%s AND deleteInfos_Account IS NULL",
             (guid, session["user"]["id"]), one=True)


@app.route("/donate/checkout", methods=["POST"])
@login_required
def donate_checkout():
    check_csrf()
    try:
        level, guid = int(request.form.get("level", 0)), int(request.form.get("guid", 0))
    except ValueError:
        abort(400)
    ch = _own_char(guid)
    cls = request.form.get("cls", type=int)
    if level not in VIP_PRICE or not ch or (cls and q(f"SELECT class FROM {CHARS}.characters WHERE guid=%s", (guid,), one=True)["class"] != cls):
        flash("Pick one of your characters and a VIP level.", "err")
        return redirect(url_for("donate"))
    have = char_vip_bought(session["user"]["id"], guid)
    if level <= have:
        flash(f"{ch['name']} already has VIP{have}. That level or a lower one gives this character nothing: pick a higher level or another character.", "err")
        return redirect(url_for("donate"))
    session["order"] = {"level": level, "guid": guid, "nonce": secrets.token_hex(8)}
    return render_template("checkout.html", page="donate", ch=ch, level=level, price=VIP_PRICE[level], info=VIP_INFO[level],
                           vip=account_vip(session["user"]["id"]), nonce=session["order"]["nonce"])


@app.route("/donate/item", methods=["POST"])
@login_required
def donate_item_checkout():
    check_csrf()
    entry, guid = request.form.get("item", 0, type=int), request.form.get("guid", 0, type=int)
    qty = request.form.get("qty", 1, type=int)
    ch = _own_char(guid)
    one_hand = next((i["slot"] == "One-Hand" for l in shop_items() for i in l["weapons"] if i["entry"] == entry), False)
    if qty == 2 and not one_hand:
        flash("Only one-hand weapons can be bought 2 at a time (one for each hand).", "err")
        return redirect(url_for("donate") + "#items")
    if entry not in ITEM_PRICE or not ch or qty not in (1, 2):
        flash("Pick one of your characters and an item.", "err")
        return redirect(url_for("donate") + "#items")
    session["order"] = {"item": entry, "qty": qty, "guid": guid, "nonce": secrets.token_hex(8)}
    return render_template("checkout_item.html", page="donate", ch=ch, entry=entry, name=item_name(entry), price=ITEM_PRICE[entry] * qty, qty=qty,
                           nonce=session["order"]["nonce"])


@app.route("/donate/jewel", methods=["POST"])
@login_required
def donate_jewel_checkout():
    check_csrf()
    tier, guid = request.form.get("tier", 0, type=int), request.form.get("guid", 0, type=int)
    ch = _own_char(guid)
    if tier not in JEWEL_PRICE or not ch:
        flash("Pick one of your characters and a jewelry set.", "err")
        return redirect(url_for("donate") + "#jewelry")
    session["order"] = {"jewel": tier, "guid": guid, "nonce": secrets.token_hex(8)}
    return render_template("checkout_item.html", page="donate", ch=ch, name=f"vip{tier} jewelry set", price=JEWEL_PRICE[tier], qty=1,
                           nonce=session["order"]["nonce"])


_guid_col = {"v": None, "at": 0}


def grant_has_guid():
    if _guid_col["v"] is None or time.time() - _guid_col["at"] > 60:
        _guid_col["v"] = bool(q("""SELECT 1 FROM information_schema.COLUMNS WHERE TABLE_SCHEMA=%s AND TABLE_NAME='amdwow_grant'
                                  AND COLUMN_NAME='guid'""", (CHARS,), one=True))
        _guid_col["at"] = time.time()
    return _guid_col["v"]


# One waitress process: this lock makes "check, then write" safe between its threads.
grant_lock = threading.Lock()


def first_use(nonce):
    db = lite()
    cur = db.execute("INSERT OR IGNORE INTO used_order VALUES (?)", (nonce,))
    db.commit()
    return cur.rowcount == 1


@app.route("/donate/pay", methods=["POST"])
@login_required
def donate_pay():
    check_csrf()
    order = session.pop("order", None)
    with grant_lock:
        if not order or request.form.get("nonce") != order["nonce"] or not first_use(order["nonce"]):
            flash("That order expired or was already used. Start again.", "err")
            return redirect(url_for("donate"))
        return deliver(order)


def deliver(order):
    ch = _own_char(order["guid"])
    if not ch:
        abort(400)
    uid = session["user"]["id"]
    if "jewel" in order:
        tier = order["jewel"]
        cls = q(f"SELECT class FROM {CHARS}.characters WHERE guid=%s", (ch["guid"],), one=True)["class"]
        gids = [ex(f"INSERT INTO {CHARS}.amdwow_grant (account, guid, kind, value, count, created_by) VALUES (%s, %s, 'item', %s, %s, %s)",
                   (uid, ch["guid"], e, n, f"web:{ch['name']}"[:32])) for e, n in jewel_items(tier, cls)]
        db = lite()
        cur = db.execute("INSERT INTO vip_order (account, guid, name, level, price, at, grant_id) VALUES (?,?,?,?,?,?,?)",
                         (uid, ch["guid"], ch["name"], -tier, JEWEL_PRICE[tier], int(time.time()), gids[0]))   # level -7/-8 = jewelry set
        db.commit()
        return render_template("paid_item.html", page="donate", ch=ch, name=f"vip{tier} jewelry set", qty=1, many=True, order_id=cur.lastrowid)
    if "item" in order:
        entry, qty = order["item"], order.get("qty", 1)
        gid = ex(f"INSERT INTO {CHARS}.amdwow_grant (account, guid, kind, value, count, created_by) VALUES (%s, %s, 'item', %s, %s, %s)",
                 (uid, ch["guid"], entry, qty, f"web:{ch['name']}"[:32]))
        db = lite()
        cur = db.execute("INSERT INTO vip_order (account, guid, name, level, price, at, grant_id) VALUES (?,?,?,?,?,?,?)",
                         (uid, ch["guid"], ch["name"], -entry, ITEM_PRICE[entry] * qty, int(time.time()), gid))
        db.commit()
        return render_template("paid_item.html", page="donate", ch=ch, name=item_name(entry), qty=qty, order_id=cur.lastrowid)
    if order["level"] <= char_vip_bought(uid, ch["guid"]):
        flash(f"{ch['name']} already has that VIP level.", "err")
        return redirect(url_for("donate"))
    # The original order form asked for account AND character ("You must use the CHAR which you enter to get the Rewards").
    # With the amdwow_grant.guid column only that character collects it; without it, the next character that logs in.
    if grant_has_guid():
        gid = ex(f"INSERT INTO {CHARS}.amdwow_grant (account, guid, kind, value, count, created_by) VALUES (%s, %s, 'vip', %s, 1, %s)",
                 (uid, ch["guid"], order["level"], f"web:{ch['name']}"[:32]))
    else:
        gid = ex(f"INSERT INTO {CHARS}.amdwow_grant (account, kind, value, count, created_by) VALUES (%s, 'vip', %s, 1, %s)",
                 (uid, order["level"], f"web:{ch['name']}"[:32]))
    db = lite()
    cur = db.execute("INSERT INTO vip_order (account, guid, name, level, price, at, grant_id) VALUES (?,?,?,?,?,?,?)",
                     (uid, ch["guid"], ch["name"], order["level"], VIP_PRICE[order["level"]], int(time.time()), gid))
    db.commit()
    return render_template("paid.html", page="donate", ch=ch, level=order["level"], order_id=cur.lastrowid, exact=grant_has_guid())


# ---- Earn items (mock voting)
def vote_state(uid, ip):
    now, db = int(time.time()), lite()
    out = []
    for sid, s in VOTE_SITES.items():
        r = db.execute("SELECT MAX(at) FROM vote WHERE (account=? OR ip=?) AND site=?", (uid, ip, sid)).fetchone()[0]
        left = max(0, (r or 0) + VOTE_COOLDOWN - now)
        out.append(dict(id=sid, left=left, wait=f"{left // 3600}h {left % 3600 // 60:02d}m", **s))
    return out


@app.route("/vote")
def vote():
    sites, total = [], 0
    if session.get("user"):
        uid = session["user"]["id"]
        sites = vote_state(uid, client_ip())
        total = lite().execute("SELECT COUNT(*) FROM vote WHERE account=?", (uid,)).fetchone()[0]
    return render_template("vote.html", page="vote", sites=sites, sites_all=VOTE_SITES, total=total)


@app.route("/vote/<int:sid>", methods=["POST"])
@login_required
def vote_go(sid):
    check_csrf()
    if sid not in VOTE_SITES:
        abort(404)
    uid, ip = session["user"]["id"], client_ip()
    with grant_lock:
        return cast_vote(uid, ip, sid)


def cast_vote(uid, ip, sid):
    st = next(s for s in vote_state(uid, ip) if s["id"] == sid)
    if st["left"]:
        flash(f"You already voted on {st['name']}. Next vote in {st['wait']}.", "err")
        return redirect(url_for("vote"))
    gid = ex(f"INSERT INTO {CHARS}.amdwow_grant (account, kind, value, count, created_by) VALUES (%s, 'vote', %s, 1, %s)",
             (uid, VOTE_TOKENS, f"web-vote:{VOTE_SITES[sid]['name']}"[:32]))
    db = lite()
    db.execute("INSERT INTO vote VALUES (?, ?, ?, ?, ?)", (uid, sid, ip, int(time.time()), gid))
    db.commit()
    flash(f"Thanks for voting on {VOTE_SITES[sid]['name']}! {VOTE_TOKENS} VOTE REWARD is waiting: open the Gem in game and click [Get items online].", "ok")
    return redirect(url_for("vote"))


@app.route("/unstuck", methods=["GET", "POST"])
@login_required
def unstuck():
    uid = session["user"]["id"]
    if request.method == "POST":
        check_csrf()
        guid = request.form.get("guid", 0, type=int)
        ch = _own_char(guid)
        if not ch:
            flash("Pick one of your characters.", "err")
        elif ch["online"]:
            flash(f"{ch['name']} is in the game. Log out first, then try again.", "err")
        else:
            hb = q(f"SELECT mapId, zoneId, posX, posY, posZ FROM {CHARS}.character_homebind WHERE guid=%s", (guid,), one=True)
            if not hb:
                flash(f"{ch['name']} has no hearthstone place yet.", "err")
            else:
                ex(f"""UPDATE {CHARS}.characters SET map=%s, zone=%s, position_x=%s, position_y=%s, position_z=%s, instance_id=0,
                       transguid=0, trans_x=0, trans_y=0, trans_z=0, trans_o=0, taxi_path=''
                       WHERE guid=%s AND account=%s AND online=0""", (hb["mapId"], hb["zoneId"], hb["posX"], hb["posY"], hb["posZ"], guid, uid))
                flash(f"{ch['name']} was moved to its hearthstone place. Log in to play.", "ok")
        return redirect(url_for("unstuck"))
    return render_template("unstuck.html", page="account", chars=account_chars(uid))


# ---- PVP Top / online
@app.route("/ranking")
def ranking():
    rows = q(f"""SELECT c.name, c.race, c.class, c.level, c.totalKills, IFNULL(k.killing_blows,0) AS kb
                 FROM {CHARS}.characters c JOIN {AUTH}.account a ON a.id=c.account
                 LEFT JOIN {CHARS}.amdwow_kill_rank k ON k.guid=c.guid
                 WHERE a.username NOT LIKE 'RNDBOT%%' AND c.deleteInfos_Account IS NULL AND (c.totalKills>0 OR k.killing_blows>0)
                 ORDER BY kb DESC, c.totalKills DESC, c.guid LIMIT 10""")
    for r in rows:
        r["race_name"], r["class_name"], r["horde"] = RACES.get(r["race"], "?"), CLASSES.get(r["class"], "?"), r["race"] in HORDE
    return render_template("ranking.html", page="ranking", rows=rows)


@app.route("/online")
def online():
    rows = q(f"""SELECT c.name, c.race, c.class, c.level, a.username LIKE 'RNDBOT%%' AS bot
                 FROM {CHARS}.characters c JOIN {AUTH}.account a ON a.id=c.account
                 WHERE c.online=1 ORDER BY bot, c.level DESC, c.name LIMIT 600""")
    for r in rows:
        r["race_name"], r["class_name"], r["horde"] = RACES.get(r["race"], "?"), CLASSES.get(r["class"], "?"), r["race"] in HORDE
    return render_template("online.html", page="online", rows=rows)


@app.errorhandler(pymysql.err.OperationalError)
def db_down(e):
    return render_template("message.html", title="Database offline",
                           text="The game database is not reachable right now. Try again in a few minutes."), 503


if __name__ == "__main__":
    app.run("127.0.0.1", 8088, debug=True)
