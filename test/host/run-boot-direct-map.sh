#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
compiler=${CC:-clang}
section_flag=
case $(uname -s) in
    Darwin) section_flag='-D__attribute__(...)=' ;;
esac
sanitize_flags=
if [ "${SANITIZE:-0}" = 1 ]; then
    sanitize_flags='-fsanitize=address,undefined -fno-sanitize-recover=all'
fi
for gigabyte_pages in 0 1; do
    "$compiler" -std=c11 -O2 $section_flag $sanitize_flags \
        -DA9N_TEST_PDPE1GB="$gigabyte_pages" -I "$a9n_dir/test/host/boot/include" \
        "$a9n_dir/test/host/boot-direct-map.c" \
        "$a9n_dir/src/hal/x86_64/boot/boot.c" -o "$test_dir/boot-direct-map"
    "$test_dir/boot-direct-map"
done
# The existing 2-MiB fallback still fits its original reserved storage.
grep -q '^KERNEL_DIRECT_MAP_GIB = 16;' "$a9n_dir/src/hal/x86_64/kernel.ld"
