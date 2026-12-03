#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>
#include <hal/x86_64/arch/cpu.hpp>
#include <hal/x86_64/interrupt/apic.hpp>
#include <hal/x86_64/interrupt/interrupt.hpp>
#include <kernel/process/remote_call.hpp>
#include <stdio.h>
#include <stdlib.h>

using namespace a9n::hal;
using namespace a9n::hal::x86_64;
using namespace a9n::kernel;
#define CHECK(e) \
    do \
    { \
        if (!(e)) \
        { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #e); \
            abort(); \
        } \
    } while (0)

namespace
{
    struct bank
    {
        io_apic *controller;
        uint32_t regs[256] {};
    } banks[16];

    unsigned  bank_count, accesses;
    bool      read_error, write_error, lapic_error, cpu_error;
    bool      eoi_error;
    unsigned  eois, notifications;
    a9n::word cpu;
    uint32_t  lapic[256] {};

    bank &registers(io_apic *controller)
    {
        for (unsigned i = 0; i < bank_count; ++i)
        {
            if (banks[i].controller == controller)
            {
                return banks[i];
            }
        }
        CHECK(false);
        return banks[0];
    }

    struct firmware
    {
        madt         header {};
        madt_io_apic controllers[2] {};
    } __attribute__((packed));
}

namespace a9n::hal::x86_64
{
    hal_result io_apic::configure_registers()
    {
        CHECK(bank_count < 16);
        auto &bank      = banks[bank_count++];
        bank.controller = this;
        bank.regs[1]    = 23 << 16; // 24 pins per controller.
        return {};
    }

    liba9n::result<uint32_t, hal_error> io_apic::read(uint32_t reg)
    {
        CHECK(reg < 256);
        ++accesses;
        if (read_error)
        {
            return hal_error::TRY_AGAIN;
        }
        return registers(this).regs[reg];
    }

    hal_result io_apic::write(uint32_t reg, uint32_t value)
    {
        CHECK(reg < 256);
        ++accesses;
        if (write_error)
        {
            return hal_error::TRY_AGAIN;
        }
        registers(this).regs[reg] = value;
        return {};
    }

    liba9n::result<uint32_t, hal_error> local_apic::read(uint32_t reg)
    {
        CHECK(reg % 16 == 0 && reg / 4 < 256);
        if (lapic_error)
        {
            return hal_error::TRY_AGAIN;
        }
        return lapic[reg / 4];
    }
}

namespace a9n::hal
{
    a9n::word core_count()
    {
        return 4;
    }

    liba9n::result<a9n::word, hal_error> current_core_number()
    {
        if (cpu_error)
        {
            return hal_error::TRY_AGAIN;
        }
        return cpu;
    }
}

namespace a9n::hal
{
    hal_result ack_interrupt()
    {
        ++eois;
        if (eoi_error)
        {
            return hal_error::TRY_AGAIN;
        }
        return {};
    }
}

namespace a9n::kernel
{
    hal::hal_result call_on_cpu(a9n::word target, hal::remote_operation operation, void *argument)
    {
        const auto saved = cpu;
        cpu              = target;
        auto result      = operation(argument);
        cpu              = saved;
        return result;
    }
}

int main()
{
    constexpr a9n::word MSI = a9n::word { 1 } << 32;
    firmware            table;
    table.header.header.length = sizeof(table);
    for (unsigned i = 0; i < 2; ++i)
    {
        table.controllers[i].type                         = madt_entry_type::IO_APIC;
        table.controllers[i].length                       = sizeof(madt_io_apic);
        table.controllers[i].io_apic_id                   = i;
        table.controllers[i].io_apic_address              = 0xfec00000 + i * 0x1000;
        table.controllers[i].global_system_interrupt_base = i * 24;
    }
    CHECK(initialize_io_apics(&table.header));
    CHECK(find_io_apic(0) && find_io_apic(47) && !find_io_apic(48));
    CHECK(get_interrupt_scope(42).unwrap() == irq_scope::SHARED);
    CHECK(get_interrupt_scope(MSI + 0x73).unwrap() == irq_scope::PER_CPU);
    CHECK(!get_interrupt_scope(UINTMAX_MAX));
    arch_cpu_local_variables[2].local_apic_id = 6;
    const irq_trigger triggers[] { irq_trigger::KEEP, irq_trigger::EDGE, irq_trigger::LEVEL };
    const irq_polarity
        polarities[] { irq_polarity::KEEP, irq_polarity::ACTIVE_HIGH, irq_polarity::ACTIVE_LOW };
    const auto reg = 0x10 + (42 - 24) * 2;
    for (auto trigger : triggers)
    {
        for (auto polarity : polarities)
        {
            // KEEP must preserve the independent firmware-configured attributes.
            banks[1].regs[reg] = (1U << 16) | (1U << 15) | (1U << 13);
            CHECK(bind_interrupt(42, 2, trigger, polarity));
            const auto low     = banks[1].regs[reg];
            const auto receive = low & 0xff;
            CHECK(banks[1].regs[reg + 1] == (6U << 24));
            CHECK(bool(low & (1U << 15)) == (trigger != irq_trigger::EDGE));
            CHECK(bool(low & (1U << 13)) == (polarity != irq_polarity::ACTIVE_HIGH));
            CHECK(!bind_interrupt(42, 1, trigger, polarity));
            CHECK(bind_interrupt(43, 1, trigger, polarity));
            const auto other = banks[1].regs[0x10 + (43 - 24) * 2] & 0xff;
            if (trigger == irq_trigger::LEVEL)
            {
                CHECK(other != receive); // Cross-CPU level EOI collision.
            }
            CHECK(mask_interrupt(42, 2, false));
            CHECK(banks[1].regs[reg] == (low & ~(1U << 16)));
            CHECK(mask_interrupt(42, 2, true));
            CHECK(banks[1].regs[reg] == low); // Mask preserves vector, destination and attributes.
            CHECK(banks[1].regs[reg + 1] == (6U << 24));
            CHECK(mask_interrupt(42, 2, false));
            CHECK(unbind_interrupt(43, 1));
            lapic[(0x200 + (receive / 32) * 16) / 4] = 1U << (receive % 32);
            CHECK(!unbind_interrupt(42, 2));
            CHECK(!mask_interrupt(42, 2, false)); // Closing cannot be re-enabled.
            CHECK(!mask_interrupt(42, 2, true));
            lapic[(0x200 + (receive / 32) * 16) / 4]  = 0;
            banks[1].regs[reg]                       |= 1U << 14;
            CHECK(!unbind_interrupt(42, 2));
            banks[1].regs[reg] &= ~(1U << 14);
            CHECK(unbind_interrupt(42, 2));
        }
    }
    CHECK(!bind_interrupt(42, 4, irq_trigger::EDGE, irq_polarity::ACTIVE_HIGH));
    CHECK(!bind_interrupt(42, 0, static_cast<irq_trigger>(3), irq_polarity::KEEP));
    CHECK(!bind_interrupt(42, 0, irq_trigger::KEEP, static_cast<irq_polarity>(3)));
    const auto before = accesses;
    CHECK(bind_interrupt(MSI + 0x73, 2, irq_trigger::KEEP, irq_polarity::KEEP));
    CHECK(!bind_interrupt(MSI + 0x73, 2, irq_trigger::EDGE, irq_polarity::ACTIVE_HIGH));
    CHECK(bind_interrupt(MSI + 0x73, 1, irq_trigger::EDGE, irq_polarity::ACTIVE_HIGH));
    CHECK(!bind_interrupt(MSI + 0x74, 2, irq_trigger::LEVEL, irq_polarity::KEEP));
    CHECK(!bind_interrupt(MSI + 0x74, 2, irq_trigger::KEEP, irq_polarity::ACTIVE_LOW));
    CHECK(unbind_interrupt(MSI + 0x73, 2)); // No ACK does not prove that the device never sent MSI.
    CHECK(!bind_interrupt(MSI + 0x73, 2, irq_trigger::KEEP, irq_polarity::KEEP));
    CHECK(bind_interrupt(MSI + 0x74, 2, irq_trigger::EDGE, irq_polarity::ACTIVE_HIGH));
    CHECK(mask_interrupt(MSI + 0x74, 2, false));
    CHECK(mask_interrupt(MSI + 0x74, 2, true)); // Device-side MSI control remains in user space.
    CHECK(unbind_interrupt(MSI + 0x74, 2));
    CHECK(!bind_interrupt(MSI + 0x74, 2, irq_trigger::KEEP, irq_polarity::KEEP));
    CHECK(accesses == before); // MSI ownership, ACK and quarantine use no IOAPIC registers.
    CHECK(unbind_interrupt(MSI + 0x73, 1));
    read_error = true;
    CHECK(!bind_interrupt(42, 2, irq_trigger::KEEP, irq_polarity::KEEP));
    read_error = false;
    CHECK(bind_interrupt(42, 2, irq_trigger::EDGE, irq_polarity::ACTIVE_HIGH));
    const auto receive                     = banks[1].regs[reg] & 0xff;
    a9n::hal::x86_64::interrupt_dispatcher = [](a9n::word irq, a9n::word receiving_cpu)
    {
        CHECK(irq == 42 && receiving_cpu == 2);
        CHECK(eois == 1);
        CHECK(banks[1].regs[0x10 + (42 - 24) * 2] & (1U << 16));
        ++notifications;
    };
    CHECK(mask_interrupt(42, 2, false));
    dispatch_irq(receive, 2);
    CHECK(notifications == 1); // Mask and EOI are established before logical delivery.
    eoi_error = true;
    dispatch_irq(receive, 2);
    CHECK(notifications == 1);
    eoi_error   = false;
    write_error = true;
    dispatch_irq(receive, 2);
    CHECK(notifications == 1 && eois == 3); // Mask failure must not skip Native completion.
    write_error = false;
    CHECK(unbind_interrupt(42, 2));
    dispatch_irq(receive, 2);
    CHECK(notifications == 1 && eois == 4); // Unknown/unbound receive is completed without
                                            // notification.
    puts(
        "PASS: x86 SHARED/PER_CPU, independent KEEP, stable masks, Native collisions, drain and "
        "MSI quarantine"
    );
}
