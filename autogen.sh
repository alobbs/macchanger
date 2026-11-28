#!/bin/sh
# Generate the build system using the installed Autotools.
set -eu
srcdir=$(CDPATH= cd "$(dirname "$0")" && pwd)
(cd "$srcdir" && autoreconf --force --install)
if test -n "${NO_CONFIGURE:-}"; then
    exit 0
fi
exec "$srcdir/configure" "$@"
