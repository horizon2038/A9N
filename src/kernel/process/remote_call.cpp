#include <kernel/process/remote_call.hpp>
#include <kernel/process/cpu.hpp>

#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>
#include <hal/interface/lock.hpp>
#include <kernel/config.hpp>

namespace a9n::kernel
{
    namespace
    {
        enum request_state : uint8_t
        {
            REQUEST_IDLE,
            REQUEST_PENDING,
            REQUEST_RUNNING,
            REQUEST_COMPLETE
        };

        // One issuer at a time, serialized by giant_lock. No allocation or queue.
        struct
        {
            hal::remote_operation operation { nullptr };
            void                 *argument { nullptr };
            hal::hal_result       result {};
            uint8_t               state[CPU_COUNT_MAX] {};
        } request;
    }

    void service_remote_call()
    {
        hal::current_core_number().and_then(
            [](a9n::word cpu) -> hal::hal_result
            {
                if (cpu >= CPU_COUNT_MAX)
                {
                    return {};
                }
                uint8_t expected = REQUEST_PENDING;
                if (__atomic_load_n(&request.state[cpu], __ATOMIC_ACQUIRE) == REQUEST_PENDING
                    && __atomic_compare_exchange_n(
                        &request.state[cpu],
                        &expected,
                        REQUEST_RUNNING,
                        false,
                        __ATOMIC_ACQUIRE,
                        __ATOMIC_RELAXED
                    ))
                {
                    request.result = request.operation(request.argument);
                    __atomic_store_n(&request.state[cpu], REQUEST_COMPLETE, __ATOMIC_RELEASE);
                }
                return {};
            }
        );
    }

    hal::hal_result call_on_cpu(a9n::word cpu, hal::remote_operation operation, void *argument)
    {
        auto invoke = [&](a9n::word current) -> hal::hal_result
        {
            if (cpu >= hal::core_count() || cpu >= CPU_COUNT_MAX
                || (!SMP_ENABLED && cpu != current))
            {
                return hal::hal_error::ILLEGAL_ARGUMENT;
            }
            if (cpu == current)
            {
                return operation(argument);
            }
            request.operation = operation;
            request.argument  = argument;
            __atomic_store_n(&request.state[cpu], REQUEST_PENDING, __ATOMIC_RELEASE);
            auto sent = hal::send_ipi(hal::ipi_type::REMOTE_CALL, cpu);
            if (!sent)
            {
                uint8_t expected = REQUEST_PENDING;
                if (__atomic_compare_exchange_n(
                        &request.state[cpu],
                        &expected,
                        REQUEST_IDLE,
                        false,
                        __ATOMIC_ACQ_REL,
                        __ATOMIC_ACQUIRE
                    ))
                {
                    return sent;
                }
                // A lock waiter already claimed it. Its argument must stay alive.
            }
            while (__atomic_load_n(&request.state[cpu], __ATOMIC_ACQUIRE) != REQUEST_COMPLETE)
            {
                hal::spin_wait();
            }
            auto result = request.result;
            __atomic_store_n(&request.state[cpu], REQUEST_IDLE, __ATOMIC_RELEASE);
            return result;
        };
        return hal::current_core_number().and_then(invoke);
    }
}
