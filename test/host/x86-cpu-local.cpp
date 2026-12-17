#include <hal/interface/cpu.hpp>
#include <hal/x86_64/arch/fsgsbase.hpp>
#include <kernel/process/cpu.hpp>

#include <asm/hwcap2.h>
#include <cstdio>
#include <sys/auxv.h>

int main()
{
    // Execute the real lookup at CPL 3. Any privileged CR4 read will fault.
    if (!(getauxval(AT_HWCAP2) & HWCAP2_FSGSBASE))
    {
        std::puts("skipped: host kernel does not enable FSGSBASE");
        return 0;
    }

    using namespace a9n::hal;
    const auto saved = x86_64::read_gs_base();
    x86_64::write_gs_base(0);
    const auto early = current_local_variable();
    const auto early_id = current_core_number();
    bool valid = !early && early.unwrap_error() == hal_error::INIT_FIRST
              && !early_id && early_id.unwrap_error() == hal_error::INIT_FIRST;

    for (a9n::word i = 0; i < 2; ++i)
    {
        auto &local = a9n::kernel::cpu_local_variables[i];
        local.core_number = i;
        x86_64::write_gs_base(reinterpret_cast<a9n::virtual_address>(&local));
        const auto pointer = current_local_variable();
        const auto number = current_core_number();
        valid = valid && pointer && pointer.unwrap() == &local && number && number.unwrap() == i;
    }
    x86_64::write_gs_base(saved);
    return valid ? 0 : 1;
}
