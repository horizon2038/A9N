#ifndef A9N_HAL_INTERFACE_TLS_HPP
#define A9N_HAL_INTERFACE_TLS_HPP

#include <kernel/process/process.hpp>
#include <kernel/types.hpp>

namespace a9n::hal
{
    // Register writes to these TLS bases must supply a user address.
    bool is_tls_address_register(a9n::word index);

    // Explicit register access on the running process's CPU, not on every syscall.
    void save_live_tls(kernel::hardware_context &context);
    void restore_live_tls(const kernel::hardware_context &context);
}

#endif
