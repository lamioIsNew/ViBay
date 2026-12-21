// PhoneKit: generic in-game phone surface module for GTA VI 1.0.2.1 + VISE 0.8.0+.
//
// PhoneKit is app-agnostic:
//  - discovers the game's 512x512 RGBA8 phone render target and overrides its
//    T1 descriptor texture/view (+0x40/+0x50) with a game texture containing
//    the RGBA surface presented by the active app;
//  - captures keyboard navigation while an app is active and emits generic
//    `phonekit:key` events;
//  - exposes the C ABI in phonekit_api.h (phonekit_get_api) and generic VISE
//    events (`phonekit:open/close/closed/key`) for apps such as viBay.
//
// PhoneKit contains no app UI, catalog, store, assets or app-specific events.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define PHONEKIT_BUILD
#include "phonekit_api.h"
#include <vise.h>
#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Logging (<runner>\bin\mf_phonekit.log)
// ---------------------------------------------------------------------------
static FILE* g_log = nullptr;
static std::mutex g_log_mu;

static void pk_log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_log_mu);
    if (!g_log) {
        wchar_t path[MAX_PATH]{};
        HMODULE hm = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&pk_log), &hm);
        if (GetModuleFileNameW(hm, path, MAX_PATH)) {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (slash) *slash = 0;
            slash = wcsrchr(path, L'\\'); // plugins -> bin
            if (slash) *slash = 0;
            wcscat_s(path, L"\\mf_phonekit.log");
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
static const vise_host_api_v1* g_host = nullptr;
static void* t1_find_desc(int id);

// ---------------------------------------------------------------------------
// Host event helpers
// ---------------------------------------------------------------------------
static std::string view_to_string(vise_str_view_t s) {
    if (!s.data || s.len == 0) return std::string();
    return std::string(s.data, s.len);
}

static bool json_get_string(const std::string& s, const std::string& key, std::string& out) {
    std::string pat = "\"" + key + "\"";
    size_t p = s.find(pat);
    if (p == std::string::npos) return false;
    p = s.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
    if (p >= s.size() || s[p] != '"') return false;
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

static void emit_host_event(const std::string& name, const std::string& payload_json) {
    if (!g_host || !g_host->emit_event) return;
    vise_str_view_t n{name.data(), name.size()};
    vise_str_view_t p{payload_json.data(), payload_json.size()};
    g_host->emit_event(g_host->ctx, n, p, VISE_EVENT_EMIT_DEFERRED);
}

// ---------------------------------------------------------------------------
// Generic active-app surface state
// ---------------------------------------------------------------------------
static std::mutex g_state_mu;
static std::string g_active_app;
static std::vector<uint8_t> g_surface_rgba;
static int g_surface_w = 0;
static int g_surface_h = 0;
static bool g_has_surface = false;
static uint32_t g_surface_serial = 0;

static void state_clear_surface_locked() {
    g_surface_rgba.clear();
    g_surface_w = 0;
    g_surface_h = 0;
    g_has_surface = false;
    ++g_surface_serial;
}

static void close_active_locked(const std::string& app_id) {
    if (app_id.empty() || g_active_app == app_id) {
        g_active_app.clear();
        state_clear_surface_locked();
    }
}

static void VISE_CALL on_host_event(void* user, vise_str_view_t name_sv, vise_str_view_t payload_sv) {
    (void)user;
    const std::string name = view_to_string(name_sv);
    const std::string payload = view_to_string(payload_sv);
    if (name == "phonekit:open") {
        std::string app;
        if (!json_get_string(payload, "app", app) || app.empty()) return;
        {
            std::lock_guard<std::mutex> lk(g_state_mu);
            g_active_app = app;
            state_clear_surface_locked();
        }
        pk_log("[PhoneKit] app open app=%s", app.c_str());
        return;
    }
    if (name == "phonekit:close" || name == "phonekit:closed") {
        std::string app;
        json_get_string(payload, "app", app);
        bool changed = false;
        {
            std::lock_guard<std::mutex> lk(g_state_mu);
            if (app.empty() || g_active_app == app) {
                changed = !g_active_app.empty();
                close_active_locked(app);
            }
        }
        if (changed) pk_log("[PhoneKit] app close app=%s", app.empty() ? "<any>" : app.c_str());
        return;
    }
}

// ---------------------------------------------------------------------------
// PhoneKit C API (phonekit_api.h)
// ---------------------------------------------------------------------------
static int __cdecl pk_present_surface(const char* app_id, const void* pixels, int width, int height, int format) {
    if (!app_id || !*app_id || !pixels || width <= 0 || height <= 0 || width > 4096 || height > 4096) return 0;
    if (format != PHONEKIT_SURFACE_BGRA8 && format != PHONEKIT_SURFACE_RGBA8) return 0;
    const size_t count = (size_t)width * (size_t)height * 4u;
    const uint8_t* src = static_cast<const uint8_t*>(pixels);
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (g_active_app != app_id) return 0;
    g_surface_rgba.resize(count);
    if (format == PHONEKIT_SURFACE_RGBA8) {
        memcpy(g_surface_rgba.data(), src, count);
    } else {
        // D2D/WIC DIB is BGRA8; the game texture creation expects RGBA8.
        for (size_t i = 0; i + 3 < count; i += 4) {
            g_surface_rgba[i + 0] = src[i + 2];
            g_surface_rgba[i + 1] = src[i + 1];
            g_surface_rgba[i + 2] = src[i + 0];
            g_surface_rgba[i + 3] = src[i + 3];
        }
    }
    g_surface_w = width;
    g_surface_h = height;
    g_has_surface = true;
    ++g_surface_serial;
    return 1;
}

static int __cdecl pk_clear_surface(const char* app_id) {
    if (!app_id || !*app_id) return 0;
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (g_active_app != app_id) return 0;
    state_clear_surface_locked();
    return 1;
}

static int __cdecl pk_is_active(const char* app_id) {
    if (!app_id || !*app_id) return 0;
    std::lock_guard<std::mutex> lk(g_state_mu);
    return g_active_app == app_id ? 1 : 0;
}

static int __cdecl pk_request_close(const char* app_id) {
    if (!app_id || !*app_id) return 0;
    bool was_active = false;
    std::string app = app_id;
    {
        std::lock_guard<std::mutex> lk(g_state_mu);
        was_active = (g_active_app == app);
        if (was_active) close_active_locked(app);
    }
    if (was_active) {
        pk_log("[PhoneKit] app requested close app=%s", app.c_str());
        emit_host_event("phonekit:closed", "{\"app\":\"" + json_escape(app) + "\",\"reason\":\"plugin_closed\"}");
    }
    return was_active ? 1 : 0;
}

static int __cdecl pk_get_surface_size(const char* app_id, int* out_width, int* out_height) {
    if (!app_id || !*app_id) return 0;
    std::lock_guard<std::mutex> lk(g_state_mu);
    if (g_active_app != app_id || !g_has_surface) return 0;
    if (out_width) *out_width = g_surface_w;
    if (out_height) *out_height = g_surface_h;
    return 1;
}

static int __cdecl pk_get_active_app(char* out, int out_size) {
    if (!out || out_size <= 0) return 0;
    std::lock_guard<std::mutex> lk(g_state_mu);
    const int n = (int)g_active_app.size();
    const int copy = n < out_size - 1 ? n : out_size - 1;
    if (copy > 0) memcpy(out, g_active_app.data(), (size_t)copy);
    out[copy > 0 ? copy : 0] = '\0';
    return copy;
}

static const PhoneKitApi g_api = {
    (uint32_t)sizeof(PhoneKitApi),
    PHONEKIT_API_VERSION,
    &pk_present_surface,
    &pk_clear_surface,
    &pk_is_active,
    &pk_request_close,
    &pk_get_surface_size,
    &pk_get_active_app,
};

extern "C" __declspec(dllexport) const PhoneKitApi* __cdecl phonekit_get_api(void) {
    return &g_api;
}

// ---------------------------------------------------------------------------
// Phone render-target discovery + override (T1 descriptor +0x40/+0x50)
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
static void* create_pk_texture_rgba(const uint8_t* rgba, int w, int h, void** out_view) {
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

static void release_pk_texture(void* tex) {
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

// ---------------------------------------------------------------------------
// Keyboard capture (generic phonekit:key events for the active app)
// ---------------------------------------------------------------------------
static HMODULE g_self_mod = nullptr;
static HHOOK g_kb_hook = nullptr;
static DWORD g_kb_tid = 0;
static std::atomic<bool> g_stop{false};

struct PendingKey {
    std::string app;
    std::string key;
};
static std::mutex g_key_mu;
static std::deque<PendingKey> g_key_queue;

static const char* map_vk_to_key(DWORD vk) {
    switch (vk) {
        case VK_UP: return "up";
        case VK_DOWN: return "down";
        case VK_LEFT: return "left";
        case VK_RIGHT: return "right";
        case VK_RETURN: return "enter";
        case VK_BACK: return "back";
        default: return nullptr;
    }
}

// Exit/back key is read from the launcher's bindings.ini (the game's B / cancel
// button, e.g. "B = Ctrl, Backspace" in Larp-City). Different launchers map it
// differently, so it must never be hardcoded to one physical key.
static std::vector<DWORD> g_exit_vks;

static void add_exit_vk(DWORD vk) {
    for (DWORD v : g_exit_vks) if (v == vk) return;
    g_exit_vks.push_back(vk);
}

static DWORD binding_name_to_vk(std::string name) {
    for (char& c : name) c = (char)tolower((unsigned char)c);
    size_t a = 0, b = name.size();
    while (a < b && (name[a] == ' ' || name[a] == '\t')) ++a;
    while (b > a && (name[b - 1] == ' ' || name[b - 1] == '\t' || name[b - 1] == '\r' || name[b - 1] == '\n')) --b;
    name = name.substr(a, b - a);
    if (name == "ctrl" || name == "control") { add_exit_vk(VK_CONTROL); add_exit_vk(VK_LCONTROL); add_exit_vk(VK_RCONTROL); return VK_CONTROL; }
    if (name == "backspace" || name == "back") return VK_BACK;
    if (name == "esc" || name == "escape") return VK_ESCAPE;
    if (name == "enter" || name == "return") return VK_RETURN;
    if (name == "space") return VK_SPACE;
    if (name == "tab") return VK_TAB;
    if (name == "shift") return VK_SHIFT;
    if (name == "alt") return VK_MENU;
    if (name == "up") return VK_UP;
    if (name == "down") return VK_DOWN;
    if (name == "left") return VK_LEFT;
    if (name == "right") return VK_RIGHT;
    if (name == "delete" || name == "del") return VK_DELETE;
    if (name == "insert") return VK_INSERT;
    if (name == "home") return VK_HOME;
    if (name == "end") return VK_END;
    if (name == "pageup") return VK_PRIOR;
    if (name == "pagedown") return VK_NEXT;
    if (name.size() == 1) {
        char c = name[0];
        if (c >= 'a' && c <= 'z') return (DWORD)toupper((unsigned char)c);
        if (c >= '0' && c <= '9') return (DWORD)c;
    }
    if (name.size() >= 2 && name[0] == 'f' && isdigit((unsigned char)name[1])) {
        int n = atoi(name.c_str() + 1);
        if (n >= 1 && n <= 24) return (DWORD)(VK_F1 + n - 1);
    }
    return 0;
}

static void load_exit_keys_from_bindings() {
    g_exit_vks.clear();
    std::wstring path = g_bin_dir + L"\\..\\bindings.ini";
    FILE* f = _wfopen(path.c_str(), L"r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            char* s = line;
            while (*s == ' ' || *s == '\t') ++s;
            if (*s == '#' || *s == ';' || *s == '[' || *s == 0) continue;
            if (!((s[0] == 'B' || s[0] == 'b') && (s[1] == ' ' || s[1] == '\t'))) continue;
            char* eq = strchr(s, '=');
            if (!eq) continue;
            char* hash = strchr(eq, '#');
            if (hash) *hash = 0;
            char* tok = eq + 1;
            while (tok && *tok) {
                char* comma = strchr(tok, ',');
                if (comma) *comma = 0;
                std::string part(tok);
                if (part.find("none") == std::string::npos) {
                    DWORD vk = binding_name_to_vk(part);
                    if (vk) add_exit_vk(vk);
                }
                tok = comma ? comma + 1 : nullptr;
            }
            break;
        }
        fclose(f);
    }
    if (g_exit_vks.empty()) {
        add_exit_vk(VK_CONTROL); add_exit_vk(VK_LCONTROL); add_exit_vk(VK_RCONTROL); add_exit_vk(VK_BACK);
    }
    std::string names;
    for (DWORD vk : g_exit_vks) { if (!names.empty()) names += ","; names += std::to_string((unsigned long)vk); }
    pk_log("[PhoneKit] exit key bindings (%ls): vk=%s", path.c_str(), names.c_str());
}

static bool is_exit_vk(DWORD vk) {
    for (DWORD v : g_exit_vks) if (v == vk) return true;
    return false;
}

static const char* map_vk_to_event(DWORD vk) {
    const char* base = map_vk_to_key(vk);
    if (base) return base;
    if (is_exit_vk(vk)) return "exit";
    return nullptr;
}

static bool any_app_active() {
    std::lock_guard<std::mutex> lk(g_state_mu);
    return !g_active_app.empty();
}

static LRESULT CALLBACK kb_proc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
        if (any_app_active()) {
            HWND fg = GetForegroundWindow();
            DWORD pid = 0;
            if (fg) GetWindowThreadProcessId(fg, &pid);
            if (pid == GetCurrentProcessId()) {
                const char* mapped = map_vk_to_event(k->vkCode);
                if (mapped) {
                    if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
                        std::lock_guard<std::mutex> lk(g_state_mu);
                        if (!g_active_app.empty()) {
                            std::lock_guard<std::mutex> qlk(g_key_mu);
                            g_key_queue.push_back({g_active_app, mapped});
                        }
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
        pk_log("keyboard hook install failed err=%lu", (unsigned long)GetLastError());
        return 0;
    }
    pk_log("keyboard hook installed");
    MSG msg;
    while (!g_stop.load() && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

static void drain_key_events() {
    std::deque<PendingKey> local;
    {
        std::lock_guard<std::mutex> lk(g_key_mu);
        local.swap(g_key_queue);
    }
    for (const auto& ev : local) {
        emit_host_event("phonekit:key", "{\"app\":\"" + json_escape(ev.app) + "\",\"key\":\"" + json_escape(ev.key) + "\"}");
    }
}

// ---------------------------------------------------------------------------
// Surface override worker
// ---------------------------------------------------------------------------
struct RetiredTexture {
    void* tex;
    ULONGLONG at_ms;
};

static DWORD WINAPI surface_thread(LPVOID) {
    std::vector<uint8_t> local_rgba;
    std::vector<RetiredTexture> retired;
    void* my_tex = nullptr;
    void* my_view = nullptr;
    void* orig_tex = nullptr;
    void* orig_view = nullptr;
    uint32_t local_serial = 0;
    bool overriding = false;
    bool logged_wait = false;
    for (;;) {
        Sleep(4);
        if (g_stop.load()) break;
        drain_key_events();
        if (!g_game_base) continue;

        // Release textures that have been out of use for a while so the game's
        // render queue never samples a freed texture.
        ULONGLONG now = GetTickCount64();
        for (size_t i = 0; i < retired.size();) {
            if (now - retired[i].at_ms >= 1000) {
                release_pk_texture(retired[i].tex);
                retired.erase(retired.begin() + (ptrdiff_t)i);
            } else {
                ++i;
            }
        }

        std::string active;
        uint32_t serial = 0;
        int sw = 0, sh = 0;
        bool has_surface = false;
        bool need_copy = false;
        {
            std::lock_guard<std::mutex> lk(g_state_mu);
            active = g_active_app;
            serial = g_surface_serial;
            sw = g_surface_w;
            sh = g_surface_h;
            has_surface = g_has_surface && !g_surface_rgba.empty() && sw > 0 && sh > 0;
            if (!active.empty() && has_surface && serial != local_serial) {
                local_rgba = g_surface_rgba;
                need_copy = true;
            }
        }
        if (!active.empty() && !has_surface && !logged_wait) {
            logged_wait = true;
            pk_log("[PhoneKit] active app=%s waiting for surface", active.c_str());
        }
        if (active.empty()) {
            logged_wait = false;
            local_serial = 0;
        }

        int id = g_phone_rt_id.load();
        void* desc = (id >= 0) ? t1_find_desc(id) : nullptr;
        if (!desc) continue;

        if (active.empty() || !has_surface) {
            if (overriding) {
                *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x40) = orig_tex;
                *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x50) = orig_view;
                overriding = false;
                if (my_tex) {
                    retired.push_back({my_tex, GetTickCount64()});
                    my_tex = nullptr;
                    my_view = nullptr;
                }
                local_serial = 0;
                pk_log("[PhoneKit] restored stock phone RT");
            }
            continue;
        }

        if (need_copy) {
            void* new_view = nullptr;
            void* new_tex = create_pk_texture_rgba(local_rgba.data(), sw, sh, &new_view);
            if (new_tex) {
                if (my_tex) retired.push_back({my_tex, GetTickCount64()});
                my_tex = new_tex;
                my_view = new_view;
                local_serial = serial;
                pk_log("[PhoneKit] surface app=%s %dx%d serial=%u tex=%p", active.c_str(), sw, sh, serial, my_tex);
            } else {
                pk_log("[PhoneKit] surface texture creation failed app=%s %dx%d", active.c_str(), sw, sh);
            }
        }

        if (my_tex) {
            if (!overriding) {
                orig_tex = *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x40);
                orig_view = *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x50);
                overriding = true;
                pk_log("[PhoneKit] overriding phone RT desc=%p orig_tex=%p orig_view=%p", desc, orig_tex, orig_view);
            }
            *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x40) = my_tex;
            *reinterpret_cast<void**>(static_cast<char*>(desc) + 0x50) = my_view;
        }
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
            pk_log("[PhoneKit] phone RT allocated id=%d (%ux%u fmt=%u) desc=%p", id, w, h, fmt, desc);
        } else {
            pk_log("[PhoneKit] phone RT allocated id=%d (desc pending)", id);
        }
    }
    return id;
}

using FnUpdateRt = bool (__fastcall*)(void*, int, int);
static FnUpdateRt g_orig_update_rt = nullptr;
static bool __fastcall det_update_rt(void* entity, int p1, int p2) {
    bool r = g_orig_update_rt(entity, p1, p2);
    if (p2 == g_phone_rt_id.load()) {
        pk_log("[PhoneKit] phone RT bound to entity=%p rt=%d -> %d", entity, p2, r ? 1 : 0);
    }
    return r;
}

static void install_game_hooks(const vise_host_api_v1* host) {
    if (!host || !host->register_hook) {
        pk_log("host register_hook unavailable");
        return;
    }
    {
        vise_hook_desc_v1 d{sizeof(vise_hook_desc_v1), 0u, 0x02615F50ull, (void*)&det_alloc_rt,
                            (void**)&g_orig_alloc_rt, nullptr, 0u, 0u};
        vise_handle_t h{};
        int st = (int)host->register_hook(host->ctx, &d, &h);
        if (st != VISE_OK) pk_log("register_hook ALLOC_RT failed %d", st);
    }
    {
        vise_hook_desc_v1 d{sizeof(vise_hook_desc_v1), 0u, 0x026175A0ull, (void*)&det_update_rt,
                            (void**)&g_orig_update_rt, nullptr, 0u, 0u};
        vise_handle_t h{};
        int st = (int)host->register_hook(host->ctx, &d, &h);
        if (st != VISE_OK) pk_log("register_hook UPDATE_RT failed %d", st);
    }
}

// ---------------------------------------------------------------------------
// Plugin entry
// ---------------------------------------------------------------------------
extern "C" VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    pk_log("=== PhoneKit init pid=%lu api=%u ===", (unsigned long)GetCurrentProcessId(), (unsigned)PHONEKIT_API_VERSION);
    if (host && host->target_image) {
        vise_target_image_info_v1 ti{};
        ti.size = sizeof(ti);
        if (host->target_image(host->ctx, &ti) == VISE_OK) {
            g_game_base = ti.base_address;
            pk_log("target image base=0x%llx size=0x%llx", (unsigned long long)g_game_base,
                   (unsigned long long)ti.image_size);
        }
    }
    {
        wchar_t path[MAX_PATH]{};
        HMODULE hm = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&pk_log), &hm);
        g_self_mod = hm;
        if (GetModuleFileNameW(hm, path, MAX_PATH)) {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (slash) *slash = 0; // plugins
            slash = wcsrchr(path, L'\\');
            if (slash) { *slash = 0; g_bin_dir = path; }
        }
    }
    g_host = host;
    load_exit_keys_from_bindings();
    if (host && host->subscribe_event) {
        const char* names[] = {"phonekit:open", "phonekit:close"};
        for (const char* n : names) {
            vise_str_view_t nv{n, strlen(n)};
            vise_handle_t h{};
            int st = (int)host->subscribe_event(host->ctx, nv, &on_host_event, nullptr, &h);
            if (st != VISE_OK) pk_log("subscribe_event %s failed %d", n, st);
        }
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
        info->version = {"0.4.0", 5};
        info->author = {"PhoneKit", 8};
    }
    {
        HANDLE th = CreateThread(nullptr, 0, surface_thread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    }
    return VISE_OK;
}

extern "C" void VISE_CALL vise_plugin_shutdown(const vise_host_api_v1* host) {
    (void)host;
    g_stop.store(true);
    if (g_kb_tid != 0) PostThreadMessageW(g_kb_tid, WM_QUIT, 0, 0);
    pk_log("=== PhoneKit shutdown ===");
}
