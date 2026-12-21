#ifndef A9N_HAL_X86_64_FLOATING_POINT_HPP
#define A9N_HAL_X86_64_FLOATING_POINT_HPP

#include <hal/x86_64/arch/control_register.hpp>
#include <kernel/process/process.hpp>

namespace a9n::hal::x86_64
{
    inline uint64_t x_save_mask = 0;

    inline namespace x_cr0_flag
    {
        inline constexpr uint64_t X87      = 1 << 0;
        inline constexpr uint64_t SSE      = 1 << 1;
        inline constexpr uint64_t AVX      = 1 << 2;
        inline constexpr uint64_t BNDREGS  = 1 << 3;
        inline constexpr uint64_t BNDCSR   = 1 << 4;
        inline constexpr uint64_t OPMASK   = 1 << 5;
        inline constexpr uint64_t ZMM_HI   = 1 << 6;
        inline constexpr uint64_t HI16_ZMM = 1 << 7;
        inline constexpr uint64_t RESERVED = 1 << 8;
        inline constexpr uint64_t PKRU     = 1 << 9;
    };

    alignas(64) inline a9n::kernel::floating_context initial_floating_context {};

    inline void     configure_floating_access(bool use_fpu);
    inline void     init_floating_context_template(void);
    inline void     reset_floating_unit(void);
    inline void     x_save_opt(a9n::kernel::floating_context *context, uint64_t mask);
    inline void     x_restore(a9n::kernel::floating_context *context, uint64_t mask);
    inline uint64_t x_get_cr0(void);
    inline uint64_t x_get_bitmap(uint32_t index);
    inline void     x_set_bitmap(uint32_t index, uint64_t value);

    inline void configure_floating_mode(void)
    {
        // XSAVE/XRSTOR themselves require TS=0. Establish the same disabled
        // state on every CPU before the first process is dispatched.
        _write_cr0(
            (_read_cr0() & ~(cr0_flag::EMULATION | cr0_flag::TASK_SWITCHED))
            | cr0_flag::MONITOR_COPROCESSOR | cr0_flag::NUMERIC_ERROR
        );
        uint64_t mask
            // = x_get_cr0()     // :)
            = x_cr0_flag::X87 // always must be set
            | x_cr0_flag::SSE // mxcsr and xmm
            | x_cr0_flag::AVX // ymm
            ;

        x_set_bitmap(0, mask);

        x_save_mask = x_get_cr0();

        init_floating_context_template();
        configure_floating_access(false);
    }

    inline void init_floating_context(a9n::kernel::floating_context &context)
    {
        context = initial_floating_context;
    }

    inline void switch_floating_context(
        a9n::kernel::floating_context &previous,
        a9n::kernel::floating_context &next
    )
    {
        const auto mask = x_save_mask;
        x_save_opt(&previous, mask);
        x_restore(&next, mask);
    }

    inline void restore_floating_context(a9n::kernel::floating_context &context)
    {
        x_restore(&context, x_save_mask);
    }

    inline void configure_floating_access(bool use_fpu)
    {
        const auto current    = _read_cr0();
        auto       configured = current & ~cr0_flag::TASK_SWITCHED;
        if (!use_fpu)
        {
            // MP makes WAIT/FWAIT obey TS as well as x87/MMX/SSE/AVX operations.
            configured = current | cr0_flag::TASK_SWITCHED | cr0_flag::MONITOR_COPROCESSOR;
        }
        if (configured != current)
        {
            _write_cr0(configured);
        }
    }

    // Native state-operation helpers.
    inline void init_floating_context_template(void)
    {
        // XCR0 / x_save_mask configured first
        reset_floating_unit();
        x_save_opt(&initial_floating_context, x_save_mask);
    }

    inline void reset_floating_unit(void)
    {
        alignas(16) static constexpr uint32_t DEFAULT_MXCSR = 0x1F80;

        asm volatile(
            "finit\n"
            "ldmxcsr %0\n"
            :
            : "m"(DEFAULT_MXCSR)
            : "memory"
        );
    }

    inline void x_save(a9n::kernel::floating_context *context, uint64_t mask)
    {
        asm volatile(
            "xsave64 %0"
            : "+m"(*context)
            : "a"(mask & 0xFFFF'FFFF),        // lower 32-bit
              "d"((mask >> 32) & 0xFFFF'FFFF) // upper 32-bit
            : "memory"
        );
    }

    inline void x_save_opt(a9n::kernel::floating_context *context, uint64_t mask)
    {
        asm volatile(
            "xsaveopt64 %0"
            : "+m"(*context)
            : "a"(mask & 0xFFFF'FFFF),        // lower 32-bit
              "d"((mask >> 32) & 0xFFFF'FFFF) // upper 32-bit
            : "memory"
        );
    }

    inline void x_restore(a9n::kernel::floating_context *context, uint64_t mask)
    {
        asm volatile(
            "xrstor64 %0"
            :
            : "m"(*context),
              "a"(mask & 0xFFFF'FFFF),        // lower 32-bit
              "d"((mask >> 32) & 0xFFFF'FFFF) // upper 32-bit
            : "memory"
        );
    }

    inline uint64_t x_get_cr0(void)
    {
        return x_get_bitmap(0);
    }

    inline uint64_t x_get_in_use(void)
    {
        return x_get_bitmap(1);
    }

    inline void x_set_bitmap(uint32_t index, uint64_t value)
    {
        uint32_t low  = value & 0xFFFF'FFFF;
        uint32_t high = (value >> 32) & 0xFFFF'FFFF;

        asm volatile("xsetbv" : : "a"(low), "c"(index), "d"(high));
    }

    inline uint64_t x_get_bitmap(uint32_t index)
    {
        uint32_t low;
        uint32_t high;

        asm volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(index));

        return low | (static_cast<uint64_t>(high) << 32);
    }
}

#endif
