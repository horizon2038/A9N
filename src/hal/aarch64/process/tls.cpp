#include <hal/interface/tls.hpp>

namespace a9n::hal
{
    // Exception entry/exit already transfers TPIDR_EL0, which can contain any word.
    bool is_tls_address_register(a9n::word) { return false; }

    void save_live_tls(kernel::hardware_context &) { }
    void restore_live_tls(const kernel::hardware_context &) { }
}
