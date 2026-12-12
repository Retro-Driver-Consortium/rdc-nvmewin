#!/bin/sh
set -eu
cd "$(dirname "$0")"
build_dir=$(mktemp -d "$PWD/.bar9x.XXXXXX")
trap 'rm -f "$build_dir/probe.exe" "$build_dir/test_bar.exe"; rmdir "$build_dir"' EXIT
export TMPDIR="$build_dir"

cc=${CC:-gcc}
set --
# Some GCC installations lack the 32-bit runtime. Check compile and execution.
if printf '#include <stdio.h>\nint main(void) { return 0; }\n' |
    "$cc" -m32 -x c - -o "$build_dir/probe.exe" >/dev/null 2>&1 &&
    "$build_dir/probe.exe"; then
    set -- -m32
fi
"$cc" "$@" -std=gnu89 -Wall -Wextra -Werror -I../../src test_bar.c -o "$build_dir/test_bar.exe"
"$build_dir/test_bar.exe"
