#!/bin/sh
set -eu
cd "$(dirname "$0")"
build_dir=$(mktemp -d "$PWD/.diag9x.XXXXXX")
trap 'rm -f "$build_dir/test_9x.exe" "$build_dir/test_nt.exe"; rmdir "$build_dir"' EXIT
export TMPDIR="$build_dir"

cc=${CC:-gcc}
"$cc" -std=gnu89 -Wall -Wextra -Werror -I../../src -DNVMEWIN_W9X test_diag.c -o "$build_dir/test_9x.exe"
"$cc" -std=gnu89 -Wall -Wextra -Werror -I../../src test_diag.c -o "$build_dir/test_nt.exe"
"$build_dir/test_9x.exe"
"$build_dir/test_nt.exe"
