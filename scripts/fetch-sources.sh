#!/usr/bin/env bash
# Fetches AzerothCore (playerbots fork) and mod-playerbots at the pinned commits, applies our patches
# and adds mod-amdwow. Result: ./build/azerothcore, ready for CMake or Docker.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; source "$ROOT/versions.env"
AC="$ROOT/build/azerothcore"
fetch() {   # <repo> <commit> <dir>
  [ -d "$3/.git" ] || git init -q "$3"
  git -C "$3" config core.autocrlf false   # the patches have LF line ends
  rm -f "$3/.git/index.lock" "$3/.git/shallow.lock"   # left behind when an earlier run was stopped
  git -C "$3" fetch -q --depth 1 "$1" "$2"; git -C "$3" checkout -q --force FETCH_HEAD; git -C "$3" clean -qfd
}
mkdir -p "$ROOT/build"
rm -f "$AC/.amdwow-sources"   # written again at the end: a run stopped halfway is done again
fetch "$AC_REPO" "$AC_COMMIT" "$AC"
fetch "$PB_REPO" "$PB_COMMIT" "$AC/modules/mod-playerbots"
git -C "$AC" apply "$ROOT/patches/core-amdwow.patch"
git -C "$AC/modules/mod-playerbots" apply "$ROOT/patches/mod-playerbots-amdwow.patch"
rm -rf "$AC/modules/mod-amdwow"; cp -r "$ROOT/modules/mod-amdwow" "$AC/modules/mod-amdwow"
cp "$ROOT/docker/docker-compose.override.yml" "$ROOT/docker/amdwow.env" "$AC/"
# the owner's own settings: never in git, never overwritten
[ -f "$ROOT/user.env" ] || printf '%s\n' '# Your own server settings, one per line. They win over ours (docker/amdwow.env) and stay across updates.' \
  '# Name: AC_ + the option in capitals. Playerbots.MinRandomBots becomes AC_PLAYERBOTS_MIN_RANDOM_BOTS.' > "$ROOT/user.env"
"$ROOT/scripts/stamp.sh" > "$AC/.amdwow-sources"
echo "sources ready in $AC"
