# Forklib

Standalone version of `forklib` from [winnie](https://github.com/sslab-gatech/winnie).
This version retrieves required `ntdll` symbols at run time and should work on
all Windows 10 and Windows 11 versions.

Keep in mind that this library is mainly aimed at providing a fork API for
fuzzing. Many Windows APIs (*e.g.*, `user32` APIs) won't work seemlessly in forked
processes.

## When to Use

Forking on Windows is much slower than on Linux, so running a single input per
fork is rarely the best option. Forklib is most useful for targets that are slow
to initialize, but can't run many inputs in the same process reliably:

| Target                                                       | Suggested approach                                    |
|--------------------------------------------------------------|-------------------------------------------------------|
| Cleans up after itself                                       | Persistent mode (i.e., loop in a single process)      |
| Slow to start, and leaks, corrupts its state or exits        | Forklib, with as many inputs per child as possible    |
| Fast to start                                                | A new process per input, which is simpler             |
| Has a GUI, needs multiple threads, or relies on kernel state | A new process per input, or virtual machine snapshots |

The benefit of forking is that children skip the target's initialization. Without
any, it's only around 1.5 times faster than `CreateProcess` (~5 ms instead of
~8 ms, in the same conditions as in [Performance](#performance)).

Forking also combines well with persistent mode: fork again after a crash, a hang
or a given number of inputs, to go back to a clean state without initializing the
target again.

## How to Build

```
cmake -B x64
cmake --build x64 --config Release -- -maxcpucount
```

## How to Test

`fork_loop_test` forks 1,000 times from a single process and checks that each
child is usable (memory, files, inherited handles, DLL loading, threads). It
requires `ntdll`'s PDBs, see [How to Use](#how-to-use). `fork_stdio_test` has the
same requirement, and checks that standard IO works in the child when
`restore_stdio` is enabled.

```
cmake -B x64 -DFORKLIB_BUILD_TESTS=ON
cmake --build x64 --config Release -- -maxcpucount
ctest --test-dir x64 -C Release
```

## Performance

`fork_benchmark` measures the cost of forking alone: children connect to CSRSS,
then exit right away. It's built along with the tests, and also requires
`ntdll`'s PDBs:

```
fork_benchmark [--forks N] [--children N] [--memory MiB] [--exit-process] [--restore-stdio]
```

Forks per second from a single parent process, on a 6-core Windows 11 machine
with real-time protection disabled:

| Scenario                                     | x64  | x86  |
|----------------------------------------------|------|------|
| 1 child at a time                            | ~200 | ~140 |
| 1 child at a time, exiting via `ExitProcess` | ~150 | ~100 |
| 2 children at a time                         | ~450 | ~330 |
| 4 children at a time                         | ~730 | ~630 |
| 8 children at a time                         | ~720 | ~650 |
| 1 child at a time, 256 MiB of touched memory | ~40  | ~37  |
| 1 child at a time, `restore_stdio` enabled   | ~5   | ~5   |

Results will vary with your hardware, the forked process and security software.

### Forking Faster

Most of the time is spent by the kernel, cloning the process and tearing it down.
What you do in your harness thus matters more than forklib's own overhead. In
rough order of impact:

- **Run multiple inputs per child**, if the target tolerates some leftover state.
  Fork again after a crash, or once the state is too dirty.
- **Overlap children.** `Fork` returns as soon as the child is started, so you can
  fork again without waiting for the previous child to exit. Running multiple
  parent processes helps as well.
- **Watch out for security software**, which can inspect each new process. With
  real-time protection enabled and the CPU busy, the machine above only reached
  ~80 forks per second on x64, with one child at a time. Consider using a
  dedicated virtual machine for fuzzing.
- **Keep the parent small.** The more memory it has touched, the longer it takes
  to clone it and to tear down its children.
- **Exit children with `TerminateProcess(GetCurrentProcess(), code)`** instead of
  `ExitProcess`, `exit` or returning from `main`. This skips DLL detach routines
  and `atexit` handlers, so flush what you need beforehand (e.g., buffered output
  or coverage data).
- **Keep `restore_stdio` disabled**, unless you need it (e.g., for debugging). It
  creates a new console for each child, which takes from 50 to 200 ms.

## How to Use

PDBs for the `ntdll` DLLs that your system uses must be available, either from
the current working directory of the application or from a properly configured
symbol server path in the `_NT_SYMBOL_PATH` environment variable.

You must copy `dbghelp.dll` and `symsrv.dll` from the `ext` folder in your
harness' working directory for the symbols to be automatically fetched from a
SymSrv path.

### Forking with Multiple Threads

Only the thread that calls `Fork` exists in the child process. All other threads
must be idle (e.g., waiting on an event) when forking. If one of them is
allocating memory, loading a DLL or using stdio, for instance, it might hold a
lock which is never released in the child, and the child can hang.

`SuspendAllOtherThreads` doesn't prevent this, as threads can be suspended while
they hold a lock.

### Differences with winnie

The public interface is different from winnie's original forklib.
