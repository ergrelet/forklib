# Forklib

## Goal

Forklib provides a `fork()`-like API for Windows 10 and 11: it clones the
calling process, and execution continues in both parent and child. It is a
standalone version of the `forklib` component of
[winnie](https://github.com/sslab-gatech/winnie), with a different public
interface.

The intended use is fuzzing, where a harness forks repeatedly from an
initialized state. This shapes the design:

- The cost of each fork matters, especially on the child side. Whatever can be
  computed once in the parent is cached there and inherited by the child.
- The child only needs to be functional enough to run a fuzzing target. Full
  Win32 support in the child is not a goal; many APIs (e.g., `user32`) are known
  not to work properly.

## How forking works

The kernel can clone a process natively, through `NtCreateUserProcess` called
without an image. That is the easy part. Most of the code exists to make the
clone usable afterwards, because Win32 expects each process to have its own
connection to CSRSS (the Windows subsystem process), whereas the child starts
with a copy of the parent's `ntdll` state, which claims to be connected already.

1. **Locate `ntdll` state** (first fork only). The variables to reset are not
   exported, so their addresses are resolved at run time from `ntdll`'s PDB,
   using DbgHelp. This avoids hardcoding offsets for each Windows build.
2. **Clone** the process, with the child's initial thread suspended.
3. **Parent**: optionally notifies CSRSS of the new process, then resumes the
   child and returns its PID.
4. **Child**: zeroes the inherited CSR state and `RtlpCurDirRef` in `ntdll`,
   reconnects to CSRSS, optionally restores standard I/O, then returns 0.

Restoring standard I/O means giving the child its own console. CRTs save the
values of the standard handles on startup, and the application's CRT may be out
of forklib's reach, so the new console handles are given the same values as the
parent's instead of being set through the CRT.

Until the child has reconnected to CSRSS, most Win32 APIs are unsafe to call
there. The order of operations on the child side is therefore significant.

The optional steps are selected by the caller for each fork, via
`ForkSettings`.

Only the calling thread exists in the child. Forklib doesn't acquire any lock
before cloning, so a lock held by another thread at that time (e.g., heap, loader
or stdio) is never released in the child, which can then deadlock. Other threads
must therefore be idle when forking. `SuspendAllOtherThreads` doesn't guarantee
this, since threads can be suspended while holding a lock.

Handles are only inherited if marked as such. `MarkAllHandlesInheritable` lets
harnesses do so before forking.

### WoW64

A 32-bit process on 64-bit Windows has two copies of `ntdll` loaded, one 32-bit
and one 64-bit, each with its own CSR state. Both must be located and reset.
Forklib accesses the 64-bit copy from 32-bit code through `wow64ext`. CSRSS
messages must also use the 64-bit structure layouts in this case.

## Components

- `include/`: public C API, usable from both C and C++.
- `src/`: the library, built as either a shared or a static library. Internal
  code lives in the `forklib` namespace.
  - `forklib.cpp`: public API entry points and the overall fork sequence.
  - `fork.*`: CSRSS notification and reconnection, and stdio restoration.
  - `csr_region.*`: locates and resets the `ntdll` state, native and WoW64.
  - `dbghelp_context.*`: lifetime of the DbgHelp symbol handler.
  - `csrss.*`: undocumented CSRSS message structures and client functions.
  - `handle_inherit.*`: enumeration and marking of the process' handles.
  - `ntdll_apis.cpp`: native API functions resolved dynamically from `ntdll`.
- `src/phnt/`: third-party Native API headers, from Process Hacker.
- `wow64ext/`: fork of the third-party `rewolf-wow64ext` library (LGPL), a
  separate DLL used by 32-bit builds only.
- `ext/`: prebuilt `dbghelp` and `symsrv` DLLs, which let applications fetch
  PDBs from a symbol server at run time.
- `tests/`: programs that exercise the public API.
  - `fork_test_c/`, `fork_test_cpp/`: small interactive examples in C and C++.
  - `fork_loop_test/`: automated test, registered with CTest. Forks repeatedly
    from one parent, like a fuzzing harness, and checks that each child is
    usable, that it's isolated from the parent, and that no handles leak. Also
    covers forking while other threads are idle.
  - `fork_stdio_test/`: automated test for the `restore_stdio` setting.
  - `fork_benchmark/`: measures forks per second, with children that exit right
    away. Not registered with CTest. The README's performance figures come from
    it.
