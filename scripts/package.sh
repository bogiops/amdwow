#!/usr/bin/env bash
# Makes the folder of a ready-made server package. Used by both build workflows.
# Usage: scripts/package.sh <linux|windows> <built binaries dir> <output folder>
#   linux: <binaries dir> is the cmake install prefix (bin/, etc/). windows: build/azerothcore/build/bin/Release.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; AC="${AC_DIR:-$ROOT/build/azerothcore}"; OS="$1"; SRC="$(cd "$2" && pwd)"
mkdir -p "$3"; OUT="$(cd "$3" && pwd)"; V="$(tr -d '\r\n' < "$ROOT/VERSION")"
cp -r "$SRC"/. "$OUT/"
if [ "$OS" = linux ]; then CONF="$OUT/etc"; cp "$ROOT/package/amdwow.sh" "$OUT/"
else CONF="$OUT/configs"; cp "$ROOT/package/amdwow.ps1" "$ROOT/package/amdwow.bat" "$OUT/"; fi
mkdir -p "$CONF/modules"   # no data folder: unpacking an update must leave the owner's alone
cp "$ROOT/modules/mod-amdwow/conf/playerbots.conf" "$CONF/modules/"
cp "$ROOT/docker/amdwow.env" "$ROOT/VERSION" "$ROOT/README.md" "$ROOT/LICENSE" "$ROOT/CREDITS.md" "$OUT/"
cp "$ROOT/package/PACKAGE.md" "$OUT/"; cp -r "$ROOT/licenses" "$OUT/"
# database files, laid out as AzerothCore's updater looks for them. A folder per version: unpacking a newer package over an
# older one must not leave an old copy of a file beside a moved one (the updater stops on two files of one name).
DB="$OUT/db/$V"; mkdir -p "$DB/data"; cp -r "$AC/data/sql" "$DB/data/"
for m in mod-amdwow mod-playerbots; do mkdir -p "$DB/modules/$m/data"; cp -r "$AC/modules/$m/data/sql" "$DB/modules/$m/data/"; done
( cd "$OUT"; find . -type f ! -name MANIFEST ! -path './etc/*.conf' ! -path './configs/*.conf' -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sed -E 's#^([0-9a-f]{64}) [ *](\./)?#\1  #' > MANIFEST
  # the module settings we ship are checked too
  sha256sum "${CONF#"$OUT"/}/modules/playerbots.conf" | sed -E 's#^([0-9a-f]{64}) [ *](\./)?#\1  #' >> MANIFEST
  # Windows' sha256sum marks files as binary ("hash *file"); both start scripts need "hash  file"
  ! grep -qvE '^[0-9a-f]{64}  [^ *.]' MANIFEST || { echo "MANIFEST has a line the start scripts cannot read" >&2; exit 1; } )
echo "package folder: $OUT"
