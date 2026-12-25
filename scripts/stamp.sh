#!/usr/bin/env bash
# Prints a fingerprint of everything the server is built from. It changes when a new release is downloaded.
set -euo pipefail
cd "$(dirname "$0")/.."
for f in versions.env VERSION patches modules docker web; do
  [ -e "$f" ] || { echo "$f is missing here: download the release again." >&2; exit 1; }
done
find versions.env VERSION patches modules docker web -type f ! -path 'web/data/*' ! -path '*/__pycache__/*' \
  | LC_ALL=C sort | while IFS= read -r f; do cksum "$f"; done | cksum | tr -d ' '
