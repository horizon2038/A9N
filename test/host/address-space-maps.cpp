#include <hal/interface/interrupt.hpp>
#include <kernel/capability/address_space.hpp>
#include <kernel/capability/capability_node.hpp>
#include <kernel/capability/frame_capability.hpp>
#include <kernel/config.hpp>
#include <test_machine.hpp>
#include <stdio.h>
#include <stdlib.h>

#ifdef TEST_AARCH64
#include <hal/aarch64/memory/paging.hpp>
#else
#include <hal/x86_64/memory/paging.hpp>
#endif

using namespace a9n::kernel;

#define CHECK(expression)                                                        \
    do                                                                          \
    {                                                                           \
        if (!(expression))                                                      \
        {                                                                       \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression);       \
            abort();                                                            \
        }                                                                       \
    } while (0)

namespace
{
    constexpr a9n::word base_address = 1ULL << 30;
    constexpr a9n::word remote_owners = (1ULL << 3) | (1ULL << 5);
    a9n::word ipi_targets = 0;
    unsigned ipi_count = 0;
    unsigned expected_local_flushes = 0;
    bool fail_ipi = false;

    struct fixture
    {
        alignas(4096) a9n::word tables[8][512] {};
        page_table root { reinterpret_cast<a9n::physical_address>(tables[0]), 4 };
        a9n::word next_table = 1;
        capability_slot root_slots[16] {}, frames[1024] {}, self {};
        capability_node root_node { 0, 4, root_slots };
        capability_node frame_node { 0, 10, frames };
        process owner {};
        ipc_buffer buffer {};

        fixture()
        {
            owner.buffer = &buffer;
            owner.core_affinity = 1;
            CHECK(try_configure_capability_node_slot(owner.root_slot, root_node));
            CHECK(try_configure_capability_node_slot(root_slots[0], frame_node));
            CHECK(try_configure_address_space_slot(self, root));
            a9n::hal::write_address_space_owners(root, remote_owners | (1ULL << 1));
            test_machine::active_root = root.address;
        }

        void prepare_frame(a9n::word slot, a9n::word address, a9n::word size_bits = 12)
        {
            CHECK(try_configure_frame_slot(frames[slot], frame { 0, size_bits, 0 }));
            for (;;)
            {
                auto missing = a9n::hal::search_unset_page_table_depth(root, address, size_bits);
                CHECK(missing);
                if (missing.unwrap() == 0)
                {
                    return;
                }
                CHECK(next_table < 8);
                page_table child {
                    reinterpret_cast<a9n::physical_address>(tables[next_table++]), missing.unwrap()
                };
                CHECK(a9n::hal::map_page_table(root, child, address));
            }
        }

        void prepare_frames(a9n::word count)
        {
            for (a9n::word index = 0; index < count; ++index)
            {
                prepare_frame(index, base_address + index * a9n::PAGE_SIZE);
            }
        }

        void prepare_page_tables(a9n::word count, a9n::word depth, a9n::word address)
        {
            for (a9n::word parent_depth = 3; parent_depth > depth; --parent_depth)
            {
                CHECK(next_table < 8);
                page_table parent {
                    reinterpret_cast<a9n::physical_address>(tables[next_table++]), parent_depth
                };
                CHECK(a9n::hal::map_page_table(root, parent, address));
            }
            for (a9n::word index = 0; index < count; ++index)
            {
                CHECK(next_table < 8);
                CHECK(try_configure_page_table_slot(frames[index], page_table {
                    reinterpret_cast<a9n::physical_address>(tables[next_table++]), depth
                }));
            }
        }

        a9n::word &leaf(a9n::word address, a9n::word size_bits = 12)
        {
            auto *table = tables[0];
            const auto leaf_depth = (size_bits - 12) / 9 + 1;
            for (a9n::word depth = 4; depth > leaf_depth; --depth)
            {
                auto entry = table[(address >> (12 + 9 * (depth - 1))) & 511];
                CHECK(entry & 1);
#ifdef TEST_AARCH64
                constexpr auto mask = a9n::hal::aarch64::descriptor_address_mask;
#else
                constexpr a9n::word mask = 0x000ffffffffff000ULL;
#endif
                table = reinterpret_cast<a9n::word *>(entry & mask);
            }
            return table[(address >> size_bits) & 511];
        }

        void reset_effects(bool active = true)
        {
            test_machine::active_root = 0;
            if (active)
            {
                test_machine::active_root = root.address;
            }
            test_machine::tlb_invalidations = 0;
            test_machine::mapping_barriers = 0;
            ipi_targets = 0;
            ipi_count = 0;
            fail_ipi = false;
            expected_local_flushes = 0;
        }

        capability_result map_range(a9n::word count, a9n::word offset = 0,
                               a9n::word address = base_address)
        {
            buffer.messages[2] = address;
            buffer.messages[3] = static_cast<a9n::word>(rights::ALL);
            buffer.messages[4] = a9n::word { 4 } << 56; // root_slots[0]: Frame Node.
            buffer.messages[5] = offset;
            buffer.messages[6] = count;
            return address_space_core.operation_map_range(owner, self);
        }

        capability_result unmap_range(a9n::word count, a9n::word offset = 0,
                                 a9n::word address = base_address)
        {
            buffer.messages[2] = address;
            buffer.messages[3] = a9n::word { 4 } << 56;
            buffer.messages[4] = offset;
            buffer.messages[5] = count;
            return address_space_core.operation_unmap_range(owner, self);
        }

        void check_completion(a9n::word count, bool active = true)
        {
            CHECK(buffer.messages[2] == count);
            unsigned flushes = 0;
            if (count != 0 && active)
            {
                flushes = 1;
            }
            CHECK(test_machine::tlb_invalidations == flushes);
            if (SMP_ENABLED && count != 0)
            {
                CHECK(ipi_targets == remote_owners);
                CHECK(ipi_count == 2);
            }
            else
            {
                CHECK(ipi_targets == 0 && ipi_count == 0);
            }
#ifdef TEST_AARCH64
            unsigned barriers = 0;
            if (count != 0 && !active)
            {
                barriers = 1;
            }
            CHECK(test_machine::mapping_barriers == barriers);
#endif
        }
    };

    void successful_batches()
    {
        const a9n::word counts[] { 0, 1, 512 };
        const bool active_states[] { false, true };
        for (auto active : active_states)
        {
            for (auto count : counts)
            {
                fixture test;
                test.prepare_frames(count);
                test.reset_effects(active);
                if (active && count != 0)
                {
                    expected_local_flushes = 1;
                }
                CHECK(test.map_range(count));
                test.check_completion(count, active);
                for (a9n::word index = 0; index < count; ++index)
                {
                    CHECK(test.leaf(base_address + index * a9n::PAGE_SIZE) & 1);
                }
                test.reset_effects(active);
                if (active && count != 0)
                {
                    expected_local_flushes = 1;
                }
                CHECK(test.unmap_range(count));
                test.check_completion(count, active);
                for (a9n::word index = 0; index < count; ++index)
                {
                    CHECK(test.leaf(base_address + index * a9n::PAGE_SIZE) == 0);
                }
            }
        }
    }

    void partial_failures()
    {
        const a9n::word failures[] { 0, 1, 7 };
        for (auto failure : failures)
        {
            fixture test;
            test.prepare_frames(8);
            test.frames[failure].init();
            test.reset_effects();
            if (failure != 0)
            {
                expected_local_flushes = 1;
            }
            auto result = test.map_range(8);
            CHECK(!result && result.unwrap_error() == capability_error::INVALID_DESCRIPTOR);
            test.check_completion(failure);
            for (a9n::word index = 0; index < 8; ++index)
            {
                CHECK(bool(test.leaf(base_address + index * a9n::PAGE_SIZE) & 1) == (index < failure));
            }
        }
    }

    void hal_failure()
    {
        fixture test;
        test.prepare_frames(8);
        const auto address = base_address + 3 * a9n::PAGE_SIZE;
        CHECK(a9n::hal::map_frame(test.root, frame { 4096, 12, 0 }, address));
        const auto existing = test.leaf(address);
        test.reset_effects();
        expected_local_flushes = 1;
        auto result = test.map_range(8);
        CHECK(!result && result.unwrap_error() == capability_error::ILLEGAL_OPERATION);
        test.check_completion(3);
        CHECK(test.leaf(address) == existing);
        CHECK(test.leaf(address + a9n::PAGE_SIZE) == 0);
    }

    void unmap_failures()
    {
        const a9n::word failures[] { 0, 1, 7 };
        const bool active_states[] { false, true };
        for (auto active : active_states)
        {
            for (auto failure : failures)
            {
                fixture test;
                test.prepare_frames(8);
                for (a9n::word index = 0; index < 8; ++index)
                {
                    CHECK(a9n::hal::map_frame(test.root, frame { 0, 12, 0 },
                                             base_address + index * a9n::PAGE_SIZE));
                }
                test.frames[failure].init();
                test.reset_effects(active);
                if (active && failure != 0)
                {
                    expected_local_flushes = 1;
                }
                auto result = test.unmap_range(8);
                CHECK(!result && result.unwrap_error() == capability_error::INVALID_DESCRIPTOR);
                test.check_completion(failure, active);
                for (a9n::word index = 0; index < 8; ++index)
                {
                    CHECK(bool(test.leaf(base_address + index * a9n::PAGE_SIZE) & 1) == (index >= failure));
                }
            }
        }

        fixture missing_table;
        const auto address = base_address + (1ULL << 21) - a9n::PAGE_SIZE;
        missing_table.prepare_frame(0, address);
        CHECK(try_configure_frame_slot(missing_table.frames[1], frame { 0, 12, 0 }));
        CHECK(a9n::hal::map_frame(missing_table.root, frame { 0, 12, 0 }, address));
        missing_table.reset_effects();
        expected_local_flushes = 1;
        auto result = missing_table.unmap_range(2, 0, address);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_DESCRIPTOR);
        missing_table.check_completion(1);
        CHECK(missing_table.leaf(address) == 0);
    }

    void node_validation_and_bounds()
    {
        fixture wrong_type;
        CHECK(try_configure_frame_slot(wrong_type.root_slots[0], frame { 0, 12, 0 }));
        wrong_type.reset_effects();
        auto result = wrong_type.map_range(1);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_DESCRIPTOR);
        wrong_type.check_completion(0);
        result = wrong_type.unmap_range(1);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_DESCRIPTOR);
        wrong_type.check_completion(0);

        fixture bounds;
        bounds.prepare_frame(1023, base_address);
        bounds.reset_effects();
        expected_local_flushes = 1;
        result = bounds.map_range(2, 1023);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_DESCRIPTOR);
        bounds.check_completion(1);
        bounds.reset_effects();
        expected_local_flushes = 1;
        result = bounds.unmap_range(2, 1023);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_DESCRIPTOR);
        bounds.check_completion(1);
        CHECK(bounds.leaf(base_address) == 0);
    }

    void mixed_frame_sizes()
    {
        fixture test;
        const auto second = base_address + (1ULL << 30);
        const auto third = second + (1ULL << 21);
        test.prepare_frame(0, base_address, 30);
        test.prepare_frame(1, second, 21);
        test.prepare_frame(2, third, 12);
        test.reset_effects();
        expected_local_flushes = 1;
        CHECK(test.map_range(3));
        test.check_completion(3);
        CHECK(test.leaf(base_address, 30) & 1);
        CHECK(test.leaf(second, 21) & 1);
        CHECK(test.leaf(third, 12) & 1);
        test.reset_effects();
        expected_local_flushes = 1;
        CHECK(test.unmap_range(3));
        test.check_completion(3);
        CHECK(test.leaf(base_address, 30) == 0);
        CHECK(test.leaf(second, 21) == 0);
        CHECK(test.leaf(third, 12) == 0);

        fixture unaligned;
        unaligned.prepare_frames(1);
        CHECK(try_configure_frame_slot(unaligned.frames[1], frame { 0, 21, 0 }));
        unaligned.reset_effects();
        expected_local_flushes = 1;
        auto result = unaligned.map_range(2);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_ARGUMENT);
        unaligned.check_completion(1);
        unaligned.reset_effects();
        expected_local_flushes = 1;
        result = unaligned.unmap_range(2);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_ARGUMENT);
        unaligned.check_completion(1);
    }

    void page_table_ranges()
    {
        const a9n::word depths[] { 1, 2, 3 };
        const bool active_states[] { false, true };
        for (auto active : active_states)
        {
            for (auto depth : depths)
            {
                fixture test;
                const auto span_bits = 12 + 9 * depth;
                const auto span = a9n::word { 1 } << span_bits;
                test.prepare_page_tables(2, depth, span);
                test.reset_effects(active);
                if (active)
                {
                    expected_local_flushes = 1;
                }
                CHECK(test.map_range(2, 0, span));
                test.check_completion(2, active);
                CHECK(test.leaf(span, span_bits) & 1);
                CHECK(test.leaf(2 * span, span_bits) & 1);
                test.reset_effects(active);
                if (active)
                {
                    expected_local_flushes = 1;
                }
                CHECK(test.unmap_range(2, 0, span));
                test.check_completion(2, active);
                CHECK(test.leaf(span, span_bits) == 0);
                CHECK(test.leaf(2 * span, span_bits) == 0);
            }
        }
    }

    void page_table_map_failures()
    {
        constexpr auto span = 1ULL << 21;
        fixture conflict;
        conflict.prepare_page_tables(2, 1, base_address);
        CHECK(a9n::hal::map_page_table(
            conflict.root, convert_slot_data_to_page_table(conflict.frames[1].data), base_address + span
        ));
        const auto existing = conflict.leaf(base_address + span, 21);
        conflict.reset_effects();
        expected_local_flushes = 1;
        auto result = conflict.map_range(2);
        CHECK(!result && result.unwrap_error() == capability_error::ILLEGAL_OPERATION);
        conflict.check_completion(1);
        CHECK(conflict.leaf(base_address, 21) & 1);
        CHECK(conflict.leaf(base_address + span, 21) == existing);

        fixture unaligned;
        unaligned.prepare_page_tables(1, 1, base_address);
        unaligned.reset_effects();
        result = unaligned.map_range(1, 0, base_address + a9n::PAGE_SIZE);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_ARGUMENT);
        unaligned.check_completion(0);
        CHECK(unaligned.leaf(base_address, 21) == 0);

        fixture missing_parent;
        CHECK(try_configure_page_table_slot(missing_parent.frames[0], page_table {
            reinterpret_cast<a9n::physical_address>(missing_parent.tables[1]), 1
        }));
        missing_parent.reset_effects();
        result = missing_parent.map_range(1);
        CHECK(!result && result.unwrap_error() == capability_error::INVALID_DESCRIPTOR);
        missing_parent.check_completion(0);
    }

    void mixed_frame_and_page_table_range()
    {
        fixture test;
        constexpr auto span = 1ULL << 21;
        test.prepare_frame(0, base_address, 21);
        CHECK(try_configure_page_table_slot(test.frames[1], page_table {
            reinterpret_cast<a9n::physical_address>(test.tables[test.next_table++]), 1
        }));
        test.prepare_frame(2, base_address + 2 * span);
        test.reset_effects();
        expected_local_flushes = 1;
        CHECK(test.map_range(3));
        test.check_completion(3);
        CHECK(test.leaf(base_address, 21) & 1);
        CHECK(test.leaf(base_address + span, 21) & 1);
        CHECK(test.leaf(base_address + 2 * span) & 1);
        test.reset_effects();
        expected_local_flushes = 1;
        CHECK(test.unmap_range(3));
        test.check_completion(3);
        CHECK(test.leaf(base_address, 21) == 0);
        CHECK(test.leaf(base_address + span, 21) == 0);
        CHECK(test.leaf(base_address + 2 * span) == 0);
    }

    void unmap_page_tables()
    {
        fixture test;
        test.prepare_frame(0, base_address);
        test.prepare_frame(1, base_address + (1ULL << 21));
        for (a9n::word index = 0; index < 2; ++index)
        {
            CHECK(try_configure_page_table_slot(test.frames[index], page_table {
                reinterpret_cast<a9n::physical_address>(test.tables[3 + index]), 1
            }));
        }
        test.reset_effects();
        expected_local_flushes = 1;
        CHECK(test.unmap_range(2));
        test.check_completion(2);
        CHECK(test.tables[2][0] == 0 && test.tables[2][1] == 0);
    }

    void shootdown_failure()
    {
        if constexpr (SMP_ENABLED)
        {
            fixture test;
            test.prepare_frames(8);
            test.reset_effects();
            expected_local_flushes = 1;
            fail_ipi = true;
            auto result = test.map_range(8);
            CHECK(!result && result.unwrap_error() == capability_error::FATAL);
            CHECK(test.buffer.messages[2] == 8);
            CHECK(test_machine::tlb_invalidations == 1);
            CHECK(ipi_count == 1 && ipi_targets == (1ULL << 3));
            test.reset_effects();
            expected_local_flushes = 1;
            fail_ipi = true;
            result = test.unmap_range(8);
            CHECK(!result && result.unwrap_error() == capability_error::FATAL);
            CHECK(test.buffer.messages[2] == 8);
            CHECK(test_machine::tlb_invalidations == 1);
            CHECK(ipi_count == 1 && ipi_targets == (1ULL << 3));
        }
    }
}

namespace a9n::kernel::utility
{
    void logger::error(const char *) { abort(); }
    void logger::printk(const char *, ...) {}
    void logger::printh(const char *, ...) {}
}

namespace a9n::hal
{
    liba9n::result<a9n::word, hal_error> get_message_register(const process &owner, a9n::word index)
    {
        CHECK(owner.buffer && index < 64);
        return owner.buffer->messages[index];
    }

    hal_result configure_message_register(process &owner, a9n::word index, a9n::word value)
    {
        CHECK(owner.buffer && index < 64);
        owner.buffer->messages[index] = value;
        return {};
    }

    bool is_valid_user_address(a9n::virtual_address address)
    {
        return address < (1ULL << 47);
    }

    hal_result send_ipi(ipi_type type, a9n::word core)
    {
        CHECK(type == ipi_type::INVALIDATE_TLB);
        CHECK(test_machine::tlb_invalidations == expected_local_flushes);
#ifdef TEST_AARCH64
        if (test_machine::active_root == 0)
        {
            CHECK(test_machine::mapping_barriers == 1);
        }
#endif
        ipi_targets |= 1ULL << core;
        ++ipi_count;
        if (fail_ipi)
        {
            return hal_error::TRY_AGAIN;
        }
        return {};
    }
}

int main()
{
    successful_batches();
    partial_failures();
    hal_failure();
    unmap_failures();
    node_validation_and_bounds();
    mixed_frame_sizes();
    page_table_ranges();
    page_table_map_failures();
    mixed_frame_and_page_table_range();
    unmap_page_tables();
    shootdown_failure();
    puts("PASS: MAP_RANGE/UNMAP_RANGE batch invalidation, partial completion, mixed sizes and shootdown failures");
}
