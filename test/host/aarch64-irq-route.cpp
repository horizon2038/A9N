#include <hal/aarch64/platform.hpp>
#include <hal/interface/cpu.hpp>
#include <hal/interrupt/interrupt_binding.hpp>
#include <kernel/config.hpp>
#include <kernel/process/remote_call.hpp>
#include <stdio.h>
#include <stdlib.h>

using namespace a9n::hal;

#define CHECK(e) \
    do \
    { \
        if (!(e)) \
        { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); \
            abort(); \
        } \
    } while (0)

namespace
{
    constexpr a9n::word TEST_PPI = 20;
    constexpr a9n::word TEST_SPI = 40;
    a9n::word           current_cpu, remote_calls, configured_cpu;
    bool                configure_failure, pending;
    bool                enabled[a9n::kernel::CPU_COUNT_MAX][IRQ_NUMBER_MAX] {};
    irq_trigger         actual_trigger[a9n::kernel::CPU_COUNT_MAX][IRQ_NUMBER_MAX] {};
}

namespace a9n::hal
{
    a9n::word core_count()
    {
        if (kernel::SMP_ENABLED)
        {
            return 4;
        }
        return 1;
    }
}

namespace a9n::kernel
{
    hal::hal_result call_on_cpu(a9n::word cpu, hal::remote_operation operation, void *argument)
    {
        const auto saved = current_cpu;
        if (cpu != current_cpu)
        {
            ++remote_calls;
        }
        current_cpu = cpu;
        auto result = operation(argument);
        current_cpu = saved;
        return result;
    }
}

namespace a9n::hal::aarch64::platform
{
    bool irq_route_available(a9n::word irq, a9n::word cpu)
    {
        return irq >= 16 && irq < IRQ_NUMBER_MAX && irq != GENERIC_TIMER_IRQ && cpu < core_count();
    }

    hal_result
        configure_irq_route(a9n::word irq, a9n::word cpu, irq_trigger trigger, irq_polarity polarity)
    {
        if (configure_failure || polarity == irq_polarity::ACTIVE_LOW)
        {
            return hal_error::UNSUPPORTED;
        }
        if (irq < 32)
        {
            CHECK(current_cpu == cpu); // Banked PPI registers must run on their owner CPU.
        }
        configured_cpu = cpu;
        if (trigger != irq_trigger::KEEP)
        {
            actual_trigger[cpu][irq] = trigger;
        }
        enabled[cpu][irq] = false;
        return {};
    }

    hal_result enable_irq(a9n::word irq)
    {
        const auto instance    = irq < 32 ? current_cpu : 0;
        enabled[instance][irq] = true;
        return {};
    }

    hal_result disable_irq(a9n::word irq)
    {
        const auto instance    = irq < 32 ? current_cpu : 0;
        enabled[instance][irq] = false;
        return {};
    }

    hal_result quiesce_irq(a9n::word irq)
    {
        enabled[current_cpu][irq] = false;
        if (pending)
        {
            return hal_error::TRY_AGAIN;
        }
        return {};
    }
}

int main()
{
    const auto target = core_count() - 1;
    CHECK(get_interrupt_scope(TEST_PPI).unwrap() == irq_scope::PER_CPU);
    CHECK(get_interrupt_scope(TEST_SPI).unwrap() == irq_scope::SHARED);
    CHECK(!get_interrupt_scope(2));
    CHECK(!get_interrupt_scope(aarch64::platform::GENERIC_TIMER_IRQ));
    CHECK(!get_interrupt_scope(IRQ_NUMBER_MAX));
    CHECK(!bind_interrupt(TEST_PPI, core_count(), irq_trigger::KEEP, irq_polarity::KEEP));
    CHECK(!bind_interrupt(TEST_PPI, target, static_cast<irq_trigger>(3), irq_polarity::KEEP));
    CHECK(!bind_interrupt(TEST_PPI, target, irq_trigger::KEEP, static_cast<irq_polarity>(3)));
    configure_failure = true;
    CHECK(!bind_interrupt(TEST_PPI, target, irq_trigger::KEEP, irq_polarity::KEEP));
    CHECK(detail::receivers[target][TEST_PPI] == 0);
    configure_failure = false;
    CHECK(!bind_interrupt(TEST_PPI, target, irq_trigger::EDGE, irq_polarity::ACTIVE_LOW));
    actual_trigger[target][TEST_PPI] = irq_trigger::LEVEL;
    CHECK(bind_interrupt(TEST_PPI, target, irq_trigger::KEEP, irq_polarity::ACTIVE_HIGH));
    CHECK(actual_trigger[target][TEST_PPI] == irq_trigger::LEVEL);
    CHECK(!enabled[target][TEST_PPI]);
    CHECK(!bind_interrupt(TEST_PPI, target, irq_trigger::KEEP, irq_polarity::KEEP));
    if (a9n::kernel::SMP_ENABLED)
    {
        CHECK(bind_interrupt(TEST_PPI, 0, irq_trigger::EDGE, irq_polarity::KEEP));
        CHECK(unbind_interrupt(TEST_PPI, 0));
    }
    const auto before_unmask = remote_calls;
    CHECK(mask_interrupt(TEST_PPI, target, false));
    CHECK(enabled[target][TEST_PPI]); // Applied before success, not merely queued.
    CHECK(remote_calls == before_unmask + static_cast<a9n::word>(target != current_cpu));
    const auto before_mask = remote_calls;
    CHECK(mask_interrupt(TEST_PPI, target, true));
    CHECK(!enabled[target][TEST_PPI]); // Both operations use the stored CPU's banked registers.
    CHECK(remote_calls == before_mask + static_cast<a9n::word>(target != current_cpu));
    CHECK(mask_interrupt(TEST_PPI, target, false));
    CHECK(enabled[target][TEST_PPI]);
    pending = true;
    CHECK(!unbind_interrupt(TEST_PPI, target));
    CHECK(!mask_interrupt(TEST_PPI, target, false));
    CHECK(!mask_interrupt(TEST_PPI, target, true));
    CHECK(!bind_interrupt(TEST_PPI, target, irq_trigger::KEEP, irq_polarity::KEEP));
    pending = false;
    CHECK(unbind_interrupt(TEST_PPI, target));
    CHECK(unbind_interrupt(TEST_PPI, target)); // Idempotent cleanup.
    CHECK(bind_interrupt(TEST_PPI, target, irq_trigger::EDGE, irq_polarity::KEEP));
    CHECK(actual_trigger[target][TEST_PPI] == irq_trigger::EDGE);
    CHECK(unbind_interrupt(TEST_PPI, target));
    const auto before_shared = remote_calls;
    CHECK(bind_interrupt(TEST_SPI, target, irq_trigger::LEVEL, irq_polarity::KEEP));
    CHECK(configured_cpu == target);
    CHECK(!bind_interrupt(TEST_SPI, 0, irq_trigger::KEEP, irq_polarity::KEEP));
    CHECK(mask_interrupt(TEST_SPI, target, false));
    CHECK(enabled[0][TEST_SPI]);
    CHECK(mask_interrupt(TEST_SPI, target, true));
    CHECK(!enabled[0][TEST_SPI]);
    CHECK(unbind_interrupt(TEST_SPI, target));
    CHECK(remote_calls == before_shared); // No unconditional ACK forwarding for globally accessible
                                          // SPI.
    puts(
        "PASS: AArch64 PPI/SPI ownership, banked CPU context, KEEP, rollback and synchronous "
        "mask/unmask"
    );
}
