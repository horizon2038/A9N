#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
mkdir "$test_dir/baseline"
git -C "$a9n_dir" archive "${BASELINE_REF:-HEAD}" src | tar -xf - -C "$test_dir/baseline"
llvm_bin=$(llvm-config --bindir)
compiler=${CODEGEN_CXX:-$llvm_bin/clang++}
ipc_scope='IPC object'
if [ "${IPC_FASTPATH_ONLY:-0}" = 1 ]; then
    ipc_scope='IPC fastpath functions'
fi
for architecture in x86_64 aarch64; do
    architecture_flags='-mcpu=cortex-a72 -mgeneral-regs-only -mno-outline-atomics'
    if [ "$architecture" = x86_64 ]; then
        architecture_flags='-mcmodel=large -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-avx -mno-avx2'
    fi
    for smp in 0 1; do
        smp_flag=
        if [ "$smp" = 1 ]; then
            smp_flag=-DA9N_CONFIG_ENABLE_SMP
        fi
        for optimization in O2 O3; do
            for component in capability/ipc_port capability/notification_port capability/capability_node kernelcall/kernel_call; do
                section_flags=
                methods=
                if [ "$component" = capability/capability_node ]; then
                    methods='retrieve_slot traverse_slot lookup_slot'
                elif [ "$component" = capability/ipc_port ] && [ "${IPC_FASTPATH_ONLY:-0}" = 1 ]; then
                    methods='execute operation_call operation_reply_receive transfer_message transfer_direct_message'
                fi
                if [ -n "$methods" ]; then
                    section_flags=-ffunction-sections
                fi
                for variant in baseline current; do
                    source_dir="$a9n_dir"
                    if [ "$variant" = baseline ]; then
                        source_dir="$test_dir/baseline"
                    fi
                    "$compiler" --target="$architecture-unknown-none" -std=c++20 "-$optimization" \
                        -DNDEBUG $smp_flag -ffreestanding -fno-exceptions -fno-rtti \
                        -fno-stack-protector -fomit-frame-pointer -fno-pic -fno-pie \
                        $architecture_flags $section_flags \
                        -I "$source_dir/src/hal/$architecture/include" \
                        -I "$source_dir/src/hal/include" -I "$source_dir/src/kernel/include" \
                        -I "$source_dir/src/liba9n/include" \
                        -c "$source_dir/src/kernel/$component.cpp" -o "$test_dir/$variant.o"
                done
                if [ -n "$methods" ]; then
                    # Match the named method itself, not one of its local lambdas.
                    for method in $methods; do
                        symbol=$("$llvm_bin/llvm-nm" --defined-only --just-symbol-name "$test_dir/baseline.o" |
                            awk -v cls="${component##*/}" -v method="$method" \
                                'index($0, "_ZN3a9n6kernel" length(cls) cls length(method) method "E") == 1 { print }')
                        test -n "$symbol"
                        section=$("$llvm_bin/llvm-objdump" -t "$test_dir/baseline.o" |
                            awk -v symbol="$symbol" '$NF == symbol { print $(NF - 2) }')
                        test -n "$section"
                        for variant in baseline current; do
                            "$llvm_bin/llvm-objcopy" --dump-section "$section=$test_dir/$variant.bin" \
                                "$test_dir/$variant.o"
                            test -s "$test_dir/$variant.bin"
                            "$llvm_bin/llvm-objdump" -r -j "$section" "$test_dir/$variant.o" |
                                sed '/file format/d' > "$test_dir/$variant.relocations"
                        done
                        if ! cmp -s "$test_dir/baseline.bin" "$test_dir/current.bin" ||
                            ! cmp -s "$test_dir/baseline.relocations" "$test_dir/current.relocations"; then
                            printf 'FAIL: function changed: %s SMP=%s %s %s\n' \
                                "$architecture" "$smp" "$optimization" "$method"
                            exit 1
                        fi
                    done
                    continue
                fi
                if ! cmp -s "$test_dir/baseline.o" "$test_dir/current.o"; then
                    printf 'FAIL: IPC object changed: %s SMP=%s %s %s\n' \
                        "$architecture" "$smp" "$optimization" "$component"
                    exit 1
                fi
            done
            printf 'PASS: identical %s, Notification/syscall objects and Node lookup code: %s SMP=%s %s\n' \
                "$ipc_scope" "$architecture" "$smp" "$optimization"
        done
    done
done
