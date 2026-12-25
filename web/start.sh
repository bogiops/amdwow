#!/usr/bin/env bash
# The website on Linux (needs Python 3.10 or newer). First run: installs what it needs and makes its database user.
set -euo pipefail
cd "$(dirname "$0")"
[ -x .venv/bin/waitress-serve ] || { python3 -m venv .venv && .venv/bin/pip install -r requirements.txt; }
[ -s data/db_password ] || .venv/bin/python db_setup.py
echo "Website on http://${AMDWEB_LISTEN:-127.0.0.1:8088}"
PROXY=()
[ -z "${AMDWEB_TRUSTED_PROXY:-}" ] || PROXY=(--trusted-proxy="$AMDWEB_TRUSTED_PROXY" --trusted-proxy-headers=x-forwarded-for)
exec .venv/bin/waitress-serve --listen="${AMDWEB_LISTEN:-127.0.0.1:8088}" --threads=4 "${PROXY[@]}" app:app
