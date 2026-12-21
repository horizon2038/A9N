#include <hal/interface/tls.hpp>

#include <hal/x86_64/arch/arch_context.hpp>
#include <hal/x86_64/arch/fsgsbase.hpp>

namespace a9n::hal
{
    static_assert(FIRST_LIVE_TLS_REGISTER == x86_64::register_index::GS_BASE);
    static_assert(FIRST_LIVE_TLS_REGISTER < x86_64::register_index::FS_BASE);

    bool is_tls_address_register(a9n::word index)
    {
        using namespace x86_64::register_index;
        return index == GS_BASE || index == FS_BASE;
    }

    void save_live_tls(kernel::hardware_context &context)
    {
        context[x86_64::register_index::FS_BASE] = x86_64::read_fs_base();
        context[x86_64::register_index::GS_BASE] = x86_64::read_user_gs_base();
    }

    void restore_live_tls(const kernel::hardware_context &context)
    {
        x86_64::write_fs_base(context[x86_64::register_index::FS_BASE]);
        x86_64::write_user_gs_base(context[x86_64::register_index::GS_BASE]);
    }
}
