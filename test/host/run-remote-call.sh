#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
"${CXX:-clang++}" -std=c++20 -O2 -pthread -DA9N_CONFIG_ENABLE_SMP \
    -fsanitize="${SANITIZERS:-address,undefined}" -fno-sanitize-recover=all \
    -I "$a9n_dir/src/hal/x86_64/include" -I "$a9n_dir/src/hal/include" \
    -I "$a9n_dir/src/kernel/include" -I "$a9n_dir/src/liba9n/include" \
    "$a9n_dir/test/host/remote-call.cpp" "$a9n_dir/src/kernel/process/remote_call.cpp" \
    "$a9n_dir/src/kernel/process/lock.cpp" -o "$test_dir/remote-call"
"$test_dir/remote-call"
