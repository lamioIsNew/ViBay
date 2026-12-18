// MoreFun phone native render probe (VISE plugin, temporary instrumentation)
// Hooks DX12 COM vtables to discover the phone screen render target and how
// the game's UI renderer draws into it. No Windows are created here.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <vise.h>
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

static FILE* g_log = nullptr;
static std::mutex g_log_mu;

static void mf_log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_log_mu);
    if (!g_log) {
        wchar_t path[MAX_PATH]{};
        HMODULE hm = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&mf_log), &hm);
        if (GetModuleFileNameW(hm, path, MAX_PATH)) {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (slash) *slash = 0;
            slash = wcsrchr(path, L'\\'); // plugins -> bin
            if (slash) *slash = 0;
            wcscat_s(path, L"\\mf_phone.log");
            g_log = _wfopen(path, L"a");
        }
    }
    if (!g_log) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fputs(buf, g_log);
    fputc('\n', g_log);
    fflush(g_log);
}

// ---------------------------------------------------------------------------
// Vtable hooking
// ---------------------------------------------------------------------------
static bool patch_vtable_slot(void* vtable, int slot, void* detour, void** out_orig) {
    void** fn = reinterpret_cast<void**>(vtable) + slot;
    DWORD old = 0;
    if (!VirtualProtect(fn, sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    *out_orig = *fn;
    *fn = detour;
    VirtualProtect(fn, sizeof(void*), old, &old);
    return true;
}

struct ResRec {
    UINT w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
    UINT16 depthOrArraySize = 0;
    UINT16 mipLevels = 0;
    bool candidate = false;
};

static std::mutex g_mu;
static std::unordered_map<void*, ResRec> g_res;
static std::unordered_map<SIZE_T, void*> g_rtv; // CPU descriptor ptr -> resource
static std::unordered_map<void*, void*> g_cl_rt; // command list -> candidate resource bound
static std::unordered_map<void*, uint32_t> g_cl_draws;

// ---------------------------------------------------------------------------
// ID3D12Device hooks
// ---------------------------------------------------------------------------
using FnCreateCommittedResource = HRESULT (STDMETHODCALLTYPE*)(
    ID3D12Device*, const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
    const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*,
    REFIID, void**);
static FnCreateCommittedResource g_orig_ccr = nullptr;

static HRESULT STDMETHODCALLTYPE det_ccr(
    ID3D12Device* self, const D3D12_HEAP_PROPERTIES* hp, D3D12_HEAP_FLAGS hf,
    const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES st, const D3D12_CLEAR_VALUE* cv,
    REFIID riid, void** out) {
    HRESULT hr = g_orig_ccr(self, hp, hf, desc, st, cv, riid, out);
    if (SUCCEEDED(hr) && out && *out && desc) {
        void* ptr = *out;
        bool tex2d = desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        bool big = tex2d && desc->Width >= 64 && desc->Height >= 64;
        bool rt = (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0;
        if (big && (rt || desc->Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc->Width == 512 || desc->Height == 512)) {
            ResRec rec{(UINT)desc->Width, (UINT)desc->Height, desc->Format, desc->Flags, desc->DepthOrArraySize, desc->MipLevels,
                       desc->Format == DXGI_FORMAT_R8G8B8A8_UNORM && desc->Width == 512 && desc->Height == 512};
            {
                std::lock_guard<std::mutex> lk(g_mu);
                g_res[ptr] = rec;
            }
            mf_log("[RES] ptr=%p %ux%u fmt=%d flags=0x%x arr=%u mips=%u state=%d heap=%d%s",
                   ptr, rec.w, rec.h, (int)rec.fmt, (unsigned)rec.flags, rec.depthOrArraySize, rec.mipLevels,
                   (int)st, hp ? (int)hp->Type : -1, rec.candidate ? " CANDIDATE" : "");
        }
    }
    return hr;
}

using FnCreateRTV = void (STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
static FnCreateRTV g_orig_crtv = nullptr;

static void STDMETHODCALLTYPE det_crtv(ID3D12Device* self, ID3D12Resource* res, const D3D12_RENDER_TARGET_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) {
    g_orig_crtv(self, res, desc, h);
    if (res) {
        bool cand = false;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            g_rtv[h.ptr] = res;
            auto rit = g_res.find(res);
            cand = rit != g_res.end() && rit->second.candidate;
        }
        if (cand) mf_log("[RTV_CAND] res=%p rtv=0x%llx", res, (unsigned long long)h.ptr);
    }
}

using FnBarrier = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
static FnBarrier g_orig_barrier = nullptr;
static void STDMETHODCALLTYPE det_barrier(ID3D12GraphicsCommandList* self, UINT n, const D3D12_RESOURCE_BARRIER* barriers) {
    if (barriers && n > 0) {
        std::lock_guard<std::mutex> lk(g_mu);
        for (UINT i = 0; i < n; ++i) {
            if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION && barriers[i].Transition.pResource) {
                auto rit = g_res.find(barriers[i].Transition.pResource);
                if (rit != g_res.end() && rit->second.candidate) {
                    mf_log("[BARRIER] cl=%p res=%p before=%d after=%d sub=%u", (void*)self, (void*)barriers[i].Transition.pResource,
                           (int)barriers[i].Transition.StateBefore, (int)barriers[i].Transition.StateAfter,
                           (unsigned)barriers[i].Transition.Subresource);
                }
            }
        }
    }
    g_orig_barrier(self, n, barriers);
}

using FnCreateSRV = void (STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
static FnCreateSRV g_orig_csrv = nullptr;

static void STDMETHODCALLTYPE det_csrv(ID3D12Device* self, ID3D12Resource* res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) {
    g_orig_csrv(self, res, desc, h);
}

using FnCreatePlaced = HRESULT (STDMETHODCALLTYPE*)(
    ID3D12Device*, ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
    const D3D12_CLEAR_VALUE*, REFIID, void**);
static FnCreatePlaced g_orig_cpr = nullptr;

static HRESULT STDMETHODCALLTYPE det_cpr(
    ID3D12Device* self, ID3D12Heap* heap, UINT64 offset, const D3D12_RESOURCE_DESC* desc,
    D3D12_RESOURCE_STATES st, const D3D12_CLEAR_VALUE* cv, REFIID riid, void** out) {
    HRESULT hr = g_orig_cpr(self, heap, offset, desc, st, cv, riid, out);
    if (SUCCEEDED(hr) && out && *out && desc) {
        bool tex2d = desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        if (tex2d && desc->Width >= 256 && desc->Height >= 256) {
            mf_log("[PLACED] ptr=%p %llux%llu fmt=%d flags=0x%x state=%d", *out,
                   (unsigned long long)desc->Width, (unsigned long long)desc->Height,
                   (int)desc->Format, (unsigned)desc->Flags, (int)st);
        }
    }
    return hr;
}

using FnCreateReserved = HRESULT (STDMETHODCALLTYPE*)(
    ID3D12Device*, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**);
static FnCreateReserved g_orig_cres = nullptr;

static HRESULT STDMETHODCALLTYPE det_cres(
    ID3D12Device* self, const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES st,
    const D3D12_CLEAR_VALUE* cv, REFIID riid, void** out) {
    HRESULT hr = g_orig_cres(self, desc, st, cv, riid, out);
    if (SUCCEEDED(hr) && out && *out && desc && desc->Width >= 256 && desc->Height >= 256) {
        mf_log("[RESERVED] ptr=%p %llux%llu fmt=%d flags=0x%x", *out,
               (unsigned long long)desc->Width, (unsigned long long)desc->Height,
               (int)desc->Format, (unsigned)desc->Flags);
    }
    return hr;
}

// ---------------------------------------------------------------------------
// ID3D12GraphicsCommandList hooks
// ---------------------------------------------------------------------------
using FnOMSetRT = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*);
static FnOMSetRT g_orig_omset = nullptr;

static void STDMETHODCALLTYPE det_omset(ID3D12GraphicsCommandList* self, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rtvs, BOOL single, const D3D12_CPU_DESCRIPTOR_HANDLE* dsv) {
    void* cand = nullptr;
    if (n > 0 && rtvs) {
        std::lock_guard<std::mutex> lk(g_mu);
        for (UINT i = 0; i < n; ++i) {
            auto it = g_rtv.find(rtvs[i].ptr);
            if (it == g_rtv.end()) continue;
            auto rit = g_res.find(it->second);
            if (rit != g_res.end() && rit->second.candidate) {
                cand = it->second;
                break;
            }
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        void* prev = nullptr;
        auto it = g_cl_rt.find(self);
        if (it != g_cl_rt.end()) prev = it->second;
        if (cand != nullptr) {
            g_cl_rt[self] = cand;
        } else {
            g_cl_rt.erase(self);
        }
        if (prev != cand) {
            auto dit = g_cl_draws.find(self);
            uint32_t draws = dit != g_cl_draws.end() ? dit->second : 0;
            if (prev != nullptr || cand != nullptr) {
                mf_log("[OMSET] cl=%p n=%u prev=%p cand=%p draws_since=%u", (void*)self, n, prev, cand, draws);
            }
            g_cl_draws[self] = 0;
        }
    }
    g_orig_omset(self, n, rtvs, single, dsv);
}

using FnClearRTV = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, D3D12_CPU_DESCRIPTOR_HANDLE, const FLOAT[4], UINT, const D3D12_RECT*);
static FnClearRTV g_orig_clear = nullptr;

static void STDMETHODCALLTYPE det_clear(ID3D12GraphicsCommandList* self, D3D12_CPU_DESCRIPTOR_HANDLE rtv, const FLOAT color[4], UINT n, const D3D12_RECT* rects) {
    bool cand = false;
    void* res = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_rtv.find(rtv.ptr);
        if (it != g_rtv.end()) {
            res = it->second;
            auto rit = g_res.find(res);
            cand = rit != g_res.end() && rit->second.candidate;
        }
    }
    if (cand) {
        static std::atomic<int> counter{0};
        int c = counter.fetch_add(1);
        if (c < 40 || (c % 120) == 0) {
            mf_log("[CLEAR] cl=%p res=%p color=(%.2f,%.2f,%.2f,%.2f) n=%u count=%d", (void*)self, res,
                   color ? color[0] : 0.f, color ? color[1] : 0.f, color ? color[2] : 0.f, color ? color[3] : 0.f, n, c + 1);
        }
    }
    g_orig_clear(self, rtv, color, n, rects);
}

using FnDraw = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
using FnDrawIdx = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, INT, UINT, UINT);
static FnDraw g_orig_draw = nullptr;
static FnDrawIdx g_orig_drawidx = nullptr;

static void note_draw(ID3D12GraphicsCommandList* self, UINT vc, UINT ic, UINT a, UINT b, bool indexed) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_cl_rt.find(self);
    if (it == g_cl_rt.end()) return;
    void* res = it->second;
    uint32_t d = ++g_cl_draws[self];
    if (d <= 6 || (d % 200) == 0) {
        mf_log("[DRAW] cl=%p res=%p indexed=%d count=%u draw_idx=%u v=%u i=%u", (void*)self, res, indexed ? 1 : 0, d, ic, vc, a);
    }
}

static void STDMETHODCALLTYPE det_draw(ID3D12GraphicsCommandList* self, UINT vc, UINT ic, UINT a, UINT b) {
    note_draw(self, vc, ic, a, b, false);
    g_orig_draw(self, vc, ic, a, b);
}
static void STDMETHODCALLTYPE det_drawidx(ID3D12GraphicsCommandList* self, UINT ic, UINT ii, INT basev, UINT start, UINT basei) {
    note_draw(self, 0, ic, start, 0, true);
    g_orig_drawidx(self, ic, ii, basev, start, basei);
}

using FnClose = HRESULT (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*);
static FnClose g_orig_close = nullptr;
static void* g_vtable_cl = nullptr;
static HRESULT STDMETHODCALLTYPE det_close(ID3D12GraphicsCommandList* self);

static void install_cl_hooks(ID3D12GraphicsCommandList* list) {
    if (!list) return;
    void** cl_vt = *reinterpret_cast<void***>(list);
    void* tmp = nullptr;
    static std::atomic<int> count{0};
    int n = count.fetch_add(1);
    if (n < 8) {
        mf_log("[CLHOOK] list=%p vt=%p n=%d", (void*)list, cl_vt, n);
    }
    // Only patch once per distinct vtable address.
    static std::mutex vmu;
    static std::vector<void**> seen;
    {
        std::lock_guard<std::mutex> lk(vmu);
        for (auto* v : seen) {
            if (v == cl_vt) return;
        }
        seen.push_back(cl_vt);
    }
    patch_vtable_slot(cl_vt, 12, (void*)&det_draw, &tmp); g_orig_draw = reinterpret_cast<FnDraw>(tmp);
    patch_vtable_slot(cl_vt, 13, (void*)&det_drawidx, &tmp); g_orig_drawidx = reinterpret_cast<FnDrawIdx>(tmp);
    patch_vtable_slot(cl_vt, 9, (void*)&det_close, &tmp); g_orig_close = reinterpret_cast<FnClose>(tmp);
    patch_vtable_slot(cl_vt, 46, (void*)&det_omset, &tmp); g_orig_omset = reinterpret_cast<FnOMSetRT>(tmp);
    patch_vtable_slot(cl_vt, 48, (void*)&det_clear, &tmp); g_orig_clear = reinterpret_cast<FnClearRTV>(tmp);
    patch_vtable_slot(cl_vt, 26, (void*)&det_barrier, &tmp); g_orig_barrier = reinterpret_cast<FnBarrier>(tmp);
    mf_log("[CLHOOK] patched vt=%p", cl_vt);
}

static HRESULT STDMETHODCALLTYPE det_close(ID3D12GraphicsCommandList* self) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_cl_rt.find(self);
        if (it != g_cl_rt.end()) {
            auto dit = g_cl_draws.find(self);
            uint32_t draws = dit != g_cl_draws.end() ? dit->second : 0;
            if (draws > 0) {
                mf_log("[CLOSE] cl=%p res=%p draws=%u", (void*)self, it->second, draws);
            }
            g_cl_rt.erase(it);
            g_cl_draws.erase(self);
        }
    }
    return g_orig_close(self);
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------
static void install_cl_hooks(ID3D12GraphicsCommandList* list);

using FnCreateCommandList = HRESULT (STDMETHODCALLTYPE*)(
    ID3D12Device*, UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*, ID3D12PipelineState*,
    REFIID, void**);
static FnCreateCommandList g_orig_ccl = nullptr;

static HRESULT STDMETHODCALLTYPE det_ccl(
    ID3D12Device* self, UINT node, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator* alloc,
    ID3D12PipelineState* pso, REFIID riid, void** out) {
    HRESULT hr = g_orig_ccl(self, node, type, alloc, pso, riid, out);
    if (SUCCEEDED(hr) && out && *out) {
        mf_log("[CREATE_CL] dev=%p type=%d list=%p", (void*)self, (int)type, *out);
        install_cl_hooks(reinterpret_cast<ID3D12GraphicsCommandList*>(*out));
    }
    return hr;
}

// Game function hooks through the VISE host API (RVA relative to game image base).
using FnAllocRt = int (__fastcall*)(int, int, int, int);
static FnAllocRt g_orig_alloc_rt = nullptr;
static int __fastcall det_alloc_rt(int p0, int p1, int p2, int p3) {
    int id = g_orig_alloc_rt(p0, p1, p2, p3);
    mf_log("[ALLOC_RT] p0=%d p1=%d p2=%d p3=%d -> id=%d (0x%x)", p0, p1, p2, p3, id, (unsigned)id);
    return id;
}

using FnUpdateRt = bool (__fastcall*)(void*, int, int);
static FnUpdateRt g_orig_update_rt = nullptr;
static bool __fastcall det_update_rt(void* entity, int p1, int p2) {
    bool r = g_orig_update_rt(entity, p1, p2);
    mf_log("[UPDATE_RT] entity=%p p1=%d p2=%d -> %d", entity, p1, p2, r ? 1 : 0);
    return r;
}

using FnTexInit = uintptr_t (__fastcall*)(void*, void*);
static FnTexInit g_orig_tex_init = nullptr;
static uintptr_t __fastcall det_tex_init(void* tex, void* src) {
    uintptr_t r = g_orig_tex_init(tex, src);
    if (tex) {
        uint16_t w = *reinterpret_cast<uint16_t*>(static_cast<char*>(tex) + 0x38);
        uint16_t h = *reinterpret_cast<uint16_t*>(static_cast<char*>(tex) + 0x3a);
        uint8_t fmt = *reinterpret_cast<uint8_t*>(static_cast<char*>(tex) + 0x3f);
        void* res = *reinterpret_cast<void**>(static_cast<char*>(tex) + 0x20);
        if (w >= 256 && h >= 256) {
            bool cand = (w == 512 && h == 512 && fmt == 0x1c);
            if (cand && res) {
                ResRec rec{512, 512, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, 1, 1, true};
                std::lock_guard<std::mutex> lk(g_mu);
                g_res[res] = rec;
                mf_log("[TEXINIT] tex=%p res=%p %ux%u fmt=%u CANDIDATE", tex, res, (unsigned)w, (unsigned)h, (unsigned)fmt);
            } else if (w == 512 || h == 512 || w * h >= 512 * 1024) {
                mf_log("[TEXINIT] tex=%p res=%p %ux%u fmt=%u", tex, res, (unsigned)w, (unsigned)h, (unsigned)fmt);
            }
        }
    }
    return r;
}

static void install_game_hooks(const vise_host_api_v1* host) {
    if (!host || !host->register_hook) {
        mf_log("host register_hook unavailable");
        return;
    }
    {
        vise_hook_desc_v1 d{sizeof(vise_hook_desc_v1), 0u, 0x02615F50ull, (void*)&det_alloc_rt,
                            (void**)&g_orig_alloc_rt, nullptr, 0u, 0u};
        vise_handle_t h{};
        mf_log("register_hook ALLOC_RT -> %d", (int)host->register_hook(host->ctx, &d, &h));
    }
    {
        vise_hook_desc_v1 d{sizeof(vise_hook_desc_v1), 0u, 0x026175A0ull, (void*)&det_update_rt,
                            (void**)&g_orig_update_rt, nullptr, 0u, 0u};
        vise_handle_t h{};
        mf_log("register_hook UPDATE_RT -> %d", (int)host->register_hook(host->ctx, &d, &h));
    }
    {
        vise_hook_desc_v1 d{sizeof(vise_hook_desc_v1), 0u, 0x0193DE10ull, (void*)&det_tex_init,
                            (void**)&g_orig_tex_init, nullptr, 0u, 0u};
        vise_handle_t h{};
        mf_log("register_hook TEXINIT -> %d", (int)host->register_hook(host->ctx, &d, &h));
    }
}

static ID3D12Device* create_probe_device(ID3D12CommandAllocator** out_alloc, ID3D12GraphicsCommandList** out_list) {
    ID3D12Device* dev = nullptr;
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))) || !dev) return nullptr;
    ID3D12CommandAllocator* alloc = nullptr;
    if (SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) && alloc) {
        ID3D12GraphicsCommandList* list = nullptr;
        if (SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&list))) && list) {
            *out_list = list;
        }
        *out_alloc = alloc;
    }
    return dev;
}

extern "C" VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    mf_log("=== MoreFun phone probe init pid=%lu ===", (unsigned long)GetCurrentProcessId());
    install_game_hooks(host);
    if (info) {
        info->size = sizeof(vise_plugin_info_v1);
        info->abi_major = VISE_ABI_MAJOR;
        info->abi_minor = VISE_ABI_MINOR;
        info->name = {"PhoneKit", 8};
        info->version = {"0.2.0", 5};
        info->author = {"ViBay", 5};
    }

    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Device* dev = create_probe_device(&alloc, &list);
    if (!dev) {
        mf_log("D3D12CreateDevice failed hr=0x%08lx", (unsigned long)GetLastError());
        return VISE_OK;
    }
    void** dev_vt = *reinterpret_cast<void***>(dev);
    void* tmp = nullptr;
    // 13 CreateCommandList, 19 CreateShaderResourceView, 21 CreateRenderTargetView, 30 CreateCommittedResource
    if (patch_vtable_slot(dev_vt, 27, (void*)&det_ccr, &tmp)) {
        g_orig_ccr = reinterpret_cast<FnCreateCommittedResource>(tmp);
    } else {
        mf_log("failed hook CreateCommittedResource");
    }
    if (patch_vtable_slot(dev_vt, 20, (void*)&det_crtv, &tmp)) {
        g_orig_crtv = reinterpret_cast<FnCreateRTV>(tmp);
    } else {
        mf_log("failed hook CreateRenderTargetView");
    }
    if (patch_vtable_slot(dev_vt, 18, (void*)&det_csrv, &tmp)) {
        g_orig_csrv = reinterpret_cast<FnCreateSRV>(tmp);
    }
    if (patch_vtable_slot(dev_vt, 12, (void*)&det_ccl, &tmp)) {
        g_orig_ccl = reinterpret_cast<FnCreateCommandList>(tmp);
    } else {
        mf_log("failed hook CreateCommandList");
    }
    if (patch_vtable_slot(dev_vt, 29, (void*)&det_cpr, &tmp)) {
        g_orig_cpr = reinterpret_cast<FnCreatePlaced>(tmp);
    }
    if (patch_vtable_slot(dev_vt, 30, (void*)&det_cres, &tmp)) {
        g_orig_cres = reinterpret_cast<FnCreateReserved>(tmp);
    }
    if (list) {
        install_cl_hooks(list);
        mf_log("hooks installed dev_vt=%p cl_vt=%p ccg=%p", dev_vt, *reinterpret_cast<void**>(list), (void*)g_orig_ccr);
        list->Release();
    } else {
        mf_log("no temp command list; device hooks installed");
    }
    if (alloc) alloc->Release();
    dev->Release();
    return VISE_OK;
}

extern "C" void VISE_CALL vise_plugin_shutdown(const vise_host_api_v1* host) {
    (void)host;
    mf_log("=== MoreFun phone probe shutdown ===");
}
