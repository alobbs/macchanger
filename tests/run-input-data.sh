#!/bin/sh
set -efu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
scratch=$(mktemp -d "${TMPDIR:-/tmp}/macchanger-input-data.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT HUP INT TERM
compiler=${CC:-cc}
compile_flags=${CFLAGS-'-O2 -g'}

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
	set --
	if [ "$variant" = sanitized ]; then
		set -- -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie
	fi
	# Intentionally split standard CC/flag variables (e.g. CC='ccache gcc').
	# Pathname expansion is disabled above, and no string is evaluated as code.
	$compiler ${CPPFLAGS:-} $compile_flags -std=c99 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
		-Wall -Wextra -Werror -Wpedantic -g -fno-builtin "$@" \
		"-DLISTDIR=\"$build/data\"" -I"$root/src" \
		"$root/tests/test-input-data.c" "$root/src/mac.c" \
		"$root/src/maclist.c" "$root/src/random.c" \
		-Wl,--wrap=malloc -Wl,--wrap=realloc -Wl,--wrap=free \
		-Wl,--wrap=syscall \
		-Wl,--wrap=fopen -Wl,--wrap=fclose -Wl,--wrap=fgetc \
		-Wl,--wrap=ferror -Wl,--wrap=clearerr -Wl,--wrap=rewind \
		${LDFLAGS:-} ${LIBS:-} ${LDLIBS:-} -o "$build/test-input-data"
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

# The entropy path must only ever ask the kernel CSPRNG. A PRNG, a device
# file or a clock would let a seeded or repeatable source stand in for it,
# so none of them may appear in the sources under test. Only calls matter,
# so comments that mention /dev/urandom are ignored.
for source in "$root/src/mac.c" "$root/src/maclist.c" "$root/src/random.c" \
              "$root/src/mac.h" "$root/src/maclist.h" "$root/src/random.h"; do
	if grep -nE '(^|[^[:alnum:]_])(rand|srand|random|srandom|rand_r|initstate|setstate|arc4random|drand48|erand48|lrand48|mrand48|nrand48|jrand48|srand48|seed48|lcong48|time|gettimeofday|clock_gettime|getpid)[[:space:]]*\(' "$source"; then
		echo 'PRNG or clock reference in the MAC entropy path' >&2
		exit 1
	fi
	if grep -nE '/dev/' "$source" | grep -vE ':[[:space:]]*(\*|/\*)'; then
		echo 'device-file fallback in the MAC entropy path' >&2
		exit 1
	fi
done
printf '%s\n' 'entropy sources: kernel getrandom only, no PRNG or device fallback'

# No getrandom syscall number in older Linux headers must compile and fail
# closed, even though the host running this test has a modern kernel.
mkdir -p "$scratch/no-syscall/sys"
printf '%s\n' '/* Simulated old sys/syscall.h without SYS_getrandom. */' > "$scratch/no-syscall/sys/syscall.h"
cat > "$scratch/no-syscall/check.c" <<'EOF'
#include <errno.h>
#include "random.h"
int main (void)
{
    unsigned char value = 0x55;
    size_t selected = 77;
    if (mc_random_bytes (NULL, 0) != 0) return 1;
    if (mc_random_bytes (&value, 1) != -1 || errno != ENOSYS || value != 0x55) return 2;
    if (mc_random_bounded (3, &selected) != -1 || errno != ENOSYS || selected != 77) return 3;
    return 0;
}
EOF
$compiler ${CPPFLAGS:-} $compile_flags -std=c99 -D_DEFAULT_SOURCE \
    -Wall -Wextra -Werror -Wpedantic -I"$scratch/no-syscall" -I"$root/src" \
    "$scratch/no-syscall/check.c" "$root/src/random.c" ${LDFLAGS:-} ${LIBS:-} ${LDLIBS:-} \
    -o "$scratch/no-syscall/check"
"$scratch/no-syscall/check"
printf '%s\n' 'old-header fallback: ENOSYS and no mutation verified'
