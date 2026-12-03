#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
compiler=${CXX:-clang++}
target_flags=
case $(uname -s) in
    Darwin)
        target_flags='-arch x86_64'
        strip_flag=-Wl,-dead_strip
        ;;
    *)
        strip_flag=-Wl,--gc-sections
        ;;
esac
# Execute only the production IPI functions; privileged entry code is discarded.
# Apple Silicon hosts run the x86_64 binary through Rosetta.
"$compiler" $target_flags -std=c++20 -O2 -DNDEBUG -mfsgsbase \
    -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
    -I "$a9n_dir/test/host/include" \
    -I "$a9n_dir/src/hal/x86_64/include" \
    -I "$a9n_dir/src/hal/include" -I "$a9n_dir/src/kernel/include" \
    -I "$a9n_dir/src/liba9n/include" \
    "$a9n_dir/test/host/x86-ipi.cpp" \
    "$a9n_dir/src/hal/x86_64/interrupt/interrupt.cpp" \
    "$strip_flag" -o "$test_dir/x86-ipi"
"$test_dir/x86-ipi"
