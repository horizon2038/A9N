#include <hal/aarch64/platform.hpp>

#include <hal/arch/arch_types.hpp>
#include <kernel/memory/memory.hpp>
#include <kernel/utility/logger.hpp>

namespace a9n::hal::aarch64::platform
{
    namespace
    {
        inline a9n::word interrupt_count = 0;
        inline uint8_t   cpu_targets[a9n::kernel::CPU_COUNT_MAX] {};

        volatile uint32_t &gicd(a9n::word offset)
        {
            return *a9n::kernel::physical_to_virtual_pointer<volatile uint32_t>(
                GIC_DISTRIBUTOR_BASE + offset
            );
        }

        volatile uint32_t &gicc(a9n::word offset)
        {
            return *a9n::kernel::physical_to_virtual_pointer<volatile uint32_t>(
                GIC_CPU_INTERFACE_BASE + offset
            );
        }
    }

    hal_result init_interrupt_controller()
    {
        a9n::kernel::utility::logger::printh(
            "GICv2: distributor=0x%016llx, CPU-interface=0x%016llx\n",
            GIC_DISTRIBUTOR_BASE,
            GIC_CPU_INTERFACE_BASE
        );
        gicd(0x000)     = 0;
        gicc(0x000)     = 0;

        interrupt_count = ((gicd(0x004) & 0x1f) + 1) * 32;
        if (interrupt_count > a9n::hal::IRQ_NUMBER_MAX)
        {
            interrupt_count = a9n::hal::IRQ_NUMBER_MAX;
        }
        a9n::kernel::utility::logger::printh(
            "GICv2: configuring %llu interrupt IDs.\n",
            interrupt_count
        );

        for (a9n::word irq = 0; irq < interrupt_count; irq += 32)
        {
            const auto index        = irq / 32;
            gicd(0x080 + index * 4) = 0xffffffff; // Group 1/non-secure.
            gicd(0x180 + index * 4) = 0xffffffff; // Disable.
            gicd(0x280 + index * 4) = 0xffffffff; // Clear pending.
        }

        for (a9n::word irq = 0; irq < interrupt_count; irq += 4)
        {
            gicd(0x400 + irq) = 0xa0a0a0a0;
            if (irq >= 32)
            {
                gicd(0x800 + irq) = 0; // Unowned SPIs have no destination.
            }
        }

        // Interrupts are assigned to Group 1 above. Enable both groups so the
        // same setup works whether firmware leaves us in the secure or the
        // non-secure GICv2 register view.
        gicd(0x000) = 3;
        asm volatile("dsb sy; isb" ::: "memory");
        return init_current_core_interrupt_controller();
    }

    hal_result init_current_core_interrupt_controller()
    {
        auto save_target = [](a9n::word core) -> hal_result
        {
            if (core >= a9n::kernel::CPU_COUNT_MAX)
            {
                return hal_error::ILLEGAL_ARGUMENT;
            }
            cpu_targets[core] = static_cast<uint8_t>(gicd(0x800));
            asm volatile("dsb sy" ::: "memory");
            return {};
        };

        // SGI and PPI state is banked per GICv2 CPU interface.
        gicd(0x080) = 0xffffffff;
        gicd(0x180) = 0xffffffff;
        gicd(0x280) = 0xffffffff;
        for (a9n::word irq = 0; irq < 32; irq += 4)
        {
            gicd(0x400 + irq) = 0xa0a0a0a0;
        }

        gicc(0x000) = 0;
        gicc(0x004) = 0xff; // Priority mask.
        gicc(0x008) = 0x3;  // No priority grouping.
        // AckCtl lets a Secure GICC_IAR access acknowledge Group 1. It is
        // ignored in the Non-secure view, where IAR already aliases Group 1.
        gicc(0x000) = 7;
        asm volatile("dsb sy; isb" ::: "memory");
        a9n::word mpidr {};
        asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
        a9n::kernel::utility::logger::printh(
            "GICv2 CPU interface enabled: MPIDR=0x%016llx, priority-mask=0xff\n",
            mpidr
        );
        return a9n::hal::current_core_number()
            .transform_error([](hal_error) { return hal_error::ILLEGAL_ARGUMENT; })
            .and_then(save_target);
    }

    hal_result enable_irq(a9n::word irq_number)
    {
        if (irq_number >= interrupt_count)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        gicd(0x100 + (irq_number / 32) * 4) = 1U << (irq_number % 32);
        asm volatile("dsb sy" ::: "memory");
        return {};
    }

    bool irq_route_available(a9n::word irq, a9n::word cpu)
    {
        return irq >= 16 && irq < interrupt_count && irq != GENERIC_TIMER_IRQ
            && cpu < a9n::kernel::CPU_COUNT_MAX && cpu_targets[cpu] != 0;
    }

    hal_result configure_irq_route(a9n::word irq, a9n::word cpu,
                                   kernel::irq_trigger trigger, kernel::irq_polarity polarity)
    {
        if (!irq_route_available(irq, cpu) || trigger > kernel::irq_trigger::LEVEL
            || polarity > kernel::irq_polarity::ACTIVE_LOW)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        if (polarity == kernel::irq_polarity::ACTIVE_LOW)
        {
            return hal_error::UNSUPPORTED; // This GIC input has no polarity inverter.
        }
        auto configure = [&]() -> hal_result
        {
            const auto shift = 2 * (irq % 16);
            const auto offset = 0xc00 + (irq / 16) * 4;
            const auto old = gicd(offset);
            auto desired = old;
            if (trigger != kernel::irq_trigger::KEEP)
            {
                desired &= ~(2U << shift);
                if (trigger == kernel::irq_trigger::EDGE)
                {
                    desired |= 2U << shift;
                }
                if (desired != old)
                {
                    gicd(offset) = desired;
                    asm volatile("dsb sy" ::: "memory");
                }
                if ((gicd(offset) & (2U << shift)) != (desired & (2U << shift)))
                {
                    gicd(offset) = old;
                    asm volatile("dsb sy; isb" ::: "memory");
                    return hal_error::UNSUPPORTED;
                }
            }
            if (irq >= 32)
            {
                const auto target_shift = 8 * (irq % 4);
                const auto target_offset = 0x800 + (irq / 4) * 4;
                const auto old_target = gicd(target_offset);
                const auto target = static_cast<uint32_t>(cpu_targets[cpu]) << target_shift;
                gicd(target_offset) = (old_target & ~(0xffU << target_shift)) | target;
                asm volatile("dsb sy" ::: "memory");
                if ((gicd(target_offset) & (0xffU << target_shift)) != target)
                {
                    gicd(target_offset) = old_target;
                    gicd(offset) = old;
                    asm volatile("dsb sy; isb" ::: "memory");
                    return hal_error::UNSUPPORTED;
                }
            }
            asm volatile("dsb sy; isb" ::: "memory");
            return {};
        };
        return disable_irq(irq).and_then(configure);
    }

    hal_result quiesce_irq(a9n::word irq)
    {
        return disable_irq(irq).and_then([&]() -> hal_result
        {
            gicd(0x280 + (irq / 32) * 4) = 1U << (irq % 32);
            asm volatile("dsb sy; isb" ::: "memory");
            const auto bit = 1U << (irq % 32);
            if ((gicd(0x200 + (irq / 32) * 4) | gicd(0x300 + (irq / 32) * 4)) & bit)
            {
                return hal_error::TRY_AGAIN;
            }
            return {};
        });
    }

    hal_result disable_irq(a9n::word irq_number)
    {
        if (irq_number >= interrupt_count)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        gicd(0x180 + (irq_number / 32) * 4) = 1U << (irq_number % 32);
        asm volatile("dsb sy" ::: "memory");
        return {};
    }

    a9n::word acknowledge_irq()
    {
        // Preserve the source CPU bits carried by an SGI acknowledgement;
        // GICC_EOIR requires the complete value returned by GICC_IAR.
        return gicc(0x00c);
    }

    void end_of_interrupt(a9n::word irq_number)
    {
        gicc(0x010) = static_cast<uint32_t>(irq_number);
        asm volatile("dsb sy" ::: "memory");
    }

    hal_result send_sgi(a9n::word sgi, a9n::word core_number)
    {
        if (sgi >= 16 || core_number >= a9n::kernel::CPU_COUNT_MAX || cpu_targets[core_number] == 0)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        gicd(0xf00) = static_cast<uint32_t>(static_cast<uint32_t>(cpu_targets[core_number]) << 16) | sgi;
        asm volatile("dsb sy" ::: "memory");
        return {};
    }
}
