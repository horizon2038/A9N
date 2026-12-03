#include <kernel/interrupt/interrupt_manager.hpp>

#include <kernel/capability/ipc_port.hpp>
#include <kernel/capability/notification_port.hpp>
#include <kernel/interrupt/irq_notification_handlers.hpp>
#include <kernel/kernelcall/kernel_call.hpp>
#include <kernel/process/cpu.hpp>
#include <kernel/process/lock.hpp>
#include <kernel/process/process_manager.hpp>
#include <kernel/types.hpp>
#include <kernel/utility/logger.hpp>

#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>

namespace a9n::kernel
{
    __attribute__((weak)) extern "C" void *memset(void *buffer, char value, size_t buffer_size)
    {
        uint8_t *buffer_pointer = reinterpret_cast<uint8_t *>(buffer);

        for (size_t i = 0; i < buffer_size; i++)
        {
            *buffer_pointer = value;
            buffer_pointer++;
        }

        return buffer;
    }

    kernel_result interrupt_manager::init(void)
    {
        init_handler();
        init_irq_notification_handlers();

        return {};
    }

    void interrupt_manager::init_handler(void)
    {
        a9n::kernel::utility::logger::printk("Initializing interrupt handlers ...\n");

        a9n::kernel::utility::logger::printk("Registering timer handler ...\n");
        a9n::hal::register_system_timer_handler(handle_timer);

        a9n::kernel::utility::logger::printk("Registering kernel call handler ...\n");
        a9n::hal::register_kernel_call_handler(handle_kernel_call);

        a9n::kernel::utility::logger::printk("Registering interrupt dispatcher ...\n");
        a9n::hal::register_interrupt_dispatcher(handle_interrupt);

        a9n::kernel::utility::logger::printk("Registering IPI reschedule handler ...\n");
        a9n::hal::register_ipi_reschedule_handler(handle_ipi_reschedule);

        a9n::kernel::utility::logger::printk("Registering fault dispatcher ...\n");
        a9n::hal::register_fault_dispatcher(handle_fault);
    }

    void interrupt_manager::init_irq_notification_handlers(void)
    {
        a9n::kernel::utility::logger::printk("Initializing IRQ notification handlers ...\n");

        initialize_irq_records();
    }

    kernel_result
        interrupt_manager::notify_interrupt(irq_notification_handler &handler, process &current)
    {
        if (handler.slot.type != capability_type::NOTIFICATION_PORT || !handler.slot.component)
        {
            return kernel_error::TRY_AGAIN;
        }
        return static_cast<notification_port *>(handler.slot.component)
            ->operation_notify(current, handler.slot)
            .transform_error(
                [](capability_error)
                {
                    return kernel_error::TRY_AGAIN;
                }
            )
            .transform(
                [&]()
                {
                    handler.state = irq_state::DISABLED;
                }
            );
    }

    void interrupt_manager::deliver_interrupt(irq_notification_handler &handler)
    {
        const bool armed = handler.state == irq_state::ENABLED;
        handler.state    = irq_state::PENDING;
        if (!armed)
        {
            return;
        }
        current_process_manager().and_then(
            [&](process_manager *manager) -> kernel_result
            {
                return manager->retrieve_current_process().and_then(
                    [&](process *current)
                    {
                        return notify_interrupt(handler, *current);
                    }
                );
            }
        );
    }

    kernel_result
        interrupt_manager::enable_interrupt(irq_notification_handler &handler, process &current)
    {
        if (handler.slot.type != capability_type::NOTIFICATION_PORT || !handler.slot.component)
        {
            return kernel_error::ILLEGAL_ARGUMENT;
        }
        if (handler.state == irq_state::PENDING)
        {
            return notify_interrupt(handler, current);
        }
        return hal::mask_interrupt(handler.owner.irq_number, handler.target_cpu, false)
            .transform_error(convert_hal_to_kernel_error)
            .transform([&]() { handler.state = irq_state::ENABLED; });
    }

    kernel_result interrupt_manager::disable_interrupt(irq_notification_handler &handler)
    {
        handler.state = irq_state::DISABLED;
        return {};
    }

    kernel_result interrupt_manager::revoke_interrupt(irq_notification_handler &handler)
    {
        auto convert_error = [](hal::hal_error error)
        {
            if (error == hal::hal_error::TRY_AGAIN)
            {
                return kernel_error::TRY_AGAIN;
            }
            return convert_hal_to_kernel_error(error);
        };
        auto remove_notification = [&]()
        {
            return handler.slot.try_remove_and_init();
        };
        handler.state = irq_state::CLOSING;
        return hal::unbind_interrupt(handler.owner.irq_number, handler.target_cpu)
            .transform_error(convert_error)
            .and_then(remove_notification);
    }

    kernel_result interrupt_manager::ack_interrupt(void)
    {
        return a9n::hal::ack_interrupt().transform_error(convert_hal_to_kernel_error);
    }

    // this handler is required
    extern "C" void handle_timer(void)
    {
        lock_guard guard(giant_lock);
        current_process_manager().and_then(
            [](process_manager *manager) -> kernel_result
            {
                return manager->handle_timer();
            }
        );

        // Complete the timer IRQ even if process lookup or timer handling failed.
        // Do not chain EOI with and_then: an error must not skip it.
        interrupt_manager_core.ack_interrupt();
    }

    extern "C" void handle_interrupt(a9n::word irq_number, a9n::word receiving_cpu)
    {
        // HAL serializes Native entry and notification under giant_lock.
        dispatch_irq(irq_number, receiving_cpu);
    }

    extern "C" void handle_ipi_reschedule(void)
    {
        lock_guard guard(giant_lock);
        auto result = current_process_manager().and_then(
            [](process_manager *manager) -> kernel_result
            {
                return manager->retrieve_current_process().and_then(
                    [&](process *current_process) -> kernel_result
                    {
                        auto local_result = a9n::hal::current_local_variable();
                        if (!local_result) [[unlikely]]
                        {
                            return convert_hal_to_kernel_error(local_result.unwrap_error());
                        }
                        auto *local                      = local_result.unwrap();
                        auto *target                     = local->pending_reschedule_target;
                        local->pending_reschedule_target = nullptr;

                        if (current_process->status == process_status::READY
                            || current_process->status == process_status::IDLE)
                        {
                            TRY_VOID(manager->mark_scheduled(*current_process));
                        }

                        if (target && target->core_affinity == local->core_number
                            && target->status == process_status::READY && target->is_in_ready_queue)
                        {
                            return manager->try_remote_target_and_switch(*target, *local);
                        }

                        return manager->try_schedule_and_switch();
                    }
                );
            }
        );

        if (!result) [[unlikely]]
        {
            DEBUG_LOG("Failed to reschedule from IPI: %s", kernel_error_to_string(result.unwrap_error()));
        }
    }

    extern "C" void handle_fault(
        a9n::kernel::fault_type type,
        a9n::sword              fault_code, // type-specific code
        a9n::word               arch_fault_code,
        a9n::virtual_address    fault_address
    )
    {
        auto entry = kernel_entry_type::INTERRUPT;
        if (type == fault_type::INVALID_KERNEL_CALL)
        {
            entry = kernel_entry_type::SYSCALL;
        }
        // Fault kind is selected at runtime; keep delivery in this handler.
        giant_lock.lock(entry);
        auto local = a9n::hal::current_local_variable();
        if (local && local.unwrap()->is_idle)
        {
            // The faulting process was reclaimed while waiting at entry.
            giant_lock.unlock();
            return;
        }
        DEBUG_LOG(
            "Handle fault : type = %s, fault_code = %d, arch_fault_code = %d, fault_address = "
            "0x%016llx",
            a9n::kernel::fault_type_to_string(type),
            fault_code,
            arch_fault_code,
            fault_address
        );
        current_process_manager().and_then(
            [=](process_manager *manager) -> kernel_result
            {
                return manager->retrieve_current_process()
                    .transform_error(convert_kernel_to_capability_error)
                    .and_then(
                        [=](process *current_process) -> capability_result
                        {
                            current_process->fault_reason    = type;
                            current_process->fault_address   = fault_address;
                            current_process->fault_code      = fault_code;
                            current_process->arch_fault_code = arch_fault_code;

                            if ((current_process->resolver_port.type != capability_type::IPC_PORT)
                                || !current_process->resolver_port.component) [[unlikely]]
                            {
#ifdef A9N_CONFIG_ENABLE_LOG_DOUBLE_FAULT
                                kernel::utility::logger::printk(
                                    "Double fault : %s, fault_code : %lld, arch_fault_code: %llu, "
                                    "fault_address : 0x%016llx\n",
                                    a9n::kernel::fault_type_to_string(type),
                                    fault_code,
                                    arch_fault_code,
                                    fault_address
                                );
#endif
                                current_process->status = process_status::BLOCKED_SUSPEND;
                                return capability_error::INVALID_DESCRIPTOR;
                            }

                            ipc_port &port
                                = static_cast<ipc_port &>(*current_process->resolver_port.component);
                            return port
                                .operation_fault_call(*current_process, current_process->resolver_port)
                                .or_else(
                                    [current_process](capability_error e) -> capability_result
                                    {
                                        current_process->status = process_status::BLOCKED_SUSPEND;
                                        return e;
                                    }
                                );
                        }
                    )
                    .or_else(
                        [=](capability_error e) -> kernel_result
                        {
#ifdef A9N_CONFIG_ENABLE_LOG_FAULT
                            a9n::kernel::utility::logger::printk(
                                "Fault : %s, fault_code : %lld, arch_fault_code: %llu, "
                                "fault_address : 0x%016llx\n",
                                a9n::kernel::fault_type_to_string(type),
                                fault_code,
                                arch_fault_code,
                                fault_address
                            );
#endif
                            return manager->try_schedule_and_switch();
                        }
                    );
            }
        );
        giant_lock.unlock();
    }
}
