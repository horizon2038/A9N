#ifndef A9N_HAL_INTERRUPT_BINDING_HPP
#define A9N_HAL_INTERRUPT_BINDING_HPP

#include <hal/arch/arch_types.hpp>
#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>

namespace a9n::hal::detail
{
    enum class binding_state : uint8_t
    {
        FREE,
        BOUND,
        CLOSING
    };

    struct interrupt_binding
    {
        a9n::word     irq { 0 };
        a9n::word     cpu { 0 };
        a9n::word     receive { 0 };
        irq_trigger   trigger { irq_trigger::KEEP };
        irq_polarity  polarity { irq_polarity::KEEP };
        binding_state state { binding_state::FREE };
    };

    inline interrupt_binding bindings[kernel::IRQ_PORT_COUNT_MAX] {};
    // Native CPU/receiver map belongs to HAL, not the common Kernel.
    inline uint16_t           receivers[kernel::CPU_COUNT_MAX][IRQ_NUMBER_MAX] {};
    inline constexpr uint16_t QUARANTINED = UINT16_MAX;

    inline interrupt_binding *find_binding(a9n::word irq, a9n::word cpu)
    {
        for (auto &binding : bindings)
        {
            if (binding.state != binding_state::FREE && binding.irq == irq && binding.cpu == cpu)
            {
                return &binding;
            }
        }
        return nullptr;
    }

    inline interrupt_binding *receive_binding(a9n::word cpu, a9n::word receive)
    {
        if (cpu >= kernel::CPU_COUNT_MAX || receive >= IRQ_NUMBER_MAX)
        {
            return nullptr;
        }
        const auto index = receivers[cpu][receive];
        if (index == 0 || index == QUARANTINED)
        {
            return nullptr;
        }
        return &bindings[index - 1];
    }

    inline void publish_binding(interrupt_binding &binding)
    {
        receivers[binding.cpu][binding.receive] = static_cast<uint16_t>(&binding - bindings + 1);
        binding.state                           = binding_state::BOUND;
    }
}

#endif
