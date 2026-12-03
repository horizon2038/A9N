#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
for smp in 0 1; do
    smp_flag=
    if [ "$smp" = 1 ]; then
        smp_flag=-DA9N_CONFIG_ENABLE_SMP
    fi
    "${CXX:-clang++}" -std=c++20 -O2 -fno-exceptions -fno-rtti $smp_flag \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I "$a9n_dir/src/hal/aarch64/include" \
        -I "$a9n_dir/src/hal/aarch64/platform/qemu/include" \
        -I "$a9n_dir/src/hal/include" -I "$a9n_dir/src/kernel/include" \
        -I "$a9n_dir/src/liba9n/include" \
        "$a9n_dir/test/host/aarch64-irq-route.cpp" \
        "$a9n_dir/src/hal/aarch64/interrupt/irq_route.cpp" -o "$test_dir/arm-route"
    "$test_dir/arm-route"
done
