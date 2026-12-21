#ifndef A9N_TEST_HOST_FSGSBASE_HPP
#define A9N_TEST_HOST_FSGSBASE_HPP

#include <kernel/types.hpp>

// Link the real x86_64 TLS implementation without touching the host's registers.
namespace a9n::hal::x86_64
{
    a9n::virtual_address read_fs_base();
    a9n::virtual_address read_user_gs_base();
    void write_fs_base(a9n::virtual_address value);
    void write_user_gs_base(a9n::virtual_address value);
}

#endif
