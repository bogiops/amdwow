#!/bin/sh
# Builds the client patch from your own game files. Usage: sh build-patch.sh "/path/to/World of Warcraft"
exec python3 -I "$(dirname "$0")/builder/build_item_patch.py" "$@"
