#include <kernel/capability/interrupt_port.hpp>

#include <hal/interface/process_manager.hpp>
#include <kernel/capability/capability_invocation.hpp>
#include <kernel/capability/capability_result.hpp>
#include <kernel/interrupt/interrupt_manager.hpp>
#include <kernel/utility/logger.hpp>

namespace a9n::kernel
{
    namespace
    {
        inline constexpr capability_error
            convert_hal_to_capability_error([[maybe_unused]] a9n::hal::hal_error e)
        {
            return capability_error::FATAL;
        }

        inline capability_error
            convert_lookup_to_capability_error([[maybe_unused]] capability_lookup_error e)
        {
            return capability_error::INVALID_DESCRIPTOR;
        };

    }

    capability_result interrupt_port::execute(process &owner, capability_slot &self)
    {
        DEBUG_LOG("interrupt_port::execute");
        if (self.data[0] >= irq_notification_handlers.size())
        {
            return capability_error::ILLEGAL_OPERATION;
        }
        const auto operation = static_cast<operation_type>(
            a9n::hal::get_message_register(owner, INDEX_OPERATION_TYPE)
                .unwrap_or(static_cast<a9n::word>(OPERATION_NONE))
        );
        auto required_right = capability_slot::WRITE;
        if (operation == OPERATION_GET_INFO)
        {
            required_right = capability_slot::READ;
        }
        if (!(self.rights & required_right))
        {
            return capability_error::PERMISSION_DENIED;
        }
        switch (operation)
        {
            case OPERATION_BIND_NOTIFICATION_PORT :
                DEBUG_LOG("interrupt_port::bind_notification_port");
                return operation_bind_notification_port(owner, self);

            case OPERATION_UNBIND_NOTIFICATION_PORT :
                DEBUG_LOG("interrupt_port::unbind_notification_port");
                return operation_unbind_notification_port(owner, self);

            case OPERATION_ACK :
                DEBUG_LOG("interrupt_port::ack");
                return operation_ack(owner, self);

            case OPERATION_GET_INFO :
                DEBUG_LOG("interrupt_port::get_info");
                return operation_get_info(owner, self);

            default :
                return capability_error::ILLEGAL_OPERATION;
        }
    }

    capability_result
        interrupt_port::operation_bind_notification_port(process &owner, capability_slot &self)
    {
        auto bind_handler = [](capability_slot *notification_slot) -> decltype(auto)
        {
            return [notification_slot](liba9n::not_null<irq_notification_handler> handler
                   ) -> capability_result
            {
                if (handler->slot.type != capability_type::NONE)
                {
                    return capability_error::ILLEGAL_OPERATION;
                }
                return try_copy_capability_slot(handler->slot, *notification_slot)
                    .transform_error(convert_kernel_to_capability_error);
            };
        };

        return a9n::hal::get_message_register(owner, INDEX_NOTIFICATION_PORT_DESCRIPTOR)
            .transform_error(convert_hal_to_capability_error)
            .and_then(
                [&](a9n::word descriptor) -> capability_result
                {
                    return owner.root_slot.component
                        ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS)
                        .transform_error(convert_lookup_to_capability_error)
                        .and_then(
                            [&](capability_slot *notification_port_slot) -> capability_result
                            {
                                if (notification_port_slot->type != capability_type::NOTIFICATION_PORT)
                                {
                                    return capability_error::INVALID_DESCRIPTOR;
                                }
                                if (!(notification_port_slot->rights & capability_slot::WRITE))
                                {
                                    return capability_error::PERMISSION_DENIED;
                                }

                                auto info = convert_slot_data_to_interrupt_port_info(self.data);

                                return lookup_irq_record(info.record)
                                    .transform_error(convert_kernel_to_capability_error)
                                    .and_then(bind_handler(notification_port_slot));
                            }
                        );
                }
            );
    }

    capability_result
        interrupt_port::operation_unbind_notification_port(process &owner, capability_slot &self)
    {
        const auto info = convert_slot_data_to_interrupt_port_info(self.data);
        return lookup_irq_record(info.record)
            .and_then(
                [](liba9n::not_null<irq_notification_handler> handler) -> kernel_result
                {
                    interrupt_manager_core.disable_interrupt(handler.get());
                    if (handler->slot.type == capability_type::NONE)
                    {
                        return {};
                    }
                    return handler->slot.try_remove_and_init();
                }
            )
            .transform_error(convert_kernel_to_capability_error);
    }

    capability_result interrupt_port::operation_ack(process &owner, capability_slot &self)
    {
        auto port_info = convert_slot_data_to_interrupt_port_info(self.data);
        return lookup_irq_record(port_info.record)
            .and_then(
                [&](liba9n::not_null<irq_notification_handler> handler) -> kernel_result
                {
                    return interrupt_manager_core.enable_interrupt(handler.get(), owner);
                }
            )
            .transform_error(convert_kernel_to_capability_error);
    }

    capability_result interrupt_port::operation_get_info(process &owner, capability_slot &self)
    {
        const auto info = convert_slot_data_to_interrupt_port_info(self.data);
        return lookup_irq_record(info.record)
            .transform_error(convert_kernel_to_capability_error)
            .and_then(
                [&](liba9n::not_null<irq_notification_handler> handler) -> capability_result
                {
                    return write_message_registers<
                        RESULT_INPUT,
                        RESULT_CPU,
                        RESULT_TRIGGER,
                        RESULT_POLARITY>(
                        owner,
                        handler->owner.irq_number,
                        handler->target_cpu,
                        static_cast<a9n::word>(handler->trigger),
                        static_cast<a9n::word>(handler->polarity)
                    );
                }
            );
    }

    capability_result interrupt_port::revoke(capability_slot &self)
    {
        const auto port_info = convert_slot_data_to_interrupt_port_info(self.data);
        if (port_info.record >= irq_notification_handlers.size())
        {
            return {};
        }

        auto convert_error = [](kernel_error error)
        {
            if (error == kernel_error::TRY_AGAIN)
            {
                return capability_error::TRY_AGAIN;
            }
            return convert_kernel_to_capability_error(error);
        };
        auto &handler = irq_notification_handlers[port_info.record];
        auto release_port = [&]()
        {
            // Keep retry authority until detach succeeds; invalidate all peers before reuse.
            auto *alias = &self;
            while (alias->preview_slot && alias->preview_slot->depth == self.depth
                   && self.is_same_object(*alias->preview_slot))
            {
                alias = alias->preview_slot;
            }
            const auto *after = self.last_alias_in_group()->next_slot;
            for (; alias != after; alias = alias->next_slot)
            {
                alias->data[0] = irq_notification_handlers.size();
            }
            release_irq_record(handler);
        };

        return interrupt_manager_core.revoke_interrupt(handler)
            .transform_error(convert_error)
            .transform(release_port);
    }
}
