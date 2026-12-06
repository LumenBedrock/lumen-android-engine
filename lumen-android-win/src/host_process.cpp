// run_process of lumen_host_api.h: CreateProcessW with stdout/stderr pipes, stdin from NUL, no console window.
// Only the three std handles are inherited (the game's sockets and files stay private).
#include <windows.h>
#include "common.h"
#include "../include/lumen_host_api.h"
#include <string>

static std::wstring wide(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

// appends one argument quoted so that CommandLineToArgvW and the MS CRT give it back unchanged
static void append_arg(std::wstring& cmd, const std::wstring& a) {
    if (!cmd.empty()) cmd += L' ';
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) { cmd += a; return; }
    cmd += L'"';
    for (size_t i = 0;; i++) {
        size_t bs = 0;
        while (i < a.size() && a[i] == L'\\') { bs++; i++; }
        if (i == a.size()) { cmd.append(bs * 2, L'\\'); break; }       // backslashes before the closing quote double
        if (a[i] == L'"') cmd.append(bs * 2 + 1, L'\\');               // and before a literal quote, plus one
        else cmd.append(bs, L'\\');
        cmd += a[i];
    }
    cmd += L'"';
}

// reads what the pipe has now, without blocking
static bool drain(HANDLE h, LumenDataSink sink, void* user) {
    char buf[4096];
    DWORD avail = 0, n = 0;
    bool any = false;
    while (PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) && avail && ReadFile(h, buf, avail < sizeof buf ? avail : sizeof buf, &n, nullptr) && n) {
        if (sink) sink(user, buf, n);
        any = true;
    }
    return any;
}

GAPI int host_run_process(const char* const* argv, int timeout_ms, LumenDataSink on_out, LumenDataSink on_err, void* user, int* exit_code) {
    std::wstring cmd;
    for (auto a = argv; *a; a++) append_arg(cmd, wide(*a));
    SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
    HANDLE out_r, out_w, err_r, err_w;
    CreatePipe(&out_r, &out_w, &sa, 0);
    CreatePipe(&err_r, &err_w, &sa, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
    HANDLE in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE inherit[] = {in, out_w, err_w};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::string attrs(size, '\0');
    auto list = (LPPROC_THREAD_ATTRIBUTE_LIST)&attrs[0];
    InitializeProcThreadAttributeList(list, 1, 0, &size);
    UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr, nullptr);
    STARTUPINFOEXW si = {};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in;
    si.StartupInfo.hStdOutput = out_w;
    si.StartupInfo.hStdError = err_w;
    si.lpAttributeList = list;
    PROCESS_INFORMATION pi = {};
    BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                             &si.StartupInfo, &pi);
    DWORD err = GetLastError();
    DeleteProcThreadAttributeList(list);
    CloseHandle(in);
    CloseHandle(out_w); // the child holds its own copies
    CloseHandle(err_w);
    int r = 0;
    if (!ok) {
        lumen_log("run_process: CreateProcessW(%s) failed: error %lu", argv[0], err);
        r = LUMEN_PROC_ERR_START;
    } else {
        DWORD start = GetTickCount();
        for (;;) {
            bool exited = WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0;
            bool got = drain(out_r, on_out, user) | drain(err_r, on_err, user); // both: a full pipe would stall the child
            if (exited) break;
            if (timeout_ms > 0 && GetTickCount() - start >= (DWORD)timeout_ms) {
                TerminateProcess(pi.hProcess, 1);
                r = LUMEN_PROC_ERR_TIMEOUT;
                break;
            }
            if (!got) WaitForSingleObject(pi.hProcess, 10);
        }
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        *exit_code = (int)code;
        lumen_log("run_process: %s -> %s %lu after %lu ms", argv[0], r ? "killed after timeout, exit code" : "exit code", code, GetTickCount() - start);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(out_r);
    CloseHandle(err_r);
    return r;
}
