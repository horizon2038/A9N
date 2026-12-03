#ifndef A9N_KERNEL_INTERRUPT_HPP
#define A9N_KERNEL_INTERRUPT_HPP

#include <kernel/interrupt/fault.hpp>
#include <kernel/types.hpp>

namespace a9n::kernel
{
    inline constexpr a9n::word IRQ_PORT_COUNT_MAX = 1024;

    enum class irq_scope : a9n::word
    {
        SHARED,
        PER_CPU,
    };

    enum class irq_trigger : a9n::word
    {
        KEEP,
        EDGE,
        LEVEL,
    };
    enum class irq_polarity : a9n::word
    {
        KEEP,
        ACTIVE_HIGH,
        ACTIVE_LOW,
    };

    struct irq_owner
    {
        a9n::word irq_number { 0 };
        // Ownership affinity, not delivery CPU; CPU_COUNT_MAX denotes SHARED.
        a9n::word affinity { 0 };
    };

    using timer_handler          = void (*)(void);
    using interrupt_dispatcher   = void (*)(a9n::word irq_number, a9n::word receiving_cpu);
    using ipi_reschedule_handler = void (*)(void);
    using fault_dispatcher       = void (*)(
        fault_type           type,
        a9n::sword           fault_code,
        a9n::word            arch_fault_code,
        a9n::virtual_address fault_address
    );
}

#endif
