#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>
#include <kernel/config.hpp>
#include <kernel/interrupt/interrupt_manager.hpp>
#include <kernel/interrupt/irq_notification_handlers.hpp>

namespace a9n::kernel
{
    namespace
    {
        constexpr a9n::word SHARED_AFFINITY = CPU_COUNT_MAX;
        // Active owners only. Chained indices avoid tombstones and CPU x IRQ arrays.
        uint16_t buckets[IRQ_PORT_COUNT_MAX] {};

        a9n::word bucket(const irq_owner &owner)
        {
            return (owner.irq_number ^ (owner.irq_number >> a9n::BYTE_BITS) ^ owner.affinity)
                 % IRQ_PORT_COUNT_MAX;
        }

        irq_notification_handler *find(const irq_owner &owner)
        {
            for (auto entry = buckets[bucket(owner)]; entry != 0;
                 entry      = irq_notification_handlers[entry - 1].next_lookup)
            {
                auto &record = irq_notification_handlers[entry - 1];
                if (record.owner.irq_number == owner.irq_number
                    && record.owner.affinity == owner.affinity)
                {
                    return &record;
                }
            }
            return nullptr;
        }

        kernel_error request_error(hal::hal_error error)
        {
            if (error == hal::hal_error::ILLEGAL_ARGUMENT || error == hal::hal_error::UNSUPPORTED)
            {
                return kernel_error::ILLEGAL_ARGUMENT;
            }
            if (error == hal::hal_error::TRY_AGAIN)
            {
                return kernel_error::TRY_AGAIN;
            }
            return convert_hal_to_kernel_error(error);
        }
    }

    void initialize_irq_records()
    {
        for (auto &entry : buckets)
        {
            entry = 0;
        }
        for (auto &record : irq_notification_handlers)
        {
            record.slot.init();
            record.state       = irq_state::FREE;
            record.next_lookup = 0;
        }
    }

    liba9n::result<liba9n::not_null<irq_notification_handler>, kernel_error>
        lookup_irq_record(a9n::word id)
    {
        if (id >= irq_notification_handlers.size())
        {
            return kernel_error::ILLEGAL_ARGUMENT;
        }
        auto &record = irq_notification_handlers[id];
        if (record.state == irq_state::FREE || record.state == irq_state::CLOSING)
        {
            return kernel_error::ILLEGAL_ARGUMENT;
        }
        return record;
    }

    liba9n::result<a9n::word, kernel_error>
        allocate_irq_record(a9n::word irq, a9n::word cpu, irq_trigger trigger, irq_polarity polarity)
    {
        if (cpu >= CPU_COUNT_MAX || cpu >= hal::core_count() || (!SMP_ENABLED && cpu != BSP_ID)
            || trigger > irq_trigger::LEVEL || polarity > irq_polarity::ACTIVE_LOW)
        {
            return kernel_error::ILLEGAL_ARGUMENT;
        }
        auto reserve = [&](irq_scope scope) -> liba9n::result<a9n::word, kernel_error>
        {
            const irq_owner owner { irq, scope == irq_scope::SHARED ? SHARED_AFFINITY : cpu };
            if (find(owner))
            {
                return kernel_error::TRY_AGAIN;
            }
            for (a9n::word id = 0; id < irq_notification_handlers.size(); ++id)
            {
                auto &record = irq_notification_handlers[id];
                if (record.state != irq_state::FREE)
                {
                    continue;
                }
                return hal::bind_interrupt(irq, cpu, trigger, polarity)
                    .transform_error(request_error)
                    .transform(
                        [&]()
                        {
                            record.slot.init();
                            record.owner       = owner;
                            record.target_cpu  = cpu;
                            record.trigger     = trigger;
                            record.polarity    = polarity;
                            record.state       = irq_state::DISABLED;
                            auto &head         = buckets[bucket(owner)];
                            record.next_lookup = head;
                            head               = static_cast<uint16_t>(id + 1);
                            return id;
                        }
                    );
            }
            return kernel_error::TRY_AGAIN;
        };
        return hal::get_interrupt_scope(irq).transform_error(request_error).and_then(reserve);
    }

    void release_irq_record(irq_notification_handler &handler)
    {
        auto *entry = &buckets[bucket(handler.owner)];
        while (&irq_notification_handlers[*entry - 1] != &handler)
        {
            entry = &irq_notification_handlers[*entry - 1].next_lookup;
        }
        *entry              = handler.next_lookup;
        handler.next_lookup = 0;
        handler.state       = irq_state::FREE;
    }

    void dispatch_irq(a9n::word irq, a9n::word receiving_cpu)
    {
        hal::get_interrupt_scope(irq).and_then(
            [&](irq_scope scope) -> hal::hal_result
            {
                const irq_owner owner { irq, scope == irq_scope::SHARED ? SHARED_AFFINITY : receiving_cpu };
                auto *record = find(owner);
                if (record && record->target_cpu == receiving_cpu
                    && record->state != irq_state::CLOSING)
                {
                    interrupt_manager_core.deliver_interrupt(*record);
                }
                return {};
            }
        );
    }
}
