// PhoneKit: native hotfix for VISE 0.8.0+ / GTA VI 1.0.2.1 that renders the
// viBay in-phone UI through the game's own phone render target.
//
// Design:
//  - No Win32 window, no external overlay, no WebView.
//  - viBay is a normal custom tile on the phone home grid (VISE GameUI phone
//    hooks, registered by the Luau mod in scripts/lib/mf_ui.luau).
//  - While the viBay app is open, PhoneKit overrides the stock 512x512 RGBA8
//    phone script render-target descriptor (T1 table entry +0x40 texture /
//    +0x50 view) with a texture holding the headless Direct2D-rendered viBay
//    UI. The game's phone script then samples that texture on the 3D phone
//    glass through its own render path.
//  - Keyboard input (arrows / Enter / Backspace) is captured by a low-level
//    hook while the app is open and fed to the VibayRenderer state machine.
//    Gamepad input arrives as VISE host events from the Luau bridge.
//  - Purchase/state events are exchanged with scripts/lib/mf_store.luau over
//    VISE host events (vibay:open/close/closed/state/wallet/owned/txn/key/buy).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <vise.h>
#include <windows.h>
#include "ui_render.hpp"
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Logging (<runner>\bin\mf_phone.log)
// ---------------------------------------------------------------------------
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

static uint64_t g_game_base = 0;
static std::wstring g_bin_dir;
static std::atomic<int> g_phone_rt_id{-1};
static void* t1_find_desc(int id);

// ---------------------------------------------------------------------------
// viBay UI state + renderer (updated from VISE host events / keyboard)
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
    if (r == "no_body_armor") return "Equip body armor first";
    if (r == "model_timeout") return "Vehicle model not ready";
    if (r == "spawn_timeout") return "Delivery timeout";
    if (r == "spawn_refused" || r == "spawn_unavailable") return "Delivery unavailable";
    if (r == "weapon_timeout" || r == "weapon_refused") return "Weapon order failed";
    if (r == "ammo_full") return "Ammo already full";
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
            g_ui_state.armor_full = false;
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
        g_ui_state.owned.clear();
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
            std::string disp = nm.empty() ? id : nm;
            if (kind == "armor") {
                g_ui_state.armor_full = true;
                g_ui_status = "Armor refilled: " + disp;
            } else {
                if (!id.empty()) g_ui_state.owned.insert(id);
                if (mode == "ammo") g_ui_status = "Ammo refilled: " + disp;
                else if (kind == "property") g_ui_status = "Purchased property: " + disp;
                else g_ui_status = "Purchased " + disp;
            }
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

// ---------------------------------------------------------------------------
// Game phone render-target override (T1 descriptor -> custom RGBA8 texture)
// ---------------------------------------------------------------------------
struct MfTexDesc {
    uint16_t width = 0, height = 0, mips = 1;
    uint8_t unk6 = 1, format = 0x1Cu, unk8 = 0xFF, unk9 = 0, unk10 = 1, unk11 = 0, flags12 = 0, flags13 = 0;
    uint8_t reserved14[2]{};
};

struct MfTexSource {
    const void* pixels = nullptr;
    uint64_t size = 0;
    uint64_t reserved[3]{};
};

static bool ui_app_open() {
    std::lock_guard<std::mutex> lk(g_ui_mu);
    return g_ui_state.app_open;
}

static void render_ui_if_dirty() {
    if (!g_ui_ready.load()) return;
    if (!g_ui_dirty.exchange(false)) return;
    vibay::VibayUiState st;
    {
        std::lock_guard<std::mutex> lk(g_ui_mu);
        g_ui_state.status_text = g_ui_status;
        g_ui_state.status_kind = g_ui_status_kind;
        st = g_ui_state;
    }
    if (!st.app_open) return;
    if (g_ui.render_force(st)) g_ui_serial.fetch_add(1);
}

// Resolves a runtime render-target id to its game descriptor via the T1
// render-target table at game_base+0x7661210 (buckets of 0x890 bytes, 16
// entries of 0x88 bytes: u32 key at +0x00, descriptor pointer/fields at +0x08).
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

// Same game texture creation/release primitives VISE 0.8.0 uses for pictures
// (create_texture 0x34BEB0, make_view 0xCC2840, release_texture 0x4FB0380).
static void* create_mf_texture_rgba(const uint8_t* rgba, int w, int h, void** out_view) {
    if (!g_game_base) return nullptr;
    MfTexDesc desc{};
    desc.width = (uint16_t)w;
    desc.height = (uint16_t)h;
    MfTexSource src{};
    src.pixels = rgba;
    src.size = (uint64_t)w * (uint64_t)h * 4ull;
    uint8_t extra[0x30]{};
    using FnLock = void (__fastcall*)(void*);
    using FnCreateTex = void* (__fastcall*)(uint64_t, const void*, uint32_t, uint32_t, const void*, uint32_t, uint8_t, void*, uint64_t, void*);
    using FnMakeView = void* (__fastcall*)(void*, void*, void*);
    FnLock lockf = reinterpret_cast<FnLock>(g_game_base + 0x4B40ull);
    FnLock unlockf = reinterpret_cast<FnLock>(g_game_base + 0x4D9DAB0ull);
    void* lockobj = reinterpret_cast<void*>(g_game_base + 0xAAD44E0ull);
    FnCreateTex createtex = reinterpret_cast<FnCreateTex>(g_game_base + 0x34BEB0ull);
    FnMakeView makeview = reinterpret_cast<FnMakeView>(g_game_base + 0xCC2840ull);
    if (lockf) lockf(lockobj);
    void* tex = createtex ? createtex(0, &desc, 0, 2, &src, 8, 0, extra, 0, nullptr) : nullptr;
    void* view = nullptr;
    if (tex && out_view && makeview) {
        uint8_t vd[16]{};
        *reinterpret_cast<uint32_t*>(vd + 8) = 0xFFFu;
        vd[12] = 0x1Cu;
        view = makeview(tex, vd, nullptr);
    }
    if (unlockf) unlockf(lockobj);
    if (out_view) *out_view = view;
    return tex;
}

static void release_mf_texture(void* tex) {
    if (!tex || !g_game_base) return;
    using FnLock = void (__fastcall*)(void*);
    using FnRelease = void (__fastcall*)(void*);
    FnLock lockf = reinterpret_cast<FnLock>(g_game_base + 0x4B40ull);
    FnLock unlockf = reinterpret_cast<FnLock>(g_game_base + 0x4D9DAB0ull);
    void* lockobj = reinterpret_cast<void*>(g_game_base + 0xAAD44E0ull);
    FnRelease rel = reinterpret_cast<FnRelease>(g_game_base + 0x4FB0380ull);
    if (!rel) return;
    if (lockf) lockf(lockobj);
    rel(tex);
    if (unlockf) unlockf(lockobj);
}

struct RetiredTexture {
    void* tex;
    ULONGLONG at_ms;
};

static DWORD WINAPI tex_override_thread(LPVOID) {
    std::vector<uint8_t> rgba;
    std::vector<RetiredTexture> retired;
    void* my_tex = nullptr;
    void* my_view = nullptr;
    void* orig_tex = nullptr;
    void* orig_view = nullptr;
    uint32_t tex_serial = 0;
    bool overriding = false;
    for (;;) {
        Sleep(4);
        if (!g_game_base) continue;
        // Release textures that have been out of use for a while so the game's
        // render queue never samples a freed texture.
        ULONGLONG now = GetTickCount64();
        for (size_t i = 0; i < retired.size();) {
            if (now - retired[i].at_ms >= 1000) {
                release_mf_texture(retired[i].tex);
                retired.erase(retired.begin() + (ptrdiff_t)i);
            } else {
                ++i;
            }
        }
        bool open = ui_app_open();
        int id = g_phone_rt_id.load();
        void* desc = (id >= 0) ? t1_find_desc(id) : nullptr;
        if (!desc) continue;
        if (!open) {
            if (overriding) {
                *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x40) = orig_tex;
                *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x50) = orig_view;
                overriding = false;
                if (my_tex) {
                    retired.push_back({my_tex, GetTickCount64()});
                    my_tex = nullptr;
                    my_view = nullptr;
                }
                tex_serial = 0;
                mf_log("[PhoneKit] restored stock phone RT");
            }
            continue;
        }
        if (!overriding) {
            orig_tex = *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x40);
            orig_view = *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x50);
            overriding = true;
            mf_log("[PhoneKit] overriding phone RT desc=%p orig_tex=%p orig_view=%p", desc, orig_tex, orig_view);
        }
        render_ui_if_dirty();
        uint32_t serial = g_ui_serial.load();
        if (serial != tex_serial && serial != 0 && g_ui.pixels()) {
            int w = g_ui.width(), h = g_ui.height(), stride = g_ui.stride();
            rgba.resize((size_t)w * (size_t)h * 4);
            const uint8_t* src = g_ui.pixels();
            for (int y = 0; y < h; ++y) {
                const uint8_t* srow = src + (size_t)y * stride;
                uint8_t* drow = &rgba[(size_t)y * (size_t)w * 4];
                for (int x = 0; x < w; ++x) {
                    const uint8_t* sp = srow + (size_t)x * 4;
                    uint8_t* dp = drow + (size_t)x * 4;
                    dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = 255;
                }
            }
            void* new_view = nullptr;
            void* new_tex = create_mf_texture_rgba(rgba.data(), w, h, &new_view);
            if (new_tex) {
                if (my_tex) retired.push_back({my_tex, GetTickCount64()});
                my_tex = new_tex;
                my_view = new_view;
                tex_serial = serial;
                mf_log("[PhoneKit] UI texture serial=%u tex=%p view=%p", serial, my_tex, my_view);
            }
        }
        if (my_tex) {
            *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x40) = my_tex;
            *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x50) = my_view;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Keyboard hook: arrows / Enter / Backspace while the viBay app is open
// ---------------------------------------------------------------------------
static HMODULE g_self_mod = nullptr;
static HHOOK g_kb_hook = nullptr;
static DWORD g_kb_tid = 0;
static std::atomic<bool> g_stop{false};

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
        if (ui_app_open()) {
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
    g_kb_tid = GetCurrentThreadId();
    g_kb_hook = SetWindowsHookExW(WH_KEYBOARD_LL, kb_proc, g_self_mod, 0);
    if (!g_kb_hook) {
        mf_log("keyboard hook install failed err=%lu", (unsigned long)GetLastError());
        return 0;
    }
    mf_log("keyboard hook installed");
    MSG msg;
    while (!g_stop.load() && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Game hooks through the VISE host API (RVAs relative to game image base)
//   ALLOC_RT  0x02615F50: _ALLOCATE_RENDER_TARGET(w, h, fmt, ...) -> rt id
//   UPDATE_RT 0x026175A0: _UPDATE_RENDER_TARGET_ON_ENTITY(entity, p1, rt id)
// ---------------------------------------------------------------------------
using FnAllocRt = int (__fastcall*)(int, int, int, int);
static FnAllocRt g_orig_alloc_rt = nullptr;
static int __fastcall det_alloc_rt(int p0, int p1, int p2, int p3) {
    int id = g_orig_alloc_rt(p0, p1, p2, p3);
    if (p0 == 512 && p1 == 512 && p2 == 28) {
        g_phone_rt_id.store(id);
        void* desc = t1_find_desc(id);
        if (desc) {
            uint32_t w = *reinterpret_cast<uint32_t*>(static_cast<char*>(desc) + 0x30);
            uint32_t h = *reinterpret_cast<uint32_t*>(static_cast<char*>(desc) + 0x34);
            uint32_t fmt = *reinterpret_cast<uint32_t*>(static_cast<char*>(desc) + 0x28);
            mf_log("[PhoneKit] phone RT allocated id=%d (%ux%u fmt=%u) desc=%p", id, w, h, fmt, desc);
        } else {
            mf_log("[PhoneKit] phone RT allocated id=%d (desc pending)", id);
        }
    }
    return id;
}

using FnUpdateRt = bool (__fastcall*)(void*, int, int);
static FnUpdateRt g_orig_update_rt = nullptr;
static bool __fastcall det_update_rt(void* entity, int p1, int p2) {
    bool r = g_orig_update_rt(entity, p1, p2);
    if (p2 == g_phone_rt_id.load()) {
        void* desc = t1_find_desc(p2);
        if (desc) {
            void* tex = *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x40);
            void* view = *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x50);
            (void)view;
            mf_log("[PhoneKit] phone RT bound to entity=%p rt=%d tex=%p -> %d", entity, p2, tex, r ? 1 : 0);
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
        int st = (int)host->register_hook(host->ctx, &d, &h);
        if (st != VISE_OK) mf_log("register_hook ALLOC_RT failed %d", st);
    }
    {
        vise_hook_desc_v1 d{sizeof(vise_hook_desc_v1), 0u, 0x026175A0ull, (void*)&det_update_rt,
                            (void**)&g_orig_update_rt, nullptr, 0u, 0u};
        vise_handle_t h{};
        int st = (int)host->register_hook(host->ctx, &d, &h);
        if (st != VISE_OK) mf_log("register_hook UPDATE_RT failed %d", st);
    }
}

// ---------------------------------------------------------------------------
// Plugin entry
// ---------------------------------------------------------------------------
extern "C" VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    mf_log("=== PhoneKit init pid=%lu ===", (unsigned long)GetCurrentProcessId());
    if (host && host->target_image) {
        vise_target_image_info_v1 ti{};
        ti.size = sizeof(ti);
        if (host->target_image(host->ctx, &ti) == VISE_OK) {
            g_game_base = ti.base_address;
            mf_log("target image base=0x%llx size=0x%llx", (unsigned long long)g_game_base,
                   (unsigned long long)ti.image_size);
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
        info->version = {"0.3.0", 5};
        info->author = {"ViBay", 5};
    }
    {
        HANDLE th = CreateThread(nullptr, 0, tex_override_thread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    }
    return VISE_OK;
}

extern "C" void VISE_CALL vise_plugin_shutdown(const vise_host_api_v1* host) {
    (void)host;
    g_stop.store(true);
    if (g_kb_tid != 0) PostThreadMessageW(g_kb_tid, WM_QUIT, 0, 0);
    mf_log("=== PhoneKit shutdown ===");
}
