// Non-interactive test for `ForkSettings::restore_stdio`. Checks that standard
// IO is usable in the child process, through both the Win32 API and the CRT.
//
// The checks are run in new consoles: without forking, then in the child of a
// process attached to the console, and of a process with redirected IO.
// Returns 0 on success and 1 on failure.
#include <Windows.h>
#include <forklib.h>

#include <cstdio>
#include <cstring>

namespace {

constexpr DWORD kChildTimeoutMs = 10000;

struct Check {
  LONG flag;
  const char* name;
};
constexpr Check kChecks[] = {
    {1 << 0, "STD_OUTPUT_HANDLE is a console"},
    {1 << 1, "STD_ERROR_HANDLE is a console"},
    {1 << 2, "STD_INPUT_HANDLE is a console"},
    {1 << 3, "WriteFile to STD_OUTPUT_HANDLE"},
    {1 << 4, "WriteFile to STD_ERROR_HANDLE"},
    {1 << 5, "printf to stdout"},
    {1 << 6, "fprintf to stderr"},
    {1 << 7, "ReadFile from STD_INPUT_HANDLE"},
    {1 << 8, "fgets from stdin"},
};
constexpr LONG kForkFailed = 1 << 9;
constexpr LONG kChildFailed = 1 << 10;

bool IsConsole(DWORD std_handle) {
  DWORD mode = 0;
  return GetConsoleMode(GetStdHandle(std_handle), &mode) != FALSE;
}

// Checks that some text is visible at the start of a line in the current console.
bool IsOnScreen(const char* text) {
  const HANDLE console =
      CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                  nullptr);
  CONSOLE_SCREEN_BUFFER_INFO info{};
  bool found = false;
  if (GetConsoleScreenBufferInfo(console, &info)) {
    const size_t length = std::strcspn(text, "\r\n");
    for (SHORT y = 0; y <= info.dwCursorPosition.Y && !found; ++y) {
      char line[64]{};
      DWORD size = 0;
      found = ReadConsoleOutputCharacterA(console, line,
                                          static_cast<DWORD>(length), {0, y},
                                          &size) &&
              size == length && std::strncmp(line, text, length) == 0;
    }
  }
  CloseHandle(console);
  return found;
}

bool WriteToHandle(DWORD std_handle, const char* text) {
  DWORD size = 0;
  WriteFile(GetStdHandle(std_handle), text,
            static_cast<DWORD>(std::strlen(text)), &size, nullptr);
  return IsOnScreen(text);
}

bool WriteToStream(FILE* stream, const char* text) {
  std::fprintf(stream, "%s", text);
  std::fflush(stream);
  return IsOnScreen(text);
}

// Simulates typing a character followed by the enter key.
void TypeLine(char c) {
  INPUT_RECORD records[4]{};
  for (int i = 0; i < 4; ++i) {
    auto& key = records[i].Event.KeyEvent;
    records[i].EventType = KEY_EVENT;
    key.bKeyDown = i % 2 == 0;
    key.wRepeatCount = 1;
    key.uChar.AsciiChar = i < 2 ? c : '\r';
    key.wVirtualKeyCode = i < 2 ? static_cast<WORD>(c) : VK_RETURN;
  }
  const HANDLE console =
      CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                  nullptr);
  DWORD count = 0;
  WriteConsoleInputA(console, records, 4, &count);
  CloseHandle(console);
}

// Results are published as we go, as reading from a broken stdin might block.
void RunChildChecks(volatile LONG* results) {
  const auto publish = [&](int index, bool success) {
    if (success) InterlockedOr(results, kChecks[index].flag);
  };
  publish(0, IsConsole(STD_OUTPUT_HANDLE));
  publish(1, IsConsole(STD_ERROR_HANDLE));
  publish(2, IsConsole(STD_INPUT_HANDLE));
  publish(3, WriteToHandle(STD_OUTPUT_HANDLE, "handle-out\r\n"));
  publish(4, WriteToHandle(STD_ERROR_HANDLE, "handle-err\r\n"));
  publish(5, WriteToStream(stdout, "stream-out\n"));
  publish(6, WriteToStream(stderr, "stream-err\n"));

  char line[16]{};
  DWORD size = 0;
  TypeLine('A');
  publish(7, ReadFile(GetStdHandle(STD_INPUT_HANDLE), line, sizeof(line), &size,
                      nullptr) &&
                 line[0] == 'A');
  TypeLine('B');
  publish(8, std::fgets(line, sizeof(line), stdin) && line[0] == 'B');
}

// Forks, and returns the flags of the checks which passed in the child.
LONG ForkAndCheck() {
  SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  const HANDLE mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, &inherit,
                                            PAGE_READWRITE, 0, 4096, nullptr);
  auto* const results = static_cast<volatile LONG*>(
      MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0));
  if (results == nullptr || !MarkAllHandlesInheritable()) return kForkFailed;

  PROCESS_INFORMATION child{};
  const DWORD pid = Fork({true, true}, &child);
  if (pid == static_cast<DWORD>(-1)) return kForkFailed;
  if (pid == 0) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    // The view isn't necessarily shared with the parent after forking
    auto* const view = static_cast<volatile LONG*>(
        MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (view == nullptr) ExitProcess(1);
    RunChildChecks(view);
    ExitProcess(0);
  }

  DWORD exit_code = 1;
  if (WaitForSingleObject(child.hProcess, kChildTimeoutMs) != WAIT_OBJECT_0) {
    TerminateProcess(child.hProcess, 1);
    WaitForSingleObject(child.hProcess, kChildTimeoutMs);
  }
  GetExitCodeProcess(child.hProcess, &exit_code);
  return *results | (exit_code != 0 ? kChildFailed : 0);
}

bool RunInNewConsole(const char* description, const char* mode, bool redirect) {
  char path[MAX_PATH]{};
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  char command_line[64]{};
  sprintf_s(command_line, "fork_stdio_test %s", mode);

  STARTUPINFOA startup_info{};
  startup_info.cb = sizeof(startup_info);
  startup_info.dwFlags = STARTF_USESHOWWINDOW;
  startup_info.wShowWindow = SW_HIDE;
  HANDLE nul = INVALID_HANDLE_VALUE;
  HANDLE nul_input = INVALID_HANDLE_VALUE;
  if (redirect) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                      OPEN_EXISTING, 0, nullptr);
    startup_info.dwFlags |= STARTF_USESTDHANDLES;
    // Input has its own handle, whereas stdout and stderr share theirs, like
    // with `> file 2>&1`
    nul_input = CreateFileA("NUL", GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                            OPEN_EXISTING, 0, nullptr);
    startup_info.hStdInput = nul_input;
    startup_info.hStdOutput = nul;
    startup_info.hStdError = nul;
  }

  PROCESS_INFORMATION process{};
  if (!CreateProcessA(path, command_line, nullptr, nullptr, redirect,
                      CREATE_NEW_CONSOLE, nullptr, nullptr, &startup_info,
                      &process)) {
    std::printf("CreateProcess failed\n");
    return false;
  }
  DWORD results = 0;
  WaitForSingleObject(process.hProcess, INFINITE);
  GetExitCodeProcess(process.hProcess, &results);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  if (redirect) {
    CloseHandle(nul);
    CloseHandle(nul_input);
  }

  std::printf("%s:\n", description);
  if (results & kForkFailed) {
    std::printf("  fork failed, are ntdll's PDBs available?\n");
    return false;
  }
  bool success = true;
  if (results & kChildFailed) {
    std::printf("  child crashed or timed out\n");
    success = false;
  }
  for (const auto& check : kChecks) {
    const bool passed = (results & check.flag) != 0;
    std::printf("  %s: %s\n", passed ? "ok  " : "FAIL", check.name);
    success = success && passed;
  }
  return success;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--fork") == 0) {
    return ForkAndCheck();
  }
  if (argc > 1 && std::strcmp(argv[1], "--no-fork") == 0) {
    volatile LONG results = 0;
    RunChildChecks(&results);
    return results;
  }

  // Make sure that the checks themselves work in this environment
  if (!RunInNewConsole("Without forking", "--no-fork", false)) return 1;
  const bool console =
      RunInNewConsole("Parent attached to a console", "--fork", false);
  const bool redirected =
      RunInNewConsole("Parent with redirected IO", "--fork", true);
  return console && redirected ? 0 : 1;
}
