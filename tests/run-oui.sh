#!/bin/sh
set -eu
if ! command -v python3 >/dev/null 2>&1; then exit 77; fi
exec python3 "$(dirname "$0")/test-oui.py"
