#include <kernel/process/floating_context.hpp>
#include <stdio.h>
#include <stdlib.h>

using namespace a9n::kernel;

#define CHECK(expression) do { if (!(expression)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); abort(); \
} } while (0)

namespace
{
    a9n::word active_cpu = 0;
    a9n::word hardware_bank[CPU_COUNT_MAX] {};
    bool access[CPU_COUNT_MAX] {};
    unsigned dispatches = 0;
    unsigned updates = 0;
    unsigned switches = 0;
    unsigned restores = 0;
    bool fail_dispatch = false;
    bool fail_restore = false;
}

static void switching_policy();

int main()
{
    switching_policy();
    const auto initial_updates = updates;
    process target {};
    target.floating_registers[0] = 17;
    CHECK(a9n::kernel::configure_floating_context(target, false));
    CHECK(a9n::kernel::configure_floating_context(target, true));
    CHECK(target.use_fpu && target.floating_registers[0] == 17);
    CHECK(a9n::kernel::configure_floating_context(target, false));
    CHECK(!target.use_fpu && dispatches == 0 && updates == initial_updates);

    for (a9n::word cpu = 0; cpu < 2; ++cpu)
    {
        target.core_affinity = cpu;
        cpu_local_variables[cpu].current_process = &target;
        CHECK(a9n::kernel::configure_floating_context(target, true));
        CHECK(target.use_fpu && access[cpu] && hardware_bank[cpu] == 17);
        const auto before = dispatches;
        CHECK(a9n::kernel::configure_floating_context(target, true));
        CHECK(dispatches == before);
        hardware_bank[cpu] = 99;
        CHECK(a9n::kernel::configure_floating_context(target, false));
        CHECK(!target.use_fpu && !access[cpu] && hardware_bank[cpu] == 0);
        CHECK(target.floating_registers[0] == 99);
        CHECK(a9n::kernel::configure_floating_context(target, false));
        CHECK(dispatches == before + 1);
        CHECK(a9n::kernel::configure_floating_context(target, true));
        CHECK(hardware_bank[cpu] == 99);

        fail_dispatch = true;
        auto failed = a9n::kernel::configure_floating_context(target, false);
        CHECK(!failed && failed.unwrap_error() == a9n::hal::hal_error::TRY_AGAIN);
        CHECK(target.use_fpu && access[cpu] && hardware_bank[cpu] == 99);
        fail_dispatch = false;
        CHECK(a9n::kernel::configure_floating_context(target, false));

        fail_restore = true;
        CHECK(!a9n::kernel::configure_floating_context(target, true));
        CHECK(!target.use_fpu && !access[cpu]);
        fail_restore = false;
        target.floating_registers[0] = 17;
        cpu_local_variables[cpu].current_process = nullptr;
    }

    target.core_affinity = CPU_COUNT_MAX;
    auto invalid = a9n::kernel::configure_floating_context(target, true);
    CHECK(!invalid && invalid.unwrap_error() == a9n::hal::hal_error::ILLEGAL_ARGUMENT);
    CHECK(!target.use_fpu);
    puts("Kernel floating policy: four switch transitions, local/remote configuration, retained banks and failure rollback PASS");
}

static void switching_policy()
{
    process previous {}, next {};
    previous.floating_registers[0] = 31;
    next.floating_registers[0] = 42;
    const auto before_updates = updates;
    const auto before_switches = switches;
    const auto before_restores = restores;
    CHECK(a9n::kernel::switch_floating_context(previous, next));
    CHECK(updates == before_updates && switches == before_switches && restores == before_restores);

    next.use_fpu = true;
    CHECK(a9n::kernel::switch_floating_context(previous, next));
    CHECK(access[0] && hardware_bank[0] == 42);
    CHECK(previous.floating_registers[0] == 31 && switches == before_switches);
    CHECK(restores == before_restores + 1);

    previous.use_fpu = true;
    hardware_bank[0] = 99;
    CHECK(a9n::kernel::switch_floating_context(previous, next));
    CHECK(previous.floating_registers[0] == 99 && hardware_bank[0] == 42);
    CHECK(updates == before_updates + 1);

    next.use_fpu = false;
    hardware_bank[0] = 77;
    CHECK(a9n::kernel::switch_floating_context(previous, next));
    CHECK(previous.floating_registers[0] == 77);
    CHECK(next.floating_registers[0] == 42);
    CHECK(!access[0] && hardware_bank[0] == 0);
    CHECK(switches == before_switches + 2);

    previous.use_fpu = false;
    const auto after_updates = updates;
    CHECK(a9n::kernel::switch_floating_context(previous, next));
    CHECK(updates == after_updates && switches == before_switches + 2);

    next.use_fpu = true;
    fail_restore = true;
    CHECK(!a9n::kernel::switch_floating_context(previous, next));
    CHECK(!access[0]);
    fail_restore = false;
    CHECK(a9n::kernel::detail::disabled_floating_context[0] == 0);
}

namespace a9n::hal
{
    hal_result configure_floating_context(process &, bool use_fpu)
    {
        ++updates;
        access[active_cpu] = use_fpu;
        return {};
    }

    hal_result switch_floating_context(floating_context &previous, floating_context &next)
    {
        CHECK(access[active_cpu]);
        CHECK(&previous != &a9n::kernel::detail::disabled_floating_context);
        ++switches;
        previous[0] = hardware_bank[active_cpu];
        hardware_bank[active_cpu] = next[0];
        return {};
    }

    hal_result restore_floating_context(floating_context &context)
    {
        CHECK(access[active_cpu]);
        ++restores;
        if (fail_restore)
        {
            return hal_error::TRY_AGAIN;
        }
        hardware_bank[active_cpu] = context[0];
        return {};
    }
}

namespace a9n::kernel
{
    hal::hal_result call_on_cpu(a9n::word cpu, hal::remote_operation operation, void *argument)
    {
        ++dispatches;
        if (fail_dispatch)
        {
            return hal::hal_error::TRY_AGAIN;
        }
        CHECK(cpu < CPU_COUNT_MAX);
        const auto previous = active_cpu;
        active_cpu = cpu;
        auto result = operation(argument);
        active_cpu = previous;
        return result;
    }
}
