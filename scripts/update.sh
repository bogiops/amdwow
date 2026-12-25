#!/usr/bin/env bash
# Updates an installed server to the release in this folder. First get the new files ("git pull"), then run this.
# Keeps accounts, characters, the database password and your settings (.env, user.env). Safe to run again after any stop.
# Usage: scripts/update.sh [--web]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; AC="$ROOT/build/azerothcore"
[ -f "$ROOT/.env" ] || { echo "No .env here: run this in the folder of your installed server (a first install is scripts/start.sh)."; exit 1; }
set -a; source "$ROOT/.env"; set +a
[ -d "$AC" ] || { echo "Nothing is installed here yet: run scripts/start.sh."; exit 1; }
export DOCKER_DB_EXTERNAL_PORT="${DOCKER_DB_EXTERNAL_PORT:-127.0.0.1:3306}"
if command -v docker >/dev/null; then DC=(docker compose); else DC=(podman-compose); fi
WEB=0; [ "${1:-}" = "--web" ] && WEB=1
# a website installed earlier is updated too, also without --web
CT=docker; command -v docker >/dev/null || CT=podman
"$CT" ps -a --format '{{.Names}}' | grep -q 'amdwow-web' && WEB=1
PROFILE=(); [ "$WEB" = 1 ] && PROFILE=(--profile web)
dc() { "${DC[@]}" ${PROFILE[@]+"${PROFILE[@]}"} "$@"; }
step() { printf '\n== %s\n' "$1"; }

step "1/4 Sources of $(cat "$ROOT/VERSION" 2>/dev/null || echo 'the new release')"
"$ROOT/scripts/fetch-sources.sh"
cp "$ROOT/.env" "$AC/.env"
grep -q '^DOCKER_DB_EXTERNAL_PORT=' "$AC/.env" || printf '\nDOCKER_DB_EXTERNAL_PORT=%s\n' "$DOCKER_DB_EXTERNAL_PORT" >> "$AC/.env"
cd "$AC"

step "2/4 Build (the old server keeps running)"
dc build

step "3/4 Stop the server and back up the database"
# if anything ends the script from here to the database change (also Ctrl+C), what ran before runs again
WAS="$("$CT" ps --format '{{.Names}}' | grep -E '^ac-worldserver$|^ac-authserver$|amdwow-web-[0-9]+$' | tr '\n' ' ' || true)"
back() { [ -z "$WAS" ] || { echo; echo "The database was not changed. Starting the old server again."; "$CT" start $WAS >/dev/null || true; }; }
trap back EXIT
dc stop -t 120 ac-worldserver ac-authserver $([ "$WEB" = 1 ] && echo amdwow-web)
dc up -d ac-database
# the password is read inside the container, so it shows in no process list on this machine
sql() { dc exec -T ac-database sh -c 'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" exec "$@"' sh "$@"; }
for i in $(seq 90); do sql mysqladmin -uroot -h127.0.0.1 ping >/dev/null 2>&1 && break
  [ "$i" = 90 ] && { echo "The database does not answer. Nothing was changed."; exit 1; }; sleep 2; done
DBS="$(sql mysql -uroot -N -e "SHOW DATABASES LIKE 'acore\_%'" | tr -d '\r' | tr '\n' ' ')"
[ -n "$DBS" ] || { echo "No database found. Is this the folder your server was installed from? Nothing was changed."; exit 1; }
mkdir -p "$ROOT/backups"
rm -f "$ROOT"/backups/*.part   # half a backup from a run that was stopped
OUT="$ROOT/backups/before-update-$(date +%Y%m%d-%H%M%S).sql"
( umask 077; sql mysqldump -uroot --single-transaction --routines --triggers --events --databases $DBS > "$OUT.part" )
tail -n 1 "$OUT.part" | grep -q 'Dump completed' || { echo "The backup is not complete (disk full?). Nothing was changed."; exit 1; }
mv "$OUT.part" "$OUT"
echo "Backup: $OUT"

step "4/4 Update the database and start"
trap - EXIT   # from here the database may be half changed: the old server must not run on it
AMDWOW_UPDATING=1 "$ROOT/scripts/start.sh" $([ "$WEB" = 1 ] && echo --web) || {
  echo; echo "The update stopped before the end. Your backup is $OUT."
  echo "Fix what the messages above name (look at: docker logs ac-db-import), then run scripts/update.sh again."; exit 1; }
echo "Updated. Build the client patch again (client/README.md)."
