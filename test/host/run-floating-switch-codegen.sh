#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
compiler=${CXX:-clang++}
objdump=${OBJDUMP:-llvm-objdump}
for arch in x86_64 aarch64; do
    if [ "$arch" = x86_64 ]; then
        arch_flags='--target=x86_64-elf -mcmodel=large -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-avx'
    else
        arch_flags='--target=aarch64-none-elf -mcpu=cortex-a72 -mgeneral-regs-only'
    fi
    "$compiler" $arch_flags -std=c++20 -O3 -DNDEBUG -ffreestanding -nostdlib \
        -nostdinc++ -fno-exceptions -fno-rtti -fno-pic -fno-pie \
        -I "$a9n_dir/src/hal/$arch/include" -I "$a9n_dir/src/hal/include" \
        -I "$a9n_dir/src/kernel/include" -I "$a9n_dir/src/liba9n/include" \
        -c "$a9n_dir/test/host/floating-switch-codegen.cpp" -o "$test_dir/switch.o"
    for probe in floating_disabled_switch floating_enabled_switch floating_enter_enabled floating_leave_enabled floating_same_owner_return floating_same_owner_switch; do
        "$objdump" -dr --demangle --disassemble-symbols="$probe" "$test_dir/switch.o" > "$test_dir/code"
        grep -q "<$probe>:" "$test_dir/code"
        case "$probe" in
            floating_disabled_switch|floating_same_owner_switch)
                if grep -Ei 'a9n::(hal|kernel)::|xsave|xrstor|%cr0|CPACR' "$test_dir/code"; then
                    echo "$arch: owner-preserving switch unexpectedly calls HAL" >&2
                    exit 1
                fi
                ;;
            floating_leave_enabled|floating_same_owner_return)
                grep -q 'a9n::hal::configure_floating_context' "$test_dir/code"
                if grep -E 'a9n::hal::(switch|restore)_floating_context' "$test_dir/code"; then
                    echo "$arch: retained owner unexpectedly transferred" >&2
                    exit 1
                fi
                ;;
            floating_enter_enabled|floating_enabled_switch)
                grep -q 'a9n::hal::switch_floating_context' "$test_dir/code"
                grep -q 'a9n::hal::restore_floating_context' "$test_dir/code"
                ;;
        esac
    done
    printf '%s: floating switch transitions and disabled fast path PASS\n' "$arch"
done
