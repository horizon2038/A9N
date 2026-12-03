#ifndef A9N_KERNEL_PROCESS_REMOTE_CALL_HPP
#define A9N_KERNEL_PROCESS_REMOTE_CALL_HPP

#include <hal/interface/cpu.hpp>

namespace a9n::kernel
{
    // The issuer holds giant_lock until completion;
    // the callee must not acquire it, schedule, or wait for the issuer.
    hal::hal_result call_on_cpu(a9n::word cpu, hal::remote_operation operation, void *argument);
    void service_remote_call();
}

#endif
