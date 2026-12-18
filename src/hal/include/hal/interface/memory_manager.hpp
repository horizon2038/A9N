#ifndef HAL_MEMORY_MANAGER_HPP
#define HAL_MEMORY_MANAGER_HPP

#include <hal/hal_result.hpp>
#include <kernel/memory/memory_type.hpp>
#include <kernel/process/process.hpp>
#include <kernel/types.hpp>
#include <stddef.h>
#include <stdint.h>

namespace a9n::hal
{
    liba9n::result<a9n::kernel::page_table, hal_error>
        make_address_space(a9n::physical_address address);

    // A word-wide bitmap of cores currently using the address space.
    a9n::word read_address_space_owners(const a9n::kernel::page_table &page_table);
    void write_address_space_owners(const a9n::kernel::page_table &page_table, a9n::word owners);

    kernel::memory_map_result<>
        validate_root_address_space(const a9n::kernel::page_table &target_root);

    enum class tlb_invalidation
    {
        IMMEDIATE,
        DEFERRED,
    };

    // DEFERRED callers must flush_address_space after any successful updates,
    // including a partially completed batch, before returning to user mode.
    kernel::memory_map_result<> map_page_table(
        const a9n::kernel::page_table &target_root,
        const a9n::kernel::page_table &target_table,
        const a9n::virtual_address     target_address,
        const a9n::word                rights = static_cast<a9n::word>(a9n::kernel::rights::ALL),
        tlb_invalidation              invalidation = tlb_invalidation::IMMEDIATE
    );
    kernel::memory_map_result<> unmap_page_table(
        const a9n::kernel::page_table &target_root,
        const a9n::kernel::page_table &target_table,
        const a9n::virtual_address     target_address,
        tlb_invalidation              invalidation = tlb_invalidation::IMMEDIATE
    );
    kernel::memory_map_result<> map_frame(
        const a9n::kernel::page_table &target_root,
        const a9n::kernel::frame      &target_frame,
        const a9n::virtual_address     target_address,
        const a9n::word                rights = static_cast<a9n::word>(a9n::kernel::rights::ALL),
        tlb_invalidation              invalidation = tlb_invalidation::IMMEDIATE
    );

    // Publish batched page-table writes and invalidate the local translations
    // if this address space is active. Remote shootdown belongs to the caller.
    void flush_address_space(const a9n::kernel::page_table &target_root);

    kernel::memory_map_result<> unmap_frame(
        const a9n::kernel::page_table &target_root,
        const a9n::kernel::frame      &target_frame,
        const a9n::virtual_address     target_address,
        tlb_invalidation              invalidation = tlb_invalidation::IMMEDIATE
    );

    kernel::memory_map_result<a9n::word> search_unset_page_table_depth(
        const a9n::kernel::page_table &top_page_table_address,
        const a9n::virtual_address     target_address
    );

    kernel::memory_map_result<a9n::word> search_unset_page_table_depth(
        const a9n::kernel::page_table &target_root,
        const a9n::virtual_address     target_address,
        a9n::word                      leaf_size_bits
    );

    kernel::memory_map_result<a9n::word> search_page_table_cover_size_by_depth(
        const a9n::kernel::page_table &target_root,
        a9n::word                      depth
    );

    kernel::memory_map_result<> validate_frame_size_bits(a9n::word size_bits);
}

#endif
