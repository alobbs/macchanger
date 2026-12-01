#!/bin/sh
# A configured build without enumeration must not need its optional headers.
# Compile only: no application network operation is executed.
set -efu
test_src=$(CDPATH= cd "$(dirname "$0")/.." && pwd)
test_tmp=$(mktemp -d)
trap 'rm -rf "$test_tmp"' EXIT HUP INT TERM
: "${CC:=cc}"
mkdir -p "$test_tmp/netpacket"
printf '%s\n' '#define VERSION "test"' > "$test_tmp/config.h"
printf '%s\n' '#error optional ifaddrs header used in fallback build' > "$test_tmp/ifaddrs.h"
printf '%s\n' '#error optional packet header used in fallback build' > "$test_tmp/netpacket/packet.h"
# The selected compiler and flags are split as normal command words, never eval.
${CC} ${CPPFLAGS:-} ${CFLAGS:--O2 -g} -D_DEFAULT_SOURCE -DHAVE_CONFIG_H \
  -I"$test_tmp" -I"$test_src/src" -Wall -Wextra -Werror \
  -c "$test_src/src/main.c" -o "$test_tmp/main.o"
printf '%s\n' 'header fallback: explicit-interface build compiles without enumeration headers'
