// Non-interactive test which forks repeatedly from a single parent process, like
// a fuzzing harness would, and checks that each child process is usable.
//
// Usage: fork_loop_test [iterations] [notify_csrss_from_parent (0 or 1)]
//                       [idle_threads]
// `idle_threads` is the number of other threads present in the parent while
// forking. They must be idle, as forking isn't safe otherwise.
// Returns 0 on success and 1 on failure.
#include <Windows.h>
#include <forklib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr DWORD kChildTimeoutMs = 10000;
constexpr int kCrashInterval = 50;
constexpr int kWarmupIterations = 10;
constexpr int kMaxFailures = 5;
constexpr DWORD kMaxHandleGrowth = 5;
constexpr size_t kBufferSize = 64 * 1024;
// Must not be loaded in the parent
constexpr char kDllName[] = "version.dll";

// Exit codes of the child process. Failures identify the check that failed.
enum ChildResult : DWORD {
  kChildSuccess = 100,
  kChildBadGlobal,
  kChildBadHeapContent,
  kChildHeapAllocFailed,
  kChildFileFailed,
  kChildEventFailed,
  kChildDllFailed,
  kChildThreadFailed,
};

volatile int g_iteration = -1;

DWORD WINAPI ThreadRoutine(LPVOID param) {
  // Use the heap from the new thread as well
  void* const block = std::malloc(256);
  if (block == nullptr) return 0;
  std::free(block);
  return *static_cast<int*>(param) + 1;
}

bool CheckHeap() {
  for (size_t size = 16; size <= 1024 * 1024; size *= 4) {
    auto* const block = static_cast<unsigned char*>(std::malloc(size));
    if (block == nullptr) return false;
    std::memset(block, 0xA5, size);
    const bool valid = block[0] == 0xA5 && block[size - 1] == 0xA5;
    std::free(block);
    if (!valid) return false;
  }
  return true;
}

bool CheckFile(int iteration) {
  char directory[MAX_PATH]{};
  char path[MAX_PATH]{};
  if (GetTempPathA(MAX_PATH, directory) == 0 ||
      GetTempFileNameA(directory, "frk", 0, path) == 0) {
    return false;
  }
  const HANDLE file =
      CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                  FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    DeleteFileA(path);
    return false;
  }
  int read_back = -1;
  DWORD size = 0;
  const bool success =
      WriteFile(file, &iteration, sizeof(iteration), &size, nullptr) &&
      SetFilePointer(file, 0, nullptr, FILE_BEGIN) == 0 &&
      ReadFile(file, &read_back, sizeof(read_back), &size, nullptr) &&
      size == sizeof(read_back) && read_back == iteration;
  CloseHandle(file);
  return success;
}

bool CheckDll() {
  const HMODULE module = LoadLibraryA(kDllName);
  if (module == nullptr) return false;
  const bool success =
      GetProcAddress(module, "GetFileVersionInfoSizeA") != nullptr;
  return FreeLibrary(module) && success;
}

bool CheckThread(int iteration) {
  const HANDLE thread =
      CreateThread(nullptr, 0, ThreadRoutine, &iteration, 0, nullptr);
  if (thread == nullptr) return false;
  DWORD exit_code = 0;
  const bool success =
      WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0 &&
      GetExitCodeThread(thread, &exit_code) &&
      exit_code == static_cast<DWORD>(iteration + 1);
  CloseHandle(thread);
  return success;
}

DWORD RunChildChecks(int iteration, unsigned char* buffer, HANDLE event) {
  // The parent's memory must be visible as it was when forking
  if (g_iteration != iteration) return kChildBadGlobal;
  for (size_t i = 0; i < kBufferSize; ++i) {
    if (buffer[i] != static_cast<unsigned char>(iteration)) {
      return kChildBadHeapContent;
    }
  }
  // The parent checks that these writes aren't visible on its side
  g_iteration = -1;
  std::memset(buffer, ~iteration, kBufferSize);

  if (!CheckHeap()) return kChildHeapAllocFailed;
  if (!CheckFile(iteration)) return kChildFileFailed;
  if (!CheckDll()) return kChildDllFailed;
  if (!CheckThread(iteration)) return kChildThreadFailed;
  // Last, so that the parent knows that the other checks were run
  if (!SetEvent(event)) return kChildEventFailed;
  return kChildSuccess;
}

[[noreturn]] void ChildMain(int iteration, bool crash, unsigned char* buffer,
                            HANDLE event) {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  const DWORD result = RunChildChecks(iteration, buffer, event);
  if (crash && result == kChildSuccess) {
    *static_cast<volatile int*>(nullptr) = 0;
  }
  ExitProcess(result);
}

DWORD WINAPI IdleThreadRoutine(LPVOID ready_semaphore) {
  // Use the heap, the loader and stdio before becoming idle, to check that this
  // doesn't leave anything behind that would affect child processes
  const bool success =
      CheckHeap() && CheckDll() && std::fflush(stdout) == 0;
  if (success) ReleaseSemaphore(ready_semaphore, 1, nullptr);
  Sleep(INFINITE);
  return 0;
}

// Starts threads and waits for all of them to be idle.
bool StartIdleThreads(int count) {
  if (count == 0) return true;
  const HANDLE ready = CreateSemaphoreA(nullptr, 0, count, nullptr);
  if (ready == nullptr) return false;
  for (int i = 0; i < count; ++i) {
    const HANDLE thread =
        CreateThread(nullptr, 0, IdleThreadRoutine, ready, 0, nullptr);
    if (thread == nullptr) return false;
    CloseHandle(thread);
  }
  for (int i = 0; i < count; ++i) {
    if (WaitForSingleObject(ready, 10000) != WAIT_OBJECT_0) return false;
  }
  CloseHandle(ready);
  return true;
}

DWORD GetHandleCount() {
  DWORD count = 0;
  GetProcessHandleCount(GetCurrentProcess(), &count);
  return count;
}

// Returns true if the child process behaved as expected.
bool CheckChild(int iteration, bool crash, const PROCESS_INFORMATION& child,
                const unsigned char* buffer, HANDLE event) {
  if (WaitForSingleObject(child.hProcess, kChildTimeoutMs) != WAIT_OBJECT_0) {
    std::printf("[%d] child %lu timed out\n", iteration, child.dwProcessId);
    TerminateProcess(child.hProcess, 1);
    WaitForSingleObject(child.hProcess, kChildTimeoutMs);
    return false;
  }

  DWORD exit_code = 0;
  GetExitCodeProcess(child.hProcess, &exit_code);
  const DWORD expected = crash ? EXCEPTION_ACCESS_VIOLATION : kChildSuccess;
  if (exit_code != expected) {
    std::printf("[%d] child exited with 0x%lX, expected 0x%lX\n", iteration,
                exit_code, expected);
    return false;
  }
  if (WaitForSingleObject(event, 0) != WAIT_OBJECT_0) {
    std::printf("[%d] event wasn't set by the child\n", iteration);
    return false;
  }
  if (g_iteration != iteration ||
      buffer[0] != static_cast<unsigned char>(iteration) ||
      buffer[kBufferSize - 1] != static_cast<unsigned char>(iteration)) {
    std::printf("[%d] parent's memory was modified by the child\n", iteration);
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const int iterations = argc > 1 ? std::atoi(argv[1]) : 1000;
  const bool notify = argc > 2 ? std::atoi(argv[2]) != 0 : true;
  const int idle_threads = argc > 3 ? std::atoi(argv[3]) : 0;
  if (iterations <= kWarmupIterations) {
    std::printf("at least %d iterations are required\n", kWarmupIterations + 1);
    return 1;
  }

  const HANDLE event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
  auto* const buffer = static_cast<unsigned char*>(std::malloc(kBufferSize));
  if (event == nullptr || buffer == nullptr) {
    std::printf("setup failed\n");
    return 1;
  }
  if (GetModuleHandleA(kDllName) != nullptr) {
    std::printf("%s is already loaded in the parent\n", kDllName);
    return 1;
  }
  if (!StartIdleThreads(idle_threads)) {
    std::printf("failed to start threads\n");
    return 1;
  }
  if (!MarkAllHandlesInheritable()) {
    std::printf("MarkAllHandlesInheritable failed\n");
    return 1;
  }

  const ForkSettings settings = {notify, false};
  int failures = 0;
  DWORD initial_handles = 0;
  ULONGLONG start = 0;
  for (int i = 0; i < iterations; ++i) {
    // Ignore what is only allocated by the first forks (e.g., symbols)
    if (i == kWarmupIterations) {
      initial_handles = GetHandleCount();
      start = GetTickCount64();
    }

    const bool crash = i % kCrashInterval == kCrashInterval - 1;
    g_iteration = i;
    std::memset(buffer, i, kBufferSize);
    ResetEvent(event);

    PROCESS_INFORMATION child{};
    const DWORD pid = Fork(settings, &child);
    if (pid == 0) {
      ChildMain(i, crash, buffer, event);
    }
    if (pid == static_cast<DWORD>(-1)) {
      std::printf("[%d] fork failed, are ntdll's PDBs available?\n", i);
      return 1;
    }

    if (!CheckChild(i, crash, child, buffer, event)) ++failures;
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    if (failures >= kMaxFailures) {
      std::printf("too many failures, stopping\n");
      return 1;
    }
  }

  const ULONGLONG elapsed_ms = GetTickCount64() - start;
  const DWORD final_handles = GetHandleCount();
  std::printf("%d forks, %d failures, handles: %lu -> %lu, %.1f forks/s\n",
              iterations, failures, initial_handles, final_handles,
              (iterations - kWarmupIterations) * 1000.0 /
                  (elapsed_ms != 0 ? elapsed_ms : 1));
  if (final_handles > initial_handles + kMaxHandleGrowth) {
    std::printf("handles are leaking\n");
    ++failures;
  }
  return failures == 0 ? 0 : 1;
}
