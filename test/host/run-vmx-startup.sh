#!/bin/sh
set -eu
a9n_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test_dir=$(mktemp -d)
trap 'rm -r "$test_dir"' EXIT HUP INT TERM
compiler=${CXX:-clang++}
target_flags=
case $(uname -s) in
    Darwin)
        compiler=${CXX:-/usr/bin/clang++}
        target_flags='-arch x86_64'
        strip_flag=-Wl,-dead_strip
        ;;
    *)
        strip_flag=-Wl,--gc-sections
        ;;
esac
"$compiler" $target_flags -std=c++20 -O2 -mfsgsbase \
    -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
    -I "$a9n_dir/src/hal/x86_64/include" -I "$a9n_dir/src/hal/include" \
    -I "$a9n_dir/src/kernel/include" -I "$a9n_dir/src/liba9n/include" \
    "$a9n_dir/test/host/vmx-startup.cpp" \
    "$a9n_dir/src/liba9n/src/libc/string/string.cpp" \
    "$strip_flag" -o "$test_dir/vmx-startup"
"$test_dir/vmx-startup"
