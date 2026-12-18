#include <hal/interface/memory_manager.hpp>

#include <kernel/memory/memory.hpp>
#include <kernel/memory/memory_type.hpp>
#include <kernel/types.hpp>
#include <kernel/utility/logger.hpp>

#include <hal/x86_64/arch/arch_types.hpp>
#include <hal/x86_64/arch/control_register.hpp>
#include <hal/x86_64/memory/paging.hpp>
#include <hal/x86_64/memory/memory_types.hpp>

#include <liba9n/libc/string.hpp>

namespace a9n::hal
{
    // helper
    namespace
    {
        template<bool FLUSH_ADDRESS_SPACE>
        void invalidate_local_tlb(
            const a9n::kernel::page_table &target_address_space,
            a9n::virtual_address           target_address
        )
        {
            if (x86_64::_read_cr3() != target_address_space.address)
            {
                return;
            }

            if constexpr (FLUSH_ADDRESS_SPACE)
            {
                x86_64::_flush_tlb();
            }
            else
            {
                x86_64::_invalidate_page(target_address);
            }
        }
    }

    static kernel::memory_map_result<hal::x86_64::page *> traverse_page_table_entry(
        const a9n::kernel::page_table &target_root,
        a9n::virtual_address           target_address,
        const a9n::word                depth
    );

    liba9n::result<a9n::kernel::page_table, hal_error>
        make_address_space(a9n::physical_address root_address)
    {
        // copy kernel_page_table.
        // no meltdown vulnerability countermeasures are taken because the page
        // table is not split.
        // => TODO: support PCID
        if (!root_address)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }

        a9n::virtual_address virtual_root = x86_64::convert_physical_to_virtual_address(root_address);
        a9n::virtual_address virtual_kernel_root = x86_64::convert_physical_to_virtual_address(
            reinterpret_cast<a9n::physical_address>(&x86_64::__kernel_pml4)
        );

        if (!virtual_root || !virtual_kernel_root)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }

        liba9n::std::memcpy(
            reinterpret_cast<void *>(virtual_root),
            reinterpret_cast<void *>(virtual_kernel_root),
            a9n::PAGE_SIZE
        );

        x86_64::write_address_space_owners(root_address, 0);

        return a9n::kernel::page_table { root_address, x86_64::PAGE_DEPTH::PML4 };
    }

    a9n::word read_address_space_owners(const a9n::kernel::page_table &page_table)
    {
        return x86_64::read_address_space_owners(page_table.address);
    }

    void write_address_space_owners(const a9n::kernel::page_table &page_table, a9n::word owners)
    {
        x86_64::write_address_space_owners(page_table.address, owners);
    }

    kernel::memory_map_result<> map_page_table(
        const a9n::kernel::page_table &target_root,
        const a9n::kernel::page_table &target_table,
        const a9n::virtual_address     target_address,
        const a9n::word                rights,
        tlb_invalidation              invalidation
    )
    {
        return validate_root_address_space(target_root)
            .and_then(
                [=](void) -> kernel::memory_map_result<>
                {
                    if (!target_table.address)
                    {
                        return kernel::memory_map_error::INVALID_PAGE_TABLE;
                    }

                    if (target_table.get_depth() <= x86_64::PAGE_DEPTH::OFFSET)
                    {
                        return kernel::memory_map_error::ILLEGAL_DEPTH;
                    }

                    if (target_table.get_depth() >= target_root.get_depth() + 1)
                    {
                        return kernel::memory_map_error::ILLEGAL_DEPTH;
                    }

                    // child table depth -> parent entry depth
                    // PT(1)   -> PD(2)
                    // PD(2)   -> PDPT(3)
                    // PDPT(3) -> PML4(4)
                    const auto parent_depth = static_cast<uint16_t>(target_table.get_depth() + 1);

                    return traverse_page_table_entry(target_root, target_address, parent_depth)
                        .and_then(
                            [=](x86_64::page *entry) -> kernel::memory_map_result<>
                            {
                                if (entry->present)
                                {
                                    return kernel::memory_map_error::ALREADY_MAPPED;
                                }

                                bool is_writable
                                    = (rights & static_cast<a9n::word>(a9n::kernel::rights::WRITE))
                                   != 0;
                                bool is_executable
                                    = (rights & static_cast<a9n::word>(a9n::kernel::rights::EXECUTE))
                                   != 0;

                                entry->init();
                                entry->configure_physical_address(target_table.address);
                                entry->present         = true;
                                entry->rw              = is_writable;
                                entry->user_supervisor = true;
                                entry->page_size       = false;
                                entry->execute_disable = !is_executable;

                                if (invalidation == tlb_invalidation::IMMEDIATE)
                                {
                                    invalidate_local_tlb<true>(target_root, target_address);
                                }
                                return {};
                            }
                        );
                }
            );
    }

    kernel::memory_map_result<> unmap_page_table(
        const a9n::kernel::page_table &target_root,
        const a9n::kernel::page_table &target_table,
        const a9n::virtual_address     target_address,
        tlb_invalidation              invalidation
    )
    {
        if (!target_table.address)
        {
            return kernel::memory_map_error::INVALID_PAGE_TABLE;
        }

        return traverse_page_table_entry(target_root, target_address, target_table.get_depth() + 1)
            .and_then(
                [=](x86_64::page *entry) -> kernel::memory_map_result<>
                {
                    if (!entry->present)
                    {
                        // already unmapped
                        return {};
                    }

                    entry->init();

                    if (invalidation == tlb_invalidation::IMMEDIATE)
                    {
                        invalidate_local_tlb<true>(target_root, target_address);
                    }
                    return {};
                }
            );
    }

    kernel::memory_map_result<> map_frame(
        const a9n::kernel::page_table &target_root,
        const a9n::kernel::frame      &target_frame,
        const a9n::virtual_address     target_address,
        const a9n::word                rights,
        tlb_invalidation              invalidation
    )
    {
        DEBUG_LOG("map_frame");
        auto target_leaf_depth_result
            = x86_64::convert_leaf_size_bits_to_internal_depth(target_frame.size_bits)
                  .transform_error(
                      [&](hal::hal_error e) -> kernel::memory_map_error
                      {
                          return kernel::memory_map_error::ILLEGAL_DEPTH;
                      }
                  );
        if (!target_leaf_depth_result)
        {
            DEBUG_LOG("invalid frame size bits");
            return target_leaf_depth_result.unwrap_error();
        }
        a9n::word target_leaf_depth = target_leaf_depth_result.unwrap();

        if (!kernel::is_valid_mapping_attribute(rights))
        {
            return kernel::memory_map_error::INVALID_FRAME;
        }

        return traverse_page_table_entry(target_root, target_address, target_leaf_depth)
            .and_then(
                [=](x86_64::page *entry) -> kernel::memory_map_result<>
                {
                    DEBUG_LOG("entry : 0x%016llx", reinterpret_cast<uint64_t>(entry));
                    if (entry->present)
                    {
                        DEBUG_LOG("already mapped!\n");
                        return kernel::memory_map_error::ALREADY_MAPPED;
                    }

                    DEBUG_LOG("target_frame : 0x%016llx", target_frame.address);

                    const a9n::word frame_size = static_cast<a9n::word>(1) << target_frame.size_bits;
                    const a9n::word frame_mask = frame_size - 1;
                    if ((target_frame.address & frame_mask) != 0 || (target_address & frame_mask) != 0)
                    {
                        DEBUG_LOG("frame or target address is not aligned to the frame size");
                        return kernel::memory_map_error::ILLEGAL_DEPTH;
                    }

                    bool is_writable
                        = (rights & static_cast<a9n::word>(a9n::kernel::rights::WRITE)) != 0;
                    bool is_executable
                        = (rights & static_cast<a9n::word>(a9n::kernel::rights::EXECUTE)) != 0;

                    // Publish the address, rights and cache type together: no
                    // page walker may first observe a present WB Device leaf.
                    x86_64::page mapping {};
                    mapping.configure_physical_address(target_frame.address);
                    mapping.present         = true;
                    mapping.rw              = is_writable;
                    mapping.user_supervisor = true;
                    mapping.page_size       = (target_leaf_depth != x86_64::PAGE_DEPTH::PT);
                    mapping.execute_disable = !is_executable;
                    mapping.all |= x86_64::mapping_cache_flags(rights);
                    entry->all = mapping.all;

                    DEBUG_LOG("entry addr : 0x%016llx", reinterpret_cast<uint64_t>(entry));
                    DEBUG_LOG("entry.all : 0x%016llx", entry->all);
                    DEBUG_LOG("entry.page_size (is huge-page): %s", entry->page_size ? "true" : "false");

                    if (invalidation == tlb_invalidation::IMMEDIATE)
                    {
                        invalidate_local_tlb<false>(target_root, target_address);
                    }
                    return {};
                }
            );
    }

    void flush_address_space(const a9n::kernel::page_table &target_root)
    {
        invalidate_local_tlb<true>(target_root, 0);
    }

    kernel::memory_map_result<> unmap_frame(
        const a9n::kernel::page_table &target_root,
        const a9n::kernel::frame      &target_frame,
        const a9n::virtual_address     target_address,
        tlb_invalidation              invalidation
    )
    {
        auto target_leaf_depth_result
            = x86_64::convert_leaf_size_bits_to_internal_depth(target_frame.size_bits)
                  .transform_error(
                      [&](hal::hal_error e) -> kernel::memory_map_error
                      {
                          return kernel::memory_map_error::ILLEGAL_DEPTH;
                      }
                  );
        if (!target_leaf_depth_result)
        {
            return target_leaf_depth_result.unwrap_error();
        }
        const a9n::word target_leaf_depth = target_leaf_depth_result.unwrap();

        return traverse_page_table_entry(target_root, target_address, target_leaf_depth)
            .and_then(
                [=](x86_64::page *entry) -> kernel::memory_map_result<>
                {
                    if (!entry->present)
                    {
                        return {};
                    }

                    entry->init();

                    if (invalidation == tlb_invalidation::IMMEDIATE)
                    {
                        invalidate_local_tlb<false>(target_root, target_address);
                    }
                    return {};
                }
            );
    }

    kernel::memory_map_result<a9n::word> search_unset_page_table_depth(
        const a9n::kernel::page_table &target_root,
        const a9n::virtual_address     target_address,
        a9n::word                      leaf_size_bits
    )
    {
        return validate_root_address_space(target_root)
            .and_then(
                [=](void) -> kernel::memory_map_result<a9n::word>
                {
                    auto target_leaf_page_result
                        = x86_64::convert_leaf_size_bits_to_internal_depth(leaf_size_bits)
                              .transform_error(
                                  [&](hal::hal_error e) -> kernel::memory_map_error
                                  {
                                      return kernel::memory_map_error::ILLEGAL_DEPTH;
                                  }
                              );
                    if (!target_leaf_page_result)
                    {
                        return target_leaf_page_result.unwrap_error();
                    }

                    const a9n::word target_leaf_depth = target_leaf_page_result.unwrap();

                    x86_64::page *current_table
                        = a9n::kernel::physical_to_virtual_pointer<x86_64::page>(target_root.address);

                    for (a9n::word current_depth = x86_64::PAGE_DEPTH::PML4;
                         current_depth > target_leaf_depth;
                         current_depth--)
                    {
                        auto current_table_index
                            = x86_64::calculate_page_table_index(target_address, current_depth);
                        x86_64::page *current_entry = &current_table[current_table_index];

                        if (!current_entry->present)
                        {
                            return current_depth - 1;
                        }

                        if (current_entry->page_size)
                        {
                            return kernel::memory_map_error::ALREADY_MAPPED;
                        }

                        auto next_physical_address = current_entry->get_physical_address();
                        if (!next_physical_address)
                        {
                            return kernel::memory_map_error::NO_SUCH_PAGE_TABLE;
                        }

                        current_table = a9n::kernel::physical_to_virtual_pointer<x86_64::page>(
                            next_physical_address
                        );
                    }

                    return static_cast<a9n::word>(0);
                }
            );
    }

    static kernel::memory_map_result<hal::x86_64::page *> traverse_page_table_entry(
        const a9n::kernel::page_table &target_root,
        a9n::virtual_address           target_address,
        const a9n::word                depth
    )
    {
        return validate_root_address_space(target_root)
            .and_then(
                [=](void) -> kernel::memory_map_result<x86_64::page *>
                {
                    DEBUG_LOG(
                        "depth : %llu, from : 0x%016llx, to : 0x%016llx",
                        depth,
                        target_root.address,
                        target_address
                    );

                    if (depth > x86_64::PAGE_DEPTH::PML4 || depth < x86_64::PAGE_DEPTH::PT)
                        [[unlikely]]
                    {
                        a9n::kernel::utility::logger::printh("illegal target depth!\n");
                        return kernel::memory_map_error::ILLEGAL_DEPTH;
                    }

                    if (!target_root.address) [[unlikely]]
                    {
                        return kernel::memory_map_error::INVALID_PAGE_TABLE;
                    }

                    x86_64::page *current_table
                        = a9n::kernel::physical_to_virtual_pointer<x86_64::page>(target_root.address);

                    x86_64::page *current_entry {};

                    for (auto i = x86_64::PAGE_DEPTH::PML4; i > depth; i--)
                    {
                        DEBUG_LOG("current depth : %llu", i);
                        auto current_table_index
                            = x86_64::calculate_page_table_index(target_address, i);
                        DEBUG_LOG("current index : 0x%16llx", current_table_index);
                        current_entry = &current_table[current_table_index];

                        if (!current_entry->present)
                        {
                            a9n::kernel::utility::logger::printh(
                                "no such next page table, no "
                                "present!\n"
                            );
                            a9n::kernel::utility::logger::printh(
                                "current entry : 0x%016llx\n",
                                current_entry->all
                            );
                            return kernel::memory_map_error::NO_SUCH_PAGE_TABLE;
                        }

                        auto next_physical_address = current_entry->get_physical_address();
                        if (!next_physical_address)
                        {
                            a9n::kernel::utility::logger::printh("no such next page table!\n");
                            return kernel::memory_map_error::NO_SUCH_PAGE_TABLE;
                        }

                        current_table = a9n::kernel::physical_to_virtual_pointer<x86_64::page>(
                            next_physical_address
                        );
                    }

                    auto current_table_index
                        = x86_64::calculate_page_table_index(target_address, depth);
                    current_entry = &current_table[current_table_index];

                    // log
                    DEBUG_LOG("index : 0x%16llx", current_table_index);
                    DEBUG_LOG(
                        "entry : 0x%16llx",
                        reinterpret_cast<uint64_t>(&current_table[current_table_index])
                    );

                    return current_entry;
                }
            );
    }

    kernel::memory_map_result<> validate_root_address_space(const a9n::kernel::page_table &target_root)
    {
        if (target_root.get_depth() != x86_64::PAGE_DEPTH::PML4) [[unlikely]]
        {
            a9n::kernel::utility::logger::printh("illegal root depth!\n");
            return kernel::memory_map_error::ILLEGAL_DEPTH;
        }

        if (!target_root.address) [[unlikely]]
        {
            a9n::kernel::utility::logger::printh("invalid page table!\n");
            return kernel::memory_map_error::INVALID_PAGE_TABLE;
        }

        return {};
    }

    kernel::memory_map_result<a9n::word>
        search_page_table_cover_size_by_depth(const a9n::kernel::page_table &target_root, a9n::word depth)
    {
        if (depth > x86_64::PAGE_DEPTH::PML4 || depth < x86_64::PAGE_DEPTH::PT) [[unlikely]]
        {
            DEBUG_LOG("illegal target depth!\n");
            return kernel::memory_map_error::ILLEGAL_DEPTH;
        }

        switch (depth)
        {
            case x86_64::PAGE_DEPTH::PML4 :
                return 512ULL * 512ULL * 512ULL * a9n::PAGE_SIZE;

            case x86_64::PAGE_DEPTH::PDPT :
                return 512ULL * 512ULL * a9n::PAGE_SIZE;

            case x86_64::PAGE_DEPTH::PD :
                return 512ULL * a9n::PAGE_SIZE;

            case x86_64::PAGE_DEPTH::PT :
                return static_cast<a9n::word>(a9n::PAGE_SIZE);

            default :
                __builtin_unreachable();
        }
    }

    kernel::memory_map_result<> validate_frame_size_bits(a9n::word size_bits)
    {
        switch (size_bits)
        {
            case 12 : // 4KiB
                return {};
            case 21 : // 2MiB
                // basically, 2MiB page is supported on all x86_64 CPUs, but we check it just in
                // case.
                if (!x86_64::SUPPORT_2MiB_PAGE) [[unlikely]]
                {
                    return kernel::memory_map_error::ILLEGAL_DEPTH;
                }
                return {};
            case 30 : // 1GiB
                // basically, 1GiB page is supported on all x86_64 CPU (since 2010), but we check it
                // just in case.
                if (!x86_64::SUPPORT_1GiB_PAGE)
                {
                    return kernel::memory_map_error::ILLEGAL_DEPTH;
                }
                return {};

            default :
                return kernel::memory_map_error::ILLEGAL_DEPTH;
        }
    }
}
