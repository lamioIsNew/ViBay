// viBay native phone UI renderer (Direct2D 1.0 + DirectWrite + WIC, software DC render target).
//
// This module draws the viBay multi-merchant marketplace into a top-down 32-bit BGRA DIB
// section (stride = width*4). The pixel buffer can be copied straight into a DX12 BGRA8
// texture (the GTA VI phone render target) or saved as PNG by the offline preview tool.
//
// Logical canvas: 864 x 1536 (portrait 9:16). All layout is authored in logical units and
// mapped into a pixel viewport on the target:
//   - default: stretch logical 864x1536 over the full target ("pre-distorted" for a square
//     512x512 phone RT that the phone model stretches back onto the portrait screen).
//   - set_viewport(x, y, w, h): draw inside a sub-rectangle of the target (pixels).
//   - set_letterbox(true): uniform scale = min(w/864, h/1536), centred inside the viewport,
//     leftover bands filled with the app background. Use this when the phone RT is shown
//     without stretching (no distortion of text).
// Calibration: if the phone glass only samples a sub-rect of the RT, call set_viewport()
// with that sub-rect; if the result looks squeezed, switch set_letterbox(true).
//
// No visible Win32 windows, no WebView, no VISE overlay canvas. Rendering happens only on
// dirty state changes (compare_state()/dirty()); the main loop calls render() when needed.
//
// Threading: single-threaded (call from the same thread that owns the renderer).
//
// Typical integration (plugin side):
//   vibay::VibayRenderer ui;
//   ui.init(rt_w, rt_h, L"<runner>\\bin\\scripts\\vibay");   // shots live in <assets>/shots/<id>.png
//   ui.load_catalog(L"<runner>\\bin\\scripts\\vibay\\ui_catalog.tsv");
//   vibay::VibayUiState st;  // persisted by the plugin / driven by Luau
//   // on phone app launch: st.app_open = true; st.wallet = wallet; ...
//   // on key event (Up/Down/Left/Right/Enter/Back):
//   vibay::VibayUiAction act = ui.handle_key(st, vibay::VibayKey::Enter);
//   // act.type == Buy -> queue purchase for the Luau store; OpenMerchant/OpenOwned/CloseApp informational
//   // when the store view changed (wallet/owned/busy/status) copy into st and call render(st);
//   // if (ui.render(st)) copy ui.pixels() (ui.width()*ui.height()*4 bytes, BGRA top-down) to the phone RT.

#pragma once

#include <cstdint>
#include <memory>
#include <set>
#include <string>

namespace vibay {

enum class VibayScreen {
    Home = 0,
    Merchant,
    Detail,
    Owned,
    Search,
};

enum class VibayKey {
    Up = 0,
    Down,
    Left,
    Right,
    Enter,
    Back,
};

enum class VibayActionType {
    None = 0,
    OpenMerchant,  // informational: merchant_id set; UI already switched to Merchant screen
    OpenOwned,     // informational: UI already switched to Owned screen
    Buy,           // queue an order for the Luau store (product_id, kind, price, quantity)
    CloseApp,      // Home + Back: hide viBay (phone stays open); UI sets app_open=false
};

// Action emitted by handle_key()/take_action().
//   Buy.kind: "vehicle" | "weapon" | "ammo" | "armor" | "property"
//   Buy.quantity: ammo rounds for "ammo", default ammo for "weapon", 1 otherwise.
struct VibayUiAction {
    VibayActionType type = VibayActionType::None;
    std::string product_id;
    std::string merchant_id;
    std::string kind;
    int64_t price = 0;
    int quantity = 0;
    int confirm_index = 0;
};

// Plain data snapshot of the UI. The plugin/Luau owns this struct (copy fields to/from the
// store view); VibayRenderer mutates the navigation fields in handle_key() and reads all
// fields in render().
struct VibayUiState {
    bool app_open = false;
    VibayScreen screen = VibayScreen::Home;

    // --- Home / directory ---
    int home_category_idx = 0;   // index into home.categories (0 = All; last = Owned)
    int home_featured_idx = 0;   // featured carousel card
    int home_merchant_idx = 0;   // index into the category-filtered merchant list
    int home_focus = 0;          // 0 = featured carousel, 1 = category chips, 2 = merchant grid
    int home_scroll_row = 0;     // top visible grid row (2 columns, 3 visible rows)

    // --- Merchant page ---
    std::string merchant_id;     // e.g. "frank_auto"
    int merchant_tab_idx = 0;    // 0..tabs-1 = merchant tabs, tabs = Search chip
    int merchant_row_idx = 0;    // selected row in the filtered product list
    int merchant_scroll = 0;     // top visible row (5 visible rows)

    // --- Search overlay (on-screen keyboard) ---
    bool search_active = false;  // filter applied to the merchant list
    std::string search_query;    // lower-case query typed on the on-screen keyboard
    int search_row = 0;          // 0..6 keyboard row
    int search_col = 0;          // 0..5 keyboard column
    int search_return_tab = 0;   // last non-search tab, restored when leaving the overlay

    // --- Product detail ---
    std::string product_id;
    bool detail_from_owned = false;  // Back returns to Owned instead of Merchant

    // --- Confirm sheet (modal over Detail) ---
    bool show_confirm = false;
    int confirm_choice = 0;      // 0 = Confirm, 1 = Cancel (Left/Right/Up/Down toggles)

    // --- Owned screen ---
    int owned_tab_idx = 0;       // 0 All, 1 Vehicles, 2 Weapons, 3 Properties
    int owned_row_idx = 0;
    int owned_scroll = 0;

    // --- Store view (filled by the plugin from the Luau store) ---
    int64_t wallet = -1;         // cash balance; < 0 = unknown ("$---")
    std::string status_text;     // last purchase / error message shown in the footer
    int status_kind = 0;         // 0 neutral, 1 info, 2 success, 3 error
    std::set<std::string> owned; // owned product ids (vehicles, weapons with ammo option, properties)
    bool busy = false;           // single-flight order pending
    bool armor_full = false;     // true -> armor refill disabled ("Armor already full")
    std::string pending_id;      // product id of the pending order (optional)
};

class VibayRenderer {
public:
    VibayRenderer();
    ~VibayRenderer();
    VibayRenderer(const VibayRenderer&) = delete;
    VibayRenderer& operator=(const VibayRenderer&) = delete;

    // Creates the DIB / D2D / DWrite / WIC resources. width/height are target pixels.
    // assets_dir: directory that contains shots/<id>.png (also tries screenshots/<id>.png
    // and <id>.png). May be empty if no screenshots are available (procedural tiles are used).
    bool init(int width, int height, const std::wstring& assets_dir);
    void shutdown();
    bool ready() const;

    // Pixel viewport inside the target. Default = full target (0,0,width,height).
    void set_viewport(float x, float y, float w, float h);
    void reset_viewport();
    // When enabled, the logical canvas is scaled uniformly and centred inside the viewport.
    void set_letterbox(bool enabled);
    bool letterbox() const;

    // Loads the catalog. Accepts the generated ui_catalog.tsv (record-type TSV) OR the
    // draft JSON (viBay/internet_catalog_draft.json, detected by a leading '{').
    // Returns false and keeps the previous catalog on parse failure.
    bool load_catalog(const std::wstring& path);
    bool catalog_loaded() const;
    int merchant_count() const;
    int product_count() const;
    int featured_count() const;
    int category_count() const;
    // Number of products reachable for a merchant ("all" tab), looked up by id.
    int merchant_product_count(const std::string& merchant_id) const;

    // Renders the state if it differs from the last rendered state (or mark_dirty() was
    // called). Returns true when the pixel buffer is up to date (also when skipped).
    bool render(const VibayUiState& state);
    // Renders unconditionally.
    bool render_force(const VibayUiState& state);

    const uint8_t* pixels() const;  // width*height*4 bytes, BGRA top-down
    int width() const;
    int height() const;
    int stride() const;             // width * 4

    // dirty(): true when the pixel buffer has never been rendered or mark_dirty() was called.
    // state_changed(state): exact check - true when render(state) would redraw.
    // render(state) itself is a no-op when the state fingerprint is unchanged, so the main
    // loop can simply call render(state) on every state update / tick boundary.
    bool dirty() const;
    bool state_changed(const VibayUiState& state) const;
    void mark_dirty();

    // Drives navigation and returns the action (also queued, retrievable with take_action).
    // Mutates state (screen/focus/selection/query, app_open=false on CloseApp).
    VibayUiAction handle_key(VibayUiState& state, VibayKey key);
    bool take_action(VibayUiAction& out);  // pops the oldest queued action

    // Query helpers mirroring the current navigation state.
    std::string current_product_id(const VibayUiState& state) const;
    std::string current_merchant_id(const VibayUiState& state) const;
    bool is_app_open(const VibayUiState& state) const;

    // Resets navigation to the Home screen (keeps app_open and store view fields).
    void reset_navigation(VibayUiState& state) const;

    // Editor-style synchronisation: copies the store view fields (wallet, status, owned,
    // busy, armor_full, pending_id) from src into dst. Returns true if anything changed.
    static bool sync_store_view(VibayUiState& dst, const VibayUiState& src);

    // Human-readable catalog diagnostics (for logs / preview tool).
    std::string catalog_summary() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace vibay
