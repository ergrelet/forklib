# Forklib

Standalone version of `forklib` from [winnie](https://github.com/sslab-gatech/winnie).
This version retrieves required `ntdll` symbols at run time and should work on
all Windows 10 and Windows 11 versions.

Keep in mind that this library is mainly aimed at providing a fork API for
fuzzing. Many Windows APIs (*e.g.*, `user32` APIs) won't work seemlessly in forked
processes.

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

As a ballpark, expect around 50-60 forks per second from a single parent
process, or around 15 with `restore_stdio` enabled:

| Target | Forks/s | Forks/s with `restore_stdio` |
|--------|---------|------------------------------|
| x64    | ~60     | ~15                          |
| x86    | ~50     | ~15                          |

`restore_stdio` creates a new console for each child, which adds around 50 ms per
fork. Keep it disabled when fuzzing, and only enable it when you need it (e.g.,
for debugging).

This was measured with `fork_loop_test` (modified to enable `restore_stdio` for
the last column) on a single Windows 11 machine. It covers the whole lifetime of each child, including
the test's own checks, so the cost of forking alone is lower. Results will vary
with your hardware, the size of the forked process and security software.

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
