#include <kernel/capability/address_space.hpp>
#include <kernel/capability/capability_invocation.hpp>
#include <kernel/capability/page_table_capability.hpp>

#include <kernel/capability/capability_result.hpp>
#include <kernel/config.hpp>
#include <kernel/types.hpp>
#include <kernel/utility/logger.hpp>

#include <hal/interface/interrupt.hpp>
#include <hal/interface/memory_manager.hpp>

namespace a9n::kernel
{
    // helper
    namespace
    {
        inline capability_error convert_memory_map_to_capability_error(memory_map_error e)
        {
            switch (e)
            {
                case memory_map_error::ILLEGAL_DEPTH :
                case memory_map_error::INVALID_PAGE_TABLE :
                case memory_map_error::INVALID_FRAME :
                case memory_map_error::NO_SUCH_PAGE_TABLE :
                    return capability_error::INVALID_DESCRIPTOR;

                case memory_map_error::ILLEGAL_AUTORITY :
                    return capability_error::PERMISSION_DENIED;

                case memory_map_error::ALREADY_MAPPED :
                    return capability_error::ILLEGAL_OPERATION;

                default :
                    return capability_error::FATAL;
            }
        };

        inline capability_error
            convert_lookup_to_capability_error([[maybe_unused]] capability_lookup_error e)
        {
            return capability_error::INVALID_DESCRIPTOR;
        };

        inline liba9n::result<a9n::word, capability_error>
            get_message_register(process &owner, a9n::word index)
        {
            return a9n::hal::get_message_register(owner, index)
                .transform_error(
                    [](a9n::hal::hal_error e) -> capability_error
                    {
                        return capability_error::FATAL;
                    }
                );
        }

        inline capability_result validate_root_address_space(const page_table &target_root)
        {
            return a9n::hal::validate_root_address_space(target_root)
                .transform_error(convert_memory_map_to_capability_error);
        }

        inline capability_result shootdown_remote_tlb(process &owner, const page_table &address_space)
        {
            if constexpr (SMP_ENABLED)
            {
                auto owners = a9n::hal::read_address_space_owners(address_space);
                auto current_owner
                    = static_cast<a9n::word>(1) << (owner.core_affinity & (a9n::WORD_BITS - 1));
                owners &= ~current_owner;

                for (a9n::word core_number = 0; owners; core_number++, owners >>= 1)
                {
                    if (!(owners & 1))
                    {
                        continue;
                    }

                    auto result = a9n::hal::send_ipi(a9n::hal::ipi_type::INVALIDATE_TLB, core_number);
                    if (!result)
                    {
                        return capability_error::FATAL;
                    }
                }
            }

            return {};
        }

        inline capability_result complete_address_space_update(
            process            &owner,
            const page_table   &address_space,
            memory_map_result<> update_result
        )
        {
            return update_result.transform_error(convert_memory_map_to_capability_error)
                .and_then(
                    [&](void) -> capability_result
                    {
                        return shootdown_remote_tlb(owner, address_space);
                    }
                );
        }
    }

    capability_result address_space::execute(process &owner, capability_slot &self)
    {
        auto target_operation = [&](void) -> operation_type
        {
            return static_cast<operation_type>(
                a9n::hal::get_message_register(owner, OPERATION_TYPE).unwrap_or(static_cast<a9n::word>(0))
            );
        };

        switch (target_operation())
        {
            case operation_type::MAP :
                DEBUG_LOG("address_space::map");
                return operation_map(owner, self);

            case operation_type::MAP_RANGE :
                DEBUG_LOG("address_space::map_range");
                return operation_map_range(owner, self);

            case operation_type::UNMAP :
                DEBUG_LOG("address_space::unmap");
                return operation_unmap(owner, self);

            case operation_type::UNMAP_RANGE :
                DEBUG_LOG("address_space::unmap_range");
                return operation_unmap_range(owner, self);

            case operation_type::GET_UNSET_DEPTH :
                DEBUG_LOG("address_space::get_unset_depth");
                return operation_get_unset_depth(owner, self);

            case operation_type::CAN_MAP_FRAME_SIZE_BITS :
                DEBUG_LOG("address_space::can_map_frame_size_bits");
                return operation_can_map_frame_size_bits(owner, self);

            default :
                DEBUG_LOG("address_space::<ILLEGAL_OPERATION>");
                return capability_error::ILLEGAL_OPERATION;
        }
    }

    capability_result address_space::operation_map(process &owner, capability_slot &self)
    {
        auto root_table = convert_slot_data_to_page_table(self.data);

        return validate_root_address_space(root_table)
            .and_then(
                [&](void) -> liba9n::result<a9n::word, capability_error>
                {
                    return get_message_register(owner, MAP_DESCRIPTOR);
                }
            )
            .and_then(
                [&](a9n::word descriptor) -> capability_result
                {
                    // get root page table from descriptor
                    return owner.root_slot.component
                        ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS)
                        .transform_error(convert_lookup_to_capability_error)
                        .and_then(
                            [&](capability_slot *slot) -> capability_result
                            {
                                auto root_table = convert_slot_data_to_page_table(self.data);

                                switch (slot->type)
                                {
                                    case capability_type::PAGE_TABLE :
                                        {
                                            DEBUG_LOG("address_space::map : PAGE_TABLE");
                                            auto target_table
                                                = convert_slot_data_to_page_table(slot->data);

                                            return get_message_register(owner, MAP_ADDRESS)
                                                .and_then(
                                                    [&](a9n::word address) -> capability_result
                                                    {
                                                        if (!a9n::hal::is_valid_user_address(address))
                                                        {
                                                            return capability_error::INVALID_ARGUMENT;
                                                        }

                                                        DEBUG_LOG(
                                                            "map : [0x%016llx] 0x%016llx -> "
                                                            "0x%016llx",
                                                            root_table.address,
                                                            address,
                                                            target_table.address
                                                        );

                                                        auto attr = TRY(
                                                            a9n::hal::get_message_register(owner, ATTRIBUTE)
                                                                .transform_error(convert_hal_to_kernel_error)
                                                                .transform_error(
                                                                    convert_kernel_to_capability_error
                                                                )
                                                        );

                                                        DEBUG_LOG("hal::map_page_table");
                                                        return complete_address_space_update(
                                                            owner,
                                                            root_table,
                                                            a9n::hal::map_page_table(
                                                                root_table,
                                                                target_table,
                                                                address,
                                                                attr
                                                            )
                                                        );
                                                    }
                                                );
                                        }

                                    case capability_type::FRAME :
                                        {
                                            DEBUG_LOG("address_space::map : FRAME");
                                            auto target_frame = convert_slot_data_to_frame(slot->data);

                                            return get_message_register(owner, MAP_ADDRESS)
                                                .and_then(
                                                    [&](a9n::word address) -> capability_result
                                                    {
                                                        if (!a9n::hal::is_valid_user_address(address))
                                                        {
                                                            return capability_error::INVALID_ARGUMENT;
                                                        }

                                                        DEBUG_LOG(
                                                            "map : [0x%016llx] 0x%016llx -> "
                                                            "0x%016llx",
                                                            root_table.address,
                                                            address,
                                                            target_frame.address
                                                        );

                                                        auto attr = TRY(
                                                            a9n::hal::get_message_register(owner, ATTRIBUTE)
                                                                .transform_error(convert_hal_to_kernel_error)
                                                                .transform_error(
                                                                    convert_kernel_to_capability_error
                                                                )
                                                        );

                                                        DEBUG_LOG("hal::map_frame");
                                                        if (!is_valid_mapping_attribute(attr))
                                                        {
                                                            return capability_error::INVALID_ARGUMENT;
                                                        }
                                                        return complete_address_space_update(
                                                            owner,
                                                            root_table,
                                                            a9n::hal::map_frame(
                                                                root_table,
                                                                target_frame,
                                                                address,
                                                                attr
                                                            )
                                                        );
                                                    }
                                                );
                                        }

                                    default :
                                        DEBUG_LOG("address_space::map : INVALID_DESCRIPTOR");
                                        return capability_error::INVALID_DESCRIPTOR;
                                }
                            }
                        );
                }
            );
    }

    capability_result address_space::operation_map_range(process &owner, capability_slot &self)
    {
        auto root_table = convert_slot_data_to_page_table(self.data);

        return with_message_registers<MAP_RANGE_ADDRESS, MAP_RANGE_ATTRIBUTE, MAP_RANGE_NODE_DESCRIPTOR, MAP_RANGE_NODE_OFFSET, MAP_RANGE_NODE_COUNT>(
            owner,
            [&](a9n::word address,
                a9n::word attribute,
                a9n::word node_descriptor,
                a9n::word node_offset,
                a9n::word node_count) -> capability_result
            {
                auto      current_address = address;
                a9n::word completed_count = 0;

                auto check_address_alignment = [](a9n::word address, a9n::word size_radix_bits) -> bool
                {
                    return (address & ((static_cast<a9n::word>(1) << size_radix_bits) - 1)) == 0;
                };

                auto map_range = [&](capability_slot *node_slot) -> capability_result
                {
                    if (node_slot->type != capability_type::NODE)
                    {
                        return capability_error::INVALID_DESCRIPTOR;
                    }

                    for (a9n::word i = 0; i < node_count; i++)
                    {
                        if (!a9n::hal::is_valid_user_address(current_address))
                        {
                            return capability_error::INVALID_ARGUMENT;
                        }

                        auto result
                            = node_slot->component->retrieve_slot(node_offset + i)
                                  .transform_error(convert_lookup_to_capability_error)
                                  .and_then(
                                      [&](capability_slot *target_slot) -> capability_result
                                      {
                                          switch (target_slot->type)
                                          {
                                              case capability_type::PAGE_TABLE :
                                                  {
                                                      auto target_table = convert_slot_data_to_page_table(
                                                          target_slot->data
                                                      );
                                                      auto size_result = a9n::hal::search_page_table_cover_size_by_depth(
                                                          root_table, target_table.get_depth() + 1
                                                      ).transform_error(convert_memory_map_to_capability_error);
                                                      if (!size_result)
                                                      {
                                                          return size_result.unwrap_error();
                                                      }
                                                      const auto size = size_result.unwrap();
                                                      if ((current_address & (size - 1)) != 0)
                                                      {
                                                          return capability_error::INVALID_ARGUMENT;
                                                      }

                                                      return a9n::hal::map_page_table(
                                                                 root_table,
                                                                 target_table,
                                                                 current_address,
                                                                 attribute,
                                                                 a9n::hal::tlb_invalidation::DEFERRED
                                                      )
                                                          .transform_error(convert_memory_map_to_capability_error)
                                                          .transform([&](void) { current_address += size; });
                                                  }

                                              case capability_type::FRAME :
                                                  {
                                                      auto target_frame = convert_slot_data_to_frame(
                                                          target_slot->data
                                                      );

                                                      if (!check_address_alignment(
                                                              current_address,
                                                              target_frame.size_bits
                                                          ))
                                                      {
                                                          return capability_error::INVALID_ARGUMENT;
                                                      }
                                                      return a9n::hal::map_frame(
                                                                 root_table,
                                                                 target_frame,
                                                                 current_address,
                                                                 attribute,
                                                                 a9n::hal::tlb_invalidation::DEFERRED
                                                      )
                                                          .transform_error(
                                                              convert_memory_map_to_capability_error
                                                          )
                                                          .transform(
                                                              [&](void) -> void
                                                              {
                                                                  current_address
                                                                      += (static_cast<a9n::word>(1)
                                                                          << target_frame.size_bits);
                                                              }
                                                          );
                                                  }

                                              default :
                                                  {
                                                      return capability_error::INVALID_DESCRIPTOR;
                                                  }
                                          }
                                      }
                                  );

                        if (!result)
                        {
                            return result;
                        }

                        completed_count = i + 1;
                    }

                    return {};
                };

                auto write_completed_count_ok = [&](void) -> capability_result
                {
                    return a9n::hal::configure_message_register(owner, COMPLETED_COUNT, completed_count)
                        .transform_error(convert_hal_to_kernel_error)
                        .transform_error(convert_kernel_to_capability_error);
                };
                auto write_completed_count_error = [&](capability_error e) -> capability_result
                {
                    a9n::hal::configure_message_register(owner, COMPLETED_COUNT, completed_count)
                        .transform_error(convert_hal_to_kernel_error)
                        .transform_error(convert_kernel_to_capability_error);
                    return e;
                };

                auto result
                    = owner.root_slot.component
                          ->traverse_slot(node_descriptor, extract_depth(node_descriptor), a9n::BYTE_BITS)
                          .transform_error(convert_lookup_to_capability_error)
                          .and_then(map_range);

                if (completed_count != 0)
                {
                    // Finish the updated prefix even when a later Frame failed.
                    // One local flush and one IPI per remote owner suffice.
                    a9n::hal::flush_address_space(root_table);
                    auto shootdown_result = shootdown_remote_tlb(owner, root_table);
                    if (!shootdown_result)
                    {
                        result = shootdown_result;
                    }
                }

                return result.and_then(write_completed_count_ok).or_else(write_completed_count_error);
            }
        );
    }

    capability_result address_space::operation_unmap(process &owner, capability_slot &self)
    {
        auto root_table = convert_slot_data_to_page_table(self.data);

        return validate_root_address_space(root_table)
            .and_then(
                [&](void) -> liba9n::result<a9n::word, capability_error>
                {
                    return get_message_register(owner, UNMAP_DESCRIPTOR);
                }
            )
            .and_then(
                [&](a9n::word descriptor) -> capability_result
                {
                    return owner.root_slot.component
                        ->traverse_slot(descriptor, extract_depth(descriptor), a9n::BYTE_BITS)
                        .transform_error(convert_lookup_to_capability_error)
                        .and_then(
                            [&](capability_slot *slot) -> capability_result
                            {
                                switch (slot->type)
                                {
                                    case capability_type::PAGE_TABLE :
                                        {
                                            auto target_table
                                                = convert_slot_data_to_page_table(slot->data);

                                            return get_message_register(owner, UNMAP_ADDRESS)
                                                .and_then(
                                                    [&](a9n::word address) -> capability_result
                                                    {
                                                        if (!a9n::hal::is_valid_user_address(address))
                                                        {
                                                            return capability_error::INVALID_ARGUMENT;
                                                        }

                                                        DEBUG_LOG(
                                                            "unmap : [0x%016llx] 0x%016llx -> "
                                                            "0x%016llx",
                                                            root_table.address,
                                                            address,
                                                            target_table.address
                                                        );

                                                        return complete_address_space_update(
                                                            owner,
                                                            root_table,
                                                            a9n::hal::unmap_page_table(
                                                                root_table,
                                                                target_table,
                                                                address
                                                            )
                                                        );
                                                    }
                                                );
                                        }

                                    case capability_type::FRAME :
                                        {
                                            auto target_frame = convert_slot_data_to_frame(slot->data);

                                            return get_message_register(owner, UNMAP_ADDRESS)
                                                .and_then(
                                                    [&](a9n::word address) -> capability_result
                                                    {
                                                        if (!a9n::hal::is_valid_user_address(address))
                                                        {
                                                            return capability_error::INVALID_ARGUMENT;
                                                        }

                                                        DEBUG_LOG(
                                                            "unmap : [0x%016llx] 0x%016llx -> "
                                                            "0x%016llx",
                                                            root_table.address,
                                                            address,
                                                            target_frame.address
                                                        );

                                                        return complete_address_space_update(
                                                            owner,
                                                            root_table,
                                                            a9n::hal::unmap_frame(
                                                                root_table,
                                                                target_frame,
                                                                address
                                                            )
                                                        );
                                                    }
                                                );
                                        }

                                    default :
                                        return capability_error::INVALID_DESCRIPTOR;
                                }
                            }
                        );
                }
            );
    }

    capability_result address_space::operation_unmap_range(process &owner, capability_slot &self)
    {
        auto root_table = convert_slot_data_to_page_table(self.data);

        return with_message_registers<UNMAP_RANGE_ADDRESS, UNMAP_RANGE_NODE_DESCRIPTOR, UNMAP_RANGE_NODE_OFFSET, UNMAP_RANGE_NODE_COUNT>(
            owner,
            [&](a9n::word address, a9n::word node_descriptor, a9n::word node_offset, a9n::word node_count)
                -> capability_result
            {
                auto      current_address = address;
                a9n::word completed_count = 0;

                auto unmap_range         = [&](capability_slot *node_slot) -> capability_result
                {
                    if (node_slot->type != capability_type::NODE)
                    {
                        return capability_error::INVALID_DESCRIPTOR;
                    }

                    for (a9n::word i = 0; i < node_count; i++)
                    {
                        if (!a9n::hal::is_valid_user_address(current_address))
                        {
                            return capability_error::INVALID_ARGUMENT;
                        }

                        auto result
                            = node_slot->component->retrieve_slot(node_offset + i)
                                  .transform_error(convert_lookup_to_capability_error)
                                  .and_then(
                                      [&](capability_slot *target_slot) -> capability_result
                                      {
                                          switch (target_slot->type)
                                          {
                                              case capability_type::PAGE_TABLE :
                                                  {
                                                      auto target_table = convert_slot_data_to_page_table(
                                                          target_slot->data
                                                      );

                                                      auto size_result
                                                          = a9n::hal::search_page_table_cover_size_by_depth(
                                                                root_table,
                                                                target_table.get_depth() + 1
                                                          )
                                                                .transform_error(
                                                                    convert_memory_map_to_capability_error
                                                                );
                                                      if (!size_result)
                                                      {
                                                          return size_result.unwrap_error();
                                                      }
                                                      const auto size = size_result.unwrap();
                                                      if ((current_address & (size - 1)) != 0)
                                                      {
                                                          return capability_error::INVALID_ARGUMENT;
                                                      }

                                                      return a9n::hal::unmap_page_table(
                                                                 root_table,
                                                                 target_table,
                                                                 current_address,
                                                                 a9n::hal::tlb_invalidation::DEFERRED
                                                      )
                                                          .transform_error(
                                                              convert_memory_map_to_capability_error
                                                          )
                                                          .transform(
                                                              [&](void)
                                                              {
                                                                  current_address += size;
                                                              }
                                                          );
                                                  }

                                              case capability_type::FRAME :
                                                  {
                                                      auto target_frame = convert_slot_data_to_frame(
                                                          target_slot->data
                                                      );

                                                      const auto size = static_cast<a9n::word>(1)
                                                                     << target_frame.size_bits;
                                                      if ((current_address & (size - 1)) != 0)
                                                      {
                                                          return capability_error::INVALID_ARGUMENT;
                                                      }

                                                      return a9n::hal::unmap_frame(
                                                                 root_table,
                                                                 target_frame,
                                                                 current_address,
                                                                 a9n::hal::tlb_invalidation::DEFERRED
                                                      )
                                                          .transform_error(
                                                              convert_memory_map_to_capability_error
                                                          )
                                                          .transform(
                                                              [&](void)
                                                              {
                                                                  current_address += size;
                                                              }
                                                          );
                                                  }

                                              default :
                                                  {
                                                      return capability_error::INVALID_DESCRIPTOR;
                                                  }
                                          }
                                      }
                                  );
                        if (!result)
                        {
                            return result;
                        }
                        completed_count = i + 1;
                    }

                    return {};
                };

                auto write_completed_count = [&](void) -> capability_result
                {
                    return a9n::hal::configure_message_register(owner, COMPLETED_COUNT, completed_count)
                        .transform_error(convert_hal_to_kernel_error)
                        .transform_error(convert_kernel_to_capability_error);
                };

                auto result
                    = owner.root_slot.component
                          ->traverse_slot(node_descriptor, extract_depth(node_descriptor), a9n::BYTE_BITS)
                          .transform_error(convert_lookup_to_capability_error)
                          .and_then(unmap_range);

                if (completed_count != 0)
                {
                    a9n::hal::flush_address_space(root_table);
                    auto shootdown_result = shootdown_remote_tlb(owner, root_table);
                    if (!shootdown_result)
                    {
                        result = shootdown_result;
                    }
                }

                auto count_result = write_completed_count();
                if (!count_result)
                {
                    return count_result;
                }
                return result;
            }
        );
    }

    capability_result address_space::operation_get_unset_depth(process &owner, capability_slot &self)
    {
        auto self_table = convert_slot_data_to_page_table(self.data);

        auto get_unset_depth_argument_address =
            [&](void) -> liba9n::result<a9n::virtual_address, capability_error>
        {
            return get_message_register(owner, GET_UNSET_DEPTH_ADDRESS);
        };

        struct get_unset_depth_argument
        {
            a9n::virtual_address address;
            a9n::word            leaf_size_bits;
        };

        auto get_leaf_size_bits = [&](a9n::virtual_address address)
            -> liba9n::result<get_unset_depth_argument, capability_error>
        {
            return get_message_register(owner, GET_UNSET_DEPTH_LEAF_SIZE_BITS)
                .and_then(
                    [&]([[maybe_unused]] a9n::word leaf_size_bits)
                        -> liba9n::result<get_unset_depth_argument, capability_error>
                    {
                        return get_unset_depth_argument { .address        = address,
                                                          .leaf_size_bits = leaf_size_bits };
                    }
                );
        };

        auto get_unset_depth =
            [&](get_unset_depth_argument argument) -> liba9n::result<a9n::word, capability_error>
        {
            return a9n::hal::search_unset_page_table_depth(self_table, argument.address, argument.leaf_size_bits)
                .transform_error(convert_memory_map_to_capability_error);
        };

        auto write_result = [&](a9n::word depth) -> capability_result
        {
            return a9n::hal::configure_message_register(owner, RESULT_DEPTH, depth)
                .transform_error(convert_hal_to_kernel_error)
                .transform_error(convert_kernel_to_capability_error);
        };

        return validate_root_address_space(self_table)
            .and_then(get_unset_depth_argument_address)
            .and_then(get_leaf_size_bits)
            .and_then(get_unset_depth)
            .and_then(write_result);
    }

    capability_result
        address_space::operation_can_map_frame_size_bits(process &owner, capability_slot &self)
    {
        auto self_table = convert_slot_data_to_page_table(self.data);

        return validate_root_address_space(self_table)
            .and_then(
                [&](void) -> liba9n::result<a9n::word, capability_error>
                {
                    return get_message_register(owner, CAN_MAP_FRAME_SIZE_BITS_SIZE_BITS);
                }
            )
            .and_then(
                [&](a9n::word size_bits) -> capability_result
                {
                    return a9n::hal::validate_frame_size_bits(size_bits).transform_error(
                        convert_memory_map_to_capability_error
                    );
                }
            );
    }
}
