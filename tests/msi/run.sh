#!/usr/bin/env bash
# Build and run the MSI-X, MSI and ISA IRQ host tests under WSL/Linux with gcc.
set -eu

src=$(cd -- "$(dirname -- "$0")" && pwd)
build=$(mktemp -d "${TMPDIR:-/tmp}/nvme-msitest.XXXXXX")
trap 'rm -r -- "$build"' EXIT
export TMPDIR="$build"

gcc -std=c89 -Wall -Wextra -Werror -DMSIXCORE_HOST_TEST -DMSIISA_HOST_TEST "$src/msitest.c" -o "$build/msitest"
"$build/msitest"
