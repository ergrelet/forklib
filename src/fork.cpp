// todo: investigate why MessageBoxA doesnt work
#include "fork.h"

#include <wchar.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

// Uncodumented headers csrss stuff
#include "csr_region.h"
#include "csrss.h"

// ReWolf's library to fuck with 64-bit memory from 32-bit WoW64 programs
#ifndef _WIN64
#include "wow64ext.h"
#endif

#include "logging.h"

namespace forklib {

// Populate this from the parent only once, to reduce the overhead on the child
// side
static const DWORD kSessionId = []() {
  DWORD session_id{};
  ProcessIdToSessionId(GetProcessId(GetCurrentProcess()), &session_id);
  return session_id;
}();
// Always 64-bit wide, as 32-bit versions of kernelbase also pass a zero-extended
// pointer when connecting to csrss
static ULONG64 ctrl_routine = reinterpret_cast<ULONG_PTR>(
    GetProcAddress(GetModuleHandleA("kernelbase"), "CtrlRoutine"));

// When a new child process is spawned, the parent must call
// CsrClientCallServer with API number BasepCreateProcess to notify
// the csrss subsystem of the new process. However, this seems to
// be optional as the child process will work without doing this
// call.
BOOL NotifyCsrssParent(HANDLE hProcess, HANDLE hThread) {
  PROCESS_BASIC_INFORMATION info;
  if (!NT_SUCCESS(NtQueryInformationProcess(hProcess, ProcessBasicInformation,
                                            &info, sizeof(info), 0))) {
    LOG("FORKLIB: NtQueryInformationProcess failed!\n");
    return FALSE;
  }

  BOOL bIsWow64;
  if (!IsWow64Process(GetCurrentProcess(), &bIsWow64)) {
    LOG("FORKLIB: IsWow64Process failed!\n");
    return FALSE;
  }

  NTSTATUS result;
  if (bIsWow64) {
    CSR_API_MSG64 csrmsg;
    RtlZeroMemory(&csrmsg, sizeof(csrmsg));
    csrmsg.CreateProcessRequest.PebAddressNative =
        (ULONGLONG)info.PebBaseAddress;
    csrmsg.CreateProcessRequest.ProcessorArchitecture =
        PROCESSOR_ARCHITECTURE_INTEL;
    csrmsg.CreateProcessRequest.ProcessHandle = (ULONGLONG)hProcess;
    csrmsg.CreateProcessRequest.ThreadHandle = (ULONGLONG)hThread;
    csrmsg.CreateProcessRequest.ClientId.UniqueProcess = GetProcessId(hProcess);
    csrmsg.CreateProcessRequest.ClientId.UniqueThread = GetThreadId(hThread);
    result = CsrClientCallServer64(
        &csrmsg, NULL,
        CSR_MAKE_API_NUMBER(BASESRV_SERVERDLL_INDEX, BasepCreateProcess),
        sizeof(csrmsg.CreateProcessRequest));
  } else {
    CSR_API_MSG csrmsg;
    RtlZeroMemory(&csrmsg, sizeof(csrmsg));
    csrmsg.CreateProcessRequest.PebAddressNative = info.PebBaseAddress;
#ifdef _WIN64
    csrmsg.CreateProcessRequest.ProcessorArchitecture =
        PROCESSOR_ARCHITECTURE_AMD64;
#else
    csrmsg.CreateProcessRequest.ProcessorArchitecture =
        PROCESSOR_ARCHITECTURE_INTEL;
#endif
    csrmsg.CreateProcessRequest.ProcessHandle = hProcess;
    csrmsg.CreateProcessRequest.ThreadHandle = hThread;
    csrmsg.CreateProcessRequest.ClientId.UniqueProcess =
        (HANDLE)((size_t)GetProcessId(hProcess));
    csrmsg.CreateProcessRequest.ClientId.UniqueThread =
        (HANDLE)((size_t)GetThreadId(hThread));
    result = CsrClientCallServer(
        &csrmsg, NULL,
        CSR_MAKE_API_NUMBER(BASESRV_SERVERDLL_INDEX, BasepCreateProcess),
        sizeof(csrmsg.CreateProcessRequest));
  }

  if (!NT_SUCCESS(result)) {
    LOG("CsrClientCallServer(BasepCreateThread) failed!\n");
    return FALSE;
  }

  LOG("FORKLIB: Successfully notified Csr of child!\n");
  return TRUE;
}

// When the a new process is spawned, it must call CsrClientConnectToServer
// and RtlRegisterThreadWithCsrss to connect to the various csrss subsystems
// (such as Windows subsystem, Console subsystem, etc). If this is not done,
// then nearly every function in the Win32 API will lead to segfault. It seems
// that internally the APIs depend on csrss in some way.
//
// j00ru documented csrss on his blog:
// https://j00ru.vexillium.org/2010/07/windows-csrss-write-up-inter-process-communication-part-1/
// https://j00ru.vexillium.org/2010/07/windows-csrss-write-up-inter-process-communication-part-2/
//
// However, our situation is even trickier than usual, since we are a *forked*
// process, meaning that all memory values are cloned from the parent process.
// This is important because CsrClientConnectToServer and
// RtlRegisterThreadWithCsrss seem to initialize some of the global variables in
// ntdll, and the two functions will not work if these variable are already
// initialized. Therefore, it's our responsibility to also *manually
// de-initialize* these global variables by zeroing them before reconnecting
// with csrss.
//
// Yet *another* complication is WoW64: WoW64 enables the execution of 32-bit
// executeables on 64-bit Windows. The program sees a 32-bit address space and
// the 32-bit version of all system dlls. However, the 32-bit ntdll is really
// just a shim to call the 64-bit version of all of the functions it exposes. In
// other words on WoW64, there are actually *two* copies of ntdll loaded: the
// 32-bit version exposed by WoW64, and the 64-bit version that is loaded into
// every process. Therefore, we need to de-initialize the global variables in
// *both the 64- and 32-bit version of ntdll*. This is accomplished using some
// tRicKErY by jumping to 64-bit code from 32-bit.
//
// This method only supports Windows 10. Somewhere between Windows 7 and Windows
// 10, Microsoft refactored Windows to rely less and less on csrss. Hence the
// API and structures are much simpler on Windows 10 than Windows 7, and as a
// result our job is much easier.
BOOL ConnectCsrChild(const CsrRegion& csr_region, bool is_windows_11) {
  BOOL bIsWow64{};
  if (!IsWow64Process(GetCurrentProcess(), &bIsWow64)) {
    LOG("FORKLIB: IsWow64Process failed!\n");
    return FALSE;
  }

  // Zero Csr fields???
  // Required or else Csr calls will crash
  LOG("FORKLIB: De-initialize ntdll csr data\n");
#ifdef _WIN64
  LOG("FORKLIB: Csr data = %llx\n", csr_region.data_offset);
  csr_region.ResetNative();
#else
  LOG("FORKLIB: Csr data = %llx\n", csr_region.data_offset);
  csr_region.ResetNative();

  if (bIsWow64) {
    LOG("FORKLIB: ntdll 64 = %llx\n", GetModuleHandle64(L"ntdll.dll"));
    LOG("FORKLIB: Csr data 64 = %llx\n", csr_region.data_offset_wow64);
    csr_region.ResetWow64();
  }
#endif

  wchar_t ObjectDirectory[100]{};
  swprintf(ObjectDirectory, ARRAYSIZE(ObjectDirectory),
           L"\\Sessions\\%d\\Windows", kSessionId);
  LOG("FORKLIB: Session_id: %d\n", kSessionId);

  // Not required?
  LOG("FORKLIB: Link Console subsystem...\n");
  BOOLEAN ServerToServerCall{};
  NTSTATUS status =
      CsrClientConnectToServer(ObjectDirectory, 1, &ctrl_routine,
                               sizeof(ctrl_routine), &ServerToServerCall);
#ifndef _WIN64
  if (status == STATUS_INVALID_PARAMETER) {
    // Fall back to a pointer-sized buffer, in case this version of Windows
    // expects one
    status = CsrClientConnectToServer(ObjectDirectory, 1, &ctrl_routine,
                                      sizeof(void*), &ServerToServerCall);
  }
#endif
  if (!NT_SUCCESS(status)) {
    LOG("FORKLIB: CsrClientConnectToServer failed!\n");
    return FALSE;
  }

  LOG("FORKLIB: Link Windows subsystem...\n");
  // passing &gfServerProcess is not necessary, actually? passing
  // &ServerToServerCall is okay?
  char buf[0x248]{};  // this seem to just be all zero everytime?
  const ULONG buf_size = is_windows_11 ? 0x248 : 0x240;
  if (!NT_SUCCESS(CsrClientConnectToServer(ObjectDirectory, 3, buf, buf_size,
                                           &ServerToServerCall))) {
    LOG("FORKLIB: CsrClientConnectToServer failed!\n");
    return FALSE;
  }

  LOG("FORKLIB: Connect to Csr...\n");
  if (!NT_SUCCESS(RtlRegisterThreadWithCsrss())) {
    LOG("FORKLIB: RtlRegisterThreadWithCsrss failed!\n");
    return FALSE;
  }

  LOG("FORKLIB: Connected to Csr!\n");
  return TRUE;
}

static bool IsHandleOpen(HANDLE handle) {
  DWORD flags{};
  return handle != nullptr && handle != INVALID_HANDLE_VALUE &&
         GetHandleInformation(handle, &flags);
}

// Duplicates `source` so that the new handle has the given value, which must be
// unused. Windows doesn't let us pick the value of a handle, but unused values
// get recycled, so we can create handles until we get the one we want.
static bool DuplicateHandleTo(HANDLE source, HANDLE target) {
  // Upper bound, to avoid looping for too long if the value is never recycled
  constexpr size_t kMaxAttempts = 0x10000;
  const HANDLE process = GetCurrentProcess();
  std::vector<HANDLE> unwanted_handles;
  bool found = false;
  while (!found && unwanted_handles.size() < kMaxAttempts) {
    HANDLE handle{};
    if (!DuplicateHandle(process, source, process, &handle, 0, TRUE,
                         DUPLICATE_SAME_ACCESS)) {
      break;
    }
    if (handle == target) {
      found = true;
    } else {
      unwanted_handles.push_back(handle);
    }
  }
  for (const HANDLE handle : unwanted_handles) {
    CloseHandle(handle);
  }
  return found;
}

// Gives the child its own console and attaches its standard IO to it. The
// console handles inherited from the parent can't be used by the child.
//
// Setting the standard handles isn't enough, as CRTs save their values on
// startup. There can be multiple CRTs in the process (e.g., the application's
// and ours, when they're linked statically), and we can only access our own.
// Therefore, we give the new handles the same values as the parent's, so that
// every CRT ends up using the new console.
//
// Must be called after ConnectCsrChild.
BOOL RestoreStdio() {
  struct StdHandle {
    DWORD id;
    const char* device;
    HANDLE value;
    bool reserved;
  };
  StdHandle std_handles[] = {
      {STD_INPUT_HANDLE, "CONIN$", GetStdHandle(STD_INPUT_HANDLE), false},
      {STD_OUTPUT_HANDLE, "CONOUT$", GetStdHandle(STD_OUTPUT_HANDLE), false},
      {STD_ERROR_HANDLE, "CONOUT$", GetStdHandle(STD_ERROR_HANDLE), false},
  };

  // Must be created before FreeConsole, which closes the parent's handles.
  // Otherwise, it could be given one of the values that we want to reserve.
  const HANDLE placeholder = CreateEventA(nullptr, FALSE, FALSE, nullptr);
  if (placeholder == nullptr) {
    LOG("FORKLIB: CreateEvent failed, 0x%X\n", GetLastError());
    return FALSE;
  }

  FreeConsole();

  // Reserve the values of the parent's handles, to prevent AllocConsole from
  // using them for something else
  for (auto& std_handle : std_handles) {
    if (std_handle.value == nullptr ||
        std_handle.value == INVALID_HANDLE_VALUE) {
      continue;
    }
    if (IsHandleOpen(std_handle.value)) {
      // This might be the placeholder from a previous iteration, in which case
      // the value simply gets reserved again
      CloseHandle(std_handle.value);
    }
    std_handle.reserved = DuplicateHandleTo(placeholder, std_handle.value);
  }

  const BOOL has_console = AllocConsole();
  if (!has_console) {
    LOG("FORKLIB: AllocConsole failed, 0x%X\n", GetLastError());
  }

  BOOL success = has_console;
  for (size_t i = 0; i < ARRAYSIZE(std_handles); ++i) {
    auto& std_handle = std_handles[i];
    // stdout and stderr often share the same handle
    bool already_restored = false;
    for (size_t j = 0; j < i; ++j) {
      if (std_handle.reserved && std_handles[j].value == std_handle.value) {
        already_restored =
            strcmp(std_handles[j].device, std_handle.device) == 0;
        // Input and output can't share a handle, use a new value
        std_handle.reserved = false;
      }
    }

    if (!already_restored) {
      SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
      HANDLE console = CreateFileA(
          std_handle.device, GENERIC_READ | GENERIC_WRITE,
          FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING, 0,
          nullptr);
      if (console == INVALID_HANDLE_VALUE) {
        LOG("FORKLIB: Failed to open %s, 0x%X\n", std_handle.device,
            GetLastError());
        success = FALSE;
      }
      if (std_handle.reserved) {
        // Release the placeholder
        CloseHandle(std_handle.value);
        if (console != INVALID_HANDLE_VALUE &&
            DuplicateHandleTo(console, std_handle.value)) {
          CloseHandle(console);
          console = std_handle.value;
        }
      }
      std_handle.value = console;
    }
    SetStdHandle(std_handle.id, std_handle.value);
  }

  CloseHandle(placeholder);
  return success;
}

#ifndef _WIN64
LONG WINAPI DiscardException(EXCEPTION_POINTERS* ExceptionInfo) {
  LOG("FORKLIB: Discarding exception %08x to %p, at instruction %08x\n",
      ExceptionInfo->ExceptionRecord->ExceptionCode,
      ExceptionInfo->ExceptionRecord->ExceptionAddress,
      ExceptionInfo->ContextRecord->Eip);
  return EXCEPTION_CONTINUE_EXECUTION;
}
#endif

}  // namespace forklib
