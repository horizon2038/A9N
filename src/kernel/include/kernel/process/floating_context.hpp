#ifndef A9N_KERNEL_PROCESS_FLOATING_CONTEXT_HPP
#define A9N_KERNEL_PROCESS_FLOATING_CONTEXT_HPP

#include <hal/interface/process_manager.hpp>
#include <kernel/process/cpu.hpp>
#include <kernel/process/remote_call.hpp>

namespace a9n::kernel
{
    namespace detail
    {
        // Initialized once by init_idle_context before dispatching any process.
        // Only restored, never used as a save destination.
        inline floating_context disabled_floating_context {};

        struct floating_configuration
        {
            process &target;
            bool     use_fpu;
        };

        inline hal::hal_result apply_floating_configuration(void *argument);
    }

    inline hal::hal_result switch_floating_context(process &previous, process &next)
    {
        const bool previous_uses_fpu = previous.use_fpu;
        const bool next_uses_fpu = next.use_fpu;
        if (!previous_uses_fpu && !next_uses_fpu)
        {
            return {};
        }
        if (previous_uses_fpu && next_uses_fpu)
        {
            return hal::switch_floating_context(previous.floating_registers, next.floating_registers);
        }
        if (previous_uses_fpu)
        {
            // Save the outgoing bank and clear the CPU bank before denying use.
            auto switched = hal::switch_floating_context(
                previous.floating_registers, detail::disabled_floating_context
            );
            if (!switched)
            {
                return switched;
            }
            return hal::configure_floating_context(next, false);
        }

        // Do not save the CPU bank into a disabled process's retained context.
        auto enabled = hal::configure_floating_context(next, true);
        if (!enabled)
        {
            return enabled;
        }
        auto restored = hal::restore_floating_context(next.floating_registers);
        if (!restored)
        {
            hal::configure_floating_context(previous, false);
        }
        return restored;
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
        target.use_fpu = use_fpu;
        return {};
    }

    namespace detail
    {
        inline hal::hal_result apply_floating_configuration(void *argument)
        {
            auto &configuration = *static_cast<floating_configuration *>(argument);
            auto &target = configuration.target;
            // The target is current on this CPU; the caller holds giant_lock.
            auto updated = hal::hal_result {};
            if (configuration.use_fpu)
            {
                updated = hal::configure_floating_context(target, true);
                if (!updated)
                {
                    return updated;
                }
                updated = hal::restore_floating_context(target.floating_registers);
                if (!updated)
                {
                    hal::configure_floating_context(target, false);
                    return updated;
                }
            }
            else
            {
                updated = hal::switch_floating_context(target.floating_registers, disabled_floating_context);
                if (!updated)
                {
                    return updated;
                }
                updated = hal::configure_floating_context(target, false);
                if (!updated)
                {
                    return updated;
                }
            }
            target.use_fpu = configuration.use_fpu;
            return {};
        }
    }
}

#endif
