// dsound.dll proxy: the game imports DSOUND.dll, so a dsound.dll next to CotW-Win64-Shipping.exe is loaded at
// startup (on Linux/Proton with the launch option WINEDLLOVERRIDES="dsound=n,b" %command%). Every export is
// forwarded to the real dsound.dll from the system folder; DllMain (dllmain.cpp) starts the mod.
// x64 has a single calling convention, so pointer-sized parameters are enough to forward any argument list.
#include <windows.h>

namespace
{
    HMODULE g_real = nullptr;

    FARPROC realProc(const char* name)
    {
        HMODULE m = g_real;
        if (!m)
        {
            wchar_t path[MAX_PATH];
            const UINT n = GetSystemDirectoryW(path, MAX_PATH);
            if (!n || n >= MAX_PATH - 12) return nullptr;
            lstrcatW(path, L"\\dsound.dll");
            m = LoadLibraryW(path);
            if (!m) return nullptr;
            g_real = m;
        }
        return GetProcAddress(m, name);
    }

    using P = void*;
    constexpr HRESULT kFail = static_cast<HRESULT>(0x80004005L); // E_FAIL
}

#define FWD2(name)                                                                                     \
    extern "C" HRESULT WINAPI Proxy_##name(P a, P b)                                                   \
    {                                                                                                  \
        auto f = reinterpret_cast<HRESULT(WINAPI*)(P, P)>(realProc(#name));                            \
        return f ? f(a, b) : kFail;                                                                    \
    }
#define FWD3(name)                                                                                     \
    extern "C" HRESULT WINAPI Proxy_##name(P a, P b, P c)                                              \
    {                                                                                                  \
        auto f = reinterpret_cast<HRESULT(WINAPI*)(P, P, P)>(realProc(#name));                         \
        return f ? f(a, b, c) : kFail;                                                                 \
    }

FWD3(DirectSoundCreate)
FWD3(DirectSoundCreate8)
FWD2(DirectSoundEnumerateA)
FWD2(DirectSoundEnumerateW)
FWD3(DirectSoundCaptureCreate)
FWD3(DirectSoundCaptureCreate8)
FWD2(DirectSoundCaptureEnumerateA)
FWD2(DirectSoundCaptureEnumerateW)
FWD2(GetDeviceID)
FWD3(DllGetClassObject)

extern "C" HRESULT WINAPI Proxy_DirectSoundFullDuplexCreate(P a, P b, P c, P d, P e, P f, P g, P h, P i, P j)
{
    auto fn = reinterpret_cast<HRESULT(WINAPI*)(P, P, P, P, P, P, P, P, P, P)>(realProc("DirectSoundFullDuplexCreate"));
    return fn ? fn(a, b, c, d, e, f, g, h, i, j) : kFail;
}

extern "C" HRESULT WINAPI Proxy_DllCanUnloadNow()
{
    if (!g_real) return S_FALSE;
    auto fn = reinterpret_cast<HRESULT(WINAPI*)()>(realProc("DllCanUnloadNow"));
    return fn ? fn() : S_FALSE;
}
