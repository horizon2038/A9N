#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>
#include <hal/interrupt/interrupt_binding.hpp>
#include <kernel/process/remote_call.hpp>
#include <hal/x86_64/arch/cpu.hpp>
#include <hal/x86_64/interrupt/apic.hpp>
#include <hal/x86_64/interrupt/interrupt.hpp>

namespace a9n::hal::x86_64
{
    namespace
    {
        constexpr a9n::word IO_APIC_MAX = 16;
        io_apic             controllers[IO_APIC_MAX] {};
        a9n::word           controller_count { 0 };
    }

    hal_result io_apic::configure_entry(uint8_t pin, uint64_t data)
    {
        const uint32_t reg = io_apic_register_index::REDIRECTION_TABLE + pin * 2;
        return write(reg, static_cast<uint32_t>(data))
            .and_then(
                [&]() -> hal_result
                {
                    return write(reg + 1, static_cast<uint32_t>(data >> 32));
                }
            );
    }

    hal_result io_apic::init(const madt_io_apic &entry)
    {
        base_address          = entry.io_apic_address;
        global_interrupt_base = entry.global_system_interrupt_base;
        return configure_registers()
            .and_then(
                [this]()
                {
                    return read(io_apic_register_index::VERSION);
                }
            )
            .and_then(
                [this](uint32_t version) -> hal_result
                {
                    redirection_count = ((version >> 16) & 0xff) + 1;
                    // IOREGSEL is 8 bits; each entry consumes two registers.
                    if (redirection_count > (256 - io_apic_register_index::REDIRECTION_TABLE) / 2)
                    {
                        return hal_error::UNSUPPORTED;
                    }
                    for (uint32_t pin = 0; pin < redirection_count; ++pin)
                    {
                        auto result = configure_entry(static_cast<uint8_t>(pin), uint64_t { 1 } << 16);
                        if (!result)
                        {
                            return result;
                        }
                    }
                    return {};
                }
            );
    }

    bool io_apic::owns(a9n::word gsi) const
    {
        return gsi >= global_interrupt_base && gsi - global_interrupt_base < redirection_count;
    }

    hal_result io_apic::route(
        a9n::word            gsi,
        uint8_t              vector,
        uint8_t              destination,
        kernel::irq_trigger  trigger,
        kernel::irq_polarity polarity
    )
    {
        if (!owns(gsi))
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        return mask(gsi, true).and_then(
            [&]() -> hal_result
            {
                const auto data = make_redirect_entry(
                    vector,
                    FIXED,
                    PHYSICAL,
                    IDLE,
                    polarity == kernel::irq_polarity::ACTIVE_LOW ? ACTIVE_LOW : ACTIVE_HIGH,
                    trigger == kernel::irq_trigger::LEVEL ? LEVEL : EDGE,
                    MASKED,
                    destination
                );
                return configure_entry(static_cast<uint8_t>(gsi - global_interrupt_base), data);
            }
        );
    }

    hal_result io_apic::mask(a9n::word gsi, bool masked)
    {
        if (!owns(gsi))
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        const auto reg = io_apic_register_index::REDIRECTION_TABLE + 2 * (gsi - global_interrupt_base);
        return read(reg).and_then(
            [&](uint32_t old) -> hal_result
            {
                auto value = old & ~(uint32_t { 1 } << 16);
                if (masked)
                {
                    value |= uint32_t { 1 } << 16;
                }
                return write(reg, value)
                    .and_then(
                        [&]()
                        {
                            return read(reg);
                        }
                    )
                    .and_then(
                        [](uint32_t) -> hal_result
                        {
                            return {};
                        }
                    ); // Flush the posted write.
            }
        );
    }

    liba9n::result<bool, hal_error> io_apic::delivery_pending(a9n::word gsi)
    {
        if (!owns(gsi))
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        return read(io_apic_register_index::REDIRECTION_TABLE + 2 * (gsi - global_interrupt_base))
            .transform(
                [](uint32_t value)
                {
                    return (value & ((uint32_t { 1 } << 12) | (uint32_t { 1 } << 14))) != 0;
                }
            );
    }

    liba9n::result<uint32_t, hal_error> io_apic::input_configuration(a9n::word gsi)
    {
        if (!owns(gsi))
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        return read(io_apic_register_index::REDIRECTION_TABLE + 2 * (gsi - global_interrupt_base));
    }

    hal_result initialize_io_apics(madt *table)
    {
        if (!table || table->header.length < sizeof(madt))
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        controller_count = 0;
        auto *entry      = reinterpret_cast<uint8_t *>(table) + sizeof(madt);
        auto *end        = reinterpret_cast<uint8_t *>(table) + table->header.length;
        while (entry < end)
        {
            if (static_cast<size_t>(end - entry) < sizeof(madt_entry_header))
            {
                return hal_error::ILLEGAL_ARGUMENT;
            }
            const auto *header = reinterpret_cast<madt_entry_header *>(entry);
            if (header->length < sizeof(madt_entry_header) || header->length > end - entry)
            {
                return hal_error::ILLEGAL_ARGUMENT;
            }
            if (header->type == madt_entry_type::IO_APIC)
            {
                if (header->length < sizeof(madt_io_apic) || controller_count == IO_APIC_MAX)
                {
                    return hal_error::UNSUPPORTED;
                }
                auto initialized
                    = controllers[controller_count].init(*reinterpret_cast<madt_io_apic *>(entry));
                if (!initialized)
                {
                    return initialized;
                }
                ++controller_count;
            }
            entry += header->length;
        }
        if (controller_count == 0)
        {
            return hal_error::NO_SUCH_DEVICE;
        }
        return {};
    }

    liba9n::result<liba9n::not_null<io_apic>, hal_error> find_io_apic(a9n::word gsi)
    {
        io_apic *found = nullptr;
        for (a9n::word i = 0; i < controller_count; ++i)
        {
            if (controllers[i].owns(gsi))
            {
                if (found)
                {
                    return hal_error::ILLEGAL_ARGUMENT; // Overlapping firmware ranges.
                }
                found = &controllers[i];
            }
        }
        if (!found)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        return *found;
    }
}

namespace a9n::hal
{
    namespace
    {
        // PC99 fixed resource convention, shared with the user Platform Driver.
        constexpr a9n::word MSI_IRQ_BASE = a9n::word { 1 } << 32;
        constexpr a9n::word VECTOR_FIRST = static_cast<a9n::word>(x86_64::reserved_irq::IO_BASE);
        constexpr a9n::word VECTOR_END   = static_cast<a9n::word>(x86_64::reserved_irq::IPI_HALT);
        using detail::interrupt_binding;
        using detail::binding_state;

        bool message_resource(a9n::word irq)
        {
            return irq >= MSI_IRQ_BASE + VECTOR_FIRST && irq < MSI_IRQ_BASE + VECTOR_END;
        }

        hal_result mask_binding(const interrupt_binding &binding, bool masked)
        {
            if (message_resource(binding.irq))
            {
                return {}; // Device-side MSI masking belongs to the user driver.
            }
            return x86_64::find_io_apic(binding.irq)
                .and_then(
                    [&](liba9n::not_null<x86_64::io_apic> controller)
                    {
                        return controller->mask(binding.irq, masked);
                    }
                );
        }

        hal_result check_local_drain(void *argument)
        {
            const auto &binding = *static_cast<interrupt_binding *>(argument);
            const auto  bank    = (binding.receive / 32) * 0x10;
            return x86_64::local_apic_core.read(x86_64::local_apic_offset::INTERRUPT_REQUEST + bank)
                .and_then(
                    [&](uint32_t irr) -> hal_result
                    {
                        return x86_64::local_apic_core
                            .read(x86_64::local_apic_offset::IN_SERVICE + bank)
                            .and_then(
                                [&](uint32_t isr) -> hal_result
                                {
                                    if ((irr | isr) & (uint32_t { 1 } << (binding.receive % 32)))
                                    {
                                        return hal_error::TRY_AGAIN;
                                    }
                                    return {};
                                }
                            );
                    }
                );
        }
    }

    liba9n::result<irq_scope, hal_error> get_interrupt_scope(a9n::word irq)
    {
        if (message_resource(irq))
        {
            return irq_scope::PER_CPU;
        }
        if (irq > UINT32_MAX)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        return x86_64::find_io_apic(irq).transform(
            [](liba9n::not_null<x86_64::io_apic>)
            {
                return irq_scope::SHARED;
            }
        );
    }

    hal_result bind_interrupt(a9n::word irq, a9n::word cpu, irq_trigger trigger, irq_polarity polarity)
    {
        if (cpu >= core_count() || cpu >= kernel::CPU_COUNT_MAX
            || x86_64::arch_cpu_local_variables[cpu].local_apic_id >= UINT8_MAX
            || trigger > irq_trigger::LEVEL || polarity > irq_polarity::ACTIVE_LOW)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        auto bind = [&](irq_scope scope) -> hal_result
        {
            auto receive = VECTOR_FIRST;
            if (scope == irq_scope::PER_CPU)
            {
                receive = irq - MSI_IRQ_BASE;
                if ((trigger != irq_trigger::KEEP && trigger != irq_trigger::EDGE)
                    || (polarity != irq_polarity::KEEP && polarity != irq_polarity::ACTIVE_HIGH))
                {
                    return hal_error::UNSUPPORTED;
                }
                trigger  = irq_trigger::EDGE;
                polarity = irq_polarity::ACTIVE_HIGH;
            }
            auto resolve_input = [&]() -> hal_result
            {
                if (scope == irq_scope::PER_CPU)
                {
                    return {};
                }
                return x86_64::find_io_apic(irq)
                    .and_then(
                        [&](liba9n::not_null<x86_64::io_apic> controller)
                        {
                            return controller->input_configuration(irq);
                        }
                    )
                    .and_then(
                        [&](uint32_t value) -> hal_result
                        {
                            if (trigger == irq_trigger::KEEP)
                            {
                                trigger = (value & (1U << 15)) ? irq_trigger::LEVEL : irq_trigger::EDGE;
                            }
                            if (polarity == irq_polarity::KEEP)
                            {
                                polarity = (value & (1U << 13)) ? irq_polarity::ACTIVE_LOW :
                                                                  irq_polarity::ACTIVE_HIGH;
                            }
                            return {};
                        }
                    );
            };
            auto reserve_receiver = [&]() -> hal_result
            {
                interrupt_binding *free = nullptr;
                bool               unavailable[IRQ_NUMBER_MAX] {};
                for (auto &owned : detail::bindings)
                {
                    if (owned.state == binding_state::FREE)
                    {
                        if (!free)
                        {
                            free = &owned;
                        }
                        continue;
                    }
                    if (owned.irq == irq && (scope == irq_scope::SHARED || owned.cpu == cpu))
                    {
                        return hal_error::TRY_AGAIN;
                    }
                    // Broadcast EOI matches vectors for level-triggered inputs across CPUs.
                    if (owned.cpu == cpu
                        || (trigger == irq_trigger::LEVEL && owned.trigger == irq_trigger::LEVEL))
                    {
                        unavailable[owned.receive] = true;
                    }
                }
                if (!free)
                {
                    return hal_error::TRY_AGAIN;
                }
                if (scope == irq_scope::SHARED)
                {
                    while (receive < VECTOR_END
                           && (unavailable[receive] || detail::receivers[cpu][receive] != 0))
                    {
                        ++receive;
                    }
                }
                if (receive == VECTOR_END || unavailable[receive]
                    || detail::receivers[cpu][receive] != 0)
                {
                    return hal_error::TRY_AGAIN;
                }
                hal_result configured {};
                if (scope == irq_scope::SHARED)
                {
                    configured = x86_64::find_io_apic(irq).and_then(
                        [&](liba9n::not_null<x86_64::io_apic> controller) -> hal_result
                        {
                            return controller->route(
                                irq,
                                static_cast<uint8_t>(receive),
                                static_cast<uint8_t>(x86_64::arch_cpu_local_variables[cpu].local_apic_id),
                                trigger,
                                polarity
                            );
                        }
                    );
                }
                return configured.transform(
                    [&]()
                    {
                        free->irq      = irq;
                        free->cpu      = cpu;
                        free->receive  = receive;
                        free->trigger  = trigger;
                        free->polarity = polarity;
                        detail::publish_binding(*free);
                    }
                );
            };
            return resolve_input().and_then(reserve_receiver);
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
        return mask_binding(*binding, masked);
    }

    hal_result unbind_interrupt(a9n::word irq, a9n::word cpu)
    {
        auto *binding = detail::find_binding(irq, cpu);
        if (!binding)
        {
            return {}; // Retry after Native detach but before Capability cleanup.
        }
        binding->state    = binding_state::CLOSING;
        auto check_source = [&]() -> hal_result
        {
            if (!message_resource(irq))
            {
                return x86_64::find_io_apic(irq)
                    .and_then(
                        [&](liba9n::not_null<x86_64::io_apic> controller)
                        {
                            return controller->delivery_pending(irq);
                        }
                    )
                    .and_then(
                        [](bool pending) -> hal_result
                        {
                            if (pending)
                            {
                                return hal_error::TRY_AGAIN;
                            }
                            return {};
                        }
                    );
            }
            return {};
        };
        auto detach = [&]() -> hal_result
        {
            return kernel::call_on_cpu(cpu, check_local_drain, binding)
                .transform(
                    [&]()
                    {
                        // Without a device-specific stop/drain proof, a bound MSI is
                        // quarantined until reboot. No old sender can reach a new owner.
                        auto &entry    = detail::receivers[cpu][binding->receive];
                        entry          = message_resource(irq) ? detail::QUARANTINED : 0;
                        binding->state = binding_state::FREE;
                    }
                );
        };
        return mask_binding(*binding, true).and_then(check_source).and_then(detach);
    }
}

namespace a9n::hal::x86_64
{
    void dispatch_irq(a9n::word receive, a9n::word cpu)
    {
        auto *binding = detail::receive_binding(cpu, receive);
        bool  notify  = false;
        if (binding)
        {
            auto masked = mask_binding(*binding, true);
            notify      = bool(masked) && binding->state != detail::binding_state::CLOSING;
        }
        // Establish Native state before another CPU can run the notified driver.
        const auto completed = ack_interrupt();
        if (completed && notify && interrupt_dispatcher)
        {
            interrupt_dispatcher(binding->irq, cpu);
        }
    }
}
