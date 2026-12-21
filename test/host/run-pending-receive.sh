#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
compiler=${CXX:-clang++}
case $(uname -s) in
    Darwin) strip_flag=-Wl,-dead_strip ;;
    *) strip_flag=-Wl,--gc-sections ;;
esac
sanitize_flags=
if [ "${SANITIZE:-0}" = 1 ]; then
    sanitize_flags='-fsanitize=address,undefined -fno-sanitize-recover=all'
fi
for smp in 0 1; do
    smp_flag=
    if [ "$smp" = 1 ]; then smp_flag=-DA9N_CONFIG_ENABLE_SMP; fi
    "$compiler" -std=c++20 -O2 -DNDEBUG $smp_flag $sanitize_flags \
    -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
    -I "$a9n_dir/test/host/tls-include" \
    -I "$a9n_dir/src/hal/x86_64/include" \
    -I "$a9n_dir/src/hal/include" -I "$a9n_dir/src/kernel/include" \
    -I "$a9n_dir/src/liba9n/include" \
    "$a9n_dir/test/host/pending-receive.cpp" \
    "$a9n_dir/src/hal/x86_64/process/tls.cpp" \
    "$a9n_dir/src/kernel/capability/process_control_block.cpp" \
    "$a9n_dir/src/kernel/capability/ipc_port.cpp" \
    "$a9n_dir/src/kernel/capability/notification_port.cpp" \
    "$a9n_dir/src/kernel/capability/capability_node.cpp" \
    "$a9n_dir/src/kernel/capability/capability_node_reclamation.cpp" \
    "$strip_flag" -o "$test_dir/pending-receive-$smp"
    "$test_dir/pending-receive-$smp"
done
printf 'Host test binaries: %s\n' "$test_dir"
