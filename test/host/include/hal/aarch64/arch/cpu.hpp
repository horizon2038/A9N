#pragma once
#define invalidate_tlb_all unused_privileged_invalidate_tlb_all
#define data_synchronization_barrier unused_privileged_data_synchronization_barrier
#include "../../../../../../src/hal/aarch64/include/hal/aarch64/arch/cpu.hpp"
#undef invalidate_tlb_all
#undef data_synchronization_barrier
#include <test_machine.hpp>

namespace a9n::hal::aarch64
{
    inline void invalidate_tlb_all() { ++test_machine::tlb_invalidations; }
    inline void data_synchronization_barrier() { ++test_machine::mapping_barriers; }
}
