# 0006. Guest thread-local storage lives behind FS, and the register is switched at every crossing

Status: accepted

## Context

On x86-64 a thread finds its thread-local variables through the FS register: the linker bakes into the code the
offset of a variable from the *thread pointer* (`%fs:-16`), and `%fs:0` holds the thread pointer itself. The PS5
programs we load follow the same convention.

Guest code runs natively on the host thread (ADR 0002), and the host needs FS for itself: the C++ runtime, `errno`,
`thread_local` variables and the stack protector canary (`%fs:0x28`) all go through it. One register cannot serve two
masters. If the guest's FS stayed installed while a host function ran, the host would read and write the guest's
memory with host offsets; if the host's FS stayed installed while the guest ran, the guest would read the host's
thread control block.

## Decision

- **Layout.** `GuestTls` maps one block per guest thread, in the "variant II" layout the System V ABI uses for an
  executable: the module's thread-local variables end at the thread pointer (their distance from it is the size of the
  `PT_TLS` segment rounded up to its alignment, which is exactly what linkers compute), and the thread control block
  follows. The block is filled from the `PT_TLS` template: `.tdata` copied from the loaded image, `.tbss` zero. The TCB
  has the fields toolchains expect: `fs:0` and `fs:0x10` hold the thread pointer, `fs:0x08` (the dynamic thread vector)
  is null, `fs:0x28` is a fixed stack protector canary. Every program gets a TCB, even one without `PT_TLS`.
- **Switching.** `callGuest` takes an optional `GuestTls`. With one, the guest's thread pointer is installed with
  `wrfsbase` just before the call and the host's is put back when the guest returns.
- **Host functions called by the guest.** A stub table created with `StubMode::SwitchThreadPointer` makes its stubs jump
  through a cell to `zenith_host_thunk`: with a guest FS installed it puts the host's FS in place, calls the host
  function, and puts the guest's FS back before returning to the guest. The argument and result registers are not
  touched, and `rbx` keeps the guest FS across the call. The bridge and the `ImportTable` use this mode. Without a guest
  FS the thunk is a plain jump. `exitGuest` needs nothing extra, because it is only reachable from host code, which
  already has the host's FS back.
- **Where the thunk finds the two values.** The GS register, which neither the host nor the guest uses, points at a
  small per-thread `ThreadState` (`hostFs`, `guestFs`) for the duration of a guest call (saved and restored for nested
  calls). Keeping this state behind GS rather than in a global makes the thunk correct for several guest threads.
- **Crash handler.** The signal handlers start in `zenith_crash_entry`, which restores the host's FS before jumping to the
  C++ handler (it uses `thread_local` variables and the stack protector), then the report is printed as before.
- **Requirement.** Switching FS from user mode needs the FSGSBASE instructions (Linux 5.9 or newer, a CPU that has
  them: Intel since Ivy Bridge, AMD since Zen). `callGuest` with a `GuestTls` fails with an explicit message if they are
  missing; calls without one still work, and GS itself falls back to `arch_prctl`.

## Consequences

- A program compiled with the local-exec model (every fixed-address executable, and position-independent ones that
  use their own variables) reads and writes its thread-local variables, and a call into the host in between does not
  disturb them. Real linker output was checked with fixed, position-independent and aligned programs.
- A host function can use `thread_local`, `errno` and any C++ feature as before.
- Each guest-to-host call through a switching stub costs two `wrfsbase`: a few cycles on modern CPUs.
- Not covered yet: thread-local storage in libraries (a library with `PT_TLS` is refused with a clear message),
  `R_X86_64_TPOFF64`, `DTPMOD64`, `DTPOFF64` and `__tls_get_addr` (the general-dynamic and initial-exec models of
  shared objects), several guest threads (the layout and the state are per thread, creating threads is the next
  milestone), and CPUs or kernels without FSGSBASE.
