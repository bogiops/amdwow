#!/usr/bin/env bash
# Docker start: fetch + patch sources (first time), build, start, set the realm address. A newer release: scripts/update.sh.
# Usage: scripts/start.sh [--web]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; AC="$ROOT/build/azerothcore"
if [ ! -f "$ROOT/.env" ]; then   # first run: a database password of its own, so no install has a known one
  PW="$(od -An -N24 -tx1 /dev/urandom | tr -d ' \n')"; [ "${#PW}" = 48 ] || { echo "Could not make a random password."; exit 1; }
  ( umask 077; sed "s/^DOCKER_DB_ROOT_PASSWORD=.*/DOCKER_DB_ROOT_PASSWORD=$PW/" "$ROOT/.env.example" > "$ROOT/.env" )
  echo "Created .env with a random database password. Set REALM_ADDRESS in it, then run again."; exit 0
fi
set -a; source "$ROOT/.env"; set +a
# MySQL answers this machine only (upstream's compose file publishes it to the whole network), and never with the well-known password.
case "${DOCKER_DB_ROOT_PASSWORD:-}" in ""|password|change-me) echo "Set your own DOCKER_DB_ROOT_PASSWORD in .env first."; exit 1;; esac
export DOCKER_DB_EXTERNAL_PORT="${DOCKER_DB_EXTERNAL_PORT:-127.0.0.1:3306}"
export DOCKER_SOAP_EXTERNAL_PORT="${DOCKER_SOAP_EXTERNAL_PORT:-127.0.0.1:7878}"
# build/installed: what the running server was built from. build/azerothcore/.amdwow-sources: what the sources are from.
STAMP="$("$ROOT/scripts/stamp.sh")"
if [ -f "$ROOT/build/installed" ] && [ "$(cat "$ROOT/build/installed")" != "$STAMP" ] && [ "${AMDWOW_UPDATING:-}" != 1 ]; then
  echo "The files here are newer than the installed server: run scripts/update.sh (it backs up first)."; exit 1
fi
[ "$(cat "$AC/.amdwow-sources" 2>/dev/null)" = "$STAMP" ] || "$ROOT/scripts/fetch-sources.sh"
cp "$ROOT/.env" "$AC/.env"
# also written into the compose .env, so a later "compose up" typed by hand keeps the database closed
grep -q '^DOCKER_DB_EXTERNAL_PORT=' "$AC/.env" || printf '\nDOCKER_DB_EXTERNAL_PORT=%s\n' "$DOCKER_DB_EXTERNAL_PORT" >> "$AC/.env"
grep -q '^DOCKER_SOAP_EXTERNAL_PORT=' "$AC/.env" || printf '\nDOCKER_SOAP_EXTERNAL_PORT=%s\n' "$DOCKER_SOAP_EXTERNAL_PORT" >> "$AC/.env"
# The containers write settings and logs here as an ordinary user. Created now, or Docker creates them as root.
mkdir -p "$AC/env/dist/etc/modules" "$AC/env/dist/logs"
if [ "$(id -u)" = 0 ]; then
  chown -R 1000:1000 "$AC/env/dist"
else
  export DOCKER_USER_ID="$(id -u)" DOCKER_GROUP_ID="$(id -g)"
  grep -q '^DOCKER_USER_ID=' "$AC/.env" || printf '\nDOCKER_USER_ID=%s\nDOCKER_GROUP_ID=%s\n' "$DOCKER_USER_ID" "$DOCKER_GROUP_ID" >> "$AC/.env"   # for later plain compose calls
fi
if command -v docker >/dev/null; then DC=(docker compose); else DC=(podman-compose); fi
PROFILE=(); [ "${1:-}" = "--web" ] && PROFILE=(--profile web)
cd "$AC"
"${DC[@]}" ${PROFILE[@]+"${PROFILE[@]}"} up -d --build
"${DC[@]}" exec -T ac-database mysql -uroot -p"$DOCKER_DB_ROOT_PASSWORD" acore_auth \
  -e "UPDATE realmlist SET address='${REALM_ADDRESS}', port=${WORLD_PORT:-8085} WHERE id=1;" 2>/dev/null
echo "$STAMP" > "$ROOT/build/installed"
echo "Server starting. Realmlist: set realmlist ${REALM_ADDRESS}"
