#ifndef A9N_KERNEL_PROCESS_CPU_HPP
#define A9N_KERNEL_PROCESS_CPU_HPP

#include <kernel/process/process.hpp>
#include <kernel/process/process_manager.hpp>
#include <kernel/types.hpp>
#include <kernel/virtualization/virtual_cpu.hpp>
#include <liba9n/libcxx/array>
#include <liba9n/result/result.hpp>
#include <stddef.h>

namespace a9n::kernel
{
    inline constexpr a9n::word CPU_COUNT_MAX         = 64;
    inline constexpr a9n::word KERNEL_STACK_SIZE_MAX = a9n::PAGE_SIZE * 2;
    inline constexpr a9n::word BSP_ID                = 0;

    using kernel_stack = liba9n::std::array<uint8_t, KERNEL_STACK_SIZE_MAX>;

    struct alignas(a9n::WORD_BITS) cpu_local_variable
    {
        // kernel_stack_top is the top address of the stack.
        // NOTE: that the value is pushed downwards.
        uint8_t *kernel_stack_pointer;

        union
        {
            // hardware_context is a first member of process
            process          *current_process;
            hardware_context *current_context;
        };

        a9n::kernel::virtual_cpu *current_virtual_cpu;

        a9n::word core_number;
        a9n::word scratch; // for temporary use in context switch, etc.

        // Keep direct IPC switch state in the first cache line.
        // The live floating bank may belong to a process other than current_process.
        alignas(sizeof(a9n::word)) process *fpu_owner { nullptr };
        bool is_idle { false };

        alignas(a9n::WORD_BITS) process_manager process_manager_core {};

        // Other CPUs can queue a reschedule here without writing the first line.
        alignas(sizeof(a9n::word)) process *pending_reschedule_target { nullptr };
    } __attribute__((packed));

    // These fields are consumed directly by the x86-64 syscall/interrupt assembly through GS.
    static_assert(offsetof(cpu_local_variable, kernel_stack_pointer) == 0x00);
    static_assert(offsetof(cpu_local_variable, current_process) == 0x08);
    static_assert(offsetof(cpu_local_variable, scratch) == 0x20);

    static_assert(offsetof(cpu_local_variable, fpu_owner) == 0x28);
    static_assert(offsetof(cpu_local_variable, is_idle) == 0x30);
    static_assert(offsetof(cpu_local_variable, process_manager_core) == 0x40);

    inline cpu_local_variable cpu_local_variables[CPU_COUNT_MAX];
    inline kernel_stack       kernel_stacks[CPU_COUNT_MAX];

    // kernel-level initialization
    inline void init_cpu_local_variable()
    {
        for (auto i = 0; i < CPU_COUNT_MAX; i++)
        {
            // *unsafe* configure kernel stack top
            uint8_t *kernel_stack_pointer = kernel_stacks[i].data() + KERNEL_STACK_SIZE_MAX;
            cpu_local_variables[i].kernel_stack_pointer = kernel_stack_pointer;

            // 1:1 map
            cpu_local_variables[i].core_number = i;
            cpu_local_variables[i].fpu_owner = nullptr;
        }
    }
}

#endif
