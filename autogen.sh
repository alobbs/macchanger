#!/bin/sh
# Generate the build system with the installed Autotools, then configure it.
#
# Optional environment overrides:
#   AUTORECONF   autoreconf replacement          (default: autoreconf)
#   NO_CONFIGURE skip the ./configure step       (default: unset)
#   MAKEINFO     texinfo converter used later    (see configure.ac)
#
# Diagnostics go to standard error so they survive output redirection.
set -eu

srcdir=$(CDPATH= cd "$(dirname "$0")" && pwd)

macc_note() {
    printf 'autogen.sh: %s\n' "$*" >&2
}

macc_toolchain=""
for macc_tool in autoconf automake; do
    if command -v "$macc_tool" >/dev/null 2>&1; then
        macc_display=$("$macc_tool" --version 2>/dev/null | head -n 1) ||
            macc_display="$macc_tool (version unknown)"
        macc_toolchain="$macc_toolchain, $macc_display"
    else
        macc_toolchain="$macc_toolchain, $macc_tool missing"
    fi
done
macc_toolchain=${macc_toolchain#, }
macc_note "bootstrap toolchain: $macc_toolchain"

if command -v "${AUTORECONF:-autoreconf}" >/dev/null 2>&1; then
    macc_note "running ${AUTORECONF:-autoreconf} --force --install in $srcdir"
else
    macc_note "${AUTORECONF:-autoreconf} not found."
    macc_note "Install the autotools (Debian/Ubuntu: autoconf, automake; Fedora: autoconf, automake)"
    macc_note "or use a release tarball, which needs neither. See README."
    exit 1
fi

(cd "$srcdir" && "${AUTORECONF:-autoreconf}" --force --install)

# The Info manual is optional; its absence never blocks the bootstrap.
if test -n "${MAKEINFO:-}" || command -v makeinfo >/dev/null 2>&1; then
    :
else
    macc_note "makeinfo not found; configure builds the program, the man page"
    macc_note "and the source archive without Info output. ./configure"
    macc_note "--enable-docs=yes requires texinfo (Debian/Ubuntu: texinfo)."
fi

if test -n "${NO_CONFIGURE:-}"; then
    macc_note "NO_CONFIGURE is set; run ./configure separately when ready"
    exit 0
fi

exec "$srcdir/configure" "$@"
