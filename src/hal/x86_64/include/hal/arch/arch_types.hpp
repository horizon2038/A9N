#ifndef A9N_HAL_ARCH_ARCH_TYPES_HPP
#define A9N_HAL_ARCH_ARCH_TYPES_HPP

#include <kernel/types.hpp>

namespace a9n::hal
{
    // memory
    inline constexpr a9n::word BYTE_BITS           = 8;
    inline constexpr a9n::word PAGE_SIZE           = 0x1000; // 4096
    inline constexpr a9n::word KERNEL_VIRTUAL_BASE = 0xFFFF800000000000;
    inline constexpr a9n::word USER_VIRTUAL_BASE   = 0x0;

    // context
    inline constexpr a9n::word HARDWARE_CONTEXT_SIZE    = 23;
    inline constexpr a9n::word MESSAGE_REGISTER_COUNT   = 10; // MR0-MR9, before the IPC buffer.
    inline constexpr a9n::word FIRST_LIVE_TLS_REGISTER  = 20; // GS_BASE
    inline constexpr a9n::word FLOATING_CONTEXT_SIZE    = 256;
    inline constexpr a9n::word VIRTUAL_CPU_CONTEXT_SIZE = a9n::PAGE_SIZE * 4;
    inline constexpr a9n::word VIRTUAL_CPU_STATE_COUNT  = 64;

    inline constexpr a9n::word IRQ_NUMBER_MAX           = 256;

    // WIP
    inline constexpr a9n::word FPU_CONTEXT_SIZE            = 0;
    inline constexpr a9n::word VIRTUAL_MEMORY_CONTEXT_SIZE = 1;

    // 2MiB
    inline constexpr a9n::word INITIAL_FRAME_SIZE_BITS = 12;
}

#endif
