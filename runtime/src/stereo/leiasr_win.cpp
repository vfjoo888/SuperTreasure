// LeiaSR weaving (leiasr_win.h). The SR runtime is MSVC C++: its classes are called through their exported (mangled)
// member functions with `this` as the first argument (x64 Microsoft ABI), and the calls go through guarded_call, a
// small SEH frame of our own, so an MSVC exception the runtime throws (no SR service, no display) or a fault inside
// it becomes an error here instead of ending the game. (A C++ catch cannot do that: the MinGW unwinder passes over
// foreign exceptions.)
#ifdef _WIN32

#include "stereo/leiasr_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef RRF_SUBKEY_WOW6464KEY  // Missing in some MinGW headers
#define RRF_SUBKEY_WOW6464KEY 0x00010000
#endif
#include <d3d11.h>
#include <dxgi1_2.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

#include <nx/runtime.h>

// ---- the SEH guard ----------------------------------------------------------------------------------------------
//
// int nx_sr_guarded_call(void (*fn)(void*), void* arg): calls fn(arg) and returns 0, or 1 when an exception left fn.
// Its frame has nx_sr_seh_handler as exception handler: the handler unwinds to nx_sr_guard_landing (running the
// runtime's own destructors on the way, as __except does) with 1 in rax; the landing runs with the stack as it was at
// the call, so it restores rsp from rbp before leaving.

extern "C" int nx_sr_guarded_call(void (*fn)(void*), void* arg);
extern "C" void nx_sr_guard_landing();

asm(R"(
    .text
    .p2align 4
    .globl nx_sr_guarded_call
    .def nx_sr_guarded_call; .scl 2; .type 32; .endef
    .seh_proc nx_sr_guarded_call
    .seh_handler nx_sr_seh_handler, @except
nx_sr_guarded_call:
    pushq %rbp
    .seh_pushreg %rbp
    movq %rsp, %rbp
    .seh_setframe %rbp, 0
    subq $32, %rsp
    .seh_stackalloc 32
    .seh_endprologue
    movq %rcx, %rax
    movq %rdx, %rcx
    callq *%rax
    nop
    xorl %eax, %eax
    leaq 0(%rbp), %rsp
    popq %rbp
    retq
    .globl nx_sr_guard_landing
nx_sr_guard_landing:
    leaq 0(%rbp), %rsp
    popq %rbp
    retq
    .seh_endproc
)");

namespace {
thread_local DWORD t_exception_code = 0;
}

extern "C" EXCEPTION_DISPOSITION nx_sr_seh_handler(EXCEPTION_RECORD* rec, void* frame, CONTEXT* ctx,
                                                   DISPATCHER_CONTEXT* dc) {
    if (rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) return ExceptionContinueSearch;
    // informational codes (thread names, debug output) are not failures: let them pass
    if ((rec->ExceptionCode & 0xC0000000u) == 0x40000000u) return ExceptionContinueSearch;
    t_exception_code = rec->ExceptionCode;
    // the context unwound to this frame has its rbp back (.seh_setframe %rbp, 0); the landing leaves through it and
    // returns 1
    RtlUnwindEx(frame, reinterpret_cast<void*>(&nx_sr_guard_landing), rec, reinterpret_cast<void*>(uintptr_t(1)), ctx,
                dc->HistoryTable);
    return ExceptionContinueSearch;  // (not reached)
}

namespace nx::stereo::leiasr {
namespace {

// Calls f() under the SEH guard. f must not own objects with destructors (they would not run on an exception).
template <class F>
bool guarded(F&& f) {
    t_exception_code = 0;
    using Fn = std::remove_reference_t<F>;
    return nx_sr_guarded_call([](void* p) { (*static_cast<Fn*>(p))(); }, &f) == 0;
}

const char* exception_text(DWORD code) {
    switch (code) {
        case 0xE06D7363u: return "the SR runtime reported an error (is the SR service running and the display connected?)";
        case 0xC0000005u: return "the SR runtime crashed (access violation)";
        default: return "the SR runtime raised an exception";
    }
}

// ---- the runtime ------------------------------------------------------------------------------------------------

struct SRContext;  // opaque

using FnNewContext = SRContext* (*)();
using FnInitContext = void (*)(SRContext*);
using FnDeleteContext = void (*)(SRContext*);
using FnWeaverCtor = void* (*)(void* self, SRContext* ctx, ID3D11Device*, ID3D11DeviceContext*, unsigned, unsigned,
                               DXGI_FORMAT, HWND);
using FnWeaverDtor = void (*)(void* self);
using FnSetInput = void (*)(void* self, ID3D11ShaderResourceView*);
using FnWeave = void (*)(void* self, unsigned, unsigned);
using FnSetLatencyFrames = void (*)(void* self, uint64_t);
using FnSetSrgb = void (*)(void* self, bool, bool);
using FnSetWindow = void (*)(void* self, HWND);
using FnLensCreate = void* (*)(SRContext*);
using FnLensCall = void (*)(void*);
using FnD3D11CreateDevice = decltype(&D3D11CreateDevice);
using FnCreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);

// SimulatedRealityDirectX.dll: SR::PredictingDX11Weaver and its base SR::DX11WeaverBase
constexpr const char* kWeaverCtor =
    "??0PredictingDX11Weaver@SR@@QEAA@AEAVSRContext@1@PEAUID3D11Device@@PEAUID3D11DeviceContext@@IIW4DXGI_FORMAT@@"
    "PEAUHWND__@@@Z";
constexpr const char* kWeaverDtor = "??1PredictingDX11Weaver@SR@@QEAA@XZ";
constexpr const char* kSetInput = "?setInputFrameBuffer@DX11WeaverBase@SR@@QEAAXPEAUID3D11ShaderResourceView@@@Z";
constexpr const char* kWeave = "?weave@DX11WeaverBase@SR@@QEAAXII@Z";
constexpr const char* kSetLatencyFrames = "?setLatencyInFrames@PredictingDX11Weaver@SR@@QEAAX_K@Z";
constexpr const char* kSetSrgb = "?setShaderSRGBConversion@DX11WeaverBase@SR@@QEAAX_N0@Z";
constexpr const char* kSetWindow = "?setWindowHandle@DX11WeaverBase@SR@@QEAAXPEAUHWND__@@@Z";

struct State {
    HMODULE core = nullptr, dx = nullptr, displays = nullptr;
    std::string dir;
    FnNewContext new_ctx = nullptr;
    FnInitContext init_ctx = nullptr;
    FnDeleteContext delete_ctx = nullptr;
    FnWeaverCtor weaver_ctor = nullptr;
    FnWeaverDtor weaver_dtor = nullptr;
    FnSetInput set_input = nullptr;
    FnWeave weave = nullptr;
    FnSetLatencyFrames set_latency = nullptr;
    FnSetSrgb set_srgb = nullptr;
    FnSetWindow set_window = nullptr;
    FnLensCreate lens_create = nullptr;      // SimulatedRealityDisplays.dll (C exports)
    FnLensCall lens_enable = nullptr, lens_disable = nullptr, lens_delete = nullptr;
    FnD3D11CreateDevice d3d11_create = nullptr;
    FnCreateDXGIFactory1 dxgi_factory = nullptr;

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Query* done = nullptr;
    SRContext* sr = nullptr;
    void* lens = nullptr;
    alignas(16) unsigned char weaver_mem[4096];  // the weaver object (a pimpl: 8 bytes in SR 1.x; room to spare)
    bool weaver_live = false;
    HWND hwnd = nullptr;
    // setWindow re-reads the window's place on the display: about 4.6 ms a call (SpatialLabs 1.x, 3840 x 2160), so
    // it is called when the weaver is made and when the window moves or is resized, not before every weave
    bool window_known = false;
    RECT window_rect{};

    uint32_t w = 0, h = 0;
    ID3D11Texture2D* in = nullptr;  // views side by side, 2w x h
    ID3D11ShaderResourceView* in_srv = nullptr;
    ID3D11Texture2D* out = nullptr;  // woven, w x h
    ID3D11RenderTargetView* out_rtv = nullptr;
} S;

void set_err(char* err, int len, const char* fmt, ...) {
    if (!err || len <= 0) return;
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(err, size_t(len), fmt, ap);
    va_end(ap);
}

template <class T>
void release(T*& p) {
    if (p) p->Release(), p = nullptr;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool has_runtime(const std::wstring& dir) {
    return !dir.empty() && GetFileAttributesW((dir + L"\\SimulatedRealityDirectX.dll").c_str()) != INVALID_FILE_ATTRIBUTES &&
           GetFileAttributesW((dir + L"\\SimulatedRealityCore.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring env(const wchar_t* name) {
    wchar_t buf[32768];
    const DWORD n = GetEnvironmentVariableW(name, buf, DWORD(std::size(buf)));
    return n && n < std::size(buf) ? std::wstring(buf, n) : std::wstring();
}

std::wstring reg_string(HKEY root, const wchar_t* key, const wchar_t* value) {
    wchar_t buf[1024];
    DWORD size = sizeof buf;
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buf,
                     &size) != ERROR_SUCCESS)
        return {};
    return buf;
}

std::wstring exe_dir() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path, n);
    const size_t slash = s.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : s.substr(0, slash);
}

// The runtime inside an install folder: the folder itself, its bin or Platform\bin, or (a few levels down) any
// folder holding the SR DLLs.
void add_install_root(std::vector<std::wstring>& out, const std::wstring& root, int depth = 3) {
    if (root.empty() || GetFileAttributesW(root.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    for (const wchar_t* sub : {L"", L"\\bin", L"\\Platform\\bin", L"\\Platform", L"\\x64", L"\\bin\\x64"})
        out.push_back(root + sub);
    if (depth <= 0) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        if (!_wcsicmp(fd.cFileName, L"x86") || !_wcsicmp(fd.cFileName, L"win32")) continue;  // 32-bit builds
        add_install_root(out, root + L"\\" + fd.cFileName, depth - 1);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Where to look, in order: an override (NX_LEIASR_DIR), the installed SR platform (its registry key, then the
// folders the Acer SpatialLabs, Samsung Odyssey 3D / LeiaSR and Dimenco installers use, then the PATH), and last the
// game's own folder, for a user without the display software who copied the runtime there.
std::vector<std::wstring> candidate_dirs() {
    std::vector<std::wstring> dirs;
    if (std::wstring o = env(L"NX_LEIASR_DIR"); !o.empty()) add_install_root(dirs, o, 1);
    // the SR platform's installer records its folder (Acer SpatialLabs, LeiaSR)
    for (const wchar_t* key : {L"SOFTWARE\\Dimenco\\Simulated Reality", L"SOFTWARE\\Leia\\LeiaSR",
                               L"SOFTWARE\\LeiaSR", L"SOFTWARE\\Leia Inc\\LeiaSR"}) {
        for (const wchar_t* value : {(const wchar_t*)nullptr, L"InstallDir", L"InstallPath", L"Path"})
            if (std::wstring d = reg_string(HKEY_LOCAL_MACHINE, key, value); !d.empty()) add_install_root(dirs, d, 1);
    }
    std::wstring pf = env(L"ProgramW6432");
    if (pf.empty()) pf = env(L"ProgramFiles");
    if (pf.empty()) pf = L"C:\\Program Files";
    for (const wchar_t* sub : {L"\\LeiaSR", L"\\Acer\\SpatialLabs\\Platform", L"\\Acer\\SpatialLabs",
                               L"\\Samsung\\Odyssey 3D", L"\\Samsung\\LeiaSR", L"\\Odyssey 3D Hub\\LeiaSR",
                               L"\\Leia Inc\\LeiaSR", L"\\Leia\\LeiaSR", L"\\Simulated Reality"})
        add_install_root(dirs, pf + sub, 3);
    // the installers also put the runtime on the PATH
    const std::wstring path = env(L"PATH");
    for (size_t a = 0; a <= path.size();) {
        size_t b = path.find(L';', a);
        if (b == std::wstring::npos) b = path.size();
        if (b > a) dirs.push_back(path.substr(a, b - a));
        a = b + 1;
    }
    dirs.push_back(exe_dir());
    return dirs;
}

HMODULE load(const std::wstring& dir, const wchar_t* name) {
    // the SR DLL's own dependencies (opencv, glog, the trackers, the MSVC runtime) come from its folder
    return LoadLibraryExW((dir + L"\\" + name).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
}

template <class F>
bool proc(HMODULE m, const char* name, F& out) {
    out = reinterpret_cast<F>(GetProcAddress(m, name));
    return out != nullptr;
}

void unload_runtime() {
    if (S.displays) FreeLibrary(S.displays);
    if (S.dx) FreeLibrary(S.dx);
    if (S.core) FreeLibrary(S.core);
    S.core = S.dx = S.displays = nullptr;
}

bool load_from(const std::wstring& dir, std::string& why) {
    S.core = load(dir, L"SimulatedRealityCore.dll");
    S.dx = S.core ? load(dir, L"SimulatedRealityDirectX.dll") : nullptr;
    if (!S.core || !S.dx) {
        char b[96];
        std::snprintf(b, sizeof b, "could not load it (error %lu)", GetLastError());
        why = b;
        unload_runtime();
        return false;
    }
    S.displays = load(dir, L"SimulatedRealityDisplays.dll");  // optional: the lens hint
    const bool ok = proc(S.core, "newSRContext", S.new_ctx) && proc(S.core, "initializeSRContext", S.init_ctx) &&
                    proc(S.core, "deleteSRContext", S.delete_ctx) && proc(S.dx, kWeaverCtor, S.weaver_ctor) &&
                    proc(S.dx, kWeaverDtor, S.weaver_dtor) && proc(S.dx, kSetInput, S.set_input) &&
                    proc(S.dx, kWeave, S.weave);
    if (!ok) {
        why = "it lacks the Direct3D 11 weaver";
        unload_runtime();
        return false;
    }
    proc(S.dx, kSetLatencyFrames, S.set_latency);
    proc(S.dx, kSetSrgb, S.set_srgb);
    proc(S.dx, kSetWindow, S.set_window);
    if (S.displays) {
        proc(S.displays, "createSwitchableLensHint", S.lens_create);
        proc(S.displays, "lensEnableHint", S.lens_enable);
        proc(S.displays, "lensDisableHint", S.lens_disable);
        proc(S.displays, "deleteSwitchableLensHint", S.lens_delete);
    }
    S.dir = narrow(dir);
    return true;
}

bool load_runtime(char* err, int len) {
    if (S.core && S.dx) return true;
    std::wstring last_dir;
    std::string last_why;
    for (const std::wstring& dir : candidate_dirs()) {
        if (!has_runtime(dir)) continue;
        std::string why;
        if (load_from(dir, why)) {
            nx::log("stereo: LeiaSR runtime from %s", S.dir.c_str());
            return true;
        }
        nx::log("stereo: LeiaSR runtime in %s skipped: %s", narrow(dir).c_str(), why.c_str());
        last_dir = dir, last_why = why;
    }
    if (!last_dir.empty())
        set_err(err, len, "the SR runtime in %s %s", narrow(last_dir).c_str(), last_why.c_str());
    else
        set_err(err, len,
                "no LeiaSR runtime found: install the display's software (Acer SpatialLabs, Samsung Odyssey 3D Hub / "
                "LeiaSR), or copy SimulatedRealityCore.dll, SimulatedRealityDirectX.dll and their DLLs next to the "
                "game");
    return false;
}

bool load_d3d(char* err, int len) {
    if (S.d3d11_create && S.dxgi_factory) return true;
    HMODULE d3d11 = LoadLibraryW(L"d3d11.dll"), dxgi = LoadLibraryW(L"dxgi.dll");
    if (d3d11) S.d3d11_create = reinterpret_cast<FnD3D11CreateDevice>(GetProcAddress(d3d11, "D3D11CreateDevice"));
    if (dxgi) S.dxgi_factory = reinterpret_cast<FnCreateDXGIFactory1>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
    if (!S.d3d11_create) return set_err(err, len, "Direct3D 11 is not available"), false;
    return true;
}

IDXGIAdapter* adapter_for(const LUID* luid) {
    if (!luid || !S.dxgi_factory) return nullptr;
    IDXGIFactory1* f = nullptr;
    if (FAILED(S.dxgi_factory(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f)))) return nullptr;
    IDXGIAdapter* found = nullptr;
    IDXGIAdapter* a = nullptr;
    for (UINT i = 0; f->EnumAdapters(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC d{};
        a->GetDesc(&d);
        if (d.AdapterLuid.LowPart == luid->LowPart && d.AdapterLuid.HighPart == luid->HighPart) {
            found = a;
            break;
        }
        a->Release();
    }
    f->Release();
    return found;
}

void destroy_weaver() {
    if (!S.weaver_live) return;
    guarded([] { S.weaver_dtor(S.weaver_mem); });
    S.weaver_live = false;
}

void release_textures() {
    release(S.in_srv);
    release(S.in);
    release(S.out_rtv);
    release(S.out);
    S.w = S.h = 0;
}

void shutdown_all() {
    release_textures();
    destroy_weaver();
    if (S.lens) {
        void* lens = S.lens;
        if (S.lens_disable) guarded([lens] { S.lens_disable(lens); });
        if (S.lens_delete) guarded([lens] { S.lens_delete(lens); });
        S.lens = nullptr;
    }
    if (S.sr) {
        SRContext* sr = S.sr;
        guarded([sr] { S.delete_ctx(sr); });
        S.sr = nullptr;
    }
    release(S.done);
    if (S.ctx) S.ctx->ClearState(), S.ctx->Flush();
    release(S.ctx);
    release(S.dev);
}

bool create_weaver(uint32_t w, uint32_t h, char* err, int len) {
    destroy_weaver();
    std::memset(S.weaver_mem, 0, sizeof S.weaver_mem);
    const bool ok = guarded([w, h] {
        S.weaver_ctor(S.weaver_mem, S.sr, S.dev, S.ctx, w * 2, h, DXGI_FORMAT_R8G8B8A8_UNORM, S.hwnd);
    });
    if (!ok) return set_err(err, len, "creating the weaver failed: %s", exception_text(t_exception_code)), false;
    S.weaver_live = true;
    S.window_known = false;  // (the new weaver is told the window at its first weave)
    // the views hold sRGB-encoded colours in a UNORM texture: the weaver blends in linear light
    if (S.set_srgb) guarded([] { S.set_srgb(S.weaver_mem, true, true); });
    if (S.set_latency) guarded([] { S.set_latency(S.weaver_mem, 2); });  // woven now, on screen about 2 frames later
    return true;
}

bool make_shared(uint32_t w, uint32_t h, UINT bind, ID3D11Texture2D*& tex, void** handle, char* err, int len) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w, d.Height = h, d.MipLevels = 1, d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = bind;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    HRESULT hr = S.dev->CreateTexture2D(&d, nullptr, &tex);
    if (FAILED(hr)) return set_err(err, len, "CreateTexture2D %ux%u failed (0x%08lx)", w, h, hr), false;
    IDXGIResource1* r = nullptr;
    hr = tex->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&r));
    if (FAILED(hr)) return set_err(err, len, "IDXGIResource1 missing (0x%08lx)", hr), false;
    HANDLE hnd = nullptr;
    hr = r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hnd);
    r->Release();
    if (FAILED(hr)) return set_err(err, len, "CreateSharedHandle failed (0x%08lx)", hr), false;
    *handle = hnd;
    return true;
}

}  // namespace

const char* runtime_dir() { return S.dir.c_str(); }

bool init(const void* luid, void* hwnd, char* err, int err_len) {
    shutdown_all();
    if (!load_runtime(err, err_len) || !load_d3d(err, err_len)) return false;
    S.hwnd = HWND(hwnd);
    IDXGIAdapter* adapter = adapter_for(static_cast<const LUID*>(luid));
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = S.d3d11_create(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                levels, 2, D3D11_SDK_VERSION, &S.dev, nullptr, &S.ctx);
    if (adapter) adapter->Release();
    if (FAILED(hr)) return set_err(err, err_len, "D3D11CreateDevice failed (0x%08lx)", hr), false;
    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
    S.dev->CreateQuery(&qd, &S.done);

    SRContext* sr = nullptr;
    if (!guarded([&sr] { sr = S.new_ctx(); }) || !sr) {
        set_err(err, err_len, "no SR service or display (is the display's software running?)");
        shutdown_all();
        return false;
    }
    S.sr = sr;
    // the weaver is made before the context is initialized, as the SR samples do; resize sets its real size
    if (!create_weaver(1920, 1080, err, err_len)) return shutdown_all(), false;
    if (S.lens_create) {
        void* lens = nullptr;
        if (guarded([&lens, sr] { lens = S.lens_create(sr); }) && lens) {
            S.lens = lens;
            if (S.lens_enable) guarded([lens] { S.lens_enable(lens); });
        }
    }
    if (!guarded([sr] { S.init_ctx(sr); })) {
        set_err(err, err_len, "starting the SR context failed: %s", exception_text(t_exception_code));
        shutdown_all();
        return false;
    }
    return true;
}

bool resize(uint32_t w, uint32_t h, void** input_handle, void** output_handle, char* err, int err_len) {
    if (!S.dev || !S.sr) return set_err(err, err_len, "not initialized"), false;
    *input_handle = *output_handle = nullptr;
    release_textures();
    if (!make_shared(w * 2, h, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, S.in, input_handle, err, err_len))
        return false;
    if (!make_shared(w, h, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, S.out, output_handle, err,
                     err_len)) {
        CloseHandle(*input_handle);
        *input_handle = nullptr;
        return false;
    }
    HRESULT hr = S.dev->CreateShaderResourceView(S.in, nullptr, &S.in_srv);
    if (SUCCEEDED(hr)) hr = S.dev->CreateRenderTargetView(S.out, nullptr, &S.out_rtv);
    if (FAILED(hr)) {
        CloseHandle(*input_handle), CloseHandle(*output_handle);
        *input_handle = *output_handle = nullptr;
        return set_err(err, err_len, "could not create the weaver's views (0x%08lx)", hr), false;
    }
    S.w = w, S.h = h;
    if (!create_weaver(w, h, err, err_len)) {
        CloseHandle(*input_handle), CloseHandle(*output_handle);
        *input_handle = *output_handle = nullptr;
        return false;
    }
    ID3D11ShaderResourceView* srv = S.in_srv;
    if (!guarded([srv] { S.set_input(S.weaver_mem, srv); }))
        return set_err(err, err_len, "setting the weaver's input failed: %s", exception_text(t_exception_code)), false;
    return true;
}

bool weave(char* err, int err_len) {
    if (!S.weaver_live || !S.out_rtv) return set_err(err, err_len, "not initialized"), false;
    if (S.set_window) {
        RECT r{};
        if (!GetWindowRect(S.hwnd, &r) || !S.window_known || std::memcmp(&r, &S.window_rect, sizeof r) != 0) {
            guarded([] { S.set_window(S.weaver_mem, S.hwnd); });
            S.window_rect = r;
            S.window_known = true;
        }
    }
    S.ctx->OMSetRenderTargets(1, &S.out_rtv, nullptr);
    D3D11_VIEWPORT vp{0.0f, 0.0f, float(S.w), float(S.h), 0.0f, 1.0f};
    S.ctx->RSSetViewports(1, &vp);
    const uint32_t w = S.w, h = S.h;
    const bool ok = guarded([w, h] { S.weave(S.weaver_mem, w, h); });
    // unbind, so the next frame's Vulkan writes to the views do not race a bound view
    ID3D11RenderTargetView* none = nullptr;
    S.ctx->OMSetRenderTargets(1, &none, nullptr);
    if (S.done) {
        S.ctx->End(S.done);
        S.ctx->Flush();
        BOOL fin = FALSE;
        for (int spin = 0; spin < 200000; ++spin) {
            if (S.ctx->GetData(S.done, &fin, sizeof fin, 0) == S_OK && fin) break;
            if (spin > 64) Sleep(0);
        }
    } else {
        S.ctx->Flush();
    }
    if (!ok) return set_err(err, err_len, "weaving failed: %s", exception_text(t_exception_code)), false;
    return true;
}

void shutdown() { shutdown_all(); }

}  // namespace nx::stereo::leiasr

#endif  // _WIN32
