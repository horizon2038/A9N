#ifndef HAL_INTERRUPT_HPP
#define HAL_INTERRUPT_HPP

#include <hal/hal_result.hpp>
#include <kernel/interrupt/interrupt.hpp>
#include <kernel/kernelcall/kernel_call.hpp>
#include <kernel/types.hpp>
#include <stdint.h>

namespace a9n::hal
{
    using interrupt_handler   = void (*)();
    using kernel_call_handler = void (*)(a9n::kernel::kernel_call_type type);

    enum class interrupt_type
    {
        INTERRUPT,
        EXCEPTION
    };

    // register handlers
    hal_result register_system_timer_handler(interrupt_handler handler);
    hal_result register_ipi_reschedule_handler(a9n::kernel::ipi_reschedule_handler handler);
    hal_result register_kernel_call_handler(kernel_call_handler handler);
    hal_result register_interrupt_dispatcher(a9n::kernel::interrupt_dispatcher dispatcher);
    hal_result register_fault_dispatcher(a9n::kernel::fault_dispatcher dispatcher);

    using kernel::irq_scope;
    using kernel::irq_trigger;
    using kernel::irq_polarity;

    liba9n::result<irq_scope, hal_error> get_interrupt_scope(a9n::word irq_number);
    // IRQ Port operations run under giant_lock. Native entry completes its
    // required receive-side work under the same lock before dispatching.
    hal_result bind_interrupt(a9n::word irq_number, a9n::word target_cpu,
                              irq_trigger trigger, irq_polarity polarity);
    // true masks the input; false unmasks it. Success means applied, not queued.
    // Device-side MSI masking remains the user driver's responsibility.
    hal_result mask_interrupt(a9n::word irq_number, a9n::word target_cpu, bool masked);
    hal_result unbind_interrupt(a9n::word irq_number, a9n::word target_cpu);

    // Current CPU's interrupt enable state; independent of IRQ Port ownership.
    hal_result mask_interrupt_all(bool masked);

    // notify
    hal_result ack_interrupt(void);

    enum class ipi_type
    {
        RESCHEDULE,
        INVALIDATE_TLB,
        REMOTE_CALL,
    };

    hal_result send_ipi(ipi_type type, a9n::word core_number);

}
#endif
