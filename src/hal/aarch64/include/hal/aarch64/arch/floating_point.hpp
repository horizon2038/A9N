#ifndef A9N_HAL_AARCH64_FLOATING_POINT_HPP
#define A9N_HAL_AARCH64_FLOATING_POINT_HPP

#include <hal/aarch64/arch/arch_context.hpp>
#include <kernel/process/process.hpp>

namespace a9n::hal::aarch64
{
    inline void configure_floating_access(bool use_fpu)
    {
        constexpr a9n::word FPEN_MASK = a9n::word { 3 } << 20;
        a9n::word current {};
        asm volatile("mrs %0, cpacr_el1" : "=r"(current));
        // FPEN=01 traps EL0 but permits the kernel's save/restore at EL1.
        a9n::word access = a9n::word { 1 } << 20;
        if (use_fpu)
        {
            access = FPEN_MASK;
        }
        const auto configured = (current & ~FPEN_MASK) | access;
        if (configured != current)
        {
            asm volatile("msr cpacr_el1, %0; isb" : : "r"(configured) : "memory");
        }
    }

    inline void switch_floating_context(
        a9n::kernel::floating_context &previous,
        a9n::kernel::floating_context &next
    )
    {
        aarch64_save_floating_context(previous.data());
        aarch64_restore_floating_context(next.data());
    }

    inline void restore_floating_context(a9n::kernel::floating_context &context)
    {
        aarch64_restore_floating_context(context.data());
    }
}

#endif
