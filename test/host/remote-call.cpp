#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>
#include <hal/interface/lock.hpp>
#include <kernel/process/lock.hpp>
#include <kernel/process/remote_call.hpp>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>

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
    thread_local a9n::word current_cpu;
    unsigned               calls, stop_polls, side_effect, expected_value;
    unsigned               ipis[4] {};
    bool worker_started, stop_worker, worker_has_lock, send_error, wait_before_error, callback_done;

    struct input
    {
        unsigned value;
        bool     fail;
    };

    a9n::hal::hal_result apply(void *argument)
    {
        CHECK(current_cpu == 1);
        const auto &data = *static_cast<input *>(argument);
        CHECK(data.value == __atomic_load_n(&expected_value, __ATOMIC_ACQUIRE));
        ++calls;
        side_effect = data.value;
        __atomic_store_n(&callback_done, true, __ATOMIC_RELEASE);
        if (data.fail)
        {
            return a9n::hal::hal_error::UNSUPPORTED;
        }
        return {};
    }

    void *lock_waiter(void *)
    {
        current_cpu = 1;
        __atomic_store_n(&worker_started, true, __ATOMIC_RELEASE);
        a9n::kernel::giant_lock.lock(); // Production contended loop services requests.
        __atomic_store_n(&worker_has_lock, true, __ATOMIC_RELEASE);
        a9n::kernel::giant_lock.unlock();
        // The eventual hardware IPI is allowed to be later than polling completion.
        while (!__atomic_load_n(&stop_worker, __ATOMIC_ACQUIRE))
        {
            a9n::kernel::service_remote_call();
            sched_yield();
        }
        return nullptr;
    }

    void *ipi_receiver(void *)
    {
        current_cpu = 1;
        __atomic_store_n(&worker_started, true, __ATOMIC_RELEASE);
        unsigned handled = 0;
        while (!__atomic_load_n(&stop_worker, __ATOMIC_ACQUIRE))
        {
            const auto queued = __atomic_load_n(&ipis[1], __ATOMIC_ACQUIRE);
            if (handled != queued)
            {
                ++handled;
                a9n::kernel::service_remote_call(); // Native IPI path: never acquires giant_lock.
            }
            sched_yield();
        }
        return nullptr;
    }

    void start(pthread_t &thread, void *(*worker)(void *))
    {
        worker_started = stop_worker = worker_has_lock = false;
        CHECK(pthread_create(&thread, nullptr, worker, nullptr) == 0);
        while (!__atomic_load_n(&worker_started, __ATOMIC_ACQUIRE))
        {
            sched_yield();
        }
    }

    void finish(pthread_t thread)
    {
        __atomic_store_n(&stop_worker, true, __ATOMIC_RELEASE);
        CHECK(pthread_join(thread, nullptr) == 0);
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
        return current_cpu;
    }

    uint32_t atomic_compare_exchange(volatile uint32_t *address, uint32_t expected, uint32_t desired)
    {
        __atomic_compare_exchange_n(address, &expected, desired, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
        return expected;
    }

    void atomic_store(volatile uint32_t *address, uint32_t value)
    {
        __atomic_store_n(address, value, __ATOMIC_RELEASE);
    }

    void spin_wait()
    {
        sched_yield();
    }

    hal_result send_ipi(ipi_type type, a9n::word cpu)
    {
        CHECK(type == ipi_type::REMOTE_CALL && cpu < 4);
        __atomic_fetch_add(&ipis[cpu], 1, __ATOMIC_RELEASE);
        if (wait_before_error)
        {
            while (!__atomic_load_n(&callback_done, __ATOMIC_ACQUIRE))
            {
                sched_yield();
            }
        }
        if (send_error)
        {
            return hal_error::TRY_AGAIN;
        }
        return {};
    }
}

namespace a9n::kernel
{
    void service_pending_stop_request(kernel_entry_type)
    {
        __atomic_fetch_add(&stop_polls, 1, __ATOMIC_RELAXED);
    }
}

int main()
{
    using namespace a9n;
    pthread_t thread;
    current_cpu = 0;
    kernel::giant_lock.lock();
    start(thread, lock_waiter);
    for (unsigned i = 1; i <= 10000; ++i)
    {
        __atomic_store_n(&expected_value, i, __ATOMIC_RELEASE);
        input argument { i, false };
        CHECK(kernel::call_on_cpu(1, apply, &argument));
        CHECK(side_effect == i);
        CHECK(!__atomic_load_n(&worker_has_lock, __ATOMIC_ACQUIRE));
    }
    CHECK(calls == 10000);
    CHECK(__atomic_load_n(&stop_polls, __ATOMIC_RELAXED) > 0);
    kernel::giant_lock.unlock();
    while (!__atomic_load_n(&worker_has_lock, __ATOMIC_ACQUIRE))
    {
        sched_yield();
    }
    const auto completed = calls;
    finish(thread);
    CHECK(calls == completed);

    // Publish/cancel on send failure. No old stack argument may execute later.
    send_error = true;
    input cancelled { 0, false };
    kernel::giant_lock.lock();
    CHECK(!kernel::call_on_cpu(1, apply, &cancelled));
    kernel::giant_lock.unlock();
    start(thread, ipi_receiver); // Includes the delayed/cancelled old IPI.
    send_error = false;
    kernel::giant_lock.lock();
    __atomic_store_n(&expected_value, 10001, __ATOMIC_RELEASE);
    input argument { 10001, true };
    auto  error = kernel::call_on_cpu(1, apply, &argument);
    CHECK(!error && error.unwrap_error() == hal::hal_error::UNSUPPORTED);
    CHECK(side_effect == 10001 && calls == completed + 1);

    // IPI reports failure after a waiter has already consumed the request.
    send_error = wait_before_error = true;
    __atomic_store_n(&callback_done, false, __ATOMIC_RELEASE);
    __atomic_store_n(&expected_value, 10002, __ATOMIC_RELEASE);
    argument = { 10002, false };
    CHECK(kernel::call_on_cpu(1, apply, &argument));
    CHECK(side_effect == 10002 && calls == completed + 2);
    CHECK(!kernel::call_on_cpu(4, apply, &argument));
    kernel::giant_lock.unlock();
    finish(thread);
    puts(
        "PASS: synchronous Native remote calls, real giant-lock wait, ordering, delayed IPIs and "
        "send-failure lifetime"
    );
}
