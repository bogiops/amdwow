#!/usr/bin/env bash
# Starts an AMDWoW server from a ready-made Linux package, and updates it: stop the server, unpack the newer package over
# this folder, run this again. Keeps accounts, characters, user.env and your own etc/*.conf. Safe to run again after any stop.
# Usage: ./amdwow.sh            back up and update the database when the package is new, then start
#        ./amdwow.sh --no-start only the back-up and update
set -euo pipefail
cd "$(dirname "$0")"
stop() { echo; echo "$*"; exit 1; }

if [ ! -f user.env ]; then
  printf '%s\n' '# Your settings, one per line, no quotes. An update never touches this file.' \
    'DB_HOST=127.0.0.1' 'DB_PORT=3306' '# a MySQL user with all rights on the acore_* databases' 'DB_USER=acore' 'DB_PASSWORD=' \
    '# the address players put in "set realmlist"' 'REALM_ADDRESS=127.0.0.1' > user.env
  stop "Made user.env: put your database password in it (see PACKAGE.md), then run this again."
fi
# NAME=value lines, taken literally (database logins hold ';'). A later file wins.
load() { local k v; while IFS='=' read -r k v || [ -n "$k" ]; do v="${v%$'\r'}"
  if [[ "$k" =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]]; then export "$k=$v"; fi; done < "$1"; }
load amdwow.env; load user.env
: "${DB_HOST:=127.0.0.1}" "${DB_PORT:=3306}" "${DB_USER:=acore}" "${DB_PASSWORD:=}" "${REALM_ADDRESS:=127.0.0.1}"
[ -n "$DB_PASSWORD" ] || stop "Set DB_PASSWORD in user.env."
BIN="${MYSQL_BIN:+$MYSQL_BIN/}"
for t in mysql mysqldump; do command -v "$BIN$t" >/dev/null || stop "$t not found: install the MySQL client, or set MYSQL_BIN=<its folder> in user.env."; done
pgrep -x worldserver >/dev/null && stop "A world server is running. Stop it first."

VERSION="$(tr -d '\r\n' < VERSION)"; HAVE=""; [ ! -f installed-version ] || HAVE="$(tr -d '\r\n' < installed-version)"
export MYSQL_PWD="$DB_PASSWORD"
sql() { local c="$1"; shift; "$BIN$c" -h"$DB_HOST" -P"$DB_PORT" -u"$DB_USER" --protocol=TCP "$@"; }
sql mysql -e 'SELECT 1' >/dev/null || stop "The database does not answer with the login in user.env. Nothing was changed."

export AC_SOURCE_DIRECTORY="$PWD/db/$VERSION" AC_DATA_DIR="${AC_DATA_DIR:-data}" AC_MY_SQL_EXECUTABLE="$(command -v "${BIN}mysql")"
db() { echo "$DB_HOST;$DB_PORT;$DB_USER;$DB_PASSWORD;acore_$1"; }
export AC_LOGIN_DATABASE_INFO="$(db auth)" AC_WORLD_DATABASE_INFO="$(db world)" AC_CHARACTER_DATABASE_INFO="$(db characters)"
export AC_PLAYERBOTS_DATABASE_INFO="$(db playerbots)" AC_DISABLE_INTERACTIVE=1
for c in authserver worldserver dbimport; do [ -f "etc/$c.conf" ] || cp "etc/$c.conf.dist" "etc/$c.conf"; done

if [ "$VERSION" != "$HAVE" ]; then
  [ -z "$HAVE" ] || [ "$(printf '%s\n%s\n' "$HAVE" "$VERSION" | sort -V | tail -1)" = "$VERSION" ] ||
    stop "This package ($VERSION) is older than the installed server ($HAVE). To go back, see PACKAGE.md."
  echo "== Checking the package"
  sha256sum --quiet -c MANIFEST || stop "Some files are missing or damaged: unpack the package again. Nothing was changed."
  DBS="$(sql mysql -N -e "SHOW DATABASES LIKE 'acore\_%'" | tr -d '\r' | tr '\n' ' ')"
  HELD="$(sql mysql -N -e "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema LIKE 'acore\_%'")"
  if [ "$HELD" != 0 ]; then
    echo "== Backing up the database"
    mkdir -p backups; rm -f backups/*.part
    OUT="backups/before-$VERSION-$(date +%Y%m%d-%H%M%S).sql"
    ( umask 077; sql mysqldump --single-transaction --routines --triggers --events --no-tablespaces --databases $DBS > "$OUT.part" )
    tail -n 1 "$OUT.part" | grep -q 'Dump completed' || stop "The backup is not complete (disk full?). Nothing was changed."
    mv "$OUT.part" "$OUT"; echo "Backup: $OUT"
  fi
  echo "== Updating the database to $VERSION"
  bin/dbimport -c etc/dbimport.conf || stop "The database update stopped before the end. Fix what it names above and run this again.${OUT:+ Backup: $OUT}"
  echo "$VERSION" > installed-version
fi
sql mysql acore_auth -e "UPDATE realmlist SET address='${REALM_ADDRESS//\'/}', port=${WORLD_PORT:-8085} WHERE id=1"
unset MYSQL_PWD
[ "${1:-}" = "--no-start" ] && exit 0
echo "== Starting (the world server console is below; type 'server exit' to stop)"
bin/authserver -c etc/authserver.conf > authserver.log 2>&1 & AUTH=$!
trap 'kill $AUTH 2>/dev/null || true' EXIT
bin/worldserver -c etc/worldserver.conf
