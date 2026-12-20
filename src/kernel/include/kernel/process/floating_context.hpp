#ifndef A9N_KERNEL_PROCESS_FLOATING_CONTEXT_HPP
#define A9N_KERNEL_PROCESS_FLOATING_CONTEXT_HPP

#include <hal/interface/process_manager.hpp>
#include <kernel/process/cpu.hpp>
#include <kernel/process/remote_call.hpp>

namespace a9n::kernel
{
    namespace detail
    {
        // Initialized once before dispatch. Restored only when retiring an
        // owner, never when merely scheduling an FPU-disabled process.
        alignas(a9n::WORD_BITS) inline floating_context disabled_floating_context {};

        struct floating_configuration
        {
            process &target;
            bool     use_fpu;
        };

        inline hal::hal_result apply_floating_configuration(void *argument);
        inline hal::hal_result release_current_floating_owner(void *argument);
        inline hal::hal_result switch_floating_owner(
            process &previous, process &next, cpu_local_variable &local
        );
        inline hal::hal_result activate_floating_owner(process &target, cpu_local_variable &local);
    }

    // Called on this CPU under giant_lock. The owner remains valid and belongs
    // to this CPU until explicitly released before migration or reclamation.
    inline hal::hal_result switch_floating_context(
        process &previous, process &next, cpu_local_variable &local
    )
    {
        const bool previous_uses_fpu = previous.use_fpu;
        if (!next.use_fpu)
        {
            if (!previous_uses_fpu)
            {
                return {};
            }
            // Retain the live owner and bank; only prohibit user instructions.
            return hal::configure_floating_context(next, false);
        }

        if (local.fpu_owner == &next)
        {
            if (previous_uses_fpu)
            {
                return {};
            }
            return hal::configure_floating_context(next, true);
        }

        return detail::switch_floating_owner(previous, next, local);
    }

    // Caller serializes configuration and scheduling with giant_lock.
    inline hal::hal_result configure_floating_context(process &target, bool use_fpu)
    {
        if (target.use_fpu == use_fpu)
        {
            return {};
        }
        if (target.core_affinity >= CPU_COUNT_MAX)
        {
            return hal::hal_error::ILLEGAL_ARGUMENT;
        }
        auto &local = cpu_local_variables[target.core_affinity];
        if (local.current_process == &target)
        {
            detail::floating_configuration configuration { target, use_fpu };
            return call_on_cpu(target.core_affinity, detail::apply_floating_configuration, &configuration);
        }
        // A disabled or blocked owner can still have an unsaved live bank.
        // Changing permission alone must not restore or discard that bank.
        target.use_fpu = use_fpu;
        return {};
    }

    // Stop the target first and keep giant_lock held. Flush on its ownership
    // CPU before changing affinity, reinitializing its bank, or freeing its PCB.
    inline hal::hal_result release_floating_context(process &target)
    {
        if (target.core_affinity >= CPU_COUNT_MAX)
        {
            return hal::hal_error::ILLEGAL_ARGUMENT;
        }
        if (cpu_local_variables[target.core_affinity].fpu_owner != &target)
        {
            return {};
        }
        return call_on_cpu(target.core_affinity, detail::release_current_floating_owner, &target);
    }

    namespace detail
    {
        inline hal::hal_result apply_floating_configuration(void *argument)
        {
            auto &configuration = *static_cast<floating_configuration *>(argument);
            auto &target = configuration.target;
            auto &local = cpu_local_variables[target.core_affinity];
            // The target is current on this CPU; the caller holds giant_lock.
            auto updated = hal::configure_floating_context(target, configuration.use_fpu);
            if (!updated)
            {
                return updated;
            }
            if (configuration.use_fpu)
            {
                updated = activate_floating_owner(target, local);
                if (!updated)
                {
                    hal::configure_floating_context(target, false);
                    return updated;
                }
            }
            target.use_fpu = configuration.use_fpu;
            return {};
        }

        inline hal::hal_result release_current_floating_owner(void *argument)
        {
            auto &target = *static_cast<process *>(argument);
            auto &local = cpu_local_variables[target.core_affinity];
            if (local.current_process == &target && !local.is_idle)
            {
                return hal::hal_error::TRY_AGAIN;
            }
            // The target is stopped and is still the live owner. The current
            // process has FPU access disabled; temporarily permit state operations.
            auto enabled = hal::configure_floating_context(target, true);
            if (!enabled)
            {
                return enabled;
            }
            auto saved = hal::switch_floating_context(
                target.floating_registers, disabled_floating_context
            );
            if (!saved)
            {
                hal::configure_floating_context(target, false);
                return saved;
            }
            auto disabled = hal::configure_floating_context(target, false);
            if (!disabled)
            {
                return disabled;
            }
            local.fpu_owner = nullptr;
            return {};
        }

        inline hal::hal_result switch_floating_owner(
            process &previous, process &next, cpu_local_variable &local
        )
        {
            const bool previous_uses_fpu = previous.use_fpu;
            if (!previous_uses_fpu)
            {
                auto enabled = hal::configure_floating_context(next, true);
                if (!enabled)
                {
                    return enabled;
                }
            }
            auto activated = activate_floating_owner(next, local);
            if (!activated && !previous_uses_fpu)
            {
                hal::configure_floating_context(previous, false);
            }
            return activated;
        }

        inline hal::hal_result activate_floating_owner(process &target, cpu_local_variable &local)
        {
            auto *owner = local.fpu_owner;
            if (owner == &target)
            {
                return {};
            }
            auto transferred = hal::hal_result {};
            if (owner)
            {
                // Save the recorded owner, not the outgoing non-FPU process.
                transferred = hal::switch_floating_context(
                    owner->floating_registers, target.floating_registers
                );
            }
            else
            {
                transferred = hal::restore_floating_context(target.floating_registers);
            }
            if (!transferred)
            {
                return transferred;
            }
            local.fpu_owner = &target;
            return {};
        }
    }
}

#endif
