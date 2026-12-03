#ifndef HAL_x86_64_APIC_HPP
#define HAL_x86_64_APIC_HPP

#include <kernel/interrupt/interrupt.hpp>
#include <kernel/types.hpp>

#include <hal/hal_result.hpp>
#include <hal/x86_64/platform/acpi.hpp>
#include <liba9n/common/not_null.hpp>

namespace a9n::hal::x86_64
{
    // Local APIC
    namespace local_apic_offset
    {
        inline constexpr uint32_t ID_REGISTER             = 0x020;
        inline constexpr uint32_t VERSION                 = 0x030;
        inline constexpr uint32_t TASK_PRIORITY           = 0x080;
        inline constexpr uint32_t ARBITRATION_PRIORITY    = 0x090;
        inline constexpr uint32_t PROCESSOR_PRIORITY      = 0x0A0;
        inline constexpr uint32_t END_OF_INTERRUPT        = 0x0B0;
        inline constexpr uint32_t LOGICAL_DESITINATION    = 0x0D0;
        inline constexpr uint32_t DESTINATION_FORMAT      = 0x0E0;
        inline constexpr uint32_t SPURIOUS_INTERRUPT      = 0x0F0;
        inline constexpr uint32_t IN_SERVICE              = 0x100;
        inline constexpr uint32_t INTERRUPT_REQUEST       = 0x200;
        inline constexpr uint32_t ICR_LOW                 = 0x300;
        inline constexpr uint32_t ICR_HIGH                = 0x310;
        inline constexpr uint32_t LVT_TIMER               = 0x320;
        inline constexpr uint32_t LVT_THERMAL_SENSOR      = 0x330;
        inline constexpr uint32_t LVT_PERFORMANCE_COUNTER = 0x340;
        inline constexpr uint32_t LVT_LINT_0              = 0x350;
        inline constexpr uint32_t LVT_LINT_1              = 0x360;
        inline constexpr uint32_t LVT_ERROR               = 0x370;
        inline constexpr uint32_t TIMER_INIT_COUNT        = 0x380;
        inline constexpr uint32_t TIMER_CURRENT_COUNT     = 0x390;
        inline constexpr uint32_t TIMER_DIVIDE            = 0x3E0;
    }

    namespace local_apic_flag
    {
        inline constexpr uint32_t APIC_ENABLE          = 1 << 11;
        inline constexpr uint32_t ICR_DELIVERY_PENDING = 1 << 12;
    }

    // IO APIC
    namespace io_apic_address
    {
        inline constexpr uint32_t IO_REGISTER_SELECT = 0xfec00000;
        inline constexpr uint32_t IO_REGISTER_WINDOW = 0xfec00010;
    }

    namespace io_apic_offset
    {
        inline constexpr uint8_t REGISTER_SELECT = 0x00;
        inline constexpr uint8_t REGISTER_WINDOW = 0x10;
    }

    namespace io_apic_register_index
    {
        inline constexpr uint8_t ID                   = 0x00;
        inline constexpr uint8_t VERSION              = 0x01;
        inline constexpr uint8_t ARBITRATION_PRIORITY = 0x02;
        inline constexpr uint8_t REDIRECTION_TABLE    = 0x10;
    }

    class io_apic
    {
      public:
        hal_result init(const madt_io_apic &entry);
        bool       owns(a9n::word gsi) const;
        hal_result route(
            a9n::word                 gsi,
            uint8_t                   vector,
            uint8_t                   destination,
            a9n::kernel::irq_trigger  trigger,
            a9n::kernel::irq_polarity polarity
        );
        hal_result                      mask(a9n::word gsi, bool masked);
        liba9n::result<bool, hal_error> delivery_pending(a9n::word gsi);
        liba9n::result<uint32_t, hal_error> input_configuration(a9n::word gsi);

        liba9n::result<uint32_t, hal_error> read(uint32_t io_apic_register);
        hal_result                          write(uint32_t io_apic_register, uint32_t value);

      private:
        uint32_t base_address;
        uint32_t global_interrupt_base;
        uint32_t redirection_count { 0 };

        volatile uint32_t *register_select;
        volatile uint32_t *window;

        hal_result configure_registers();
        hal_result configure_entry(uint8_t irq_number, uint64_t entry);

        enum DELIVERY_MODE : uint8_t
        {
            FIXED                       = 0b000,
            LOWEST_PRIORITY             = 0b001,
            SYSTEM_MANAGEMENT_INTERRUPT = 0b010,
            NON_MASKABLE_INTERRUPT      = 0b100,
            INIT                        = 0b101,
            EXTERNAL_INTERRUPT          = 0b111,
        };

        enum DESTINATION_MODE : bool
        {
            PHYSICAL = false,
            LOGICAL  = true,
        };

        enum DELIVERY_STATUS : bool
        {
            IDLE = false,
            PENDING,
        };

        enum PIN_POLARITY : bool
        {
            ACTIVE_HIGH = false,
            ACTIVE_LOW,
        };

        enum TRIGGER_MODE : bool
        {
            EDGE = false,
            LEVEL,
        };

        enum MASK : bool
        {
            UNMASKED = false,
            MASKED   = true,
        };

        inline constexpr uint64_t make_redirect_entry(
            uint8_t          vector,
            DELIVERY_MODE    delivery_mode,
            DESTINATION_MODE destination_mode,
            DELIVERY_STATUS  delivery_status,
            PIN_POLARITY     pin_polarity,
            TRIGGER_MODE     trigger_mode,
            MASK             mask,
            uint8_t          destination
        )
        {
            return (static_cast<uint64_t>(vector) << 0) | (static_cast<uint64_t>(delivery_mode) << 8)
                 | (static_cast<uint64_t>(destination_mode) << 11)
                 | (static_cast<uint64_t>(delivery_status) << 12)
                 | (static_cast<uint64_t>(pin_polarity) << 13)
                 | (static_cast<uint64_t>(trigger_mode) << 15) | (static_cast<uint64_t>(mask) << 16)
                 | (static_cast<uint64_t>(destination) << 56);
        }
    };

    hal_result                                           initialize_io_apics(madt *table);
    liba9n::result<liba9n::not_null<io_apic>, hal_error> find_io_apic(a9n::word gsi);

    class local_apic
    {
      public:
        hal_result init();

        liba9n::result<uint32_t, hal_error> read(uint32_t offset);
        liba9n::result<uint8_t, hal_error>  id();
        hal_result                          write(uint32_t offset, uint64_t value);

        hal_result end_of_interrupt();

      private:
        volatile uint32_t *base;
    };

    // WARN: global
    inline local_apic local_apic_core {};

}

#endif
