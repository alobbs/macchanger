#!/bin/sh
# Offline regression tests for the IEEE OUI updater and the vendor data path.
#
# No network access, no privileges and no interface changes: every case uses
# committed fixtures from tests/vendor-data or synthetic in-memory data.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)

if ! command -v python3 >/dev/null 2>&1; then
	echo "run-oui.sh: python3 not found; skipping offline OUI tests" >&2
	exit 77
fi
python3 -c 'import sys; sys.exit(0 if sys.version_info >= (3, 6) else 1)' || {
	echo "run-oui.sh: python3 3.6 or newer is required for these tests" >&2
	exit 77
}
if [ ! -d "$root/tests/vendor-data" ]; then
	# The corpus is only installed by "make dist" once tests/vendor-data is
	# listed in EXTRA_DIST. Until then, test-oui.py carries the identical
	# bytes, so the suite stays complete out of a tarball.
	echo "run-oui.sh: tests/vendor-data is not installed; using the embedded corpus" >&2
fi
exec python3 "$here/test-oui.py"
