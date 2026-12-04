#include <cstdio>
#include <cstdlib>

// Keep the production register definitions, replacing only privileged MSR
// access and CPUID results. Unused VMX instructions are discarded at link time.
#define _read_msr native_read_msr
#define _write_msr native_write_msr
#define try_get_vendor_id native_try_get_vendor_id
#define try_get_processor_info_and_feature native_try_get_processor_info_and_feature
#include <hal/x86_64/arch/msr.hpp>
#include <hal/x86_64/arch/cpuid.hpp>
#undef _read_msr
#undef _write_msr
#undef try_get_vendor_id
#undef try_get_processor_info_and_feature

#define CHECK(expression) \
    do \
    { \
        if (!(expression)) \
        { \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); \
            std::abort(); \
        } \
    } while (0)

namespace
{
    uint64_t feature_control;
    unsigned writes;
    bool intel = true, vmx = true;
}

namespace a9n::hal::x86_64
{
    uint64_t _read_msr(uint32_t number)
    {
        CHECK(number == msr::FEATURE_CONTROL);
        return feature_control;
    }

    void _write_msr(uint32_t number, uint64_t value)
    {
        CHECK(number == msr::FEATURE_CONTROL);
        CHECK((feature_control & liba9n::enum_cast(msr_feature_control::LOCK_BIT)) == 0);
        ++writes;
        feature_control = value;
    }

    liba9n::result<vendor_id, hal_error> try_get_vendor_id()
    {
        vendor_id result {};
        const char *name = intel ? vendor_identifier::INTEL : vendor_identifier::AMD;
        for (size_t i = 0; i < result.size(); ++i)
        {
            result[i] = name[i];
        }
        return result;
    }

    liba9n::result<cpuid_info, hal_error> try_get_processor_info_and_feature()
    {
        cpuid_info result {};
        if (vmx)
        {
            result.rcx = liba9n::enum_cast(cpuid_feature_information::VMX);
        }
        return result;
    }
}

#include "../../src/hal/x86_64/virtualization/vmx/vmx.cpp"

namespace a9n::kernel::utility
{
    void logger::printh(const char *, ...)
    {
    }
}

int main()
{
    using namespace a9n::hal;
    using namespace a9n::hal::x86_64;
    constexpr auto lock = liba9n::enum_cast(msr_feature_control::LOCK_BIT);
    constexpr auto enable = liba9n::enum_cast(msr_feature_control::ENABLE_VMX_OUTSIDE_SMX);
    constexpr auto inside = liba9n::enum_cast(msr_feature_control::ENABLE_VMX_INSIDE_SMX);

    const uint64_t unlocked[] { 0, enable, inside, inside | enable };
    for (uint64_t value : unlocked)
    {
        feature_control = value;
        writes = 0;
        CHECK(check_support_vmx());
        CHECK(writes == 1 && feature_control == (value | lock | enable));
    }

    feature_control = lock | enable;
    writes = 0;
    CHECK(check_support_vmx());
    CHECK(writes == 0);

    const uint64_t disabled[] { lock, lock | inside };
    for (uint64_t value : disabled)
    {
        feature_control = value;
        writes = 0;
        auto result = check_support_vmx();
        CHECK(!result && result.unwrap_error() == hal_error::UNSUPPORTED);
        CHECK(writes == 0 && feature_control == value);
    }

    for (unsigned unsupported = 0; unsupported < 2; ++unsupported)
    {
        intel = unsupported != 0;
        vmx = unsupported == 0;
        writes = 0;
        auto result = check_support_vmx();
        CHECK(!result && result.unwrap_error() == hal_error::UNSUPPORTED);
        CHECK(writes == 0);
    }

    static_assert(sizeof(vmxon_region) == a9n::PAGE_SIZE);
    for (size_t cpu = 0; cpu < a9n::kernel::CPU_COUNT_MAX; ++cpu)
    {
        CHECK(reinterpret_cast<uintptr_t>(&vmxon_regions[cpu]) % a9n::PAGE_SIZE == 0);
        vmxon_regions[cpu].revision_id = cpu + 1;
    }
    for (size_t cpu = 0; cpu < a9n::kernel::CPU_COUNT_MAX; ++cpu)
    {
        CHECK(vmxon_regions[cpu].revision_id == cpu + 1);
    }
    std::puts("PASS VMX firmware lock handling and per-CPU VMXON regions");
}
