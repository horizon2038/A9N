#ifndef INTERRUPT_MANAGER_HPP
#define INTERRUPT_MANAGER_HPP

#include <stdint.h>

#include <hal/interface/interrupt.hpp>
#include <kernel/kernel_result.hpp>

namespace a9n::kernel
{
    class process;
    struct irq_notification_handler;

    class interrupt_manager
    {
      public:
        kernel_result init(void);

        kernel_result enable_interrupt(irq_notification_handler &handler, process &current);
        kernel_result disable_interrupt(irq_notification_handler &handler);
        kernel_result revoke_interrupt(irq_notification_handler &handler);
        void          deliver_interrupt(irq_notification_handler &handler);
        kernel_result ack_interrupt();

      private:
        kernel_result notify_interrupt(irq_notification_handler &handler, process &current);
        void          init_handler(void);
        void          init_irq_notification_handlers(void);
    };

    inline interrupt_manager interrupt_manager_core {};

    extern "C" void handle_timer();
    extern "C" void handle_ipi_reschedule();
    extern "C" void handle_interrupt(a9n::word irq_number, a9n::word receiving_cpu);
    extern "C" void handle_fault(
        a9n::kernel::fault_type type,
        a9n::sword              fault_code,
        a9n::word               arch_fault_code,
        a9n::virtual_address    fault_address
    );
}

#endif
