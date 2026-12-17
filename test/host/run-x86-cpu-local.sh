#!/bin/sh
set -eu
if [ "$(uname -s)-$(uname -m)" != Linux-x86_64 ]; then
    echo "skipped: requires Linux x86_64"
    exit 0
fi
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
compiler=${CXX:-clang++}
"$compiler" -std=c++20 -O2 -DNDEBUG -mfsgsbase -DA9N_CONFIG_ENABLE_LOG_CORE_ID \
    -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
    -I "$a9n_dir/src/hal/x86_64/include" -I "$a9n_dir/src/hal/include" \
    -I "$a9n_dir/src/kernel/include" -I "$a9n_dir/src/liba9n/include" \
    "$a9n_dir/test/host/x86-cpu-local.cpp" "$a9n_dir/src/hal/x86_64/arch/cpu.cpp" \
    -Wl,--gc-sections -o "$test_dir/x86-cpu-local"
"$test_dir/x86-cpu-local"
