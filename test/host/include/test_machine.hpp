#pragma once
#include <kernel/types.hpp>

namespace test_machine
{
    inline a9n::physical_address active_root = 0;
    inline unsigned tlb_invalidations = 0;
    inline unsigned mapping_barriers = 0;
}
