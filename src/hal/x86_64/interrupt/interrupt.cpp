#include <hal/interface/interrupt.hpp>
#include <kernel/process/lock.hpp>
#include <kernel/process/remote_call.hpp>

#include <hal/hal_result.hpp>
#include <hal/x86_64/interrupt/interrupt.hpp>
#include <hal/x86_64/process/idle.hpp>

#include <hal/x86_64/arch/arch_context.hpp>
#include <hal/x86_64/arch/cpu.hpp>
#include <hal/x86_64/interrupt/apic.hpp>
#include <hal/x86_64/interrupt/interrupt_descriptor.hpp>
#include <hal/x86_64/memory/paging.hpp>
#include <hal/x86_64/systemcall/syscall.hpp>
#include <hal/x86_64/time/acpi_pm_timer.hpp>

// HACK
#include <hal/x86_64/io/port_io.hpp>
#include <hal/x86_64/io/serial.hpp>

#include <kernel/process/cpu.hpp>
#include <kernel/process/process.hpp>
#include <kernel/types.hpp>

#include <kernel/utility/logger.hpp>

#include <liba9n/common/enum.hpp>

namespace a9n::hal::x86_64
{
    // size of interrupt handler (cf., _x86_64_interrupt.s)
    using interrupt_handler_asm = uint8_t[16];
    extern "C" interrupt_handler_asm _interrupt_handlers[];

    a9n::virtual_address read_cr0()
    {
        a9n::virtual_address cr0;

        asm volatile("mov %%cr0, %0" : "=r"(cr0) : :);
        return cr0;
    }

    a9n::virtual_address read_cr2()
    {
        a9n::virtual_address cr2;

        asm volatile("mov %%cr2, %0" : "=r"(cr2) : :);
        return cr2;
    }

    a9n::virtual_address read_cr3()
    {
        a9n::virtual_address cr3;

        asm volatile("mov %%cr3, %0" : "=r"(cr3) : :);
        return cr3;
    }

    a9n::virtual_address read_cr4()
    {
        a9n::virtual_address cr4;

        asm volatile("mov %%cr4, %0" : "=r"(cr4) : :);
        return cr4;
    }

    uint64_t read_user_gs_base()
    {
        uint64_t user_gs_base {};
        asm volatile("swapgs; rdgsbase %0; swapgs" : "=r"(user_gs_base)::);
        return user_gs_base;
    }

    uint64_t read_kernel_gs_base()
    {
        uint64_t kernel_gs_base {};
        asm volatile("rdgsbase %0" : "=r"(kernel_gs_base)::);
        return kernel_gs_base;
    }

    a9n::kernel::hardware_context *current_context()
    {
        a9n::kernel::hardware_context *context;

        asm volatile("mov %%gs:0x08, %0" : "=r"(context) : :);

        return context;
    }

    void print_page_fault_reason(uint64_t error_code, a9n::virtual_address fault_address)
    {
#ifdef A9N_CONFIG_ENABLE_LOG_PAGE_FAULT
        using a9n::kernel::utility::logger;

        bool is_present           = error_code >> 0 & 1;
        bool is_write             = error_code >> 1 & 1;
        bool is_user              = error_code >> 2 & 1;
        bool is_reserved_write    = error_code >> 3 & 1;
        bool is_instruction_fetch = error_code >> 4 & 1;
        bool is_protection_key    = error_code >> 5 & 1;
        bool is_shadow_stack      = error_code >> 6 & 1;
        bool is_sgx               = error_code >> 7 & 1;

        logger::printh("===== PAGE FAULT HAS OCCURED =====\n");
        logger::printh("fault address : 0x%016llx\n", fault_address);
        logger::printh("- present           : %s\n", is_present ? "Y" : "N");
        logger::printh("- write             : %s\n", is_write ? "Y" : "N");
        logger::printh("- user              : %s\n", is_user ? "Y" : "N");
        logger::printh("- reserved_write    : %s\n", is_reserved_write ? "Y" : "N");
        logger::printh("- instruction_fetch : %s\n", is_instruction_fetch ? "Y" : "N");
        logger::printh("- protection_key    : %s\n", is_protection_key ? "Y" : "N");
        logger::printh("- shadow_stack      : %s\n", is_shadow_stack ? "Y" : "N");
        logger::printh("- sgx               : %s\n", is_sgx ? "Y" : "N");
#endif
    }

    inline constexpr const char *register_names[]
        = { "RAX", "RBX", "RCX", "RDX", "RDI", "RSI", "RBP",    "R8",  "R9", "R10",     "R11",
            "R12", "R13", "R14", "R15", "RIP", "CS",  "RFLAGS", "RSP", "SS", "GS_BASE", "FS_BASE" };

    inline void dispatch_external_interrupt(uint16_t irq_number)
    {
        switch (auto type = static_cast<reserved_irq>(irq_number))
        {
            case reserved_irq::TIMER :
                timer_handler();
                break;

            case reserved_irq::IPI_HALT :
                DEBUG_LOG("IPI HALT");
                // TODO
                break;

            case reserved_irq::IPI_RESCHEDULE :
                DEBUG_LOG("IPI RESCHEDULE");
                ipi_reschedule_handler();
                ack_interrupt();
                break;

            case reserved_irq::IPI_INVALIDATE_TLB :
                DEBUG_LOG("IPI INVALIDATE TLB");
                _flush_tlb();
                ack_interrupt();
                break;

            case reserved_irq::IPI_REMOTE_CALL :
                kernel::service_remote_call();
                ack_interrupt();
                break;

            default :
            {
                kernel::lock_guard guard(kernel::giant_lock);
                current_core_number().and_then([&](a9n::word cpu) -> hal_result
                {
                    dispatch_irq(irq_number, cpu);
                    return {};
                }).or_else([](hal_error error) -> hal_result
                {
                    ack_interrupt();
                    return error;
                });
                break;
            }
        }
    }

    void print_registers()
    {
        auto context = current_context();
        if (!context)
        {
            a9n::kernel::utility::logger::printh("failed to read hardware context\n");
            return;
        }

        for (a9n::word i = 0; i < 22; i++)
        {
            a9n::word value = (*context)[i];
            a9n::kernel::utility::logger::printh("%s : 0x%016llx\n", register_names[i], value);
        }

        a9n::kernel::utility::logger::printh("CR0 : 0x%016llx\n", read_cr0());
        a9n::kernel::utility::logger::printh("CR2 : 0x%016llx\n", read_cr2());
        a9n::kernel::utility::logger::printh("CR3 : 0x%016llx\n", read_cr3());
        a9n::kernel::utility::logger::printh("CR4 : 0x%016llx\n", read_cr4());
        a9n::kernel::utility::logger::printh("kernel_gs_base : 0x%016llx\n", read_kernel_gs_base());
        a9n::kernel::utility::logger::printh("user_gs_base : 0x%016llx\n", read_user_gs_base());
        a9n::kernel::utility::logger::split();
    }

    // called from asm
    extern "C" void do_irq_from_kernel(uint16_t irq_number, uint64_t error_code)
    {
        auto *local_variable
            = reinterpret_cast<a9n::kernel::cpu_local_variable *>(read_kernel_gs_base());
        if (irq_number >= liba9n::enum_cast(reserved_irq::BASE) && local_variable->is_idle)
        {
            dispatch_external_interrupt(irq_number);

            if (local_variable->is_idle)
            {
                restore_kernel_context();
            }

            restore_user_context();
        }

        const auto fault_address = read_cr2();
        const char *exception_type = get_exception_type_string(irq_number);

        a9n::kernel::utility::logger::printh(
            "[kernel -> kernel] exception [%2d] : %s : %llu\n",
            static_cast<int>(irq_number),
            exception_type,
            error_code
        );
        if (irq_number == liba9n::enum_cast(exception_type::PAGE_FAULT))
        {
            print_page_fault_reason(error_code, fault_address);
        }

        // A kernel exception is fatal. Returning to the faulting instruction only repeats the
        // exception and can overwrite the original CR2/IRET frame with a diagnostic fault.
        for (;;)
        {
            asm volatile("cli; hlt" ::: "memory");
        }
    }

    // called from asm
    extern "C" void do_irq_from_user(uint16_t irq_number, uint64_t error_code)
    {
        // exception
        if (irq_number < liba9n::enum_cast(reserved_irq::BASE))
        {
            auto                  fault         = a9n::kernel::fault_type::NONE;
            a9n::physical_address fault_address = (*current_context())[x86_64::register_index::RIP];

            switch (auto type = static_cast<exception_type>(irq_number))
            {
                case exception_type::DIVISION_ERROR :
                case exception_type::OVERFLOW :
                case exception_type::X87_FLOATING_POINT_EXCEPTION :
                    fault = a9n::kernel::fault_type::INVALID_ARITHMETIC;
                    break;

                [[likely]] case exception_type::PAGE_FAULT :
                    fault         = error_code & (1 << 4) ?
                                        a9n::kernel::fault_type::MEMORY_INSTRUCTION_FETCH :
                                        a9n::kernel::fault_type::MEMORY;
                    fault_address = read_cr2(); // overwrite
#ifdef A9N_CONFIG_ENABLE_LOG_PAGE_FAULT
                    print_registers();
                    print_page_fault_reason(error_code, fault_address);
#endif
                    break;

                case exception_type::INVALID_OPCODE :
                    fault = a9n::kernel::fault_type::INVALID_INSTRUCTION;
                    break;

                case exception_type::BREAKPOINT :
                case exception_type::DEBUG :
                    fault      = a9n::kernel::fault_type::ARCHITECTURE;
                    error_code = irq_number;
                    break;

                case exception_type::DEVICE_NOT_AVAILABLE :
                    fault = a9n::kernel::fault_type::FPU_UNAVAILABLE;
                    break;

                case exception_type::NMI :
                case exception_type::BOUND_RANGE_EXCEEDED :
                case exception_type::DOUBLE_FAULT :
                case exception_type::COPROCESSOR_SEGMENT_OVERRUN :
                case exception_type::INVALID_TSS :
                case exception_type::SEGMENT_NOT_PRESENT :
                case exception_type::STACK_SEGMENT_FAULT :
                case exception_type::GENERAL_PROTECTION_FAULT :
                case exception_type::ALIGNMENT_CHECK :
                case exception_type::MACHINE_CHECK :
                case exception_type::SIMD_FLOATING_POINT_EXCEPTION :
                case exception_type::VIRTUALIZATION_EXCEPTION :
                case exception_type::CONTROL_PROTECTION_EXCEPTION :
                case exception_type::HYPERVISOR_INJECTION_EXCEPTION :
                case exception_type::VMM_COMMUNICATION_EXCEPTION :
                case exception_type::SECURITY_EXCEPTION :
                    a9n::kernel::utility::logger::printh("===== FATAL FAULT HAS OCCURED =====\n");
                    a9n::kernel::utility::logger::printh(
                        "exception [%2d] : %s : %llu\n",
                        irq_number,
                        get_exception_type_string(irq_number),
                        error_code
                    );
                    print_registers();
                    fault = a9n::kernel::fault_type::FATAL;
                    break;

                default :
                    break;
            }

            // configure architecture-specific fault reason
            fault_dispatcher(
                fault,
                static_cast<a9n::sword>(irq_number),
                static_cast<a9n::word>(error_code),
                fault_address
            );
        }
        else
        {
            dispatch_external_interrupt(irq_number);
        }

        auto *local_variable
            = reinterpret_cast<a9n::kernel::cpu_local_variable *>(read_kernel_gs_base());
        if (local_variable->is_idle)
        {
            idle_loop();
        }
        restore_user_context();
    }

    // register initial IDT handlers; this contains the *common* code of ASM.
    // each IDT handler calls `do_irq_from_*` with the irq number as an argument.
    hal_result init_idt_handler(void)
    {
        hal_result result {};

        for (uint16_t i = 0; i < 256; i++)
        {
            result = register_idt_handler(
                i,
                reinterpret_cast<a9n::hal::interrupt_handler>(&_interrupt_handlers[i])
            );

            if (!result)
            {
                break;
            }
        }

        return result;
    }

    hal_result register_idt_handler(a9n::word irq_number, a9n::hal::interrupt_handler target_handler)
    {
        return current_arch_local_variable().and_then(
            [=](arch_cpu_local_variable *local_variable) -> hal_result
            {
                interrupt_descriptor_table &idt       = local_variable->idt;
                interrupt_descriptor_64    *idt_entry = &idt[irq_number];
                uint64_t interrupt_handler_address    = reinterpret_cast<uint64_t>(target_handler);

                idt_entry->offset_low                 = interrupt_handler_address & 0xffff;
                idt_entry->kernel_cs                  = 0x08; // kernel code segment
                idt_entry->ist                        = 1;    // kernel stack (ist_1)
                idt_entry->type                       = INTERRUPT_GATE | PRESENT | DPL_3;
                idt_entry->offset_mid                 = (interrupt_handler_address >> 16) & 0xffff;
                idt_entry->offset_high = (interrupt_handler_address >> 32) & 0xffffffff;
                idt_entry->reserved    = 0;

                return {};
            }
        );
    }

    hal_result ipi(
        uint8_t                   vector,
        ipi_delivery_mode         mode,
        ipi_destination_shorthand shorthand,
        uint8_t                   receiver_cpu,
        ipi_trigger_mode          trigger_mode,
        ipi_level_state           level_state
    )
    {
        // cf., Intel SDM vol. 3A 11-19, figure 11-12, "Interrupt Command Register (ICR)"
        //      (combined : page 3403)

        // ICR high (32bit)
        // +-------------------+----------+
        // |       63-56       |  55-32   |
        // +-------------------+----------+
        // | destination field |        - |
        // +-------------------+----------+

        // ICR low (32bit)
        // clang-format off
        // +-------+-----------------------+-------+---------+-------+----+-----------------+------------------+---------------+--------+
        // | 31-20 |         19-18         | 17-16 |   15    |  14   | 13 |       12        |        11        |     10-8      |  7-0   |
        // +-------+-----------------------+-------+---------+-------+----+-----------------+------------------+---------------+--------+
        // |     - | destination shorthand |     - | trigger | level |  - | delivery status | destination mode | delivery mode | vector |
        // +-------+-----------------------+-------+---------+-------+----+-----------------+------------------+---------------+--------+
        // clang-format on

        uint32_t icr_high = static_cast<uint32_t>(receiver_cpu) << 24;

        // enable "level" bits (1<<14 => 0<<11)
        uint32_t icr_low = 0;

        // Destination Shorthand
        icr_low |= (static_cast<uint32_t>(shorthand) & 0x03) << 18;

        // Delivery Mode
        icr_low |= (static_cast<uint32_t>(mode) & 0x07) << 8;

        icr_low |= (static_cast<uint32_t>(level_state) & 0x01) << 14;  // Level State
        icr_low |= (static_cast<uint32_t>(trigger_mode) & 0x01) << 15; // Trigger Mode
        icr_low |= (vector & 0xFF);                                    // Vector

        auto write_destination = [=](void) -> hal_result
        {
            return local_apic_core.write(local_apic_offset::ICR_HIGH, icr_high);
        };
        auto send_command = [=](void) -> hal_result
        {
            return local_apic_core.write(local_apic_offset::ICR_LOW, icr_low);
        };

        // Do not overwrite an outstanding command. Delivery does not imply remote completion.
        return ipi_wait().and_then(write_destination).and_then(send_command);
    }

    hal_result ipi_wait(void)
    {
        bool pending = true;
        auto check_delivery = [&](uint32_t icr) -> hal_result
        {
            pending = (icr & local_apic_flag::ICR_DELIVERY_PENDING) != 0;
            return {};
        };

        while (pending)
        {
            auto result = local_apic_core.read(local_apic_offset::ICR_LOW).and_then(check_delivery);
            if (!result)
            {
                return result;
            }
            if (pending)
            {
                asm volatile("pause" ::: "memory");
            }
        }

        return {};
    }

    hal_result ipi_init(uint8_t receiver_cpu)
    {
        using kernel::utility::logger;
        logger::printh("IPI init (APIC id : 0x%02x)\n", receiver_cpu);

        return ipi(0,
                   ipi_delivery_mode::INIT,
                   ipi_destination_shorthand::NO_SHORTHAND,
                   receiver_cpu,
                   ipi_trigger_mode::LEVEL,
                   ipi_level_state::ASSERT)
            .and_then(
                [](void) -> hal_result
                {
                    return acpi_pm_timer_core.wait(100);
                }
            )
            .and_then(
                [=](void) -> hal_result
                {
                    return ipi(
                        0,
                        ipi_delivery_mode::INIT,
                        ipi_destination_shorthand::NO_SHORTHAND,
                        receiver_cpu,
                        ipi_trigger_mode::LEVEL,
                        ipi_level_state::DEASSERT
                    );
                }
            );
    }

    hal_result ipi_startup(a9n::physical_address trampoline_address, uint8_t receiver_cpu)
    {
        // in ipi starup, the first address of the target trampoline code is specified in vector
        // by *physical page frame number*.
        // therefore, a 12bit shift is performed; because base is aligned to 4KiB : 2^12.

        using kernel::utility::logger;

        if ((trampoline_address % a9n::PAGE_SIZE) != 0)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }

        if (trampoline_address > (4096 * UINT8_MAX))
        {
            // out of range
            return hal_error::ILLEGAL_ARGUMENT;
        }

        uint8_t page_number = trampoline_address >> 12;

        logger::printh("IPI startup: 0x%016llx -> (APIC ID: 0x%02x)\n", page_number, receiver_cpu);

        return ipi(
            page_number,
            ipi_delivery_mode::STARTUP,
            ipi_destination_shorthand::NO_SHORTHAND,
            receiver_cpu,
            ipi_trigger_mode::EDGE
        );
    }
}

// interface implementation
namespace a9n::hal
{
    hal_result register_system_timer_handler(interrupt_handler handler)
    {
        if (!handler)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }

        // x86_64::interrupt_handler_table[0x20] = handler; // TODO: remove this
        x86_64::timer_handler = handler;

        return {};
    }

    hal_result register_ipi_reschedule_handler(a9n::kernel::ipi_reschedule_handler handler)
    {
        if (!handler)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }

        x86_64::ipi_reschedule_handler = handler;
        return {};
    }

    hal_result register_kernel_call_handler(kernel_call_handler handler)
    {
        if (!handler)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }

        x86_64::kernel_call_handler = handler;

        return {};
    }

    hal_result register_interrupt_dispatcher(a9n::kernel::interrupt_dispatcher dispatcher)
    {
        if (!dispatcher)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }

        x86_64::interrupt_dispatcher = dispatcher;

        return {};
    }

    hal_result register_fault_dispatcher(a9n::kernel::fault_dispatcher dispatcher)
    {
        if (!dispatcher)
        {
            return hal_error::ILLEGAL_ARGUMENT;
        }

        x86_64::fault_dispatcher = dispatcher;

        return {};
    }

    hal_result mask_interrupt_all(bool masked)
    {
        if (masked)
        {
            asm volatile("cli" ::: "memory");
        }
        else
        {
            asm volatile("sti" ::: "memory");
        }
        return {};
    }

    // notify
    hal_result ack_interrupt(void)
    {
        return x86_64::local_apic_core.end_of_interrupt();
    }

    hal_result send_ipi(ipi_type type, a9n::word core_number)
    {
        static_assert(
            static_cast<uint8_t>(ipi_type::INVALIDATE_TLB)
                == static_cast<uint8_t>(ipi_type::RESCHEDULE) + 1
            && static_cast<uint16_t>(x86_64::reserved_irq::IPI_INVALIDATE_TLB)
                   == static_cast<uint16_t>(x86_64::reserved_irq::IPI_RESCHEDULE) + 1
            && static_cast<uint8_t>(ipi_type::REMOTE_CALL)
                   == static_cast<uint8_t>(ipi_type::RESCHEDULE) + 2
            && static_cast<uint16_t>(x86_64::reserved_irq::IPI_REMOTE_CALL)
                   == static_cast<uint16_t>(x86_64::reserved_irq::IPI_RESCHEDULE) + 2
        );

        auto raw_type = static_cast<uint8_t>(type);
        const uint8_t vector = static_cast<uint8_t>(x86_64::reserved_irq::IPI_RESCHEDULE) + raw_type;
        const auto local_apic_id
            = static_cast<uint8_t>(x86_64::arch_cpu_local_variables[core_number].local_apic_id);

        return x86_64::ipi(
            vector,
            x86_64::ipi_delivery_mode::FIXED,
            x86_64::ipi_destination_shorthand::NO_SHORTHAND,
            local_apic_id,
            x86_64::ipi_trigger_mode::EDGE,
            x86_64::ipi_level_state::ASSERT
        );
    }
}
