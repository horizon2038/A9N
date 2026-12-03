#ifndef A9N_KERNEL_IRQ_NOTIFICATION_HANDLERS_HPP
#define A9N_KERNEL_IRQ_NOTIFICATION_HANDLERS_HPP

#include <kernel/capability/capability_component.hpp>
#include <kernel/interrupt/interrupt.hpp>
#include <liba9n/common/not_null.hpp>
#include <liba9n/libcxx/array>

namespace a9n::kernel
{
    enum class irq_state : uint8_t { FREE, DISABLED, ENABLED, PENDING, CLOSING };

    struct irq_notification_handler
    {
        capability_slot slot;
        irq_owner owner {};
        a9n::word target_cpu { 0 };
        irq_trigger trigger { irq_trigger::KEEP };
        irq_polarity polarity { irq_polarity::KEEP };
        irq_state state { irq_state::FREE };
        uint16_t next_lookup { 0 };
    };

    inline liba9n::std::array<irq_notification_handler, IRQ_PORT_COUNT_MAX> irq_notification_handlers;
    static_assert(IRQ_PORT_COUNT_MAX < UINT16_MAX);

    void initialize_irq_records();
    liba9n::result<a9n::word, kernel_error> allocate_irq_record(
        a9n::word irq, a9n::word cpu, irq_trigger trigger, irq_polarity polarity
    );
    liba9n::result<liba9n::not_null<irq_notification_handler>, kernel_error>
        lookup_irq_record(a9n::word record);
    void release_irq_record(irq_notification_handler &handler);
    void dispatch_irq(a9n::word irq, a9n::word receiving_cpu);
}

#endif
