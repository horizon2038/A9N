#include <hal/interface/interrupt.hpp>
#include <initializer_list>
#include <kernel/capability/capability_node.hpp>
#include <kernel/capability/interrupt_port.hpp>
#include <kernel/capability/interrupt_region.hpp>
#include <kernel/capability/notification_port.hpp>
#include <kernel/config.hpp>
#include <kernel/interrupt/interrupt_manager.hpp>
#include <kernel/interrupt/irq_notification_handlers.hpp>
#include <kernel/process/process_manager.hpp>
#include <kernel/utility/logger.hpp>
#include <stdio.h>
#include <stdlib.h>

using namespace a9n::kernel;
#define CHECK(e) \
    do \
    { \
        if (!(e)) \
        { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); \
            abort(); \
        } \
    } while (0)

namespace
{
    constexpr a9n::word MESSAGE_BASE = a9n::word { 1 } << 32;
    constexpr a9n::word LOCAL_FIRST  = 1000;
    a9n::word           cpu;
    process_manager     manager;
    process             current;
    notification_port   irq_notification;
    unsigned            notifications, eois, binds, unmasks, unbinds, unbind_attempts;
    bool                bind_error, unmask_error, unbind_error, unbind_fatal;
    bool                notify_error, process_error, notification_revoke_error;
    a9n::word           last_target;
    a9n::word           messages[10] {};
    a9n::word           failed_message = UINTMAX_MAX;

    struct native_binding
    {
        a9n::word    irq, cpu;
        irq_trigger  trigger;
        irq_polarity polarity;
        bool         bound, closing, pending;
    } native_slots[IRQ_PORT_COUNT_MAX] {};

    native_binding *native(a9n::word irq, a9n::word target)
    {
        for (auto &binding : native_slots)
        {
            if (binding.bound && binding.irq == irq && binding.cpu == target)
            {
                return &binding;
            }
        }
        return nullptr;
    }

    void reset()
    {
        initialize_irq_records();
        cpu           = 0;
        notifications = eois = binds = unmasks = unbinds = unbind_attempts = 0;
        bind_error = unmask_error = unbind_error = unbind_fatal = false;
        notify_error = process_error = notification_revoke_error = false;
        failed_message                                                          = UINTMAX_MAX;
        for (auto &binding : native_slots)
        {
            binding = {};
        }
        for (auto &message : messages)
        {
            message = 0;
        }
    }

    a9n::word make(
        a9n::word    irq,
        a9n::word    target   = 0,
        irq_trigger  trigger  = irq_trigger::EDGE,
        irq_polarity polarity = irq_polarity::ACTIVE_HIGH
    )
    {
        auto result = allocate_irq_record(irq, target, trigger, polarity);
        CHECK(result);
        return result.unwrap();
    }

    void bind(a9n::word id)
    {
        CHECK(
            try_configure_notification_port_slot(irq_notification_handlers[id].slot, irq_notification, 1)
        );
    }

    void ack(a9n::word id)
    {
        CHECK(interrupt_manager_core.enable_interrupt(irq_notification_handlers[id], current));
    }

    void receive(a9n::word irq, a9n::word target = 0)
    {
        ++eois; // The Native entry has completed before calling the common dispatcher.
#ifdef A9N_IRQ_ENTRY_TEST
        handle_interrupt(irq, target);
#else
        dispatch_irq(irq, target);
#endif
    }
}

namespace a9n::hal
{
    liba9n::result<a9n::word, hal_error> get_message_register(const process &, a9n::word index)
    {
        CHECK(index < 10);
        return messages[index];
    }

    hal_result configure_message_register(process &, a9n::word index, a9n::word value)
    {
        if (index == failed_message)
        {
            return hal_error::TRY_AGAIN;
        }
        CHECK(index < 10);
        messages[index] = value;
        return {};
    }

    a9n::word core_count()
    {
        return SMP_ENABLED ? 8 : 1;
    }

    liba9n::result<a9n::word, hal_error> current_core_number()
    {
        return cpu;
    }

    liba9n::result<irq_scope, hal_error> get_interrupt_scope(a9n::word irq)
    {
        if ((irq >= LOCAL_FIRST && irq < LOCAL_FIRST + 16)
            || (irq >= MESSAGE_BASE + 0x30 && irq < MESSAGE_BASE + 0xf0))
        {
            return irq_scope::PER_CPU;
        }
        if (irq < 256)
        {
            return irq_scope::SHARED;
        }
        return hal_error::ILLEGAL_ARGUMENT;
    }

    hal_result
        bind_interrupt(a9n::word irq, a9n::word target, irq_trigger trigger, irq_polarity polarity)
    {
        ++binds;
        if (bind_error)
        {
            return hal_error::TRY_AGAIN;
        }
        auto scope = get_interrupt_scope(irq);
        CHECK(scope);
        for (auto &binding : native_slots)
        {
            if (binding.bound && binding.irq == irq
                && (scope.unwrap() == irq_scope::SHARED || binding.cpu == target))
            {
                return hal_error::TRY_AGAIN;
            }
        }
        for (auto &binding : native_slots)
        {
            if (!binding.bound)
            {
                binding = { irq, target, trigger, polarity, true, false, false };
                return {};
            }
        }
        return hal_error::TRY_AGAIN;
    }

    hal_result mask_interrupt(a9n::word irq, a9n::word target, bool masked)
    {
        CHECK(!masked); // ACK requests unmask; logical Notification unlink is unchanged.
        auto *binding = native(irq, target);
        CHECK(binding && !binding->closing);
        if (unmask_error)
        {
            return hal_error::TRY_AGAIN;
        }
        last_target = target;
        ++unmasks;
        return {};
    }

    hal_result unbind_interrupt(a9n::word irq, a9n::word target)
    {
        ++unbind_attempts;
        auto *binding = native(irq, target);
        if (!binding)
        {
            return {};
        }
        binding->closing = true;
        if (unbind_fatal)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }
        if (unbind_error || binding->pending)
        {
            return hal_error::TRY_AGAIN;
        }
        ++unbinds;
        binding->bound = false;
        return {};
    }
}

namespace a9n::kernel
{
    liba9n::result<process_manager *, kernel_error> current_process_manager()
    {
        return &manager;
    }

    liba9n::result<process *, kernel_error> process_manager::retrieve_current_process()
    {
        if (process_error)
        {
            return kernel_error::TRY_AGAIN;
        }
        return &current;
    }

    capability_result notification_port::execute(process &, capability_slot &)
    {
        abort();
    }

    capability_result notification_port::revoke(capability_slot &)
    {
        if (notification_revoke_error)
        {
            return capability_error::TRY_AGAIN;
        }
        return {};
    }

    capability_result notification_port::operation_notify(process &, capability_slot &)
    {
        if (notify_error)
        {
            return capability_error::FATAL;
        }
        ++notifications;
        return {};
    }
}

namespace a9n::kernel::utility
{
    void logger::printk(const char *, ...)
    {
    }

    void logger::printh(const char *, ...)
    {
    }
}

static void ownership_and_configuration()
{
    reset();
    for (auto trigger : { irq_trigger::KEEP, irq_trigger::EDGE, irq_trigger::LEVEL })
    {
        for (auto polarity :
             { irq_polarity::KEEP, irq_polarity::ACTIVE_HIGH, irq_polarity::ACTIVE_LOW })
        {
            const auto id = make(42, 0, trigger, polarity);
            CHECK(irq_notification_handlers[id].owner.irq_number == 42);
            CHECK(irq_notification_handlers[id].owner.affinity == CPU_COUNT_MAX);
            CHECK(irq_notification_handlers[id].target_cpu == 0);
            CHECK(irq_notification_handlers[id].trigger == trigger);
            CHECK(irq_notification_handlers[id].polarity == polarity);
            CHECK(!allocate_irq_record(42, 0, trigger, polarity));
            if constexpr (SMP_ENABLED)
            {
                CHECK(!allocate_irq_record(42, 1, trigger, polarity));
            }
            capability_slot port;
            configure_interrupt_port_slot(port, interrupt_port_core, id);
            CHECK(port.try_remove_and_init());
            CHECK(irq_notification_handlers[id].state == irq_state::FREE);
        }
    }
    CHECK(!allocate_irq_record(42, 64, irq_trigger::EDGE, irq_polarity::KEEP));
    CHECK(!allocate_irq_record(42, 0, static_cast<irq_trigger>(3), irq_polarity::KEEP));
    CHECK(!allocate_irq_record(42, 0, irq_trigger::KEEP, static_cast<irq_polarity>(3)));
    CHECK(!allocate_irq_record(UINTMAX_MAX, 0, irq_trigger::KEEP, irq_polarity::KEEP));
    bind_error = true;
    CHECK(!allocate_irq_record(42, 0, irq_trigger::KEEP, irq_polarity::KEEP));
    CHECK(irq_notification_handlers[0].state == irq_state::FREE);
    bind_error = false;
    CHECK(make(42) == 0);
    if constexpr (SMP_ENABLED)
    {
        const auto a = make(LOCAL_FIRST, 1);
        const auto b = make(LOCAL_FIRST, 2);
        CHECK(irq_notification_handlers[a].owner.affinity == 1);
        CHECK(irq_notification_handlers[b].owner.affinity == 2);
        bind(a);
        bind(b);
        ack(a);
        CHECK(last_target == 1);
        ack(b);
        CHECK(last_target == 2);
        receive(LOCAL_FIRST, 2);
        CHECK(notifications == 1);
        CHECK(irq_notification_handlers[a].state == irq_state::ENABLED);
        receive(LOCAL_FIRST, 1);
        CHECK(notifications == 2);
        receive(LOCAL_FIRST, 0);
        CHECK(notifications == 2);
    }
}

static void pending_and_lifecycle()
{
    reset();
    const auto target = SMP_ENABLED ? 2 : 0;
    const auto id     = make(42, target);
    auto      &record = irq_notification_handlers[id];
    receive(42, target);
    CHECK(notifications == 0 && record.state == irq_state::PENDING);
    bind(id);
    ack(id);
    CHECK(notifications == 1 && unmasks == 0);
    ack(id);
    CHECK(unmasks == 1 && last_target == static_cast<a9n::word>(target));
    receive(42, target);
    CHECK(notifications == 2 && record.state == irq_state::DISABLED);
    for (unsigned i = 0; i < 100; ++i)
    {
        receive(42, target);
    }
    CHECK(notifications == 2 && record.state == irq_state::PENDING);
    ack(id);
    CHECK(notifications == 3 && unmasks == 1);
    ack(id);
    notify_error = true;
    receive(42, target);
    CHECK(record.state == irq_state::PENDING);
    notify_error = false;
    ack(id);
    CHECK(notifications == 4);
    process_error = true;
    ack(id);
    receive(42, target);
    CHECK(record.state == irq_state::PENDING);
    process_error = false;
    ack(id);
    unmask_error = true;
    CHECK(!interrupt_manager_core.enable_interrupt(record, current));
    CHECK(record.state == irq_state::DISABLED);
    unmask_error = false;
    ack(id);
    messages[1] = 2;
    capability_slot port;
    configure_interrupt_port_slot(port, interrupt_port_core, id);
    const auto native_unbinds = unbinds;
    CHECK(interrupt_port_core.execute(current, port));
    CHECK(record.state == irq_state::DISABLED && unbinds == native_unbinds);
    bind(id);
    receive(42, target); // Reconnected, but no ACK yet: no new irq_notification.
    const auto before = notifications;
    ack(id);
    CHECK(notifications == before + 1);
    auto *hardware        = native(42, target);
    hardware->pending     = true;
    auto revoked = port.try_revoke();
    CHECK(!revoked && revoked.unwrap_error() == kernel_error::TRY_AGAIN);
    CHECK(record.state == irq_state::CLOSING && port.data[0] == id);
    receive(42, target);
    CHECK(notifications == before + 1);
    CHECK(!allocate_irq_record(42, target, irq_trigger::KEEP, irq_polarity::KEEP));
    CHECK(!lookup_irq_record(id));
    hardware->pending = false;
    const auto attempts = unbind_attempts;
    make(43); // Allocation does not service a previous, now-completable release.
    CHECK(unbind_attempts == attempts && record.state == irq_state::CLOSING);
    CHECK(port.try_revoke());
    CHECK(record.state == irq_state::FREE);
    CHECK(make(42, target) == id);
    CHECK(port.try_revoke()); // An invalidated Slot cannot revoke its replacement.
    CHECK(record.state == irq_state::DISABLED);
    CHECK(port.try_remove_and_init());
    capability_slot replacement;
    configure_interrupt_port_slot(replacement, interrupt_port_core, id);
    CHECK(replacement.try_remove_and_init());
    CHECK(make(42, target) == id);
    receive(255, target);
    CHECK(notifications == before + 1);
    CHECK(eois > 100); // Common delivery itself performed no Native EOI.
}

static void revoke_aliases()
{
    for (unsigned selected = 0; selected < 3; ++selected)
    {
        reset();
        const auto id       = make(42);
        const auto other_id = make(43);
        capability_slot region, aliases[3], other, replacement, copied, moved;
        CHECK(try_configure_interrupt_region_slot(region));
        configure_interrupt_port_slot(aliases[0], interrupt_port_core, id);
        region.insert_child(aliases[0]);
        CHECK(try_copy_capability_slot(aliases[1], aliases[0]));
        CHECK(try_copy_capability_slot(aliases[2], aliases[1]));
        aliases[(selected + 1) % 3].rights = capability_slot::READ;
        configure_interrupt_port_slot(other, interrupt_port_core, other_id);
        region.insert_child(other);
        bind(id);

        CHECK(aliases[selected].try_revoke());
        CHECK(irq_notification_handlers[id].state == irq_state::FREE);
        CHECK(irq_notification_handlers[other_id].state == irq_state::DISABLED);
        CHECK(make(44) == id); // Reuse the same record for a different IRQ.
        configure_interrupt_port_slot(replacement, interrupt_port_core, id);
        CHECK(!replacement.is_same_object(aliases[0]));
        CHECK(!replacement.is_same_object(other));

        for (auto &alias : aliases)
        {
            CHECK(alias.type == capability_type::INTERRUPT_PORT);
            for (a9n::word operation = 1; operation <= 4; ++operation)
            {
                messages[1] = operation;
                messages[2] = 0;
                CHECK(!interrupt_port_core.execute(current, alias));
            }
        }
        // Copying or moving a revoked Slot cannot restore authority.
        CHECK(try_copy_capability_slot(copied, aliases[0]));
        CHECK(try_move_capability_slot(moved, copied));
        CHECK(moved.try_revoke());
        CHECK(moved.try_remove_and_init());
        for (auto &alias : aliases)
        {
            CHECK(alias.try_revoke());
            CHECK(alias.try_remove_and_init());
        }
        CHECK(irq_notification_handlers[id].state == irq_state::DISABLED);
        CHECK(irq_notification_handlers[other_id].state == irq_state::DISABLED);

        // Region cleanup follows its descendants, not the global record pool.
        CHECK(region.try_revoke());
        CHECK(other.type == capability_type::NONE);
        CHECK(irq_notification_handlers[other_id].state == irq_state::FREE);
        CHECK(irq_notification_handlers[id].state == irq_state::DISABLED);
        CHECK(replacement.try_remove_and_init());
        CHECK(irq_notification_handlers[id].state == irq_state::FREE);
        CHECK(region.try_remove_and_init());
    }

    reset();
    const auto id = make(42);
    capability_slot original, alias;
    configure_interrupt_port_slot(original, interrupt_port_core, id);
    CHECK(try_copy_capability_slot(alias, original));
    CHECK(original.try_remove_and_init());
    CHECK(irq_notification_handlers[id].state == irq_state::DISABLED);
    CHECK(alias.try_remove_and_init());
    CHECK(irq_notification_handlers[id].state == irq_state::FREE);
    CHECK(unbinds == 1);
}

static void retryable_reclamation()
{
    constexpr a9n::word NODE_REVOKE = 5;
    constexpr a9n::word NODE_REMOVE = 6;
    for (auto operation : { NODE_REVOKE, NODE_REMOVE })
    {
        for (unsigned failure = 0; failure < 3; ++failure)
        {
            reset();
            capability_slot slots[4] {}, authority {}, copied {}, moved {};
            capability_node node(0, 2, slots);
            CHECK(try_configure_capability_node_slot(authority, node));
            const auto id = make(42);
            auto &record = irq_notification_handlers[id];
            configure_interrupt_port_slot(slots[0], interrupt_port_core, id);
            if (operation == NODE_REVOKE)
            {
                CHECK(try_copy_capability_slot(slots[1], slots[0]));
            }
            bind(id);
            unbind_error = failure == 0;
            notification_revoke_error = failure == 1;
            unbind_fatal = failure == 2;
            messages[1] = operation;
            messages[2] = 0;
            auto failed = node.execute(current, authority);
            CHECK(!failed);
            if (unbind_fatal)
            {
                CHECK(failed.unwrap_error() == capability_error::FATAL);
            }
            else
            {
                CHECK(failed.unwrap_error() == capability_error::TRY_AGAIN);
            }
            CHECK(record.state == irq_state::CLOSING && slots[0].data[0] == id);
            CHECK(record.slot.type == capability_type::NOTIFICATION_PORT);
            CHECK(!slots[0].reclaiming && !node.is_reclaiming());
            const auto attempts = unbind_attempts;
            const auto masked = unmasks;
            if (operation == NODE_REVOKE)
            {
                CHECK(slots[0].is_same_object(slots[1]));
                CHECK(try_copy_capability_slot(copied, slots[1]));
                CHECK(try_move_capability_slot(moved, copied));
                messages[1] = 3; // An alias cannot ACK a closing Port.
                CHECK(!interrupt_port_core.execute(current, moved));
            }
            messages[1] = 3;
            CHECK(!interrupt_port_core.execute(current, slots[0]));
            CHECK(unmasks == masked);
            receive(42);
            CHECK(notifications == 0);
            CHECK(!allocate_irq_record(42, 0, irq_trigger::KEEP, irq_polarity::KEEP));
            CHECK(unbind_attempts == attempts);
            unbind_error = notification_revoke_error = unbind_fatal = false;
            CHECK(make(43) != id);
            CHECK(unbind_attempts == attempts && record.state == irq_state::CLOSING);
            messages[1] = operation;
            messages[2] = 0;
            CHECK(node.execute(current, authority));
            CHECK(record.state == irq_state::FREE && record.slot.type == capability_type::NONE);
            CHECK(unbinds == 1);
            CHECK(make(44) == id);
            CHECK(slots[1].try_remove_and_init());
            CHECK(moved.try_remove_and_init());
            CHECK(slots[0].try_remove_and_init());
            CHECK(record.state == irq_state::DISABLED);
        }
    }
}

static void capability_calls()
{
    reset();

    struct tree_type : capability_component
    {
        capability_slot node, destination[2], notification_slot;

        capability_result execute(process &, capability_slot &) override
        {
            abort();
        }

        capability_result revoke(capability_slot &) override
        {
            return {};
        }

        capability_lookup_result retrieve_slot(a9n::word index) override
        {
            if (index >= 2)
            {
                return capability_lookup_error::INDEX_OUT_OF_RANGE;
            }
            return &destination[index];
        }

        capability_lookup_result traverse_slot(a9n::word descriptor, a9n::word, a9n::word) override
        {
            if (descriptor == 2)
            {
                return &notification_slot;
            }
            return &node;
        }
    } tree;

    tree.node.init();
    tree.node.type      = capability_type::NODE;
    tree.node.component = &tree;
    for (auto &slot : tree.destination)
    {
        slot.init();
    }
    CHECK(try_configure_notification_port_slot(tree.notification_slot, irq_notification, 8));
    current.root_slot.component = &tree;
    capability_slot region;
    CHECK(try_configure_interrupt_region_slot(region));
    messages[1]   = 1;
    messages[2]   = 42;
    messages[3]   = 0;
    messages[4]   = 0;
    messages[5]   = 2;
    messages[6]   = 1;
    messages[7]   = 0;
    messages[8]   = UINTMAX_MAX; // MR8 is no longer a receiver argument.
    region.rights = capability_slot::READ;
    CHECK(!interrupt_region_core.execute(current, region));
    region.rights = capability_slot::ALL;
    messages[4]   = 256;
    CHECK(!interrupt_region_core.execute(current, region));
    messages[4] = 0;
    bind_error = true;
    auto failed_bind = interrupt_region_core.execute(current, region);
    CHECK(!failed_bind && failed_bind.unwrap_error() == capability_error::TRY_AGAIN);
    CHECK(tree.destination[0].type == capability_type::NONE && !native(42, 0));
    CHECK(irq_notification_handlers[0].state == irq_state::FREE);
    bind_error = false;
    CHECK(interrupt_region_core.execute(current, region));
    CHECK(messages[2] == 42 && messages[3] == 0);
    auto      &port = tree.destination[0];
    const auto info = convert_slot_data_to_interrupt_port_info(port.data);
    CHECK(try_copy_capability_slot(tree.destination[1], port));
    CHECK(port.is_same_object(tree.destination[1]));
    tree.destination[1].data[0] = irq_notification_handlers.size();
    CHECK(!port.is_same_object(tree.destination[1]));
    messages[1] = 4;
    CHECK(!interrupt_port_core.execute(current, tree.destination[1]));
    tree.destination[1].data[0] = info.record;
    port.rights = capability_slot::WRITE;
    CHECK(!interrupt_port_core.execute(current, port));
    port.rights = capability_slot::READ;
    CHECK(interrupt_port_core.execute(current, port));
    CHECK(messages[2] == 42 && messages[3] == 0 && messages[4] == 0 && messages[5] == 2);
    CHECK(irq_notification_handlers[info.record].state == irq_state::DISABLED);
    for (a9n::word mr = 2; mr <= 5; ++mr)
    {
        failed_message = mr;
        CHECK(!interrupt_port_core.execute(current, port));
    }
    failed_message = UINTMAX_MAX;
    port.rights    = capability_slot::ALL;
    messages[1]    = 1;
    messages[2]    = 2;
    CHECK(interrupt_port_core.execute(current, port));
    messages[1] = 3;
    CHECK(interrupt_port_core.execute(current, tree.destination[1]));
    receive(42);
    CHECK(notifications == 1);
    messages[1] = 2;
    CHECK(interrupt_port_core.execute(current, port));
    CHECK(irq_notification_handlers[info.record].state == irq_state::DISABLED);
    CHECK(native(42, 0)); // Notification unlink preserves ownership.
    CHECK(region.try_revoke());
    CHECK(port.type == capability_type::NONE);
    CHECK(tree.destination[1].type == capability_type::NONE);
    CHECK(!native(42, 0));
    CHECK(tree.notification_slot.try_remove_and_init());
    CHECK(region.try_remove_and_init());
}

int main()
{
    ownership_and_configuration();
    pending_and_lifecycle();
    revoke_aliases();
    retryable_reclamation();
    capability_calls();
    puts(
        "PASS: logical IRQ ownership, independent attributes, ACK/pending, aliases, Notification "
        "unlink and caller-driven reclamation"
    );
}
