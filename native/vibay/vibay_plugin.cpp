// viBay native module (VISE plugin vibay.asi)
//
// Built on top of the generic PhoneKit C ABI (../phonekit/phonekit_api.h):
//  - renders the viBay marketplace UI headlessly (Direct2D/DirectWrite/WIC via
//    ui_render.cpp/.hpp) into an RGBA/BGRA surface;
//  - presents that surface to PhoneKit (present_surface "vibay") while the
//    PhoneKit app `vibay` is active;
//  - consumes generic PhoneKit events (phonekit:open/close/closed/key) and
//    its own store events (vibay:state/wallet/owned/txn), and emits
//    vibay:buy / phonekit close requests.
//
// No Win32 window, no WebView, no game-file modifications.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <vise.h>
#include <windows.h>
#include "../phonekit/phonekit_api.h"
#include "ui_render.hpp"
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

static const char* const kVibayAppId = "vibay";
static const int kVibaySurfaceSize = 1024; // 2x surface for sharper in-phone text (logical 864x1536 UI rendered into 1024x1024); requires the split PhoneKit surface texture path

// ---------------------------------------------------------------------------
// Logging (<runner>\bin\mf_vibay.log)
// ---------------------------------------------------------------------------
static FILE* g_log = nullptr;
static std::mutex g_log_mu;

static void vb_log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_log_mu);
    if (!g_log) {
        wchar_t path[MAX_PATH]{};
        HMODULE hm = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&vb_log), &hm);
        if (GetModuleFileNameW(hm, path, MAX_PATH)) {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (slash) *slash = 0;
            slash = wcsrchr(path, L'\\'); // plugins -> bin
            if (slash) *slash = 0;
            wcscat_s(path, L"\\mf_vibay.log");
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
// PhoneKit C API resolution (phonekit.asi exports phonekit_get_api)
// ---------------------------------------------------------------------------
static const vise_host_api_v1* g_host = nullptr;
static std::atomic<const PhoneKitApi*> g_pk_api{nullptr};
static std::atomic<bool> g_ready{false};
static std::atomic<bool> g_stop{false};

static const PhoneKitApi* resolve_phonekit_api() {
    const PhoneKitApi* api = g_pk_api.load();
    if (api) return api;
    HMODULE hm = GetModuleHandleW(L"phonekit.asi");
    if (!hm) hm = GetModuleHandleW(L"PhoneKit.asi");
    if (!hm) return nullptr;
    auto fn = reinterpret_cast<PhoneKitGetApiFn>(GetProcAddress(hm, "phonekit_get_api"));
    if (!fn) return nullptr;
    api = fn();
    if (!api || api->struct_size < sizeof(PhoneKitApi) || api->version < PHONEKIT_API_VERSION) return nullptr;
    const PhoneKitApi* expected = nullptr;
    if (g_pk_api.compare_exchange_strong(expected, api)) {
        vb_log("[viBay] PhoneKit API resolved version=%u", api->version);
    }
    return api;
}

// ---------------------------------------------------------------------------
// JSON / host event helpers
// ---------------------------------------------------------------------------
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

static std::string app_from_payload(const std::string& payload) {
    std::string app;
    json_get_string(payload, "app", app);
    return app;
}

static bool is_vibay_payload(const std::string& payload) {
    std::string app = app_from_payload(payload);
    return app.empty() || app == kVibayAppId;
}

// ---------------------------------------------------------------------------
// viBay UI state + renderer (updated from host events)
// ---------------------------------------------------------------------------
static vibay::VibayRenderer g_ui;
static vibay::VibayUiState g_ui_state;
static std::mutex g_ui_mu;
static std::atomic<bool> g_ui_dirty{true};
static std::atomic<bool> g_ui_ready{false};
static std::string g_ui_status;
static int g_ui_status_kind = 0;
static std::atomic<bool> g_close_requested{false};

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
        g_ui_state.app_open = false;
        g_close_requested.store(true);
        g_ui_dirty.store(true);
    }
}

static void queue_ui_key_locked(vibay::VibayKey key) {
    if (!g_ui_state.app_open) return;
    vibay::VibayUiAction act = g_ui.handle_key(g_ui_state, key);
    handle_ui_action_locked(act);
    g_ui_dirty.store(true);
}

static void update_ui_state_from_event(const std::string& name, const std::string& payload) {
    std::lock_guard<std::mutex> lk(g_ui_mu);
    if (name == "phonekit:open") {
        if (!is_vibay_payload(payload)) return;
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
    if (name == "phonekit:close" || name == "phonekit:closed") {
        if (!is_vibay_payload(payload)) return;
        if (g_ui_state.app_open) {
            g_ui_state.app_open = false;
            g_ui_status.clear();
            g_ui_status_kind = 0;
            g_ui_dirty.store(true);
        }
        return;
    }
    if (name == "phonekit:key") {
        if (!is_vibay_payload(payload)) return;
        std::string k;
        if (!json_get_string(payload, "key", k)) return;
        if (k == "exit") {
            // Game-mapped exit key (PhoneKit resolves it from the launcher bindings,
            // e.g. Ctrl in Larp-City). Close viBay back to the phone home screen from
            // any viBay screen.
            if (g_ui_state.app_open) {
                g_ui_state.app_open = false;
                g_ui_status.clear();
                g_ui_status_kind = 0;
                g_ui_dirty.store(true);
                g_close_requested.store(true);
            }
            return;
        }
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
}

static void VISE_CALL on_host_event(void* user, vise_str_view_t name_sv, vise_str_view_t payload_sv) {
    (void)user;
    update_ui_state_from_event(view_to_string(name_sv), view_to_string(payload_sv));
}

// ---------------------------------------------------------------------------
// Render + present worker
// ---------------------------------------------------------------------------
static DWORD WINAPI render_thread(LPVOID) {
    for (;;) {
        Sleep(4);
        if (g_stop.load()) break;
        const PhoneKitApi* api = resolve_phonekit_api();
        if (g_close_requested.load()) {
            if (api) {
                if (g_close_requested.exchange(false)) {
                    int closed = api->request_close(kVibayAppId);
                    vb_log("[viBay] close requested -> PhoneKit request_close=%d", closed);
                }
            } else {
                // PhoneKit ABI not resolved yet; keep the close request pending.
                Sleep(20);
                continue;
            }
        }
        if (!g_ui_ready.load()) continue;
        if (!g_ui_dirty.exchange(false)) continue;
        vibay::VibayUiState st;
        std::string status;
        int status_kind = 0;
        {
            std::lock_guard<std::mutex> lk(g_ui_mu);
            g_ui_state.status_text = g_ui_status;
            g_ui_state.status_kind = g_ui_status_kind;
            st = g_ui_state;
            status = g_ui_status;
            status_kind = g_ui_status_kind;
        }
        (void)status;
        (void)status_kind;
        if (!st.app_open) {
            if (api) api->clear_surface(kVibayAppId);
            continue;
        }
        api = resolve_phonekit_api();
        if (!api) {
            // PhoneKit may not be loaded yet; retry without redrawing forever.
            g_ui_dirty.store(true);
            Sleep(20);
            continue;
        }
        bool rendered = g_ui.render_force(st);
        if (!rendered || !g_ui.pixels()) continue;
        if (!api->present_surface(kVibayAppId, g_ui.pixels(), g_ui.width(), g_ui.height(), PHONEKIT_SURFACE_BGRA8)) {
            // PhoneKit has not processed phonekit:open yet; keep the rendered
            // pixels pending and retry shortly.
            g_ui_dirty.store(true);
            Sleep(16);
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Plugin entry
// ---------------------------------------------------------------------------
extern "C" VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    vb_log("=== viBay native module init pid=%lu ===", (unsigned long)GetCurrentProcessId());
    g_host = host;
    resolve_phonekit_api();
    if (host && host->subscribe_event) {
        const char* names[] = {
            "phonekit:open", "phonekit:close", "phonekit:closed", "phonekit:key",
            "vibay:state", "vibay:wallet", "vibay:owned", "vibay:txn",
        };
        for (const char* n : names) {
            vise_str_view_t nv{n, strlen(n)};
            vise_handle_t h{};
            int st = (int)host->subscribe_event(host->ctx, nv, &on_host_event, nullptr, &h);
            if (st != VISE_OK) vb_log("subscribe_event %s failed %d", n, st);
        }
    }
    {
        wchar_t path[MAX_PATH]{};
        HMODULE hm = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&vb_log), &hm);
        std::wstring bin_dir;
        if (GetModuleFileNameW(hm, path, MAX_PATH)) {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (slash) *slash = 0;
            slash = wcsrchr(path, L'\\');
            if (slash) { *slash = 0; bin_dir = path; }
        }
        std::wstring assets = bin_dir + L"\\scripts\\vibay";
        std::wstring cat = assets + L"\\ui_catalog.tsv";
        bool inited = g_ui.init(kVibaySurfaceSize, kVibaySurfaceSize, assets);
        bool loaded = inited && g_ui.load_catalog(cat);
        vb_log("[viBay] UI init=%d catalog=%d (%s) assets=%ls", inited ? 1 : 0, loaded ? 1 : 0,
               loaded ? g_ui.catalog_summary().c_str() : "missing catalog", assets.c_str());
        g_ui_ready.store(inited && loaded);
    }
    {
        HANDLE th = CreateThread(nullptr, 0, render_thread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    }
    if (info) {
        info->size = sizeof(vise_plugin_info_v1);
        info->abi_major = VISE_ABI_MAJOR;
        info->abi_minor = VISE_ABI_MINOR;
        info->name = {"viBay", 5};
        info->version = {"0.3.0", 5};
        info->author = {"ViBay", 5};
    }
    return VISE_OK;
}

extern "C" void VISE_CALL vise_plugin_shutdown(const vise_host_api_v1* host) {
    (void)host;
    g_stop.store(true);
    vb_log("=== viBay native module shutdown ===");
}
