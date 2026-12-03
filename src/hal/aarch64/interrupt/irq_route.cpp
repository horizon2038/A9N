#include <hal/aarch64/platform.hpp>
#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>
#include <hal/interrupt/interrupt_binding.hpp>
#include <kernel/process/remote_call.hpp>

namespace a9n::hal
{
    namespace
    {
        constexpr a9n::word SPI_BASE = 32;
        using detail::interrupt_binding;
        using detail::binding_state;

        hal_result configure_native(void *argument)
        {
            const auto &binding = *static_cast<interrupt_binding *>(argument);
            return aarch64::platform::configure_irq_route(
                binding.irq,
                binding.cpu,
                binding.trigger,
                binding.polarity
            );
        }

        hal_result mask_native(void *argument)
        {
            return aarch64::platform::disable_irq(static_cast<interrupt_binding *>(argument)->irq);
        }

        hal_result unmask_native(void *argument)
        {
            return aarch64::platform::enable_irq(static_cast<interrupt_binding *>(argument)->irq);
        }

        hal_result unbind_native(void *argument)
        {
            return aarch64::platform::quiesce_irq(static_cast<interrupt_binding *>(argument)->irq);
        }

        hal_result on_context(interrupt_binding &binding, remote_operation operation)
        {
            if (binding.irq < SPI_BASE)
            {
                return kernel::call_on_cpu(binding.cpu, operation, &binding);
            }
            return operation(&binding);
        }
    }

    liba9n::result<irq_scope, hal_error> get_interrupt_scope(a9n::word irq)
    {
        if (!aarch64::platform::irq_route_available(irq, kernel::BSP_ID))
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        return irq < SPI_BASE ? irq_scope::PER_CPU : irq_scope::SHARED;
    }

    hal_result bind_interrupt(a9n::word irq, a9n::word cpu, irq_trigger trigger, irq_polarity polarity)
    {
        if (cpu >= core_count() || cpu >= kernel::CPU_COUNT_MAX || trigger > irq_trigger::LEVEL
            || polarity > irq_polarity::ACTIVE_LOW
            || !aarch64::platform::irq_route_available(irq, cpu))
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        auto bind = [&](irq_scope scope) -> hal_result
        {
            interrupt_binding *free = nullptr;
            for (auto &owned : detail::bindings)
            {
                if (owned.state == binding_state::FREE)
                {
                    if (!free)
                    {
                        free = &owned;
                    }
                }
                else if (owned.irq == irq && (scope == irq_scope::SHARED || owned.cpu == cpu))
                {
                    return hal_error::TRY_AGAIN;
                }
            }
            if (!free || detail::receivers[cpu][irq] != 0)
            {
                return hal_error::TRY_AGAIN;
            }
            free->irq      = irq;
            free->cpu      = cpu;
            free->receive  = irq;
            free->trigger  = trigger;
            free->polarity = polarity;
            return on_context(*free, configure_native)
                .transform(
                    [&]()
                    {
                        detail::publish_binding(*free);
                    }
                );
        };
        return get_interrupt_scope(irq).and_then(bind);
    }

    hal_result mask_interrupt(a9n::word irq, a9n::word cpu, bool masked)
    {
        auto *binding = detail::find_binding(irq, cpu);
        if (!binding || binding->state == binding_state::CLOSING)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        if (masked)
        {
            return on_context(*binding, mask_native);
        }
        return on_context(*binding, unmask_native);
    }

    hal_result unbind_interrupt(a9n::word irq, a9n::word cpu)
    {
        auto *binding = detail::find_binding(irq, cpu);
        if (!binding)
        {
            return {};
        }
        binding->state = binding_state::CLOSING;
        return on_context(*binding, unbind_native)
            .transform(
                [&]()
                {
                    detail::receivers[cpu][binding->receive] = 0;
                    binding->state                           = binding_state::FREE;
                }
            );
    }

}
