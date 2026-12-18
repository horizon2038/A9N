#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
compiler=${CXX:-clang++}
case $(uname -s) in
    Darwin) strip_flag=-Wl,-dead_strip ;;
    *) strip_flag=-Wl,--gc-sections ;;
esac
for architecture in x86_64 aarch64; do
    architecture_flag=
    if [ "$architecture" = aarch64 ]; then
        architecture_flag=-DTEST_AARCH64
    fi
    for smp in off on; do
        smp_flag=
        if [ "$smp" = on ]; then
            smp_flag=-DA9N_CONFIG_ENABLE_SMP
        fi
        "$compiler" -std=c++20 -O2 -g -DNDEBUG -fno-exceptions -fno-rtti \
            -fsanitize=address,undefined -fno-sanitize-recover=all \
            -ffunction-sections -fdata-sections $architecture_flag $smp_flag \
            -I "$a9n_dir/test/host/include" \
            -I "$a9n_dir/src/hal/$architecture/include" \
            -I "$a9n_dir/src/hal/include" -I "$a9n_dir/src/kernel/include" \
            -I "$a9n_dir/src/liba9n/include" \
            "$a9n_dir/test/host/address-space-maps.cpp" \
            "$a9n_dir/src/hal/$architecture/memory/memory_manager.cpp" \
            "$a9n_dir/src/kernel/capability/address_space.cpp" \
            "$a9n_dir/src/kernel/capability/frame_capability.cpp" \
            "$a9n_dir/src/kernel/capability/capability_node.cpp" \
            "$a9n_dir/src/kernel/capability/capability_node_reclamation.cpp" \
            "$strip_flag" -o "$test_dir/maps-$architecture-$smp"
        printf '%s SMP=%s: ' "$architecture" "$smp"
        "$test_dir/maps-$architecture-$smp"
    done
done
