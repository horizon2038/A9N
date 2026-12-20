#include <kernel/process/floating_context.hpp>

extern "C" void floating_disabled_switch(a9n::kernel::process &__restrict previous, a9n::kernel::process &__restrict next, a9n::kernel::cpu_local_variable &__restrict local)
{
    previous.use_fpu = false;
    next.use_fpu = false;
    a9n::kernel::switch_floating_context(previous, next, local);
}

extern "C" void floating_enabled_switch(a9n::kernel::process &__restrict previous, a9n::kernel::process &__restrict next, a9n::kernel::cpu_local_variable &__restrict local)
{
    previous.use_fpu = true;
    next.use_fpu = true;
    a9n::kernel::switch_floating_context(previous, next, local);
}

extern "C" void floating_leave_enabled(a9n::kernel::process &__restrict previous, a9n::kernel::process &__restrict next, a9n::kernel::cpu_local_variable &__restrict local)
{
    previous.use_fpu = true;
    next.use_fpu = false;
    a9n::kernel::switch_floating_context(previous, next, local);
}

extern "C" void floating_enter_enabled(a9n::kernel::process &__restrict previous, a9n::kernel::process &__restrict next, a9n::kernel::cpu_local_variable &__restrict local)
{
    previous.use_fpu = false;
    next.use_fpu = true;
    a9n::kernel::switch_floating_context(previous, next, local);
}

extern "C" void floating_same_owner_return(
    a9n::kernel::process &__restrict previous,
    a9n::kernel::process &__restrict next,
    a9n::kernel::cpu_local_variable &__restrict local
)
{
    previous.use_fpu = false;
    next.use_fpu = true;
    local.fpu_owner = &next;
    a9n::kernel::switch_floating_context(previous, next, local);
}

extern "C" void floating_same_owner_switch(
    a9n::kernel::process &target, a9n::kernel::cpu_local_variable &__restrict local
)
{
    target.use_fpu = true;
    local.fpu_owner = &target;
    a9n::kernel::switch_floating_context(target, target, local);
}
