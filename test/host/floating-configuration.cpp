#include <kernel/process/floating_context.hpp>
#include <kernel/config.hpp>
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
    unsigned dispatches = 0, updates = 0, switches = 0, restores = 0;
    bool fail_dispatch = false, fail_restore = false, fail_switch = false;
}

static void owner_round_trip();
static void permission_changes();
static void permission_replaces_cached_owner();
static void remote_release_and_migration();
static void failed_transfers();
static void repeated_switching();
static void reset_model();
static void switch_to(process &previous, process &next, a9n::word cpu = 0);

int main()
{
    owner_round_trip();
    permission_changes();
    permission_replaces_cached_owner();
    remote_release_and_migration();
    failed_transfers();
    repeated_switching();
    puts("FPU owners: retained banks, same-owner return, old-owner save, permissions, migration, release/reuse and failures PASS");
}

static void owner_round_trip()
{
    reset_model();
    process idle {}, a {}, b {}, c {}, d {};
    a.use_fpu = c.use_fpu = true;
    a.floating_registers[0] = 11;
    b.floating_registers[0] = 33;
    c.floating_registers[0] = 22;
    d.floating_registers[0] = 44;
    auto &local = cpu_local_variables[0];
    switch_to(idle, a);
    CHECK(local.fpu_owner == &a && restores == 1 && switches == 0);
    hardware_bank[0] = 101;
    switch_to(a, b);
    CHECK(local.fpu_owner == &a && !access[0] && hardware_bank[0] == 101);
    CHECK(a.floating_registers[0] == 11 && switches == 0 && restores == 1);
    const auto before = updates;
    switch_to(b, d);
    switch_to(d, b);
    CHECK(updates == before && local.fpu_owner == &a);
    switch_to(b, a);
    CHECK(access[0] && hardware_bank[0] == 101 && switches == 0 && restores == 1);
    switch_to(a, d);
    switch_to(d, c);
    CHECK(local.fpu_owner == &c && hardware_bank[0] == 22 && switches == 1);
    CHECK(a.floating_registers[0] == 101);
    CHECK(b.floating_registers[0] == 33 && d.floating_registers[0] == 44);
    const auto no_update = updates;
    switch_to(c, c);
    CHECK(updates == no_update && switches == 1 && restores == 1);
    hardware_bank[0] = 202;
    switch_to(c, a);
    CHECK(c.floating_registers[0] == 202 && hardware_bank[0] == 101 && switches == 2);
    switch_to(a, idle);
    CHECK(release_floating_context(a));
    CHECK(!local.fpu_owner && !access[0] && hardware_bank[0] == 0);
    CHECK(a.floating_registers[0] == 101);
}

static void permission_changes()
{
    reset_model();
    process target {}, idle {};
    target.floating_registers[0] = 17;
    auto &local = cpu_local_variables[0];
    CHECK(a9n::kernel::configure_floating_context(target, true));
    CHECK(a9n::kernel::configure_floating_context(target, false));
    CHECK(updates == 0 && dispatches == 0 && !local.fpu_owner);
    local.current_process = &target;
    CHECK(a9n::kernel::configure_floating_context(target, true));
    CHECK(local.fpu_owner == &target && hardware_bank[0] == 17);
    hardware_bank[0] = 99;
    CHECK(a9n::kernel::configure_floating_context(target, false));
    CHECK(!access[0] && local.fpu_owner == &target && target.floating_registers[0] == 17);
    const auto saved = switches, restored = restores, sent = dispatches;
    CHECK(a9n::kernel::configure_floating_context(target, false));
    CHECK(dispatches == sent);
    CHECK(a9n::kernel::configure_floating_context(target, true));
    CHECK(hardware_bank[0] == 99 && switches == saved && restores == restored);
    auto busy = release_floating_context(target);
    CHECK(!busy && busy.unwrap_error() == a9n::hal::hal_error::TRY_AGAIN);
    CHECK(local.fpu_owner == &target && access[0]);

    CHECK(a9n::kernel::configure_floating_context(target, false));
    switch_to(target, idle);
    CHECK(a9n::kernel::configure_floating_context(target, true));
    CHECK(!access[0] && local.fpu_owner == &target);
    switch_to(idle, target);
    CHECK(hardware_bank[0] == 99 && switches == saved && restores == restored);
    switch_to(target, idle);
    CHECK(release_floating_context(target));
    CHECK(!local.fpu_owner && target.floating_registers[0] == 99);
    // The same PCB address may now be reinitialized without a cached owner alias.
    target.floating_registers[0] = 123;
    switch_to(idle, target);
    CHECK(hardware_bank[0] == 123 && restores == restored + 1);
    switch_to(target, idle);
    CHECK(release_floating_context(target));
}

static void permission_replaces_cached_owner()
{
    reset_model();
    process a {}, b {}, idle {};
    a.use_fpu = true;
    a.floating_registers[0] = 11;
    b.floating_registers[0] = 22;
    switch_to(idle, a);
    hardware_bank[0] = 99;
    switch_to(a, b);
    CHECK(a9n::kernel::configure_floating_context(b, true));
    CHECK(a.floating_registers[0] == 99 && hardware_bank[0] == 22);
    CHECK(cpu_local_variables[0].fpu_owner == &b && b.use_fpu);
    hardware_bank[0] = 77;
    CHECK(a9n::kernel::configure_floating_context(b, false));
    CHECK(b.floating_registers[0] == 22);
    switch_to(b, a);
    CHECK(b.floating_registers[0] == 77 && hardware_bank[0] == 99);
    switch_to(a, idle);
    CHECK(release_floating_context(a));
    CHECK(release_floating_context(b));
}

static void remote_release_and_migration()
{
    if constexpr (!SMP_ENABLED)
    {
        return;
    }
    reset_model();
    process target {}, idle0 {}, idle1 {};
    target.core_affinity = idle1.core_affinity = 1;
    target.floating_registers[0] = 41;
    auto &old_cpu = cpu_local_variables[1];
    old_cpu.current_process = &target;
    CHECK(a9n::kernel::configure_floating_context(target, true));
    CHECK(old_cpu.fpu_owner == &target && access[1] && !access[0]);
    hardware_bank[1] = 77;
    switch_to(target, idle1, 1);
    CHECK(old_cpu.fpu_owner == &target && target.floating_registers[0] == 41);
    fail_dispatch = true;
    CHECK(!release_floating_context(target));
    CHECK(old_cpu.fpu_owner == &target && hardware_bank[1] == 77);
    fail_dispatch = false;
    CHECK(release_floating_context(target));
    CHECK(!old_cpu.fpu_owner && !access[1] && target.floating_registers[0] == 77);
    target.core_affinity = 0;
    switch_to(idle0, target);
    CHECK(cpu_local_variables[0].fpu_owner == &target && hardware_bank[0] == 77);
    CHECK(!old_cpu.fpu_owner);
    switch_to(target, idle0);
    CHECK(release_floating_context(target));
}

static void failed_transfers()
{
    reset_model();
    process idle {}, a {}, b {};
    a.use_fpu = b.use_fpu = true;
    a.floating_registers[0] = 10;
    b.floating_registers[0] = 20;
    auto &local = cpu_local_variables[0];
    fail_restore = true;
    CHECK(!a9n::kernel::switch_floating_context(idle, a, local));
    CHECK(!local.fpu_owner && !access[0]);
    fail_restore = false;
    switch_to(idle, a);
    hardware_bank[0] = 88;
    switch_to(a, idle);
    fail_switch = true;
    CHECK(!a9n::kernel::switch_floating_context(idle, b, local));
    CHECK(local.fpu_owner == &a && !access[0] && hardware_bank[0] == 88);
    CHECK(a.floating_registers[0] == 10 && b.floating_registers[0] == 20);
    CHECK(!release_floating_context(a));
    CHECK(local.fpu_owner == &a && !access[0] && hardware_bank[0] == 88);
    fail_switch = false;
    switch_to(idle, a);
    CHECK(hardware_bank[0] == 88);
    switch_to(a, idle);
    CHECK(release_floating_context(a));
    CHECK(a.floating_registers[0] == 88 && !local.fpu_owner);
    a.core_affinity = CPU_COUNT_MAX;
    CHECK(!release_floating_context(a));
}

static void repeated_switching()
{
    reset_model();
    process tasks[6] {}, idle {};
    a9n::word expected[6] {};
    for (unsigned i = 0; i < 6; ++i)
    {
        tasks[i].use_fpu = (i % 3) == 0;
        tasks[i].floating_registers[0] = expected[i] = i + 1;
    }
    auto &local = cpu_local_variables[0];
    unsigned current = 0;
    switch_to(idle, tasks[current]);
    for (unsigned iteration = 0; iteration < 5000; ++iteration)
    {
        if (tasks[current].use_fpu)
        {
            hardware_bank[0] = expected[current] = 100 + iteration;
        }
        const auto next = (iteration * 7 + iteration / 5) % 6;
        switch_to(tasks[current], tasks[next]);
        current = next;
        CHECK(access[0] == tasks[current].use_fpu);
        if (tasks[current].use_fpu)
        {
            CHECK(local.fpu_owner == &tasks[current] && hardware_bank[0] == expected[current]);
        }
        for (unsigned i = 0; i < 6; ++i)
        {
            if (local.fpu_owner != &tasks[i])
            {
                CHECK(tasks[i].floating_registers[0] == expected[i]);
            }
        }
    }
    switch_to(tasks[current], idle);
    if (local.fpu_owner)
    {
        CHECK(release_floating_context(*local.fpu_owner));
    }
    for (unsigned i = 0; i < 6; ++i)
    {
        CHECK(tasks[i].floating_registers[0] == expected[i]);
    }
    CHECK(a9n::kernel::detail::disabled_floating_context[0] == 0);
}

static void reset_model()
{
    CHECK((reinterpret_cast<a9n::word>(&a9n::kernel::detail::disabled_floating_context)
           % a9n::WORD_BITS) == 0);
    active_cpu = 0;
    dispatches = updates = switches = restores = 0;
    fail_dispatch = fail_restore = fail_switch = false;
    for (unsigned i = 0; i < CPU_COUNT_MAX; ++i)
    {
        cpu_local_variables[i].core_number = i;
        cpu_local_variables[i].current_process = nullptr;
        cpu_local_variables[i].is_idle = false;
        cpu_local_variables[i].fpu_owner = nullptr;
        hardware_bank[i] = 0;
        access[i] = false;
    }
}

static void switch_to(process &previous, process &next, a9n::word cpu)
{
    const auto previous_cpu = active_cpu;
    active_cpu = cpu;
    auto &local = cpu_local_variables[cpu];
    CHECK(a9n::kernel::switch_floating_context(previous, next, local));
    local.current_process = &next;
    active_cpu = previous_cpu;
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
        CHECK(cpu_local_variables[active_cpu].fpu_owner);
        CHECK(&previous == &cpu_local_variables[active_cpu].fpu_owner->floating_registers);
        CHECK(&previous != &a9n::kernel::detail::disabled_floating_context);
        ++switches;
        if (fail_switch)
        {
            return hal_error::TRY_AGAIN;
        }
        previous[0] = hardware_bank[active_cpu];
        hardware_bank[active_cpu] = next[0];
        return {};
    }

    hal_result restore_floating_context(floating_context &context)
    {
        CHECK(access[active_cpu]);
        CHECK(!cpu_local_variables[active_cpu].fpu_owner);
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
