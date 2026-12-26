// Measures how many times per second a single parent process can fork. Child
// processes exit right away, so this only covers the cost of forking itself.
//
// Usage: fork_benchmark [options]
//   --forks N        number of forks to measure (default: 1000)
//   --children N     maximum number of children alive at once (default: 1)
//   --memory N       MiB of memory touched by the parent beforehand (default: 0)
//   --exit-process   exit with ExitProcess instead of TerminateProcess
//   --restore-stdio  enable `restore_stdio`
// Returns 0 on success and 1 on failure.
#include <Windows.h>
#include <forklib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr DWORD kChildTimeoutMs = 10000;
constexpr DWORD kChildExitCode = 100;
constexpr int kWarmupForks = 10;

struct Options {
  int forks = 1000;
  int children = 1;
  int memory_mib = 0;
  bool exit_process = false;
  bool restore_stdio = false;
};

bool ParseInt(const char* text, int min, int max, int* value) {
  char* end = nullptr;
  const long parsed = std::strtol(text, &end, 10);
  if (end == text || *end != '\0' || parsed < min || parsed > max) return false;
  *value = static_cast<int>(parsed);
  return true;
}

bool ParseOptions(int argc, char** argv, Options* options) {
  for (int i = 1; i < argc; ++i) {
    const char* const name = argv[i];
    if (std::strcmp(name, "--exit-process") == 0) {
      options->exit_process = true;
      continue;
    }
    if (std::strcmp(name, "--restore-stdio") == 0) {
      options->restore_stdio = true;
      continue;
    }

    if (++i == argc) return false;
    bool valid = false;
    if (std::strcmp(name, "--forks") == 0) {
      valid = ParseInt(argv[i], 1, 1000000, &options->forks);
    } else if (std::strcmp(name, "--children") == 0) {
      valid = ParseInt(argv[i], 1, MAXIMUM_WAIT_OBJECTS, &options->children);
    } else if (std::strcmp(name, "--memory") == 0) {
      valid = ParseInt(argv[i], 0, 1024 * 1024, &options->memory_mib);
    }
    if (!valid) return false;
  }
  return true;
}

// Commits memory and writes to each page, so that it has to be cloned.
bool TouchMemory(int mib) {
  if (mib == 0) return true;
  const size_t size = static_cast<size_t>(mib) * 1024 * 1024;
  auto* const memory = static_cast<volatile char*>(VirtualAlloc(
      nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  if (memory == nullptr) return false;
  for (size_t i = 0; i < size; i += 4096) memory[i] = 1;
  return true;
}

// Waits for any of the children to exit, and removes it from the array.
bool ReapChild(HANDLE* children, int* count) {
  const DWORD index =
      WaitForMultipleObjects(*count, children, FALSE, kChildTimeoutMs);
  if (index >= static_cast<DWORD>(*count)) {
    std::printf("timed out while waiting for a child\n");
    return false;
  }
  DWORD exit_code = 0;
  GetExitCodeProcess(children[index], &exit_code);
  CloseHandle(children[index]);
  children[index] = children[--*count];
  if (exit_code != kChildExitCode) {
    std::printf("a child exited with 0x%lX, expected 0x%lX\n", exit_code,
                kChildExitCode);
    return false;
  }
  return true;
}

// Forks `forks` times and waits for all of the children to exit.
bool RunForks(const Options& options, int forks) {
  const ForkSettings settings = {true, options.restore_stdio};
  HANDLE children[MAXIMUM_WAIT_OBJECTS]{};
  int count = 0;
  bool success = true;
  for (int i = 0; success && i < forks; ++i) {
    if (count == options.children && !ReapChild(children, &count)) {
      success = false;
      break;
    }

    PROCESS_INFORMATION child{};
    const DWORD pid = Fork(settings, &child);
    if (pid == 0) {
      if (options.exit_process) ExitProcess(kChildExitCode);
      TerminateProcess(GetCurrentProcess(), kChildExitCode);
    }
    if (pid == static_cast<DWORD>(-1)) {
      std::printf("fork failed, are ntdll's PDBs available?\n");
      success = false;
      break;
    }
    CloseHandle(child.hThread);
    children[count++] = child.hProcess;
  }
  while (success && count > 0) success = ReapChild(children, &count);

  // Only reached with children left in case of failure
  for (int i = 0; i < count; ++i) {
    TerminateProcess(children[i], 1);
    CloseHandle(children[i]);
  }
  return success;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Options options;
  if (!ParseOptions(argc, argv, &options)) {
    std::printf(
        "usage: fork_benchmark [--forks N] [--children N (1-%d)] [--memory "
        "MiB] [--exit-process] [--restore-stdio]\n",
        MAXIMUM_WAIT_OBJECTS);
    return 1;
  }
  if (!TouchMemory(options.memory_mib)) {
    std::printf("failed to allocate memory\n");
    return 1;
  }

  // Exclude what is only done by the first forks (e.g., loading symbols)
  if (!RunForks(options, kWarmupForks)) return 1;

  LARGE_INTEGER frequency{};
  LARGE_INTEGER start{};
  LARGE_INTEGER end{};
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&start);
  if (!RunForks(options, options.forks)) return 1;
  QueryPerformanceCounter(&end);

  const double seconds = static_cast<double>(end.QuadPart - start.QuadPart) /
                         static_cast<double>(frequency.QuadPart);
  std::printf("%d forks in %.2f s: %.1f forks/s, %.2f ms per fork\n",
              options.forks, seconds, options.forks / seconds,
              seconds * 1000.0 / options.forks);
  return 0;
}
