#ifndef HAL_CONTEXT_SWITCH_HPP
#define HAL_CONTEXT_SWITCH_HPP

#include <kernel/process/process.hpp>

#include <kernel/types.hpp>

#include <hal/hal_result.hpp>

namespace a9n::hal
{
    enum class register_type
    {
        INSTRUCTION_POINTER,
        STACK_POINTER,
        THREAD_LOCAL_BASE, // TODO: implement this
    };

    enum cpu_mode
    {
        KERNEL,
        USER,
        IDLE, // specific
        VM    // TODO: remove this
    };

    hal_result
        switch_context(a9n::kernel::process &preview_process, a9n::kernel::process &next_process);
    hal_result        restore_context(cpu_mode current_mode);
    [[noreturn]] void idle(void);
    hal_result        init_hardware_context(cpu_mode mode, a9n::kernel::hardware_context &context);
    hal_result        init_floating_context(a9n::kernel::floating_context &context);

    // Native operations on this CPU. The Kernel selects the banks and ensures
    // floating access is enabled before invoking state instructions.
    hal_result switch_floating_context(
        a9n::kernel::floating_context &previous, a9n::kernel::floating_context &next
    );
    hal_result restore_floating_context(a9n::kernel::floating_context &context);

    // Controls this CPU's access for the selected process. Does not mutate
    // use_fpu, transfer banks, schedule, or dispatch a remote call.
    hal_result configure_floating_context(a9n::kernel::process &target, bool use_fpu);

    // The syscall has not been executed, or its fault IPC was cancelled.
    // Called only on a stopped context; ordinary entry/return paths do not use it.
    void restart_syscall(a9n::kernel::process &target);

    liba9n::result<a9n::word, hal_error>
        get_message_register(const a9n::kernel::process &target_process, a9n::word index);

    liba9n::result<a9n::word, hal_error>
        get_general_register(const a9n::kernel::process &target_process, register_type type);

    hal_result
        configure_message_register(a9n::kernel::process &target_process, a9n::word index, a9n::word value);

    hal_result configure_general_register(
        a9n::kernel::process &target_process,
        register_type         type,
        a9n::word             value
    );

    bool is_valid_user_address(a9n::virtual_address address);
}

#endif
