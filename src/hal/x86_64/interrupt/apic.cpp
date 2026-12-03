#include <hal/x86_64/interrupt/apic.hpp>

#include <hal/hal_result.hpp>
#include <hal/x86_64/arch/msr.hpp>
#include <hal/x86_64/interrupt/interrupt.hpp>
#include <hal/x86_64/interrupt/pic.hpp>
#include <hal/x86_64/platform/acpi.hpp>

#include <kernel/memory/memory.hpp>
#include <kernel/types.hpp>
#include <kernel/utility/logger.hpp>

#include <liba9n/common/enum.hpp>

namespace a9n::hal::x86_64
{
    // IO APIC

    hal_result io_apic::configure_registers(void)
    {
        uint8_t *io_apic_base = a9n::kernel::physical_to_virtual_pointer<uint8_t>(base_address);
        if (!io_apic_base)
        {
            return hal_error::NO_SUCH_ADDRESS;
        }

        register_select
            = reinterpret_cast<volatile uint32_t *>(io_apic_base + io_apic_offset::REGISTER_SELECT);
        window = reinterpret_cast<volatile uint32_t *>(io_apic_base + io_apic_offset::REGISTER_WINDOW);

        return {};
    }
    liba9n::result<uint32_t, hal_error> io_apic::read(uint32_t io_apic_register)
    {
        if (!register_select || !window)
        {
            return hal_error::NO_SUCH_ADDRESS;
        }

        *register_select = io_apic_register;
        return static_cast<uint32_t>(*window);
    }

    hal_result io_apic::write(uint32_t io_apic_register, uint32_t value)
    {
        if (!register_select || !window)
        {
            return hal_error::NO_SUCH_ADDRESS;
        }

        *register_select = io_apic_register;
        *window          = value;

        return {};
    }

    // Local APIC
    hal_result local_apic::init(void)
    {
        using a9n::kernel::utility::logger;

        uint64_t              apic_base_msr     = _read_msr(msr::APIC_BASE);
        a9n::physical_address apic_base_address = apic_base_msr & 0xFFFF'1000;

        base = a9n::kernel::physical_to_virtual_pointer<uint32_t>(apic_base_address);
        if (!base)
        {
            return hal_error::NO_SUCH_ADDRESS;
        }

        logger::printh("APIC base address: 0x%016llx\n", apic_base_address);

        // enable APIC
        apic_base_address |= local_apic_flag::APIC_ENABLE;
        _write_msr(msr::APIC_BASE, apic_base_address);

        auto write_register = [this](uint32_t offset, uint64_t value) -> decltype(auto)
        {
            return [this, offset, value](void) -> hal_result
            {
                return write(offset, value);
            };
        };

        // configure spurious
        return write(local_apic_offset::SPURIOUS_INTERRUPT, (1 << 8) | ((1 << 4) - 1))
            .and_then(write_register(local_apic_offset::TASK_PRIORITY, 0x0))
            .and_then(write_register(local_apic_offset::LOGICAL_DESITINATION, 0x100'0000))
            .and_then(write_register(local_apic_offset::DESTINATION_FORMAT, 0xFFFF'FFFF))
            .and_then(write_register(local_apic_offset::LVT_TIMER, 1 << 16))
            .and_then(write_register(local_apic_offset::LVT_PERFORMANCE_COUNTER, 1 << 16))
            .and_then(write_register(local_apic_offset::LVT_LINT_0, 0x8700))
            .and_then(write_register(local_apic_offset::LVT_LINT_1, 0x400))
            .and_then(write_register(local_apic_offset::LVT_ERROR, 1 << 16))
            .and_then(write_register(local_apic_offset::END_OF_INTERRUPT, 0));
    }

    liba9n::result<uint32_t, hal_error> local_apic::read(uint32_t offset)
    {
        if (!base)
        {
            return hal_error::NO_SUCH_ADDRESS;
        }

        return static_cast<uint32_t>(base[offset / 4]);
    }

    hal_result local_apic::write(uint32_t offset, uint64_t value)
    {
        if (!base)
        {
            return hal_error::NO_SUCH_ADDRESS;
        }

        base[offset / 4] = value;

        return {};
    }

    liba9n::result<uint8_t, hal_error> local_apic::id(void)
    {
        return read(local_apic_offset::ID_REGISTER)
            .transform(
                [](uint32_t id_register) -> uint8_t
                {
                    return static_cast<uint8_t>((id_register >> 24) & 0xFF);
                }
            );
    }

    hal_result local_apic::end_of_interrupt(void)
    {
        return write(local_apic_offset::END_OF_INTERRUPT, 0);
    }
}
