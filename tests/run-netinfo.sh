#!/bin/sh
# Compile and run syscall-stubbed tests without touching network interfaces.
set -efu

case ${1-} in
    '') sanitize=no ;;
    --sanitize) sanitize=yes ;;
    *) echo "Usage: $0 [--sanitize]" >&2; exit 2 ;;
esac
if [ "$#" -gt 1 ]; then
    echo "Usage: $0 [--sanitize]" >&2
    exit 2
fi

test_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/macchanger-netinfo.XXXXXX")
trap 'rm -rf -- "$build_dir"' EXIT HUP INT TERM
compiler=${CC:-cc}

# Split standard compiler/flag command words without eval or pathname expansion.
set -- ${CPPFLAGS:-} ${CFLAGS:-} -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g
if [ "$sanitize" = yes ]; then
    set -- "$@" -O1 -fno-omit-frame-pointer -fsanitize=address,undefined
else
    set -- "$@" -O2
fi

# Also compile the production file on its own, outside the stub macros.
$compiler "$@" -c "$test_dir/../src/netinfo.c" -o "$build_dir/netinfo.o"
$compiler "$@" "$test_dir/test-netinfo.c" ${LDFLAGS:-} -o "$build_dir/test-netinfo"

if [ "$sanitize" = yes ]; then
    # Preserve explicit overrides, e.g. detect_leaks=0 under a ptrace sandbox.
    ASAN_OPTIONS="detect_leaks=1:halt_on_error=1${ASAN_OPTIONS:+:$ASAN_OPTIONS}"
    UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1${UBSAN_OPTIONS:+:$UBSAN_OPTIONS}"
    export ASAN_OPTIONS UBSAN_OPTIONS
fi

if "$build_dir/test-netinfo" 2>"$build_dir/diagnostics.log"; then
    if [ "$sanitize" = yes ]; then
        echo "netinfo: AddressSanitizer and UndefinedBehaviorSanitizer passed"
    fi
else
    result=$?
    cat "$build_dir/diagnostics.log" >&2
    exit "$result"
fi
