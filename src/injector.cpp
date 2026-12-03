// Loads CotWReplayTakeover.dll (same folder as this exe) into a running CotW-Win64-Shipping.exe.
#include <Windows.h>
#include <TlHelp32.h>
#include <cstdio>
#include <cwchar>

int wmain()
{
    wchar_t dll[MAX_PATH];
    GetModuleFileNameW(nullptr, dll, MAX_PATH);
    wcscpy_s(wcsrchr(dll, L'\\') + 1, MAX_PATH - (wcsrchr(dll, L'\\') + 1 - dll), L"CotWReplayTakeover.dll");
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES) { wprintf(L"Missing %s\n", dll); return 1; }

    DWORD pid = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (_wcsicmp(pe.szExeFile, L"CotW-Win64-Shipping.exe") == 0) { pid = pe.th32ProcessID; break; }
    CloseHandle(snap);
    if (!pid) { wprintf(L"Game is not running.\n"); return 1; }

    HANDLE proc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!proc) { wprintf(L"OpenProcess failed (%lu). Try running as administrator.\n", GetLastError()); return 1; }

    const SIZE_T bytes = (wcslen(dll) + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    WriteProcessMemory(proc, remote, dll, bytes, nullptr);
    auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    HANDLE th = CreateRemoteThread(proc, nullptr, 0, loadLib, remote, 0, nullptr);
    if (!th) { wprintf(L"CreateRemoteThread failed (%lu)\n", GetLastError()); return 1; }
    WaitForSingleObject(th, 10000);
    DWORD code = 0; GetExitCodeThread(th, &code);
    VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
    CloseHandle(th); CloseHandle(proc);
    wprintf(code ? L"Injected into PID %lu. See CotWReplayTakeover.log next to the DLL.\n" : L"LoadLibrary failed in PID %lu.\n", pid);
    return code ? 0 : 1;
}
