#include <kernel/process/floating_context.hpp>

extern "C" void floating_disabled_switch(a9n::kernel::process &__restrict previous, a9n::kernel::process &__restrict next)
{
    previous.use_fpu = false;
    next.use_fpu = false;
    a9n::kernel::switch_floating_context(previous, next);
}

extern "C" void floating_enabled_switch(a9n::kernel::process &__restrict previous, a9n::kernel::process &__restrict next)
{
    previous.use_fpu = true;
    next.use_fpu = true;
    a9n::kernel::switch_floating_context(previous, next);
}

extern "C" void floating_leave_enabled(a9n::kernel::process &__restrict previous, a9n::kernel::process &__restrict next)
{
    previous.use_fpu = true;
    next.use_fpu = false;
    a9n::kernel::switch_floating_context(previous, next);
}

extern "C" void floating_enter_enabled(a9n::kernel::process &__restrict previous, a9n::kernel::process &__restrict next)
{
    previous.use_fpu = false;
    next.use_fpu = true;
    a9n::kernel::switch_floating_context(previous, next);
}
