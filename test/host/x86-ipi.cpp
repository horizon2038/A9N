#include <hal/x86_64/interrupt/apic.hpp>
#include <hal/x86_64/interrupt/interrupt.hpp>
#include <hal/x86_64/time/acpi_pm_timer.hpp>
#include <kernel/utility/logger.hpp>

#include <cstdio>
#include <cstdlib>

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
    using namespace a9n::hal;
    using namespace a9n::hal::x86_64;

    constexpr uint32_t DELIVERY_PENDING = 1u << 12;
    constexpr uint8_t  VECTOR = 0x41, DESTINATION = 0x23;
    unsigned           pending_reads, reads, writes, fail_read, timer_waits;
    uint32_t           fail_write, commands[2];
    bool               startup;

    void reset(unsigned pending = 0)
    {
        pending_reads = pending;
        reads = writes = fail_read = timer_waits = fail_write = 0;
        commands[0] = commands[1] = 0;
        startup                   = false;
    }

    hal_result send()
    {
        return ipi(
            VECTOR,
            ipi_delivery_mode::FIXED,
            ipi_destination_shorthand::NO_SHORTHAND,
            DESTINATION,
            ipi_trigger_mode::EDGE
        );
    }

    void check_error(hal_result result)
    {
        CHECK(!result && result.unwrap_error() == hal_error::NO_SUCH_ADDRESS);
        CHECK(timer_waits == 0);
    }
}

namespace a9n::hal::x86_64
{
    liba9n::result<uint32_t, hal_error> local_apic::read(uint32_t offset)
    {
        CHECK(offset == local_apic_offset::ICR_LOW);
        ++reads;
        if (reads == fail_read)
        {
            return hal_error::NO_SUCH_ADDRESS;
        }
        if (pending_reads != 0)
        {
            --pending_reads;
            return uint32_t { DELIVERY_PENDING };
        }
        return uint32_t { 0 };
    }

    hal_result local_apic::write(uint32_t offset, uint64_t value)
    {
        CHECK(pending_reads == 0); // The previous IPI must finish before either ICR write.
        if (writes % 2 == 0)
        {
            CHECK(offset == local_apic_offset::ICR_HIGH);
            CHECK(value == static_cast<uint32_t>(DESTINATION) << 24);
        }
        else
        {
            CHECK(offset == local_apic_offset::ICR_LOW);
            CHECK(writes / 2 < sizeof(commands) / sizeof(commands[0]));
            commands[writes / 2] = value;
        }
        ++writes;
        if (offset == fail_write)
        {
            return hal_error::NO_SUCH_ADDRESS;
        }
        if (offset == local_apic_offset::ICR_LOW)
        {
            pending_reads = 3; // Sending returns before this new IPI finishes delivery.
        }
        return {};
    }

    hal_result acpi_pm_timer::wait(uint32_t microseconds)
    {
        // A normal IPI may never enter a timed wait, even after many pending reads.
        CHECK(startup && microseconds == 100 && writes == 2);
        ++timer_waits;
        return {};
    }
}

namespace a9n::kernel::utility
{
    void logger::printh(const char *, ...)
    {
    }
}

int main()
{
    static_assert(local_apic_flag::ICR_DELIVERY_PENDING == DELIVERY_PENDING);

    const unsigned delays[] { 0, 1, 4096 };
    for (unsigned pending : delays)
    {
        reset(pending);
        CHECK(send());
        CHECK(reads == pending + 1 && writes == 2 && timer_waits == 0);
        CHECK(commands[0] == (VECTOR | (1u << 14)));
        CHECK(pending_reads == 3); // No post-send poll or wait.

        const unsigned previous_reads = reads;
        CHECK(send());
        CHECK(reads == previous_reads + 4 && writes == 4 && timer_waits == 0);
        CHECK(commands[1] == commands[0] && pending_reads == 3);
    }

    const unsigned failed_reads[] { 1, 3 };
    for (unsigned failed_read : failed_reads)
    {
        reset(4);
        fail_read = failed_read;
        check_error(send());
        CHECK(reads == failed_read && writes == 0);
    }

    const uint32_t offsets[] { local_apic_offset::ICR_HIGH, local_apic_offset::ICR_LOW };
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i)
    {
        reset();
        fail_write = offsets[i];
        check_error(send());
        CHECK(reads == 1 && writes == i + 1);
    }

    reset();
    startup = true;
    CHECK(ipi_init(DESTINATION));
    CHECK(writes == 4 && timer_waits == 1);
    CHECK(commands[0] == ((5u << 8) | (1u << 14) | (1u << 15)));
    CHECK(commands[1] == ((5u << 8) | (1u << 15)));

    reset();
    CHECK(ipi_startup(0x5000, DESTINATION));
    CHECK(writes == 2 && timer_waits == 0 && commands[0] == ((6u << 8) | (1u << 14) | 5u));

    std::puts("PASS: IPI pre-send readiness, no timed/post-send wait, MMIO errors and INIT/SIPI");
}
