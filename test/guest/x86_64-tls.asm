; x86_64 Init image. Two PCBs on the BSP share a root node and address space.
; Build with NASM and doc/a9n-manual/examples/x86_64-hello/link.ld.
bits 64
default rel
extern __init_info_start, __init_ipc_buffer_start, __init_stack_end
global _start

%define SLOT(i) ((8 << 56) | ((i) << 48))
%define MR(i) [__init_ipc_buffer_start + (i) * 8]
%define SELF SLOT(1)
%define ROOT SLOT(3)
%define SERVER SLOT(16)
%define PORT SLOT(17)
%define REMOTE SLOT(18)
%define ROUNDS 10000
%define BATCHES 9
%ifndef USE_FPU
    %define USE_FPU 1
%endif

%macro invoke 2
    mov rdi, %1
    mov esi, %2
    mov rax, -1
    syscall
    cmp rdi, 1
    jne cap_error
%endmacro

%macro convert 2
    mov edx, %1
    xor r8d, r8d
    mov r9d, 1
    mov r10, ROOT
    mov r12d, %2
    invoke rbx, 0
%endmacro

%macro timestamp 0
    lfence
    rdtsc
    lfence
    shl rdx, 32
    or rax, rdx
%endmacro

section .text.entry progbits alloc exec nowrite
_start:
    lea rsp, [__init_stack_end]
    lea rsi, [start_msg]
    call puts
    ; Locate an ordinary generic in the InitInfo array, rooted at slot 7.
    xor ebx, ebx
    lea rax, [__init_info_start + 149 * 8]
.generic:
    cmp rbx, [__init_info_start + 405 * 8]
    jae cap_error
    cmp byte [rax + 9], 0
    jne .next
    cmp byte [rax + 8], 17
    jae .found
.next:
    add rax, 16
    inc ebx
    jmp .generic
.found:
    shl rbx, 41
    mov rax, (15 << 56) | (7 << 48)
    or rbx, rax
    convert 7, 16                    ; PCB
    convert 8, 17                    ; IPC port
    convert 7, 18                    ; optional second CPU
    mov edx, 1 << 10
    mov qword MR(13), USE_FPU
    invoke SELF, 1
    mov edx, 0x567                   ; AS, root, IPC buffer, IP, SP, priority, FPU
    mov r8, SLOT(2)
    mov r9, ROOT
    mov r10, SLOT(6)                 ; server uses only register-backed messages
    lea r14, [server]
    lea r15, [server_stack_top]
    mov qword MR(11), 31
    mov qword MR(13), USE_FPU
    invoke SERVER, 1
    invoke SERVER, 4

    ; Warm up, then time complete CALL + REPLY_RECEIVE pairs. No serial
    ; output and no user FSGSBASE instructions in the measured loop.
    mov ebx, 1000
    call ping
    mov dword [batches], BATCHES
.batch:
    mov ebx, ROUNDS
    timestamp
    mov rbp, rax
    call ping
    timestamp
    sub rax, rbp
    mov rbx, rax
    lea rsi, [ticks_msg]
    call puts
    call hex
    dec dword [batches]
    jnz .batch

    ; Now change both bases in each process before crossing the IPC path.
    mov ebx, 128
    mov byte [check_tls], 1
.test:
    lea eax, [rbx + 0x11110000]
    wrfsbase rax
    lea eax, [rbx + 0x22220000]
    wrgsbase rax
    mov edx, 1
    invoke PORT, 3
    rdfsbase rax
    lea ecx, [rbx + 0x11110000]
    cmp rax, rcx
    jne tls_error
    rdgsbase rax
    lea ecx, [rbx + 0x22220000]
    cmp rax, rcx
    jne tls_error
    dec ebx
    jnz .test

    ; A non-switching syscall must not replay stale PCB values.
    mov eax, 0x33330000
    wrfsbase rax
    mov eax, 0x44440000
    wrgsbase rax
    mov edi, '.'
    mov rax, -3
    syscall
    mov rax, -2                     ; YIELD with no other runnable process
    syscall
    rdfsbase rax
    cmp rax, 0x33330000
    jne tls_error
    rdgsbase rax
    cmp rax, 0x44440000
    jne tls_error
    ; Reply MR3..MR9 overwrite these seven registers. Their original values
    ; must already be in the buffer when returning a self-read.
    mov r8d,  0x108
    mov r9d,  0x109
    mov r10d, 0x110
    mov r12d, 0x112
    mov r13d, 0x113
    mov r14d, 0x114
    mov r15d, 0x115
    mov edx, 22
    invoke SELF, 2                   ; READ_REGISTER
    cmp qword MR(10), 0x108
    jne tls_error
    cmp qword MR(11), 0x109
    jne tls_error
    cmp qword MR(12), 0x110
    jne tls_error
    cmp qword MR(14), 0x112
    jne tls_error
    cmp qword MR(15), 0x113
    jne tls_error
    cmp qword MR(16), 0x114
    jne tls_error
    cmp qword MR(17), 0x115
    jne tls_error
    cmp qword MR(23), 0x44440000
    jne tls_error
    cmp qword MR(24), 0x33330000
    jne tls_error
    ; A canonical upper-half GS base must be rejected by PCB WRITE_REGISTER.
    mov rax, 0xffff800000000000
    mov MR(23), rax
    mov edx, 21
    mov rdi, SERVER
    mov esi, 3
    mov rax, -1
    syscall
    test rdi, rdi
    jnz tls_error
    cmp rsi, 4                       ; INVALID_ARGUMENT
    jne tls_error
    mov edx, 1 << 7
    mov qword MR(10), 0x55550000
    invoke SELF, 1                   ; CONFIGURE GS only
    rdgsbase rax
    cmp rax, 0x55550000
    jne tls_error
    rdfsbase rax
    cmp rax, 0x33330000
    jne tls_error
    ; Invalid kernel calls send a snapshot to the resolver before switching.
    mov edx, 1 << 4
    mov r13, PORT
    invoke SELF, 1
    mov byte [check_tls], 2
    mov eax, 0x12340000
    wrfsbase rax
    mov eax, 0x56780000
    wrgsbase rax
    mov eax, 1234
    syscall
    cmp byte [fault_seen], 1
    jne tls_error
    rdgsbase rax
    cmp rax, 0x56780000
    jne tls_error
    rdfsbase rax
    cmp rax, 0x12340000
    jne tls_error
    cmp qword [__init_info_start + 19 * 8], 2
    jb .pass
    ; Read and change a process running in userspace on another CPU.
    mov edx, 0x367
    mov r8, SLOT(2)
    mov r9, ROOT
    mov r10, SLOT(6)
    lea r14, [remote]
    lea r15, [remote_stack_top]
    mov qword MR(11), 31
    mov qword MR(12), 1
    invoke REMOTE, 1
    invoke REMOTE, 4
.wait:
    pause
    cmp byte [ready], 1
    jne .wait
    mov edx, 22
    invoke REMOTE, 2
    cmp qword MR(23), 0x11112222
    jne tls_error
    cmp qword MR(24), 0x33334444
    jne tls_error
    mov edx, 1 << 7
    mov qword MR(10), 0x55556666
    invoke REMOTE, 1
    mov byte [ready], 2
.wait_ack:
    pause
    cmp byte [ready], 3
    jne .wait_ack
    lea rsi, [smp_msg]
    call puts
.pass:
    lea rsi, [pass_msg]
    jmp done

ping:
    mov edx, 1
    invoke PORT, 3
    dec ebx
    jnz ping
    ret

server:
    mov edx, 1
    invoke PORT, 2
.reply:
    mov edx, 1
    invoke PORT, 5
    cmp byte [check_tls], 0
    je .reply
    cmp byte [check_tls], 2
    je .fault
    mov eax, 0x66660000
    wrfsbase rax
    mov eax, 0x77770000
    wrgsbase rax
    mov edx, 1
    invoke PORT, 5
    rdfsbase rax
    cmp rax, 0x66660000
    jne tls_error
    rdgsbase rax
    cmp rax, 0x77770000
    jne tls_error
    jmp .reply
.fault:
    cmp r9, 5                        ; INVALID_KERNEL_CALL
    jne tls_error
    cmp r12, 1234
    jne tls_error
    cmp qword MR(27), 0x56780000
    jne tls_error
    cmp qword MR(28), 0x12340000
    jne tls_error
    mov byte [fault_seen], 1
    jmp .reply

remote:
    mov eax, 0x11112222
    wrgsbase rax
    mov eax, 0x33334444
    wrfsbase rax
    mov byte [ready], 1
.wait:
    pause
    cmp byte [ready], 2
    jne .wait
    rdgsbase rax
    cmp rax, 0x55556666
    jne tls_error
    rdfsbase rax
    cmp rax, 0x33334444
    jne tls_error
    mov byte [ready], 3
    jmp done.idle

cap_error:
    mov rbx, rsi
    lea rsi, [cap_msg]
    call puts
    call hex
tls_error:
    lea rsi, [fail_msg]
done:
    call puts
.idle:
    mov rax, -2
    syscall
    jmp .idle

puts:
    lodsb
    test al, al
    jz .end
    movzx edi, al
    mov rax, -3
    syscall
    jmp puts
.end:
    ret

hex:
    mov ebp, 16
.digit:
    rol rbx, 4
    mov edi, ebx
    and edi, 15
    movzx edi, byte [digits + rdi]
    mov rax, -3
    syscall
    dec ebp
    jnz .digit
    lea rsi, [newline]
    jmp puts

section .rodata
digits: db '0123456789abcdef'
newline: db 13, 10, 0
start_msg: db 'TLS init', 13, 10, 0
ticks_msg: db 'IPC ticks/10000: ', 0
cap_msg: db 'Capability error: ', 0
fail_msg: db 'TLS FAIL', 13, 10, 0
pass_msg: db 'TLS PASS', 13, 10, 0
smp_msg: db 'Remote TLS OK', 13, 10, 0

section .bss
alignb 16
resb 4096
server_stack_top:
resb 4096
remote_stack_top:
batches: resd 1
check_tls: resb 1
fault_seen: resb 1
ready: resb 1
