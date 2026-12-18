// MoreFun phone native render probe (VISE plugin, temporary instrumentation)
// Hooks DX12 COM vtables to discover the phone screen render target and how
// the game's UI renderer draws into it. No Windows are created here.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <vise.h>
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include "ui_render.hpp"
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
static std::unordered_map<void*, void*> g_cl_phone; // command list -> phone RT touched (persists until Close)
static std::unordered_map<void*, uint32_t> g_cl_draws;

// ---------------------------------------------------------------------------
// viBay phone UI state + renderer (updated from VISE host events / keyboard)
// ---------------------------------------------------------------------------
static const vise_host_api_v1* g_host = nullptr;
static vibay::VibayRenderer g_ui;
static vibay::VibayUiState g_ui_state;
static std::mutex g_ui_mu;
static std::atomic<bool> g_ui_dirty{true};
static std::atomic<bool> g_ui_ready{false};
static std::atomic<uint32_t> g_ui_serial{0};
static std::string g_ui_status;
static int g_ui_status_kind = 0;

static std::string view_to_string(vise_str_view_t s) {
    if (!s.data || s.len == 0) return std::string();
    return std::string(s.data, s.len);
}

static bool json_find_value(const std::string& s, const std::string& key, size_t& out_pos) {
    std::string pat = "\"" + key + "\"";
    size_t p = s.find(pat);
    if (p == std::string::npos) return false;
    p = s.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
    out_pos = p;
    return true;
}

static bool json_get_string(const std::string& s, const std::string& key, std::string& out) {
    size_t p = 0;
    if (!json_find_value(s, key, p) || p >= s.size() || s[p] != '"') return false;
    ++p;
    std::string v;
    while (p < s.size()) {
        char c = s[p++];
        if (c == '"') { out = v; return true; }
        if (c == '\\' && p < s.size()) {
            char e = s[p++];
            if (e == 'n') v.push_back('\n');
            else if (e == 't') v.push_back('\t');
            else v.push_back(e);
        } else {
            v.push_back(c);
        }
    }
    return false;
}

static bool json_get_number(const std::string& s, const std::string& key, double& out) {
    size_t p = 0;
    if (!json_find_value(s, key, p) || p >= s.size()) return false;
    char* end = nullptr;
    double v = strtod(s.c_str() + p, &end);
    if (end == s.c_str() + p) return false;
    out = v;
    return true;
}

static bool json_get_bool(const std::string& s, const std::string& key, bool& out) {
    size_t p = 0;
    if (!json_find_value(s, key, p)) return false;
    if (s.compare(p, 4, "true") == 0) { out = true; return true; }
    if (s.compare(p, 5, "false") == 0) { out = false; return true; }
    return false;
}

static std::vector<std::string> json_get_string_array(const std::string& s, const std::string& key) {
    std::vector<std::string> out;
    size_t p = 0;
    if (!json_find_value(s, key, p) || p >= s.size() || s[p] != '[') return out;
    ++p;
    while (p < s.size()) {
        while (p < s.size() && (s[p] == ' ' || s[p] == ',' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
        if (p >= s.size() || s[p] == ']') break;
        if (s[p] != '"') { ++p; continue; }
        ++p;
        std::string v;
        while (p < s.size()) {
            char c = s[p++];
            if (c == '"') break;
            if (c == '\\' && p < s.size()) v.push_back(s[p++]); else v.push_back(c);
        }
        out.push_back(v);
    }
    return out;
}

static std::string friendly_reason_ui(const std::string& r) {
    if (r == "insufficient_funds") return "Not enough cash";
    if (r == "phone_closed") return "Phone closed";
    if (r == "already_owned") return "Already owned";
    if (r == "not_owned") return "Weapon not owned";
    if (r == "armor_full" || r == "already_full") return "Armor already full";
    if (r == "model_timeout") return "Vehicle model not ready";
    if (r == "spawn_timeout") return "Delivery timeout";
    if (r == "spawn_refused" || r == "spawn_unavailable") return "Delivery unavailable";
    if (r == "weapon_timeout" || r == "weapon_refused") return "Weapon order failed";
    if (r == "ammo_unavailable") return "Ammo unavailable";
    if (r == "busy") return "Another order is processing";
    if (r.rfind("spend_failed", 0) == 0) return "Payment failed";
    if (r == "deduct_unverified" || r == "deduct_mismatch") return "Payment not confirmed";
    if (r == "player_unavailable") return "Player unavailable";
    if (r == "unknown_product" || r == "unknown_vehicle") return "Product unavailable";
    return r.empty() ? "Failed" : r;
}

static void emit_host_event(const std::string& name, const std::string& payload_json) {
    if (!g_host || !g_host->emit_event) return;
    vise_str_view_t n{name.data(), name.size()};
    vise_str_view_t p{payload_json.data(), payload_json.size()};
    g_host->emit_event(g_host->ctx, n, p, VISE_EVENT_EMIT_DEFERRED);
}

static std::string json_escape(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (c == '\\' || c == '"') { out.push_back('\\'); out.push_back(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

static void update_ui_state_from_event(const std::string& name, const std::string& payload);

static void handle_ui_action_locked(const vibay::VibayUiAction& act) {
    if (act.type == vibay::VibayActionType::Buy) {
        std::string mode = "buy";
        if (act.kind == "ammo") mode = "ammo";
        else if (act.kind == "armor") mode = "buy";
        std::string js = "{\"id\":\"" + json_escape(act.product_id) + "\",\"mode\":\"" + mode + "\"}";
        emit_host_event("vibay:buy", js);
        g_ui_status = "Processing order...";
        g_ui_status_kind = 1;
    } else if (act.type == vibay::VibayActionType::CloseApp) {
        g_ui_status.clear();
        g_ui_status_kind = 0;
        emit_host_event("vibay:closed", "{}");
    }
}

static void queue_ui_key(vibay::VibayKey key) {
    std::lock_guard<std::mutex> lk(g_ui_mu);
    if (!g_ui_state.app_open) return;
    vibay::VibayUiAction act = g_ui.handle_key(g_ui_state, key);
    handle_ui_action_locked(act);
    g_ui_dirty.store(true);
}

static void VISE_CALL on_host_event(void* user, vise_str_view_t name_sv, vise_str_view_t payload_sv) {
    (void)user;
    update_ui_state_from_event(view_to_string(name_sv), view_to_string(payload_sv));
}

static void update_ui_state_from_event(const std::string& name, const std::string& payload) {
    std::lock_guard<std::mutex> lk(g_ui_mu);
    if (name == "vibay:open") {
        if (!g_ui_state.app_open) {
            g_ui_state.app_open = true;
            g_ui.reset_navigation(g_ui_state);
            g_ui_status = "Welcome to viBay";
            g_ui_status_kind = 1;
        }
        g_ui_dirty.store(true);
        return;
    }
    if (name == "vibay:close" || name == "vibay:closed") {
        if (g_ui_state.app_open) {
            g_ui_state.app_open = false;
            g_ui_dirty.store(true);
        }
        return;
    }
    if (name == "vibay:wallet") {
        double w = -1;
        if (json_get_number(payload, "wallet", w)) {
            g_ui_state.wallet = static_cast<int64_t>(w);
            g_ui_dirty.store(true);
        }
        return;
    }
    if (name == "vibay:state") {
        double w = -1;
        if (json_get_number(payload, "wallet", w)) g_ui_state.wallet = static_cast<int64_t>(w);
        auto add_all = [&](const char* key) {
            for (const auto& id : json_get_string_array(payload, key)) g_ui_state.owned.insert(id);
        };
        add_all("vehicles");
        add_all("weapons");
        add_all("properties");
        g_ui_dirty.store(true);
        return;
    }
    if (name == "vibay:owned") {
        std::string kind, id;
        json_get_string(payload, "kind", kind);
        json_get_string(payload, "id", id);
        if (kind == "all") {
            g_ui_state.owned.clear();
            for (const auto& v : json_get_string_array(payload, "vehicles")) g_ui_state.owned.insert(v);
            for (const auto& v : json_get_string_array(payload, "weapons")) g_ui_state.owned.insert(v);
            for (const auto& v : json_get_string_array(payload, "properties")) g_ui_state.owned.insert(v);
        } else if (!id.empty()) {
            bool owned = true;
            json_get_bool(payload, "owned", owned);
            if (owned) g_ui_state.owned.insert(id); else g_ui_state.owned.erase(id);
        }
        g_ui_dirty.store(true);
        return;
    }
    if (name == "vibay:txn") {
        std::string id, nm, reason, kind, mode;
        json_get_string(payload, "id", id);
        json_get_string(payload, "name", nm);
        json_get_string(payload, "reason", reason);
        json_get_string(payload, "kind", kind);
        json_get_string(payload, "mode", mode);
        bool ok = false;
        json_get_bool(payload, "ok", ok);
        double w = -1;
        if (json_get_number(payload, "wallet", w) && w >= 0) g_ui_state.wallet = static_cast<int64_t>(w);
        if (ok) {
            if (!id.empty()) g_ui_state.owned.insert(id);
            std::string disp = nm.empty() ? id : nm;
            if (mode == "ammo") g_ui_status = "Ammo refilled: " + disp;
            else if (kind == "property") g_ui_status = "Purchased property: " + disp;
            else g_ui_status = "Purchased " + disp;
            g_ui_status_kind = 2;
        } else {
            std::string why = friendly_reason_ui(reason);
            g_ui_status = "Failed: " + why;
            g_ui_status_kind = 3;
            if (reason == "armor_full" || reason == "already_full") g_ui_state.armor_full = true;
        }
        g_ui_dirty.store(true);
        return;
    }
    if (name == "vibay:key") {
        std::string k;
        if (json_get_string(payload, "key", k)) {
            vibay::VibayKey vk = vibay::VibayKey::Enter;
            bool valid = true;
            if (k == "up") vk = vibay::VibayKey::Up;
            else if (k == "down") vk = vibay::VibayKey::Down;
            else if (k == "left") vk = vibay::VibayKey::Left;
            else if (k == "right") vk = vibay::VibayKey::Right;
            else if (k == "enter") vk = vibay::VibayKey::Enter;
            else if (k == "back") vk = vibay::VibayKey::Back;
            else valid = false;
            if (valid && g_ui_state.app_open) {
                vibay::VibayUiAction act = g_ui.handle_key(g_ui_state, vk);
                handle_ui_action_locked(act);
                g_ui_dirty.store(true);
            }
        }
        return;
    }
}

static HMODULE g_self_mod = nullptr;
static HHOOK g_kb_hook = nullptr;

static bool map_vk_to_key(DWORD vk, vibay::VibayKey& out) {
    switch (vk) {
        case VK_UP: out = vibay::VibayKey::Up; return true;
        case VK_DOWN: out = vibay::VibayKey::Down; return true;
        case VK_LEFT: out = vibay::VibayKey::Left; return true;
        case VK_RIGHT: out = vibay::VibayKey::Right; return true;
        case VK_RETURN: out = vibay::VibayKey::Enter; return true;
        case VK_BACK: out = vibay::VibayKey::Back; return true;
        default: return false;
    }
}

static LRESULT CALLBACK kb_proc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
        bool app_open = false;
        {
            std::lock_guard<std::mutex> lk(g_ui_mu);
            app_open = g_ui_state.app_open;
        }
        if (app_open) {
            HWND fg = GetForegroundWindow();
            DWORD pid = 0;
            if (fg) GetWindowThreadProcessId(fg, &pid);
            if (pid == GetCurrentProcessId()) {
                vibay::VibayKey key;
                if (map_vk_to_key(k->vkCode, key)) {
                    if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
                        queue_ui_key(key);
                    }
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(g_kb_hook, code, wp, lp);
}

static DWORD WINAPI kb_thread_proc(LPVOID) {
    g_kb_hook = SetWindowsHookExW(WH_KEYBOARD_LL, kb_proc, g_self_mod, 0);
    if (!g_kb_hook) {
        mf_log("keyboard hook install failed err=%lu", (unsigned long)GetLastError());
        return 0;
    }
    mf_log("keyboard hook installed");
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

static bool ui_app_open() {
    std::lock_guard<std::mutex> lk(g_ui_mu);
    return g_ui_state.app_open;
}

static void render_ui_if_dirty() {
    if (!g_ui_ready.load()) return;
    bool dirty = g_ui_dirty.exchange(false);
    vibay::VibayUiState st;
    {
        std::lock_guard<std::mutex> lk(g_ui_mu);
        g_ui_state.status_text = g_ui_status;
        g_ui_state.status_kind = g_ui_status_kind;
        st = g_ui_state;
    }
    if (st.app_open) {
        if (dirty || g_ui.state_changed(st)) {
            if (g_ui.render_force(st)) {
                g_ui_serial.fetch_add(1);
            }
        }
    }
}

static uint64_t g_game_base = 0;
static std::atomic<int> g_phone_rt_id{-1};
static std::atomic<void*> g_phone_rt_res{nullptr};
static std::atomic<ID3D12Device*> g_game_dev{nullptr};
static std::atomic<int> g_phone_w{512};
static std::atomic<int> g_phone_h{512};
static std::atomic<D3D12_RESOURCE_STATES> g_phone_state{D3D12_RESOURCE_STATE_RENDER_TARGET};
static std::wstring g_bin_dir;

static void* t1_find_desc(int id) {
    if (g_game_base == 0 || id < 0) return nullptr;
    uint32_t buckets = *reinterpret_cast<uint32_t*>(g_game_base + 0x7661208ull);
    void* base = *reinterpret_cast<void**>(g_game_base + 0x7661210ull);
    if (!base || buckets == 0 || (buckets & (buckets - 1u)) != 0) return nullptr;
    uint32_t x = static_cast<uint32_t>(id);
    x ^= x >> 16; x *= 0x85EBCA6Bu; x ^= x >> 13; x *= 0xC2B2AE35u; x ^= x >> 16;
    uint32_t b = x & (buckets - 1u);
    char* bucket = static_cast<char*>(base) + static_cast<size_t>(b) * 0x890;
    for (int i = 0; i < 16; ++i) {
        char* E = bucket + 0x10 + i * 0x88;
        uint32_t key = *reinterpret_cast<uint32_t*>(E);
        if (key == static_cast<uint32_t>(id)) return E + 8;
    }
    return nullptr;
}

static bool inject_flag_on() {
    static ULONGLONG last = 0;
    static bool value = false;
    ULONGLONG now = GetTickCount64();
    if (now - last >= 250 || last == 0) {
        last = now;
        std::wstring p = g_bin_dir + L"\\vibay_inject.on";
        value = GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
    }
    return value;
}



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
        D3D12_RESOURCE_DESC rd = res->GetDesc();
        bool cand = false;
        size_t mapsz = 0;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            g_rtv[h.ptr] = res;
            auto rit = g_res.find(res);
            if (rit == g_res.end() || rit->second.w == 0) {
                ResRec rec{(UINT)rd.Width, (UINT)rd.Height, rd.Format, rd.Flags, rd.DepthOrArraySize, rd.MipLevels, false};
                if (rit != g_res.end()) rec.candidate = rit->second.candidate;
                g_res[res] = rec;
                rit = g_res.find(res);
            }
            cand = rit != g_res.end() && rit->second.candidate;
            mapsz = g_rtv.size();
        }
        static std::atomic<int> n{0};
        int c = n.fetch_add(1);
        if (c < 6) mf_log("[RTV_ANY] res=%p rtv=0x%llx desc=%d mapsz=%zu", res, (unsigned long long)h.ptr, desc ? 1 : 0, mapsz);
        if (rd.Width == 512 && rd.Height == 512 && rd.Format == DXGI_FORMAT_R8G8B8A8_UNORM) {
            static std::atomic<int> n512{0};
            int c512 = n512.fetch_add(1);
            if (c512 < 10 || (c512 % 200) == 0)
                mf_log("[RTV512] res=%p rtv=0x%llx cand=%d n=%d", res, (unsigned long long)h.ptr, cand ? 1 : 0, c512 + 1);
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
                    if (barriers[i].Transition.pResource == g_phone_rt_res.load()) {
                        g_phone_state.store(barriers[i].Transition.StateAfter);
                    }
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
    void* r512 = nullptr;
    if (n > 0 && rtvs) {
        std::lock_guard<std::mutex> lk(g_mu);
        for (UINT i = 0; i < n; ++i) {
            auto it = g_rtv.find(rtvs[i].ptr);
            if (it == g_rtv.end()) continue;
            auto rit = g_res.find(it->second);
            if (rit != g_res.end()) {
                if (rit->second.candidate && cand == nullptr) cand = it->second;
                if (rit->second.w == 512 && rit->second.h == 512 && rit->second.fmt == DXGI_FORMAT_R8G8B8A8_UNORM) r512 = it->second;
            }
        }
    }
    if (r512) {
        static std::atomic<int> n512{0};
        int c512 = n512.fetch_add(1);
        if (c512 < 10 || (c512 % 300) == 0)
            mf_log("[OMSET512] cl=%p n=%u res=%p cand=%d", (void*)self, n, r512, cand == r512 ? 1 : 0);
    }
    static std::atomic<int> anyn{0};
    int anyc = anyn.fetch_add(1);
    if (anyc < 6) {
        size_t mapsz = 0, rtvn = 0;
        void* mapped = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            mapsz = g_rtv.size();
            if (n > 0 && rtvs) {
                auto it0 = g_rtv.find(rtvs[0].ptr);
                if (it0 != g_rtv.end()) mapped = it0->second;
            }
            rtvn = g_res.size();
        }
        mf_log("[OMSET_ANY] cl=%p n=%u rtv0=0x%llx mapped=%p mapsz=%zu resn=%zu", (void*)self, n, (n > 0 && rtvs) ? (unsigned long long)rtvs[0].ptr : 0ull, mapped, mapsz, rtvn);
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        void* prev = nullptr;
        auto it = g_cl_rt.find(self);
        if (it != g_cl_rt.end()) prev = it->second;
        if (cand != nullptr) {
            g_cl_rt[self] = cand;
            g_phone_state.store(D3D12_RESOURCE_STATE_RENDER_TARGET);
            if (cand == g_phone_rt_res.load()) g_cl_phone[self] = cand;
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
            if (rit != g_res.end() && rit->second.w == 512 && rit->second.h == 512 &&
                rit->second.fmt == DXGI_FORMAT_R8G8B8A8_UNORM) {
                static std::atomic<int> n512{0};
                int c512 = n512.fetch_add(1);
                if (c512 < 10 || (c512 % 300) == 0)
                    mf_log("[CLEAR512] cl=%p res=%p cand=%d", (void*)self, res, cand ? 1 : 0);
            }
        }
    }
    static std::atomic<int> anyc{0};
    int ac = anyc.fetch_add(1);
    if (ac < 6) mf_log("[CLEAR_ANY] cl=%p rtv=0x%llx mapped=%p cand=%d", (void*)self, (unsigned long long)rtv.ptr, res, cand ? 1 : 0);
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

// ---------------------------------------------------------------------------
// Phone RT UI injection (DX12 fullscreen textured quad at end of the UI list)
// ---------------------------------------------------------------------------
struct UiGpuState {
    std::mutex mu;
    ID3D12Device* dev = nullptr;
    ID3D12RootSignature* rs = nullptr;
    ID3D12PipelineState* pso = nullptr;
    ID3D12DescriptorHeap* srv_heap = nullptr;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu{};
    ID3D12Resource* tex = nullptr;
    D3D12_RESOURCE_STATES tex_state = D3D12_RESOURCE_STATE_COPY_DEST;
    int tex_w = 0;
    int tex_h = 0;
    static const int RING = 16;
    ID3D12Resource* upload[RING]{};
    uint8_t* mapped[RING]{};
    int ring_idx = 0;
    uint32_t uploaded_serial = 0;
    bool logged_first = false;
};

static UiGpuState g_gpu;

static ID3D12Resource* create_buffer(ID3D12Device* dev, UINT64 size) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* r = nullptr;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

static bool init_ui_gpu(ID3D12Device* dev, int w, int h) {
    if (g_gpu.pso && g_gpu.tex && g_gpu.tex_w == w && g_gpu.tex_h == h) return true;
    if (!dev) return false;
    if (!g_gpu.rs) {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;
        range.BaseShaderRegister = 0;
        range.RegisterSpace = 0;
        range.OffsetInDescriptorsFromTableStart = 0;
        D3D12_ROOT_PARAMETER param{};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        param.DescriptorTable.NumDescriptorRanges = 1;
        param.DescriptorTable.pDescriptorRanges = &range;
        param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        samp.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        samp.MaxAnisotropy = 1;
        samp.ShaderRegister = 0;
        samp.RegisterSpace = 0;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 1;
        rsd.pParameters = &param;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &samp;
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ID3DBlob* sig = nullptr;
        ID3DBlob* err = nullptr;
        HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err);
        if (FAILED(hr) || !sig) { mf_log("SerializeRootSignature failed 0x%lx", (unsigned long)hr); return false; }
        hr = dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g_gpu.rs));
        sig->Release();
        if (err) err->Release();
        if (FAILED(hr)) { mf_log("CreateRootSignature failed 0x%lx", (unsigned long)hr); return false; }
    }
    if (!g_gpu.pso) {
        static const char* kShader =
            "Texture2D ui_tex : register(t0);\n"
            "SamplerState ui_samp : register(s0);\n"
            "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
            "VSOut VSMain(uint id : SV_VertexID) {\n"
            "  VSOut o; float2 uv = float2((id << 1) & 2, id & 2);\n"
            "  o.uv = uv; o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);\n"
            "  return o;\n"
            "}\n"
            "float4 PSMain(VSOut i) : SV_TARGET {\n"
            "  float4 c = ui_tex.Sample(ui_samp, i.uv);\n"
            "  return float4(c.rgb, 1.0);\n"
            "}\n";
        ID3DBlob* vs = nullptr;
        ID3DBlob* ps = nullptr;
        ID3DBlob* err = nullptr;
        HRESULT hr = D3DCompile(kShader, strlen(kShader), "vibay_ui", nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vs, &err);
        if (FAILED(hr) || !vs) { mf_log("D3DCompile VS failed 0x%lx %s", (unsigned long)hr, err ? (const char*)err->GetBufferPointer() : ""); if (err) err->Release(); return false; }
        if (err) { err->Release(); err = nullptr; }
        hr = D3DCompile(kShader, strlen(kShader), "vibay_ui", nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &ps, &err);
        if (FAILED(hr) || !ps) { mf_log("D3DCompile PS failed 0x%lx %s", (unsigned long)hr, err ? (const char*)err->GetBufferPointer() : ""); if (err) err->Release(); vs->Release(); return false; }
        if (err) { err->Release(); err = nullptr; }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = g_gpu.rs;
        pd.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        pd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.DepthStencilState.StencilEnable = FALSE;
        hr = dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g_gpu.pso));
        vs->Release();
        ps->Release();
        if (FAILED(hr)) { mf_log("CreateGraphicsPipelineState failed 0x%lx", (unsigned long)hr); return false; }
    }
    if (!g_gpu.srv_heap) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 1;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_gpu.srv_heap)))) return false;
        g_gpu.srv_gpu = g_gpu.srv_heap->GetGPUDescriptorHandleForHeapStart();
    }
    if (!g_gpu.rtv_heap) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 1;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_gpu.rtv_heap)))) return false;
        g_gpu.rtv = g_gpu.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    }
    if (!g_gpu.tex || g_gpu.tex_w != w || g_gpu.tex_h != h) {
        if (g_gpu.tex) { g_gpu.tex->Release(); g_gpu.tex = nullptr; }
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = w;
        td.Height = h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_gpu.tex));
        if (FAILED(hr) || !g_gpu.tex) { mf_log("UI texture create failed 0x%lx", (unsigned long)hr); return false; }
        g_gpu.tex_state = D3D12_RESOURCE_STATE_COPY_DEST;
        g_gpu.tex_w = w;
        g_gpu.tex_h = h;
        g_gpu.uploaded_serial = 0;
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MostDetailedMip = 0;
        sd.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(g_gpu.tex, &sd, g_gpu.srv_heap->GetCPUDescriptorHandleForHeapStart());
        g_gpu.uploaded_serial = 0;
    }
    if (!g_gpu.upload[0]) {
        UINT64 pitch = ((UINT64)w * 4 + 255) & ~255ull;
        UINT64 size = pitch * (UINT64)h;
        for (int i = 0; i < UiGpuState::RING; ++i) {
            g_gpu.upload[i] = create_buffer(dev, size);
            if (!g_gpu.upload[i]) { mf_log("UI upload buffer create failed"); return false; }
            D3D12_RANGE rr{0, 0};
            if (FAILED(g_gpu.upload[i]->Map(0, &rr, reinterpret_cast<void**>(&g_gpu.mapped[i])))) return false;
        }
    }
    return true;
}

static void barrier_transition(ID3D12GraphicsCommandList* cl, ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (before == after) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    cl->ResourceBarrier(1, &b);
}

static void inject_ui_draw(ID3D12GraphicsCommandList* cl, void* res, int w, int h) {
    if (!res || w <= 0 || h <= 0) return;
    ID3D12Device* dev = g_game_dev.load();
    if (!dev) return;
    render_ui_if_dirty();
    std::lock_guard<std::mutex> lk(g_gpu.mu);
    if (!init_ui_gpu(dev, w, h)) return;
    dev->CreateRenderTargetView(static_cast<ID3D12Resource*>(res), nullptr, g_gpu.rtv);
    bool uploaded = false;
    uint32_t serial = g_ui_serial.load();
    if (serial != g_gpu.uploaded_serial && g_ui.pixels()) {
        int slot = g_gpu.ring_idx++ % UiGpuState::RING;
        UINT pitch = ((UINT)w * 4 + 255) & ~255u;
        const uint8_t* src = g_ui.pixels();
        int sw = g_ui.width(), sh = g_ui.height();
        int stride = g_ui.stride();
        uint8_t* dst = g_gpu.mapped[slot];
        for (int y = 0; y < h; ++y) {
            int sy = (sh == h) ? y : (y * sh) / h;
            const uint8_t* srow = src + (size_t)sy * stride;
            uint8_t* drow = dst + (size_t)y * pitch;
            for (int x = 0; x < w; ++x) {
                int sx = (sw == w) ? x : (x * sw) / w;
                const uint8_t* sp = srow + (size_t)sx * 4;
                uint8_t* dp = drow + (size_t)x * 4;
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = 255;
            }
        }
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = g_gpu.upload[slot];
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLoc.PlacedFootprint.Offset = 0;
        srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srcLoc.PlacedFootprint.Footprint.Width = (UINT)w;
        srcLoc.PlacedFootprint.Footprint.Height = (UINT)h;
        srcLoc.PlacedFootprint.Footprint.Depth = 1;
        srcLoc.PlacedFootprint.Footprint.RowPitch = pitch;
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = g_gpu.tex;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;
        barrier_transition(cl, g_gpu.tex, g_gpu.tex_state, D3D12_RESOURCE_STATE_COPY_DEST);
        cl->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        barrier_transition(cl, g_gpu.tex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        g_gpu.tex_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        g_gpu.uploaded_serial = serial;
        uploaded = true;
    }
    D3D12_RESOURCE_STATES prev = g_phone_state.load();
    barrier_transition(cl, static_cast<ID3D12Resource*>(res), prev, D3D12_RESOURCE_STATE_RENDER_TARGET);
    g_orig_omset(cl, 1, &g_gpu.rtv, FALSE, nullptr);
    D3D12_VIEWPORT vp{};
    vp.Width = (float)w; vp.Height = (float)h; vp.MaxDepth = 1.0f;
    D3D12_RECT sr{0, 0, w, h};
    cl->RSSetViewports(1, &vp);
    cl->RSSetScissorRects(1, &sr);
    ID3D12DescriptorHeap* heaps[1] = {g_gpu.srv_heap};
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetGraphicsRootSignature(g_gpu.rs);
    cl->SetGraphicsRootDescriptorTable(0, g_gpu.srv_gpu);
    cl->SetPipelineState(g_gpu.pso);
    cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl->DrawInstanced(3, 1, 0, 0);
    barrier_transition(cl, static_cast<ID3D12Resource*>(res), D3D12_RESOURCE_STATE_RENDER_TARGET, prev);
    g_phone_state.store(prev);
    if (!g_gpu.logged_first) {
        g_gpu.logged_first = true;
        mf_log("[INJECT] drew UI %dx%d tex %dx%d uploaded=%d cl=%p res=%p", w, h, g_ui.width(), g_ui.height(), uploaded ? 1 : 0, (void*)cl, res);
    }
}

using FnBeginPass = void (STDMETHODCALLTYPE*)(
    ID3D12GraphicsCommandList*, UINT, const D3D12_RENDER_PASS_RENDER_TARGET_DESC*,
    const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC*, D3D12_RENDER_PASS_FLAGS);
static FnBeginPass g_orig_beginpass = nullptr;
static void STDMETHODCALLTYPE det_beginpass(
    ID3D12GraphicsCommandList* self, UINT n, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* rts,
    const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* ds, D3D12_RENDER_PASS_FLAGS flags) {
    static std::atomic<int> anyn{0};
    int ac = anyn.fetch_add(1);
    void* mapped = nullptr;
    bool cand = false;
    if (n > 0 && rts) {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_rtv.find(rts[0].cpuDescriptor.ptr);
        if (it != g_rtv.end()) {
            mapped = it->second;
            auto rit = g_res.find(mapped);
            cand = rit != g_res.end() && rit->second.candidate;
            if (rit != g_res.end() && rit->second.w == 512 && rit->second.h == 512 &&
                rit->second.fmt == DXGI_FORMAT_R8G8B8A8_UNORM && ac < 20) {
                mf_log("[PASS512] cl=%p res=%p cand=%d", (void*)self, mapped, cand ? 1 : 0);
            }
        }
        if (cand) {
            g_cl_rt[self] = mapped;
            if (mapped == g_phone_rt_res.load()) g_cl_phone[self] = mapped;
            g_phone_state.store(D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
    }
    if (ac < 6) mf_log("[BEGINPASS_ANY] cl=%p n=%u rtv0=0x%llx mapped=%p cand=%d", (void*)self, n,
                       (n > 0 && rts) ? (unsigned long long)rts[0].cpuDescriptor.ptr : 0ull, mapped, cand ? 1 : 0);
    g_orig_beginpass(self, n, rts, ds, flags);
}

using FnDraw = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
using FnDrawIdx = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, INT, UINT, UINT);
static FnDraw g_orig_draw = nullptr;
static FnDrawIdx g_orig_drawidx = nullptr;

static void note_draw(ID3D12GraphicsCommandList* self, UINT vc, UINT ic, UINT a, UINT b, bool indexed) {
    static std::atomic<int> anyn{0};
    int ac = anyn.fetch_add(1);
    if (ac < 6) mf_log("[DRAW_ANY] cl=%p indexed=%d", (void*)self, indexed ? 1 : 0);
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
    patch_vtable_slot(cl_vt, 68, (void*)&det_beginpass, &tmp); g_orig_beginpass = reinterpret_cast<FnBeginPass>(tmp);
    mf_log("[CLHOOK] patched vt=%p", cl_vt);
}

static HRESULT STDMETHODCALLTYPE det_close(ID3D12GraphicsCommandList* self) {
    static std::atomic<int> anyn{0};
    int ac = anyn.fetch_add(1);
    if (ac < 4) mf_log("[CLOSE_ANY] cl=%p", (void*)self);
    void* phone_res = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_cl_rt.find(self);
        if (it != g_cl_rt.end()) {
            auto dit = g_cl_draws.find(self);
            uint32_t draws = dit != g_cl_draws.end() ? dit->second : 0;
            if (draws > 0 && (draws % 120) == 1) {
                mf_log("[CLOSE] cl=%p res=%p draws=%u", (void*)self, it->second, draws);
            }
            g_cl_rt.erase(it);
            g_cl_draws.erase(self);
        }
        auto pit = g_cl_phone.find(self);
        if (pit != g_cl_phone.end()) {
            phone_res = pit->second;
            g_cl_phone.erase(pit);
        }
    }
    if (phone_res) {
        if (inject_flag_on()) {
            // Diagnostic: flat magenta clear of the phone RT.
            ID3D12Device* dev = g_game_dev.load();
            if (dev) {
                std::lock_guard<std::mutex> lk(g_gpu.mu);
                if (!g_gpu.rtv_heap) {
                    D3D12_DESCRIPTOR_HEAP_DESC hd{};
                    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
                    hd.NumDescriptors = 1;
                    if (SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_gpu.rtv_heap))) && g_gpu.rtv_heap) {
                        g_gpu.rtv = g_gpu.rtv_heap->GetCPUDescriptorHandleForHeapStart();
                    }
                }
                if (g_gpu.rtv_heap) {
                    dev->CreateRenderTargetView(static_cast<ID3D12Resource*>(phone_res), nullptr, g_gpu.rtv);
                    D3D12_RESOURCE_STATES prev = g_phone_state.load();
                    barrier_transition(self, static_cast<ID3D12Resource*>(phone_res), prev, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    g_orig_omset(self, 1, &g_gpu.rtv, FALSE, nullptr);
                    const FLOAT magenta[4] = {1.0f, 0.0f, 1.0f, 1.0f};
                    g_orig_clear(self, g_gpu.rtv, magenta, 0, nullptr);
                    barrier_transition(self, static_cast<ID3D12Resource*>(phone_res), D3D12_RESOURCE_STATE_RENDER_TARGET, prev);
                }
            }
        } else if (ui_app_open() && g_ui_ready.load()) {
            inject_ui_draw(self, phone_res, g_phone_w.load(), g_phone_h.load());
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
    g_game_dev.store(self);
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
    if (p0 == 512 && p1 == 512 && p2 == 28) {
        g_phone_rt_id.store(id);
        g_phone_w.store(p0);
        g_phone_h.store(p1);
        void* desc = t1_find_desc(id);
        if (desc) {
            uint32_t w = *reinterpret_cast<uint32_t*>(static_cast<char*>(desc) + 0x30);
            uint32_t h = *reinterpret_cast<uint32_t*>(static_cast<char*>(desc) + 0x34);
            uint32_t fmt = *reinterpret_cast<uint32_t*>(static_cast<char*>(desc) + 0x28);
            if (w > 0 && h > 0) { g_phone_w.store((int)w); g_phone_h.store((int)h); }
            mf_log("[T1] desc=%p %ux%u fmt=%u", desc, w, h, fmt);
        } else {
            mf_log("[T1] desc not found for id=%d", id);
        }
    }
    return id;
}

using FnUpdateRt = bool (__fastcall*)(void*, int, int);
static FnUpdateRt g_orig_update_rt = nullptr;
static bool __fastcall det_update_rt(void* entity, int p1, int p2) {
    bool r = g_orig_update_rt(entity, p1, p2);
    void* desc = t1_find_desc(p2);
    void* tex = nullptr; void* res = nullptr; void* view = nullptr;
    if (desc) {
        tex = *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x40);
        view = *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x50);
        if (tex) res = *reinterpret_cast<void**>(static_cast<char*>(tex) + 0x20);
        uint32_t w = *reinterpret_cast<uint32_t*>(static_cast<char*>(desc) + 0x30);
        uint32_t h = *reinterpret_cast<uint32_t*>(static_cast<char*>(desc) + 0x34);
        if (p2 == g_phone_rt_id.load() && w > 0 && h > 0) { g_phone_w.store((int)w); g_phone_h.store((int)h); }
    }
    mf_log("[UPDATE_RT] entity=%p p1=%d p2=%d -> %d desc=%p tex=%p res=%p view=%p", entity, p1, p2, r ? 1 : 0, desc, tex, res, view);
    if (p2 == g_phone_rt_id.load() && res) {
        g_phone_rt_res.store(res);
        std::lock_guard<std::mutex> lk(g_mu);
        g_res[res].candidate = true;
    }
    return r;
}

using FnMakeView = void* (__fastcall*)(void*, void*, void*);
static FnMakeView g_orig_make_view = nullptr;
static void* __fastcall det_make_view(void* tex, void* desc, void* flags) {
    void* ret = g_orig_make_view(tex, desc, flags);
    if (tex) {
        uint16_t w = *reinterpret_cast<uint16_t*>(static_cast<char*>(tex) + 0x38);
        uint16_t h = *reinterpret_cast<uint16_t*>(static_cast<char*>(tex) + 0x3a);
        uint8_t fmt = *reinterpret_cast<uint8_t*>(static_cast<char*>(tex) + 0x3f);
        void* res = *reinterpret_cast<void**>(static_cast<char*>(tex) + 0x20);
        if (w == 512 && h == 512 && fmt == 0x1c) {
            uint64_t cpu = ret ? *reinterpret_cast<uint64_t*>(static_cast<char*>(ret) + 0x20) : 0;
            mf_log("[MAKEVIEW512] tex=%p res=%p view=%p cpu=0x%llx", tex, res, ret, (unsigned long long)cpu);
            if (cpu && res) {
                std::lock_guard<std::mutex> lk(g_mu);
                g_rtv[cpu] = res;
                auto rit = g_res.find(res);
                if (rit == g_res.end()) {
                    D3D12_RESOURCE_DESC rd{};
                    if (auto* rr = static_cast<ID3D12Resource*>(res)) rd = rr->GetDesc();
                    g_res[res] = ResRec{(UINT)rd.Width, (UINT)rd.Height, rd.Format, rd.Flags, rd.DepthOrArraySize, rd.MipLevels, false};
                }
            }
        }
    }
    return ret;
}

using FnLazyTex = bool (__fastcall*)(void*);
static FnLazyTex g_orig_lazy_tex = nullptr;
static bool __fastcall det_lazy_tex(void* obj) {
    bool r = g_orig_lazy_tex(obj);
    if (obj) {
        uint32_t w = *reinterpret_cast<uint32_t*>(static_cast<char*>(obj) + 0x30);
        uint32_t h = *reinterpret_cast<uint32_t*>(static_cast<char*>(obj) + 0x34);
        uint32_t fmt = *reinterpret_cast<uint32_t*>(static_cast<char*>(obj) + 0x28);
        void* tex = *reinterpret_cast<void**>(static_cast<char*>(obj) + 0x40);
        void* res = tex ? *reinterpret_cast<void**>(static_cast<char*>(tex) + 0x20) : nullptr;
        if (w == 512 && h == 512 && fmt == 0x1c) {
            mf_log("[LAZY_TEX] obj=%p %ux%u fmt=%u tex=%p res=%p", obj, w, h, fmt, tex, res);
            int rtid = g_phone_rt_id.load();
            if (rtid >= 0 && t1_find_desc(rtid) == obj && res) {
                g_phone_rt_res.store(res);
                std::lock_guard<std::mutex> lk(g_mu);
                g_res[res].candidate = true;
                mf_log("[PHONE_RT] res=%p tex=%p", res, tex);
            }
        }
    }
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
    {
        vise_hook_desc_v1 d{sizeof(vise_hook_desc_v1), 0u, 0x00876250ull, (void*)&det_lazy_tex,
                            (void**)&g_orig_lazy_tex, nullptr, 0u, 0u};
        vise_handle_t h{};
        mf_log("register_hook LAZY_TEX -> %d", (int)host->register_hook(host->ctx, &d, &h));
    }
    {
        vise_hook_desc_v1 d{sizeof(vise_hook_desc_v1), 0u, 0x00CC2840ull, (void*)&det_make_view,
                            (void**)&g_orig_make_view, nullptr, 0u, 0u};
        vise_handle_t h{};
        mf_log("register_hook MAKE_VIEW -> %d", (int)host->register_hook(host->ctx, &d, &h));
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
    mf_log("=== PhoneKit phone probe init pid=%lu ===", (unsigned long)GetCurrentProcessId());
    if (host && host->target_image) {
        vise_target_image_info_v1 ti{};
        ti.size = sizeof(ti);
        if (host->target_image(host->ctx, &ti) == VISE_OK) {
            g_game_base = ti.base_address;
            mf_log("target image base=0x%llx size=0x%llx", (unsigned long long)g_game_base, (unsigned long long)ti.image_size);
        }
    }
    {
        wchar_t path[MAX_PATH]{};
        HMODULE hm = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&mf_log), &hm);
        g_self_mod = hm;
        if (GetModuleFileNameW(hm, path, MAX_PATH)) {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (slash) *slash = 0; // plugins
            slash = wcsrchr(path, L'\\');
            if (slash) { *slash = 0; g_bin_dir = path; }
        }
    }
    g_host = host;
    if (host && host->subscribe_event) {
        const char* names[] = {"vibay:open", "vibay:close", "vibay:closed", "vibay:state", "vibay:wallet", "vibay:owned", "vibay:txn", "vibay:key"};
        for (const char* n : names) {
            vise_str_view_t nv{n, strlen(n)};
            vise_handle_t h{};
            int st = (int)host->subscribe_event(host->ctx, nv, &on_host_event, nullptr, &h);
            if (st != VISE_OK) mf_log("subscribe_event %s failed %d", n, st);
        }
    }
    {
        std::wstring assets = g_bin_dir + L"\\scripts\\vibay";
        std::wstring cat = assets + L"\\ui_catalog.tsv";
        bool inited = g_ui.init(512, 512, assets);
        bool loaded = inited && g_ui.load_catalog(cat);
        mf_log("viBay UI init=%d catalog=%d (%s) assets=%ls", inited ? 1 : 0, loaded ? 1 : 0,
               loaded ? g_ui.catalog_summary().c_str() : "missing catalog", assets.c_str());
        g_ui_ready.store(inited && loaded);
    }
    {
        HANDLE th = CreateThread(nullptr, 0, kb_thread_proc, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    }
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
