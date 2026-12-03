#include <kernel/capability/interrupt_region.hpp>

#include <kernel/capability/capability_component.hpp>
#include <kernel/capability/capability_invocation.hpp>
#include <kernel/capability/interrupt_port.hpp>
#include <kernel/interrupt/irq_notification_handlers.hpp>
#include <kernel/utility/logger.hpp>

#include <hal/interface/process_manager.hpp>

namespace a9n::kernel
{
    namespace
    {
        inline constexpr capability_error convert_lookup_error(capability_lookup_error e)
        {
            return capability_error::INVALID_DESCRIPTOR;
        }
    }

    capability_result interrupt_region::execute(process &owner, capability_slot &self)
    {
        auto operation = static_cast<operation_type>(
            a9n::hal::get_message_register(owner, OPERATION_TYPE)
                .unwrap_or(static_cast<a9n::word>(OPERATION_NONE))
        );

        switch (operation)
        {
            case OPERATION_MAKE_PORT :
                DEBUG_LOG("interrupt_region::make_port");
                return operation_make_port(owner, self);

            default :
                return capability_error::ILLEGAL_OPERATION;
        }
    }

    capability_lookup_result get_capability_by_descriptor(process &owner, a9n::word descriptor)
    {
        return owner.root_slot.component
            ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS);
    }

    capability_lookup_result get_empty_capability_slot_by_descriptor_and_index(
        process  &owner,
        a9n::word descriptor,
        a9n::word index
    )
    {
        return get_capability_by_descriptor(owner, descriptor)
            .and_then(
                [&](capability_slot *slot) -> capability_lookup_result
                {
                    if (slot->type != capability_type::NODE)
                    {
                        return capability_lookup_error::TERMINAL;
                    }

                    if (!slot->component)
                    {
                        // normally unreachable
                        return capability_lookup_error::UNEXPECTED;
                    }

                    return slot->component->retrieve_slot(index).and_then(
                        [&](capability_slot *target_slot) -> capability_lookup_result
                        {
                            if (target_slot->type != capability_type::NONE)
                            {
                                return capability_lookup_error::UNAVAILABLE;
                            }

                            return target_slot;
                        }
                    );
                }
            );
    }

    capability_result interrupt_region::operation_make_port(process &owner, capability_slot &self)
    {
        if (!(self.rights & capability_slot::WRITE))
        {
            return capability_error::PERMISSION_DENIED;
        }
        auto allocation_error = [](kernel_error error)
        {
            if (error == kernel_error::TRY_AGAIN)
            {
                return capability_error::TRY_AGAIN;
            }
            if (error == kernel_error::ILLEGAL_ARGUMENT)
            {
                return capability_error::INVALID_ARGUMENT;
            }
            return capability_error::FATAL;
        };
        auto make_port =
            [&](a9n::word irq,
                a9n::word cpu,
                a9n::word trigger,
                a9n::word polarity,
                a9n::word node,
                a9n::word index) -> capability_result
        {
            if (trigger > static_cast<a9n::word>(irq_trigger::LEVEL)
                || polarity > static_cast<a9n::word>(irq_polarity::ACTIVE_LOW))
            {
                return capability_error::INVALID_ARGUMENT;
            }
            auto allocate_port = [&](capability_slot *target) -> capability_result
            {
                auto configure_port = [&](a9n::word id) -> capability_result
                {
                    configure_interrupt_port_slot(*target, interrupt_port_core, id);
                    self.insert_child(*target);
                    return {};
                };
                return allocate_irq_record(
                           irq,
                           cpu,
                           static_cast<irq_trigger>(trigger),
                           static_cast<irq_polarity>(polarity)
                )
                    .transform_error(allocation_error)
                    .and_then(configure_port);
            };
            return get_empty_capability_slot_by_descriptor_and_index(owner, node, index)
                .transform_error(convert_lookup_error)
                .and_then(allocate_port);
        };
        return with_message_registers<IRQ_NUMBER, CPU_NUMBER, TRIGGER, POLARITY, TARGET_NODE, TARGET_NODE_INDEX>(
            owner,
            make_port
        );
    }

    capability_result interrupt_region::revoke(capability_slot &self)
    {
        // The Node layer revokes the generated Ports before this callback.
        return {};
    }
}
