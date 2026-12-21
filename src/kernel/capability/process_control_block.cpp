#include <kernel/capability/process_control_block.hpp>

#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>
#include <hal/interface/tls.hpp>
#include <kernel/capability/capability_component.hpp>
#include <kernel/capability/frame_capability.hpp>
#include <kernel/capability/notification_port.hpp>
#include <kernel/ipc/ipc_buffer.hpp>
#include <kernel/memory/memory.hpp>
#include <kernel/process/cpu.hpp>
#include <kernel/process/floating_context.hpp>
#include <kernel/process/process.hpp>
#include <kernel/process/process_manager.hpp>
#include <kernel/process/reclamation.hpp>
#include <kernel/process/remote_call.hpp>

#include <hal/interface/process_manager.hpp>
#include <kernel/utility/logger.hpp>

namespace a9n::kernel
{
    namespace
    {
        enum class register_access
        {
            READ,
            WRITE,
        };

        template<register_access Access, typename Operation>
        capability_result access_registers(
            const process &owner, process &target, a9n::word count, Operation operation
        );

        inline bool is_running_on_assigned_core(const process &target)
        {
            return cpu_local_variables[target.core_affinity].current_process == &target
                && !cpu_local_variables[target.core_affinity].is_idle;
        }

        void clear_fault(process &target)
        {
            target.fault_reason    = fault_type::NONE;
            target.fault_code      = 0;
            target.arch_fault_code = 0;
            target.fault_address   = 0;
        }

    }

    process_control_block::process_control_block()
    {
        // init hardware-specific contexts
        hal::init_hardware_context(hal::cpu_mode::USER, process_core.registers);
        hal::init_floating_context(process_core.floating_registers);
    }

    capability_result process_control_block::execute(process &owner, capability_slot &self)
    {
        auto target_operation = [&](void) -> operation_type
        {
            return static_cast<operation_type>(
                a9n::hal::get_message_register(owner, OPERATION_TYPE).unwrap_or(static_cast<a9n::word>(0))
            );
        };

        switch (target_operation())
        {
            case operation_type::CONFIGURE :
                DEBUG_LOG("process_control_block::configure");
                return operation_configure(owner, self);

            case operation_type::READ_REGISTER :
                DEBUG_LOG("process_control_block::read_register");
                return operation_read_register(owner, self);

            case operation_type::WRITE_REGISTER :
                DEBUG_LOG("process_control_block::write_register");
                return operation_write_register(owner, self);

            case operation_type::RESUME :
                DEBUG_LOG("process_control_block::resume");
                return operation_resume(owner, self);

            case operation_type::SUSPEND :
                DEBUG_LOG("process_control_block::suspend");
                return operation_suspend(owner, self);

            default :
                return capability_error::ILLEGAL_OPERATION;
        }
    };

    capability_result process_control_block::operation_configure(process &owner, capability_slot &self)
    {
        auto request = a9n::hal::get_message_register(owner, CONFIGURATION_INFO);
        if (!request)
        {
            return capability_error::FATAL;
        }
        const configuration_info configuration { request.unwrap() };

        // Apply capability bindings in ABI order, stopping at the first failure.
        struct capability_configuration
        {
            configuration_flag        flag;
            operation_configure_index message_index;
            capability_result (process_control_block::*configure)(process &, a9n::capability_descriptor);
        };

        static constexpr capability_configuration capability_configurations[] {
            { configuration_flag::ADDRESS_SPACE,
              ADDRESS_SPACE_DESCRIPTOR,
              &process_control_block::configure_address_space },
            { configuration_flag::ROOT_NODE,
              ROOT_NODE_DESCRIPTOR,
              &process_control_block::configure_root_node },
            { configuration_flag::FRAME_IPC_BUFFER,
              FRAME_IPC_BUFFER_DESCRIPTOR,
              &process_control_block::configure_frame_ipc_buffer },
            { configuration_flag::NOTIFICATION_PORT,
              NOTIFICATION_PORT_DESCRIPTOR,
              &process_control_block::configure_notification_port },
            { configuration_flag::IPC_PORT_RESOLVER,
              IPC_PORT_RESOLVER,
              &process_control_block::configure_ipc_port_resolver },
        };

        for (const auto &binding : capability_configurations)
        {
            if (!configuration.contains(binding.flag))
            {
                continue;
            }

            auto descriptor_result = a9n::hal::get_message_register(owner, binding.message_index);
            if (!descriptor_result)
            {
                return capability_error::FATAL;
            }

            auto configure_result = (this->*binding.configure)(owner, descriptor_result.unwrap());
            if (!configure_result)
            {
                return configure_result;
            }
        }

        struct register_configuration
        {
            configuration_flag        flag;
            operation_configure_index message_index;
            a9n::hal::register_type   register_type;
            capability_error          invalid_address_error;
        };

        // Preserve the ABI's FATAL error for invalid TLS, unlike IP/SP.
        static constexpr register_configuration register_configurations[] {
            { configuration_flag::INSTRUCTION_POINTER,
              INSTRUCTION_POINTER,
              a9n::hal::register_type::INSTRUCTION_POINTER,
              capability_error::ILLEGAL_OPERATION },
            { configuration_flag::STACK_POINTER,
              STACK_POINTER,
              a9n::hal::register_type::STACK_POINTER,
              capability_error::ILLEGAL_OPERATION },
            { configuration_flag::THREAD_LOCAL_BASE,
              THREAD_LOCAL_BASE,
              a9n::hal::register_type::THREAD_LOCAL_BASE,
              capability_error::FATAL },
        };

        for (const auto &register_setting : register_configurations)
        {
            if (!configuration.contains(register_setting.flag))
            {
                continue;
            }

            auto value_result = a9n::hal::get_message_register(owner, register_setting.message_index);
            if (!value_result)
            {
                return capability_error::FATAL;
            }
            const auto register_value = value_result.unwrap();
            if (!a9n::hal::is_valid_user_address(register_value))
            {
                return register_setting.invalid_address_error;
            }

            auto configure = [&]() -> capability_result
            {
                if (
                    !hal::configure_general_register(process_core, register_setting.register_type, register_value)
                )
                {
                    return capability_error::FATAL;
                }
                return {};
            };
            auto configure_result
                = register_setting.flag == configuration_flag::THREAD_LOCAL_BASE ?
                      access_registers<register_access::WRITE>(
                          owner, process_core, hal::HARDWARE_CONTEXT_SIZE, configure
                      ) :
                      configure();
            if (!configure_result)
            {
                return capability_error::FATAL;
            }
        }

        if (configuration.contains(configuration_flag::PRIORITY))
        {
            auto priority_result = a9n::hal::get_message_register(owner, PRIORITY);
            if (!priority_result)
            {
                return capability_error::FATAL;
            }

            const auto new_priority = priority_result.unwrap();
            if (new_priority >= PRIORITY_MAX)
            {
                return capability_error::INVALID_ARGUMENT;
            }
            process_core.priority = new_priority;
        }

        if (configuration.contains(configuration_flag::AFFINITY))
        {
            auto affinity_result = a9n::hal::get_message_register(owner, AFFINITY);
            if (!affinity_result)
            {
                return capability_error::FATAL;
            }

            const auto new_affinity = affinity_result.unwrap();
            if (new_affinity >= a9n::hal::core_count())
            {
                return capability_error::INVALID_ARGUMENT;
            }

            // A ready/running process must be stopped before moving cores.
            if (new_affinity != process_core.core_affinity
                && (process_core.status == process_status::READY
                    || is_running_on_assigned_core(process_core)))
            {
                return capability_error::INVALID_ARGUMENT;
            }
            if (new_affinity != process_core.core_affinity)
            {
                // A blocked process can still own its old CPU's live FP bank.
                // Materialize that state before changing the ownership CPU.
                auto released = release_floating_context(process_core);
                if (!released)
                {
                    return capability_error::FATAL;
                }
                process_core.core_affinity = new_affinity;
            }
        }

        if (configuration.contains(configuration_flag::USE_FPU))
        {
            auto fpu_result = a9n::hal::get_message_register(owner, USE_FPU);
            if (!fpu_result)
            {
                return capability_error::FATAL;
            }

            auto configured
                = a9n::kernel::configure_floating_context(process_core, fpu_result.unwrap() != 0);
            if (!configured)
            {
                return capability_error::FATAL;
            }
        }

        return {};
    }

    capability_result process_control_block::configure_address_space(
        process                   &owner,
        a9n::capability_descriptor descriptor
    )
    {
        auto convert_lookup_to_capability_error = [](capability_lookup_error e) -> capability_error
        {
            return capability_error::INVALID_DESCRIPTOR;
        };

        return owner.root_slot.component
            ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS)
            .transform_error(convert_lookup_to_capability_error)
            .and_then(
                [&](capability_slot *slot) -> capability_result
                {
                    DEBUG_LOG("configure_address_space");
                    if (slot->type != capability_type::ADDRESS_SPACE)
                    {
                        return capability_error::INVALID_DESCRIPTOR;
                    }

                    auto result = process_core.root_address_space.try_remove_and_init();
                    if (!result)
                    {
                        DEBUG_LOG("error : %s", kernel_error_to_string(result.unwrap_error()));
                        a9n::kernel::utility::logger::error("failed to remove the address space");
                        DEBUG_LOG(
                            "rights : 0x%llx",
                            static_cast<a9n::word>(process_core.root_address_space.rights)
                        );
                        return capability_error::FATAL;
                    }

                    DEBUG_LOG("copy address space");
                    return try_copy_capability_slot(process_core.root_address_space, *slot)
                        .transform_error(
                            [&](kernel_error e) -> capability_error
                            {
                                if (e == kernel_error::INIT_FIRST)
                                {
                                    DEBUG_LOG("init first");
                                    return capability_error::INVALID_DESCRIPTOR;
                                }

                                if (e == kernel_error::PERMISSION_DENIED)
                                {
                                    DEBUG_LOG("permission denied");
                                    DEBUG_LOG("rights : 0x%llx", static_cast<a9n::word>(slot->rights));
                                    return capability_error::PERMISSION_DENIED;
                                }

                                return capability_error::INVALID_ARGUMENT;
                            }
                        );
                }
            );
    }

    capability_result
        process_control_block::configure_root_node(process &owner, a9n::capability_descriptor descriptor)
    {
        auto convert_lookup_to_capability_error = [](capability_lookup_error e) -> capability_error
        {
            return capability_error::INVALID_DESCRIPTOR;
        };

        return owner.root_slot.component
            ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS)
            .transform_error(convert_lookup_to_capability_error)
            .and_then(
                [&](capability_slot *slot) -> capability_result
                {
                    if (slot->type != capability_type::NODE)
                    {
                        return capability_error::INVALID_DESCRIPTOR;
                    }

                    auto result = process_core.root_slot.try_remove_and_init();
                    if (!result)
                    {
                        return capability_error::FATAL;
                    }

                    return try_copy_capability_slot(process_core.root_slot, *slot)
                        .transform_error(convert_kernel_to_capability_error);
                }
            );
    }

    capability_result process_control_block::configure_frame_ipc_buffer(
        process                   &owner,
        a9n::capability_descriptor descriptor
    )
    {
        auto convert_lookup_to_capability_error = [](capability_lookup_error e) -> capability_error
        {
            return capability_error::INVALID_DESCRIPTOR;
        };

        return owner.root_slot.component
            ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS)
            .transform_error(convert_lookup_to_capability_error)
            .and_then(
                [&](capability_slot *slot) -> capability_result
                {
                    if (slot->type != capability_type::FRAME)
                    {
                        return capability_error::INVALID_DESCRIPTOR;
                    }

                    auto result = process_core.buffer_frame.try_remove_and_init();
                    if (!result)
                    {
                        return capability_error::FATAL;
                    }

                    auto target_frame = convert_slot_data_to_frame(slot->data);
                    return try_copy_capability_slot(process_core.buffer_frame, *slot)
                        .transform_error(convert_kernel_to_capability_error)
                        .and_then(
                            [&]() -> capability_result
                            {
                                process_core.buffer
                                    = physical_to_virtual_pointer<ipc_buffer>(target_frame.address);
                                return {};
                            }
                        );
                }
            );
    }

    capability_result process_control_block::configure_notification_port(
        process                   &owner,
        a9n::capability_descriptor descriptor
    )
    {
        return owner.root_slot.component
            ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS)
            .transform_error(
                [](capability_lookup_error e) -> capability_error
                {
                    return capability_error::INVALID_DESCRIPTOR;
                }
            )
            .and_then(
                [&](capability_slot *source_notification_port) -> capability_result
                {
                    if (source_notification_port->type != capability_type::NOTIFICATION_PORT
                        || !source_notification_port->component)
                    {
                        return capability_error::INVALID_DESCRIPTOR;
                    }

                    auto *target_notification_port
                        = static_cast<notification_port *>(source_notification_port->component);

                    if (process_core.binded_notification_port.type == capability_type::NOTIFICATION_PORT
                        && process_core.binded_notification_port.component)
                    {
                        // unsafe downcast
                        auto *old_notification_port = static_cast<notification_port *>(
                            process_core.binded_notification_port.component
                        );

                        old_notification_port->unbind_process(process_core);
                    }

                    auto result = process_core.binded_notification_port.try_remove_and_init();
                    if (!result)
                    {
                        return capability_error::FATAL;
                    }

                    return target_notification_port->bind_process(process_core)
                        .transform_error(convert_kernel_to_capability_error)
                        .and_then(
                            [&]() -> capability_result
                            {
                                return try_copy_capability_slot(
                                           process_core.binded_notification_port,
                                           *source_notification_port
                                )
                                    .transform_error(convert_kernel_to_capability_error);
                            }
                        );
                }
            );
    }

    capability_result process_control_block::configure_ipc_port_resolver(
        process                   &owner,
        a9n::capability_descriptor descriptor
    )
    {
        auto convert_lookup_to_capability_error = [](capability_lookup_error e) -> capability_error
        {
            return capability_error::INVALID_DESCRIPTOR;
        };

        return owner.root_slot.component
            ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS)
            .transform_error(convert_lookup_to_capability_error)
            .and_then(
                [&](capability_slot *slot) -> capability_result
                {
                    if (slot->type != capability_type::IPC_PORT)
                    {
                        return capability_error::INVALID_DESCRIPTOR;
                    }

                    auto result = process_core.resolver_port.try_remove_and_init();
                    if (!result)
                    {
                        return capability_error::FATAL;
                    }

                    DEBUG_LOG("resolver source=%p data[0]=0x%016llx", slot, slot->data[0]);
                    DEBUG_LOG(
                        "resolver dest  =%p data[0]=0x%016llx",
                        &process_core.resolver_port,
                        process_core.resolver_port.data[0]
                    );

                    return try_copy_capability_slot(process_core.resolver_port, *slot)
                        .transform_error(convert_kernel_to_capability_error);
                }
            );
    }

    capability_result
        process_control_block::operation_read_register(process &owner, capability_slot &self)
    {
        return a9n::hal::get_message_register(owner, REGISTER_COUNT)
            .transform_error(convert_hal_to_kernel_error)
            .transform_error(convert_kernel_to_capability_error)
            .and_then(
                [&](a9n::word register_count) -> capability_result
                {
                    if (register_count > a9n::hal::HARDWARE_CONTEXT_SIZE)
                    {
                        return capability_error::INVALID_ARGUMENT;
                    }

                    if (register_count == 0)
                    {
                        return {};
                    }
                    return access_registers<register_access::READ>(
                        owner,
                        process_core,
                        register_count,
                        [&]() -> capability_result
                        {
                            // Drain the buffer-backed part first. On a self-read MR3 and
                            // above alias later context words, so return inline MRs backwards.
                            const auto  count  = register_count;
                            const auto &source = process_core.registers;
                            if (count > INLINE_REGISTER_WORDS)
                            {
                                auto *buffer = owner.buffer;
                                if (!buffer)
                                {
                                    return capability_error::FATAL;
                                }
                                for (a9n::word i = INLINE_REGISTER_WORDS; i < count; ++i)
                                {
                                    buffer->set_message(REGISTER + i, source[i]);
                                }
                            }
                            for (a9n::word n = INLINE_REGISTER_WORDS; n > 0; --n)
                            {
                                if (n > count)
                                {
                                    continue;
                                }
                                const auto i = n - 1;
                                if (!hal::configure_message_register(owner, REGISTER + i, source[i]))
                                {
                                    return capability_error::FATAL;
                                }
                            }
                            return {};
                        }
                    );
                }
            );
    }

    capability_result
        process_control_block::operation_write_register(process &owner, capability_slot &self)
    {
        return a9n::hal::get_message_register(owner, REGISTER_COUNT)
            .transform_error(convert_hal_to_kernel_error)
            .transform_error(convert_kernel_to_capability_error)
            .and_then(
                [&](a9n::word register_count) -> capability_result
                {
                    if (register_count > a9n::hal::HARDWARE_CONTEXT_SIZE)
                    {
                        return capability_error::INVALID_ARGUMENT;
                    }

                    if (register_count == 0)
                    {
                        return {};
                    }
                    const auto *buffer = owner.buffer;
                    if (register_count > INLINE_REGISTER_WORDS && !buffer)
                    {
                        return capability_error::FATAL;
                    }
                    // Stage only the inline MRs and the validated suffix. The intervening
                    // words can go straight from the IPC buffer to the destination.
                    constexpr auto direct_words = hal::FIRST_LIVE_TLS_REGISTER - INLINE_REGISTER_WORDS;
                    liba9n::std::array<a9n::word, hal::HARDWARE_CONTEXT_SIZE - direct_words> values;
                    for (a9n::word i = 0; i < INLINE_REGISTER_WORDS && i < register_count; ++i)
                    {
                        auto result = hal::get_message_register(owner, REGISTER + i);
                        if (!result)
                        {
                            return capability_error::FATAL;
                        }
                        values[i] = result.unwrap();
                    }
                    // Keep validated words private, even when another process can
                    // change the IPC buffer while we wait for a remote CPU.
                    for (a9n::word i = hal::FIRST_LIVE_TLS_REGISTER; i < register_count; ++i)
                    {
                        const auto value = buffer->get_message(REGISTER + i);
                        if (hal::is_tls_address_register(i) && !hal::is_valid_user_address(value))
                        {
                            return capability_error::INVALID_ARGUMENT;
                        }
                        values[i - direct_words] = value;
                    }

                    return access_registers<register_access::WRITE>(
                        owner,
                        process_core,
                        register_count,
                        [&, buffer, register_count]() -> capability_result
                        {
                            for (a9n::word i = 0; i < INLINE_REGISTER_WORDS && i < register_count; ++i)
                            {
                                process_core.registers[i] = values[i];
                            }
                            for (a9n::word i = INLINE_REGISTER_WORDS;
                                 i < hal::FIRST_LIVE_TLS_REGISTER && i < register_count;
                                 ++i)
                            {
                                process_core.registers[i] = buffer->get_message(REGISTER + i);
                            }
                            for (a9n::word i = hal::FIRST_LIVE_TLS_REGISTER; i < register_count; ++i)
                            {
                                process_core.registers[i] = values[i - direct_words];
                            }
                            return {};
                        }
                    );
                }
            );
    }

    namespace
    {
        // The giant lock pins the target. Run the update on its owning CPU, since
        // IPI entry itself can refresh the PCB before the remote callback runs.
        template<register_access Access, typename Operation>
        capability_result access_registers(
            const process &owner, process &target, a9n::word count, Operation operation
        )
        {
            if (count <= hal::FIRST_LIVE_TLS_REGISTER || !is_running_on_assigned_core(target))
            {
                return operation();
            }
            auto access = [&]() -> hal::hal_result
            {
                hal::save_live_tls(target.registers);
                if (!operation())
                {
                    return hal::hal_error::UNEXPECTED;
                }
                if constexpr (Access == register_access::WRITE)
                {
                    hal::restore_live_tls(target.registers);
                }
                return {};
            };
            auto remote = [](void *arg) { return (*static_cast<decltype(access) *>(arg))(); };
            auto result = &owner == &target ? access() :
                                               call_on_cpu(target.core_affinity, remote, &access);
            if (!result)
            {
                return capability_error::FATAL;
            }
            return {};
        }
    }

    capability_result process_control_block::operation_resume(process &owner, capability_slot &self)
    {
        // A process still executing on its assigned CPU cannot be resumed.
        if (is_running_on_assigned_core(process_core)) [[unlikely]]
        {
            return capability_error::INVALID_ARGUMENT;
        }
        // Parked fault handlers may write the result and resume without a
        // Suspend. Retire their old IPC relationship, not their new context.
        auto cancelled = cancel_own_wait();
        if (!cancelled)
        {
            return cancelled;
        }
        clear_fault(process_core);
        process_core.status = process_status::READY;

        return mark_scheduled(owner, process_core).transform_error(convert_kernel_to_capability_error);
    }

    capability_result process_control_block::detach_from_wait_queues(void)
    {
        if (process_core.current_ipc_port)
        {
            auto result = process_core.current_ipc_port->remove_ipc_queue(process_core);
            if (!result) [[unlikely]]
            {
                return result.transform_error(convert_kernel_to_capability_error);
            }
        }

        if (process_core.current_notification_port)
        {
            auto result
                = process_core.current_notification_port->remove_notification_queue(process_core);
            if (!result) [[unlikely]]
            {
                return result.transform_error(convert_kernel_to_capability_error);
            }
        }

        return {};
    }

    capability_result process_control_block::operation_suspend(process &owner, capability_slot &self)
    {
        // The stop routine changes status; keep only the information needed
        // to complete this cancellation, without per-invocation saved state.
        const auto fault = process_core.fault_reason;
        const bool native_wait
            = fault == fault_type::NONE
           && (process_core.current_ipc_port || process_core.current_notification_port
               || process_core.source_reply_state == process::source_reply_state_object::WAIT
               || process_core.status == process_status::BLOCKED_SEND
               || process_core.status == process_status::BLOCKED_RECEIVE
               || process_core.status == process_status::BLOCKED_REPLY
               || process_core.status == process_status::BLOCKED_WAIT);

        auto stopped = stop_process_for_reclamation(process_core);
        if (!stopped)
        {
            return convert_kernel_to_capability_error(stopped.unwrap_error());
        }

        if (native_wait)
        {
            // Unlike a fault IPC, a native invocation has an error-result ABI.
            // Write it before detaching so an output error remains retryable.
            auto result = a9n::hal::configure_message_register(process_core, IS_SUCCESS, false);
            if (!result)
            {
                return capability_error::FATAL;
            }
            result = a9n::hal::configure_message_register(
                process_core,
                ERROR_CODE,
                static_cast<a9n::word>(capability_error::ILLEGAL_OPERATION)
            );
            if (!result)
            {
                return capability_error::FATAL;
            }
        }

        auto cancelled = cancel_own_wait();
        if (!cancelled)
        {
            return cancelled;
        }
        if (fault == fault_type::INVALID_KERNEL_CALL)
        {
            // Fault IPC never overwrites the original syscall number/args.
            // A pre-lock entry was already rewound by the remote stop hook;
            // it has no fault_reason yet and cannot enter this branch twice.
            a9n::hal::restart_syscall(process_core);
        }
        clear_fault(process_core);
        return {};
    }

    capability_result process_control_block::cancel_own_wait(void)
    {
        return detach_from_wait_queues().and_then(
            [&]() -> capability_result
            {
                return ipc_port::cancel_reply(process_core, ipc_port::reply_cancellation_mode::DETACH_ONLY);
            }
        );
    }

    capability_result process_control_block::revoke(capability_slot &self)
    {
        // No CPU may still use this process's resources during teardown.
        auto stop_result = stop_process_for_reclamation(process_core);
        if (!stop_result)
        {
            return convert_kernel_to_capability_error(stop_result.unwrap_error());
        }
        auto detach_result = detach_from_wait_queues();
        if (!detach_result) [[unlikely]]
        {
            return detach_result;
        }

        // Wake this process's caller, but only detach its own pending reply.
        if (process_core.destination_reply_target)
        {
            auto caller_cancel_result = ipc_port::cancel_reply(
                *process_core.destination_reply_target,
                ipc_port::reply_cancellation_mode::RESUME_WITH_ERROR
            );
            if (!caller_cancel_result)
            {
                return caller_cancel_result;
            }
        }
        auto own_reply_cancel_result
            = ipc_port::cancel_reply(process_core, ipc_port::reply_cancellation_mode::DETACH_ONLY);
        if (!own_reply_cancel_result)
        {
            return own_reply_cancel_result;
        }

        capability_slot *owned_slots[] {
            &process_core.root_slot,
            &process_core.root_address_space,
            &process_core.buffer_frame,
            &process_core.resolver_port,
        };
        for (auto *owned_slot : owned_slots)
        {
            auto remove_result = owned_slot->try_remove_and_init();
            if (owned_slot == &process_core.buffer_frame)
            {
                // Stop using the buffer even if its Frame cleanup failed.
                process_core.buffer = nullptr;
            }
            if (!remove_result)
            {
                return convert_kernel_to_capability_error(remove_result.unwrap_error());
            }
        }

        a9n::hal::init_hardware_context(hal::cpu_mode::USER, process_core.registers);
        a9n::hal::init_floating_context(process_core.floating_registers);
        process_core.use_fpu     = false;

        auto &bound_notification = process_core.binded_notification_port;
        if (bound_notification.type == capability_type::NOTIFICATION_PORT
            && bound_notification.component)
        {
            auto *bound_port = static_cast<notification_port *>(bound_notification.component);
            bound_port->unbind_process(process_core);
        }

        auto notification_remove_result = bound_notification.try_remove_and_init();
        if (!notification_remove_result)
        {
            return convert_kernel_to_capability_error(notification_remove_result.unwrap_error());
        }
        return {};
    }
}
