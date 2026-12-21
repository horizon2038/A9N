# Floating-point access and switching

```sh
sh test/host/run-floating-configuration.sh
sh test/host/run-floating-switch-codegen.sh
sh test/host/run-pcb-lifecycle.sh
SANITIZE=1 sh test/host/run-pending-receive.sh
```

The configuration suite executes the production Kernel owner policy and configuration dispatcher
with modeled CPU-local floating banks and synchronous CPU calls. It checks
owner retention across disabled processes, same-owner returns without copies,
replacement of the recorded owner rather than the outgoing process, permission
changes, owner release before migration/reuse, failure rollback and 5,000 mixed
switches. The PCB and IPC suites cover
USE_FPU (bit 10 / MR13), revoke/reset and FPU_UNAVAILABLE (reason 8) delivery to
the resolver without automatically granting floating access. Failed release
retains the owner and prevents affinity changes or PCB reinitialization.

The code-generation suite compiles the production Kernel switching policy for
x86_64 and AArch64. Disabled-to-disabled and already-active same-owner switches
call no HAL operation. Entering or leaving a retained owner changes only access
permissions. A different owner triggers the two-context HAL primitive; the
first owner needs only restore. The SMP reclamation suite also exercises live
owner retirement through the production stop mailbox, giant-lock waiter and
synchronous Remote Call transport on two host threads.
Hardware traps, privileged state transitions and real register
isolation still require QEMU or physical-machine validation. Host models and
object-code checks do not execute those operations.

Keeping a live bank behind a disabled FPU is not a speculative-execution
confidentiality guarantee on affected Intel CPUs; see
[Intel SA-00145](https://www.intel.com/content/www/us/en/security-center/advisory/intel-sa-00145.html).

# x86_64 boot direct map

```sh
SANITIZE=1 sh test/host/run-boot-direct-map.sh
```

Runs the production boot page-table initializer against guarded storage. It
checks both CPUID.PDPE1GB branches, every populated PDPT/PDE entry, the temporary
low alias, unchanged page attributes, the former 16-GiB boundary, the observed
high-RAM allocations and the final byte below the 512-GiB physical-address limit.
With 1-GiB pages, the full PDPT maps that range without touching or enlarging the
reserved page directories. CPUs without that feature retain the existing 16-GiB
2-MiB-page fallback. Kernel image size, public interfaces and memory attributes
are unchanged; high-RAM Kernel objects require a CPU supporting 1-GiB pages.

# IRQ routing (A9N 0.4.0)

```sh
sh test/host/run-x86-ipi.sh
SANITIZE=1 sh test/host/run-irq-routing.sh
SANITIZE=1 sh test/host/run-external-irq.sh
SANITIZE=1 sh test/host/run-timer-irq.sh
sh test/host/run-x86-irq-route.sh
sh test/host/run-aarch64-irq-route.sh
sh test/host/run-remote-call.sh
SANITIZERS=thread sh test/host/run-remote-call.sh
```

The x86 IPI suite executes the production send path with modeled LAPIC MMIO.
It checks readiness before either ICR write, back-to-back sends, immediate
return after command submission, no timed wait even after 4,096 pending reads,
read/write error propagation and unchanged INIT/SIPI commands. Apple Silicon
hosts need Rosetta to execute this x86_64 suite. Runtime delivery waits only on
the hardware status, without a timeout or polling budget; an APIC that never
completes delivery therefore leaves the sender waiting. Remote-call completion
remains a separate synchronization operation.

The Kernel suites execute production IRQ ownership, Region/Port operations,
Notification state and the common dispatcher with SMP on/off. They cover the
six-word MAKE_PORT ABI (MR2..MR7), four-word GET_INFO, independent KEEP values,
invalid attributes, SHARED/PER_CPU identity, failure rollback, pending replay,
Notification unlink/reconnect, caller-driven reclamation and revoked capability aliases.
The bounded IRQ_PORT_COUNT_MAX pool retains the shared capability object and
slot.data record index. The existing revoke callback invalidates every peer Slot
after detach succeeds and before releasing its record; no generation counter or extra lifecycle callback is
needed. Tests use production Node reclamation for REVOKE and final REMOVE,
including revocation through the first, middle and last alias, attenuated aliases,
record reuse, copying/moving revoked Slots and unrelated IRQ owners. Real Node
REVOKE/REMOVE calls retain retry authority on HAL or Notification cleanup failures,
propagate TRY_AGAIN through ancestors, reject ACK through closing aliases and do
not retry releases during unrelated allocations. Permanent errors remain errors.
A chained irq_owner lookup distinguishes
ownership from delivery CPU without a CPU-by-logical-IRQ array. irq_owner.affinity
is the ownership CPU for PER_CPU, or CPU_COUNT_MAX for SHARED; target_cpu separately
stores the delivery CPU.

The four HAL operations are get_interrupt_scope, bind_interrupt,
mask_interrupt and unbind_interrupt. mask_interrupt(irq, cpu, true) masks the
input; false unmasks it. mask_interrupt_all(masked) controls the current CPU's
interrupt enable state, not every CPU or every controller input.
Native CPU/receiver lookup belongs to HAL.
Native entry and the common dispatcher execute under one giant-lock scope;
entry masks/completes before a notified driver can run. Notification delivery
starts only with ACK. Unlink closes logical delivery but retains ownership.
Unfinished releases keep ownership and return TRY_AGAIN. Only an explicit retry
of REVOKE or the final REMOVE advances cleanup; Timer/IPI and allocation do not
service a reclamation list. Closing Ports cannot resume Notification delivery.
MAKE_PORT performs fallible validation and HAL binding before infallible Slot
publication, so it needs no detached-record rollback queue.

The x86 suite runs production routing with modeled IOAPIC/LAPIC access. It covers
multiple controllers, non-identity CPU/APIC IDs, all nine KEEP/EDGE/LEVEL and
KEEP/HIGH/LOW combinations, stable masks, Native conflicts, IRR/Remote-IRR drain,
and MSI isolation without IOAPIC writes. Level-triggered lines cannot share a
vector across CPUs because IOAPIC broadcast EOI matches the vector.
The AArch64 suite runs production PPI/SPI binding with substituted platform
operations. It checks banked PPI context, synchronous mask/unmask, direct shared-SPI
control, KEEP forwarding, rejected polarity, rollback and pending release.
It does not execute actual GIC MMIO or AArch64 exception entry on the host.

Remote-call request management and lock coordination live in kernel/process;
HAL retains IPI operations and the Native callbacks. The remote-call suite uses
the production transport and contended giant-lock
loop with two host threads. A waiter completes 10,000 operations while the issuer
holds the lock. It checks applied-before-return semantics, memory publication,
late IPI no-ops, cancellation before claim, send failure after claim, native
errors and continued stop-request polling. The callback never acquires the lock.
The default run uses AddressSanitizer and UndefinedBehaviorSanitizer; the separate
thread run uses ThreadSanitizer. Neither is a hardware memory-model proof or a
physical-machine latency benchmark.

PC99 predefines MSI logical resources as (1 << 32) + vector, vector 0x30..0xef,
per CPU. Platform boot information arch_info[16] supplies the CPU count and
arch_info[17 + CPU] the physical APIC ID. Alpha selects a free logical resource;
the user Driver derives message address/data. WORD_MAX is only a Nanami service
request, never a Kernel IRQ number. IOAPIC registers belong exclusively to HAL;
PCI/MSI configuration belongs exclusively to the user Driver.
The current API cannot convey a device-specific stop/drain proof. Every released
MSI receiver is therefore quarantined until reboot, even before its first ACK.
Line allocation also respects this quarantine. Failed HAL binds publish no
binding; this conservative final-release policy is not a dynamic MSI allocator.

Nanami's tests/network/qemu-http.py --machine q35 --hpet-msi --gui-checks exercises
MSI, USB IRQs, DHCP and HTTP. NANAMI_TIMER_IRQ_CPU=0 routes HPET IRQs to CPU 0
while leaving the Timer Driver's scheduling affinity unchanged. Host models and
QEMU do not replace physical I219/I211, IOAPIC or GIC hardware validation.

# Physical page zero regression tests

From the A9N repository root:

```sh
sh test/host/run-frame-zero.sh
SANITIZE=1 sh test/host/run-frame-zero.sh
```

Both runs compile and execute the production x86_64 and AArch64 memory managers
on the host, plus production Generic allocation arithmetic and Frame capability
configuration. Only the physical-to-host pointer translation, privileged register
access/TLB effects, and unused logging/message-register effects are substituted.
The production PTE layouts, page-table traversal and mapping operations are used.

Coverage includes a 4 GiB Generic starting at PA 0, normal/device Frame metadata,
4 KiB/2 MiB/1 GiB mappings of PA 0 at a nonzero VA, unmap/remap, TLB invalidation,
read-only/non-executable permissions, and rejection of invalid sizes, alignment
and duplicate mappings. No host memory at address zero is accessed.

These tests do not replace booting the kernel on actual hardware.

# IPC fastpath isolation

```sh
sh test/host/run-ipc-codegen.sh
IPC_FASTPATH_ONLY=1 sh test/host/run-ipc-codegen.sh
sh test/host/run-ipc-fastpath-benchmark.sh
```

The code-generation test compiles baseline (`BASELINE_REF`, default `HEAD`) and
current production IPC, Notification, Node lookup and syscall-entry translation
units with the same LLVM toolchain. It requires byte-identical IPC, Notification
and syscall-entry object files for x86_64 and AArch64, SMP on/off, O2 and O3.
Node REVOKE/REMOVE intentionally changed to propagate TRY_AGAIN; its three lookup
methods are checked separately for identical machine code and relocations.
Temporary sources and objects are removed on exit. This checks code generation, not final-LTO
placement, physical-machine cache effects or giant-lock contention.

When intentionally changing fault replies, use `IPC_FASTPATH_ONLY=1` to compare
the code and relocations of IPC execute, CALL, REPLY_RECEIVE, transfer_message
and transfer_direct_message separately. The default still rejects any change
to the whole IPC object. Neither variant measures the HAL or assembly entry
and return paths; use the [x86_64 guest test](../guest/README.md) for those.

The host benchmark exercises real IPC CALL/Reply-Receive code with substituted
HAL and scheduling effects. Its timings are not hardware syscall latencies.

# Capability reclamation and lookup hot-path regressions

## Batched address-space mapping

`sh test/host/run-address-space-maps.sh` runs production MAP_RANGE/UNMAP_RANGE, Node lookup and
x86_64/AArch64 page-table code with ASan/UBSan, with SMP enabled and disabled.
Only privileged effects and message-register/IPI transport are substituted.
It checks empty and 512-Frame batches, partial validation/HAL failures, Node
bounds, mixed Frame sizes and Frame/PageTable ranges, consecutive PageTable
mapping/removal at each supported depth, inactive local roots and shootdown-send
failures.
An updated batch performs one local invalidation when active and sends at most
one IPI per remote owner; zero completed Frames cause neither. Partial batches
flush their updated prefix before returning its completed count. AArch64 also
publishes descriptors before remote shootdown when the local root is inactive.
These counters check batching and ordering, not hardware latency or remote ACKs.

## Capability lookup and reclamation

```sh
sh test/host/run-capability-reclamation.sh
sh test/host/run-smp-reclamation.sh
sh test/host/run-capability-lookup-codegen.sh
```

The reclamation tests use the production Node implementation with AddressSanitizer
and UndefinedBehaviorSanitizer. They cover sibling aliases, slot-local identity,
weak-capability removal, Node containment/cycles, failed cleanup and retry, and
Node construction/descriptor traversal. Active Node finalizers are tracked
on a giant-lock-protected stack chain; lookup fields and the 32-byte Node layout
are unchanged. An internal lookup during a failing or successful finalizer
verifies that reclamation state does not alter lookup geometry.

Dependency traversal and Slot removal are implemented by the Node layer in
`capability_node_reclamation.cpp`; the existing Slot methods only forward to it.
Each Object's `revoke` owns its own teardown. There is no `prepare_revoke` hook or
global process-preparation pass. Descendants are reclaimed independently before
their parent callback, so failed cleanup prevents the parent Generic's allocator
reset. Tests check this postorder and retained dependency links on failure.
Slot size is also constrained to eight words by a production `static_assert`.

`last_alias_in_group` names the shared alias-boundary walk used by child lookup,
insertion and revocation. Slot removal spells out active-cycle, empty-Slot,
remaining-alias and final-alias cases, sharing only the unlink/reset step.
Regressions also exercise both const/mutable alias lookup and empty linked-Slot
removal without disturbing neighboring Slots or finalizing their Objects.

Node geometry checks run at construction/configuration. Invalid Nodes cannot be
published; lookup assumes a valid Node with configured Slot storage. Public
`retrieve_slot` checks index bounds. Internal `lookup_slot` extracts a radix-masked
index and calls the private, nonvirtual `retrieve_slot_unchecked` without repeating
the bounds check. Host regressions check interface bounds, rejection of invalid
Nodes at publication and the helper's private visibility. `traverse_slot` retains its original `.and_then`
chain for termination and recursive lookup, without a per-Node reclamation flag
mask or new depth-validation branch.
Descriptors must supply a valid depth for each traversed Node, as in the
original lookup contract.

The code-generation check exports `BASELINE_REF` (default: `HEAD`) into an
isolated temporary directory, compiles baseline and current production Node
code for both architectures at O2/O3, retains their disassembly, and rejects
increases in static instruction or conditional-branch counts in `traverse_slot`
and `lookup_slot`. Like the production toolchains, its default compiler and
disassembler come from `llvm-config --bindir`; `CODEGEN_CXX` and `LLVM_OBJDUMP`
can override them.

These are translation-unit code-generation checks, not final-LTO byte equality
or real syscall latency measurements. In particular, the separate SMP
giant-lock contention/rendezvous is not measured by this lookup check.

`run-smp-reclamation.sh` exercises the production stop mailbox and giant lock
over 100 modeled IRQ-masked remote entries, checking acknowledgment after the
context switch, pending-target removal, and retry after a failed IPI send.
The existing spin lock uses a separate contention function, with no special
lock subclass, per-lock rendezvous flag, or nonstandard compiler attributes.
Only giant-lock waiters service stop requests; other locks cannot retire their
caller's context. Privileged HAL effects are substituted, and host atomic
operations use a pthread mutex. The test is not an IPC performance benchmark.
Request servicing and ACK waiting are named helpers in the contention/teardown
code; the ordinary lock-acquisition path is unchanged. IPI-send failure still
precedes request publication, and ACK still follows the context switch.
The stop protocol and its per-CPU requests live in `process/reclamation.cpp`;
`process/lock.cpp` only implements the contended lock loop and calls its
giant-lock reclamation and Native remote-call hooks. This stop-only suite has no
Native requests; the separate remote-call suite exercises their production transport.

A separate Release/full-LTO audit against the baseline above checked actual
x86_64 and AArch64 kernel executables. Uncontended kernel entry retains the
same register saves and has no additional lock checks, branches or calls;
the stop-request handling stays in the contention path. This is a code-path
comparison, not a claim of equal measured IPC latency.

# PCB configuration and reclamation regressions

```sh
sh test/host/run-pcb-lifecycle.sh
```

The production PCB implementation is tested with and without SMP under
AddressSanitizer/UndefinedBehaviorSanitizer; HAL and scheduling effects are
substituted. All 1,024 configuration masks are exercised across 21 profiles:
success, each message-read failure, invalid IP/SP/TLS, priority/affinity limits,
register-write failures, and retargeting a ready process. Five further cases
inject failure at each owned-slot cleanup stage and then retry, checking that
failed cleanup retains the backing metadata, including the
existing IPC-buffer clearing order. PCB `revoke` is called directly, without a
preparation call, and its owned-resource callbacks require the process to have
been stopped first. A further Node/PCB regression injects a stop failure during
ancestor reclamation: PCB resources, dependency
links and the ancestor allocation state must remain available for retry. The
current suite exercises 21,510 cases in each SMP configuration.

Ordinary PCB `SUSPEND` uses the same synchronous stop routine as `revoke`.
Additional lifecycle tests check remote-running and self-suspend routing,
stop failure/retry, idempotent suspension, preserved priority, and IPC/notification
queue detachment failures. `run-smp-reclamation.sh` separately checks the shared
production protocol's context-switch-before-ACK ordering, including IRQ-masked
remote entries. A successful remote `SUSPEND` therefore waits for context and
page-table retirement rather than merely sending a reschedule IPI.
The optional common-ABI guest probe in `tests/alpha/capabilities` additionally
checks that a spinning worker stops changing shared memory after `SUSPEND`,
round-trips its saved registers and resumes immediately, and that a suspended
caller returns only after its worker resumes it. It runs on the real kernel
with either one or four virtual CPUs on x86_64 and AArch64.
The root repository's `tests/alpha/boot-smoke.py --expect-suspend` checks these
kernel observations and boot/rootfs readiness without depending on interleaved
startup logs from unrelated Alter services. Other boot-test modes retain their
existing service-readiness checks.

The PCB readability refactor keeps table-driven configuration, with typed,
named selection flags separate from message-register indices. The register
table explicitly preserves the distinct invalid-address error for TLS.
The suite pins the pre-refactor ordered-operation trace
`12865827607116404806` in both SMP configurations, covering argument reads,
configuration effects, errors and resource-cleanup order.

Before the Object-owned revoke change, both the pre-refactor and simplified
implementations produced 21,509 passing
cases and the same ordered-operation trace, 9504414185266343312. The trace covers
argument reads, capability lookup/binding, register writes, errors and cleanup.
Node tests additionally exercise COPY/MOVE/MINT through the public operation
entry, sibling depth/identity, weak rights and attenuation.

The simplification keeps IPC CALL/Reply-Receive and giant-lock entry code intact.
Release/full-LTO comparisons on both architectures found identical opcode
sequences and instruction/branch/call counts in IPC execute, Reply-Receive and
message-transfer helpers, and syscall entry. This is a code-generation check,
not a real-hardware latency measurement.

The Object-owned revoke refactor was separately checked against the preceding
simplified implementation. Release/full-LTO builds for x86_64 and AArch64 retain
the same opcode sequences and instruction/branch/call counts in the six audited
IPC/syscall-entry functions above. QEMU boots with the updated kernels passed
on both architectures with one and four CPUs, including Capability reclamation,
reuse and provider handover probes.

# External IRQ completion regression tests

```sh
sh test/host/run-external-irq.sh
SANITIZE=1 sh test/host/run-external-irq.sh
```

This runs the IRQ routing suite through production `handle_interrupt`, including
its giant-lock entry, with SMP on/off and optional sanitizers. HAL and scheduling
effects are substituted. Owned routes mask before notification; every receive,
including unowned and retiring vectors, attempts local EOI. Mask and notification
failures must not skip EOI. Deferred updates may retry a failed mask afterwards.

Vector selection is user-level policy; tests do not assume `vector = 0x30 + GSI` or apply
ISA overrides in Kernel. The HAL register-model suite checks reserved vectors,
multiple IOAPICs, mask preservation and receive quiescence separately. QEMU
checks exercise actual interrupt delivery but do not establish physical-machine
behavior or replace testing the target device.

# Timer IRQ completion regression tests

```sh
sh test/host/run-timer-irq.sh
SANITIZE=1 sh test/host/run-timer-irq.sh
```

These compile the production `interrupt_manager.cpp` both with and without SMP.
Process-manager lookup, timer processing and HAL EOI are substituted. All eight
combinations of success/failure at those three stages verify exactly one EOI
attempt after timer processing, including lookup/processing failure and EOI
failure itself. Timer processing must not run if manager lookup failed.

Before the fix, the error cases skipped EOI because it was inside the success
chain. The corrected handler completes the IRQ outside that chain while still
holding the giant lock. These tests do not exercise hardware IRQ delivery or
establish that the physical-machine stall encountered an injected error.

# Local APIC timer start-order regression

```sh
sh test/host/run-local-apic-timer.sh
SANITIZE=1 sh test/host/run-local-apic-timer.sh
```

These compile the production `local_apic_timer.cpp`, substituting only APIC
register access, the calibration wait and logging. The counter model lets time
elapse immediately after the initial-count write, enough to expire a one-shot
counter before the next register write. The old BSP/AP initialization returns
success with a stopped counter in that case. The corrected order is divide,
periodic LVT (vector `0x20`), then initial count, and keeps counting periodically.

Coverage includes both entry points with and without the injected delay,
uninitialized/zero-frequency rejection, and errors at each programming write.
Failed setup must not replace the frequency used to start subsequent APs.
The test does not simulate interrupt delivery or prove that the physical-machine
stall encountered this delay; a hardware boot test is still required.

# Direct-schedule quantum regression tests

```sh
sh test/host/run-direct-schedule-quantum.sh
SANITIZE=1 sh test/host/run-direct-schedule-quantum.sh
```

These compile the production process manager and scheduler with and without SMP.
Only HAL local-variable lookup, context switching and logging are substituted.
Nine scenarios cover repeated self-switches, switches to another process,
a self-switch request selecting a queued higher-priority process, timer expiry
despite repeated self-switches, an invalid target rejected without altering
quantum, repeated caller/server switches, continuous calls between server timer
ticks, continuous calls between caller timer ticks, and a target whose quantum
is already exhausted. Both direct-schedule
overloads preserve each process's remaining quantum.

Quantum donation is removed, including the former `ShouldAddQuantum` template
parameter. Before removal, switching to another process increased its quantum;
the unchanged-quantum regression fails against that implementation. After 1,000
modeled calls, a queued peer runs within the server's original five remaining
ticks. Continuous calls between server timer ticks must also leave that quantum
unchanged, allowing a same-priority third process to run when it expires.
Direct scheduling, priority selection, cross-core routing and interrupt vectors
are unchanged. Fast Reply-Receive no longer refreshes the caller's quantum;
modeled continuous calls must therefore let a queued peer run when the caller's
seven remaining ticks expire, even if all timer ticks fall on that caller.
These scheduler host tests do not execute the full IPC Reply path or physical SMP races,
and do not establish that quantum growth caused the reported hardware stall.

# Receive notifications and Reply-Receive quantum

```sh
sh test/host/run-pending-receive.sh
SANITIZE=1 sh test/host/run-pending-receive.sh
```

These tests compile the actual IPC and notification capability code, with
scheduling, HAL register access and logging substituted. They invoke the
capability's public `execute` entry point, both with and without SMP.
Before the fix, Reply-Receive consumed a bound pending notification without
blocking, but plain Receive left it pending and blocked the server. Plain
Receive now uses the same pending-notification helper before entering the
receive queue. Pending-notification handling in Call and Reply-Receive is unchanged.

Thirteen scenarios cover blocking/nonblocking Receive and the Reply-Receive control,
subsequent blocking and notification wakeup, another queued receiver, precedence
of an already queued sender, empty nonblocking Receive, removal of stale reply
links, injected MR2/MR3 delivery errors, and missing read permission. They also
check that a notification return does not advertise a receiver that was never
queued. Three additional scenarios perform 1,000 actual Call/Reply-Receive
transactions each, with scheduling substituted: a partially consumed caller
quantum, an exhausted caller quantum, and a same-core fast return on core 2
(BSP in the non-SMP build). They verify preserved budgets, payload transfer,
reply-link cleanup and the server's receive-queue state. Before removing the
fast Reply-Receive reset, the first transaction changes the caller's budget
and fails this regression. Both SMP configurations pass with and without
AddressSanitizer and UndefinedBehaviorSanitizer.

Port revoke cancels only senders and receivers still on that Port's queue.
Accepted CALLs remain blocked waiting for their receiver's reply, independently
of the original Port's lifetime. Additional regressions cover queue-first and
receiver-first acceptance, cancellation of queued calls/receivers, and destruction
and reconstruction of a Port at the same address while old and new CALLs wait.
Replies through a different live Port must reach the correct callers. PCB-side
reply cancellation still removes caller/server links when either process is
reclaimed. No global process registry or per-CALL Port reference is maintained.
Reply cancellation uses explicit `DETACH_ONLY` and `RESUME_WITH_ERROR` modes;
the former preserves both the suspended state and existing message registers.
The error-result register indices are named without changing their wire values.

Unlike the SDK deferred-notification regression, this flag has **not** been
consumed by a previous Call: it is still in the kernel notification object.
If it represents an already-masked timer IRQ, the driver may block waiting for
another event while the IRQ needed to wake it cannot be delivered. Whether the
reported physical-machine halt took this path remains unconfirmed.
