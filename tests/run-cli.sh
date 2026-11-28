#!/bin/sh
set -efu
test_src=$(CDPATH= cd "$(dirname "$0")/.." && pwd)
test_tmp=$(mktemp -d)
trap 'rm -rf "$test_tmp"' EXIT HUP INT TERM
: "${CC:=cc}"
if ! command -v python3 >/dev/null 2>&1; then exit 77; fi
# These linker wrappers replace every application socket/ioctl and interface
# enumeration. Even the --all tests operate only on synthetic interfaces.
${CC} ${CPPFLAGS:-} ${CFLAGS:--O2 -g} -D_DEFAULT_SOURCE -DVERSION='"test"' \
  -I"$test_src/src" -DLISTDIR="\"$test_src/data\"" \
  "$test_src/src/main.c" "$test_src/src/mac.c" "$test_src/src/maclist.c" \
  "$test_src/src/netinfo.c" "$test_src/src/random.c" "$test_src/tests/cli-kernel.c" \
  ${LDFLAGS:-} -Wl,--wrap=socket -Wl,--wrap=ioctl \
  -Wl,--wrap=tmpfile -Wl,--wrap=fork -Wl,--wrap=waitpid -Wl,--wrap=fopen \
  -Wl,--wrap=syscall \
  -Wl,--wrap=getifaddrs -Wl,--wrap=freeifaddrs -o "$test_tmp/macchanger"
python3 "$test_src/tests/test-cli.py" "$test_tmp/macchanger"
