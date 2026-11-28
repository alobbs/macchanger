#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
scratch=$(mktemp -d "${TMPDIR:-/tmp}/macchanger-input-data.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT HUP INT TERM
compiler=${CC:-cc}

case ${1-} in
    '') variant=normal ;;
    --sanitize) variant=sanitized ;;
    *) echo "Usage: $0 [--sanitize]" >&2; exit 2 ;;
esac
if [ "$#" -gt 1 ]; then echo "Usage: $0 [--sanitize]" >&2; exit 2; fi
for variant in "$variant"; do
	build="$scratch/$variant"
	mkdir -p "$build/data"
	cp "$root/data/OUI.list" "$root/data/wireless.list" "$build/data/"
	# distcheck makes the source tree read-only; only our fixture copies
	# should be writable for malformed-data and allocation-failure tests.
	chmod u+w "$build/data/OUI.list" "$build/data/wireless.list"
	set -- -O2
	if [ "$variant" = sanitized ]; then
		set -- -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie
	fi
	"$compiler" -std=c99 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
		-Wall -Wextra -Werror -Wpedantic -g -fno-builtin "$@" \
		"-DLISTDIR=\"$build/data\"" -I"$root/src" \
		"$root/tests/test-input-data.c" "$root/src/mac.c" \
		"$root/src/maclist.c" "$root/src/random.c" \
		-Wl,--wrap=malloc -Wl,--wrap=realloc -Wl,--wrap=free \
		-Wl,--wrap=open -Wl,--wrap=read -Wl,--wrap=close \
		-Wl,--wrap=fopen -Wl,--wrap=fclose -Wl,--wrap=fgetc \
		-Wl,--wrap=ferror -Wl,--wrap=clearerr -Wl,--wrap=rewind \
		-o "$build/test-input-data"
	# Allocation wrappers check cleanup in all builds. LeakSanitizer remains
	# enabled by default; traced environments can explicitly override it.
	if ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1:halt_on_error=1}" \
		UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}" \
		"$build/test-input-data" >"$build/output" 2>"$build/errors"; then
		printf '%s: ' "$variant"
		cat "$build/output"
	else
		cat "$build/output" >&2
		tail -n 100 "$build/errors" >&2
		exit 1
	fi
done
