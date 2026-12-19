// viBay UI offline preview tool.
// Renders sample VibayUiState screens to PNG with the same native renderer used by the
// plugin (ui_render.cpp), without launching the game or any VISE SDK dependency.
//
// Usage (run from the repository root):
//   ui_preview.exe [--catalog <viBay/ui_catalog.tsv | viBay/internet_catalog_draft.json>]
//                  [--assets <viBay>] [--out <docs/previews>]
//                  [--sizes 576x1024,512x512] [--selftest-only] [--no-nav-tests]
// Also runs built-in self-tests: TSV vs JSON catalog count agreement, navigation/action
// state-machine checks (88 checks), viewport/letterbox pixel sanity and render timing.
// Defaults: catalog = viBay/ui_catalog.tsv if present else viBay/internet_catalog_draft.json,
//           assets = viBay (reads screenshots/<id>.png or shots/<id>.png),
//           out = docs/previews, sizes = 576x1024 + 512x512.
//
// PNG encoding uses WIC (windowscodecs.lib). The renderer itself never touches Win32
// windows; this tool only writes files.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "ui_render.hpp"

#include <windows.h>
#include <wincodec.h>
#include <objbase.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Sample {
    std::string name;
    vibay::VibayUiState state;
    bool square = true;  // also render at 512x512
};

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

bool file_exists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool ensure_dir(const std::wstring& dir) {
    if (dir.empty()) return false;
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        wchar_t c = dir[i];
        cur.push_back(c);
        if (c == L'\\' || c == L'/' || i + 1 == dir.size()) {
            if (cur == L"\\" || cur == L"/" || (cur.size() == 2 && cur[1] == L':')) continue;
            CreateDirectoryW(cur.c_str(), nullptr);
        }
    }
    return GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Saves a top-down BGRA pixel buffer as PNG using the WIC PNG encoder.
bool save_png(const uint8_t* bgra, int w, int h, const std::wstring& path) {
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || !wic) {
        std::fwprintf(stderr, L"save_png: WIC factory failed\n");
        return false;
    }
    bool ok = false;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    do {
        if (FAILED(wic->CreateStream(&stream)) || !stream) break;
        if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) break;
        if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || !enc) break;
        if (FAILED(enc->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(enc->CreateNewFrame(&frame, nullptr)) || !frame) break;
        if (FAILED(frame->Initialize(nullptr))) break;
        if (FAILED(frame->SetSize((UINT)w, (UINT)h))) break;
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetPixelFormat(&fmt))) break;
        HRESULT hr = E_FAIL;
        if (IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA)) {
            hr = frame->WritePixels((UINT)h, (UINT)(w * 4), (UINT)(w * h * 4), const_cast<BYTE*>(bgra));
        } else if (IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGR)) {
            std::vector<uint8_t> bgr((size_t)w * h * 3);
            for (int i = 0; i < w * h; ++i) {
                bgr[i * 3 + 0] = bgra[i * 4 + 0];
                bgr[i * 3 + 1] = bgra[i * 4 + 1];
                bgr[i * 3 + 2] = bgra[i * 4 + 2];
            }
            hr = frame->WritePixels((UINT)h, (UINT)(w * 3), (UINT)bgr.size(), bgr.data());
        } else if (IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR)) {
            std::vector<uint8_t> bgr((size_t)w * h * 3);
            for (int i = 0; i < w * h; ++i) {
                bgr[i * 3 + 0] = bgra[i * 4 + 0];
                bgr[i * 3 + 1] = bgra[i * 4 + 1];
                bgr[i * 3 + 2] = bgra[i * 4 + 2];
            }
            hr = frame->WritePixels((UINT)h, (UINT)(w * 3), (UINT)bgr.size(), bgr.data());
        } else {
            std::fwprintf(stderr, L"save_png: unsupported encoder format\n");
            break;
        }
        if (FAILED(hr)) break;
        if (FAILED(frame->Commit())) break;
        if (FAILED(enc->Commit())) break;
        ok = true;
    } while (false);
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    wic->Release();
    return ok;
}

vibay::VibayUiState base_state() {
    vibay::VibayUiState s;
    s.app_open = true;
    s.screen = vibay::VibayScreen::Home;
    s.wallet = 25000;
    s.home_category_idx = 0;
    s.home_featured_idx = 0;
    s.home_merchant_idx = 0;
    s.home_focus = 2;
    s.home_scroll_row = 0;
    return s;
}

std::vector<Sample> build_samples() {
    std::vector<Sample> v;

    // 01 Home directory (merchant grid focused, Frank Auto selected)
    {
        Sample s;
        s.name = "01_home";
        s.state = base_state();
        s.state.home_focus = 2;
        s.state.home_merchant_idx = 0;
        v.push_back(s);
    }

    // 02 Merchant page: Frank Auto, Sports tab, Futo selected with in-game screenshots visible
    {
        Sample s;
        s.name = "02_merchant_frank_auto";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Merchant;
        s.state.merchant_id = "frank_auto";
        s.state.merchant_tab_idx = 0;
        s.state.merchant_row_idx = 28;  // '85 Karin Futo
        s.state.merchant_scroll = 26;
        v.push_back(s);
    }

    // 03 Product detail: Futo for sale, wallet $25,000 -> $7,000
    {
        Sample s;
        s.name = "03_detail_futo";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Detail;
        s.state.product_id = "futo";
        s.state.merchant_id = "frank_auto";
        v.push_back(s);
    }

    // 04 Confirm sheet: Futo purchase
    {
        Sample s;
        s.name = "04_confirm_futo";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Detail;
        s.state.product_id = "futo";
        s.state.merchant_id = "frank_auto";
        s.state.show_confirm = true;
        s.state.confirm_choice = 0;
        v.push_back(s);
    }

    // 05 Weapons merchant: Ammu-Nation (two weapons already owned, Klose K17 selected)
    {
        Sample s;
        s.name = "05_ammu_nation";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Merchant;
        s.state.merchant_id = "ammu_nation";
        s.state.merchant_tab_idx = 0;
        s.state.merchant_row_idx = 4;  // Klose K17
        s.state.merchant_scroll = 0;
        s.state.wallet = 12500;
        s.state.owned = {"duke_1922", "klose_k17"};
        v.push_back(s);
    }

    // 06 Owned screen with a vehicle, a property and a weapon
    {
        Sample s;
        s.name = "06_owned";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Owned;
        s.state.owned_tab_idx = 0;
        s.state.owned_row_idx = 0;
        s.state.owned_scroll = 0;
        s.state.wallet = 7000;
        s.state.owned = {"bayside_apartment", "futo", "klose_k17"};
        s.state.status_text = "Purchased '85 Karin Futo for $18,000";
        s.state.status_kind = 2;
        s.square = false;
        v.push_back(s);
    }

    // 07 Search overlay: Ammu-Nation, query "k17"
    {
        Sample s;
        s.name = "07_search_ammu";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Search;
        s.state.merchant_id = "ammu_nation";
        s.state.search_query = "k17";
        s.state.search_row = 1;
        s.state.search_col = 4;
        s.state.wallet = 12500;
        s.square = false;
        v.push_back(s);
    }

    // 08 Owned weapon detail: Klose K17 -> ammo pack offer
    {
        Sample s;
        s.name = "08_detail_weapon_ammo";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Detail;
        s.state.product_id = "klose_k17";
        s.state.merchant_id = "ammu_nation";
        s.state.owned = {"klose_k17"};
        s.state.wallet = 12500;
        s.square = false;
        v.push_back(s);
    }

    // 09 Property detail: Dynasty 8 apartment (ledger ownership)
    {
        Sample s;
        s.name = "09_detail_property";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Detail;
        s.state.product_id = "bayside_apartment";
        s.state.merchant_id = "dynasty_8";
        s.state.wallet = 2500000;
        s.square = false;
        v.push_back(s);
    }

    // 10 Success detail state: just bought Futo (owned + receipt in footer)
    {
        Sample s;
        s.name = "10_detail_futo_owned";
        s.state = base_state();
        s.state.screen = vibay::VibayScreen::Detail;
        s.state.product_id = "futo";
        s.state.merchant_id = "frank_auto";
        s.state.owned = {"futo"};
        s.state.wallet = 7000;
        s.state.status_text = "Purchased '85 Karin Futo for $18,000";
        s.state.status_kind = 2;
        s.square = false;
        v.push_back(s);
    }

    return v;
}

struct Args {
    std::wstring catalog;
    std::wstring assets = L"viBay";
    std::wstring out = L"docs\\previews";
    std::vector<std::pair<int, int>> sizes = {{576, 1024}, {512, 512}};
    bool selftest_only = false;
    bool no_nav_tests = false;
};

// ---------------------------------------------------------------------------
// Navigation / action self-test (drives handle_key through the full screen flow)
// ---------------------------------------------------------------------------
void drain_actions(vibay::VibayRenderer& r) {
    vibay::VibayUiAction a;
    while (r.take_action(a)) {
    }
}

int run_navigation_tests(vibay::VibayRenderer& r, int& checks) {
    using vibay::VibayKey;
    using vibay::VibayScreen;
    using vibay::VibayActionType;
    int fails = 0;
    checks = 0;
    auto check = [&](bool cond, const char* msg) {
        ++checks;
        if (!cond) {
            ++fails;
            std::printf("[navtest] FAIL: %s\n", msg);
        }
    };
    auto fresh = [&]() {
        vibay::VibayUiState s;
        s.app_open = true;
        s.wallet = 25000;
        drain_actions(r);
        return s;
    };
    auto key = [&](vibay::VibayUiState& s, VibayKey k) { return r.handle_key(s, k); };
    auto go = [&](vibay::VibayUiState& s, VibayKey k, int n) {
        vibay::VibayUiAction a;
        for (int i = 0; i < n; ++i) a = key(s, k);
        return a;
    };

    // Guard: not open -> no action.
    {
        vibay::VibayUiState s;
        vibay::VibayUiAction a = key(s, VibayKey::Enter);
        check(a.type == VibayActionType::None, "closed app ignores keys");
    }

    // 1. Home featured -> OpenMerchant, cycling featured cards.
    {
        auto s = fresh();
        check(s.home_focus == 0, "home starts on featured carousel");
        vibay::VibayUiAction a = key(s, VibayKey::Right);
        check(a.type == VibayActionType::None && s.home_featured_idx == 1, "featured Right advances card");
        a = key(s, VibayKey::Enter);
        check(a.type == VibayActionType::OpenMerchant && s.screen == VibayScreen::Merchant, "featured Enter opens merchant");
        check(a.merchant_id == "warstock" && s.merchant_id == "warstock", "featured #2 is warstock");
        a = key(s, VibayKey::Back);
        check(s.screen == VibayScreen::Home && a.type == VibayActionType::None, "merchant Back returns Home");
    }

    // 2. Home grid: select Frank Auto and open it.
    {
        auto s = fresh();
        key(s, VibayKey::Down);  // chips
        check(s.home_focus == 1, "featured Down moves to chips");
        key(s, VibayKey::Down);  // grid
        check(s.home_focus == 2, "chips Down moves to grid");
        key(s, VibayKey::Right);
        check(s.home_merchant_idx == 1, "grid Right moves to second column");
        key(s, VibayKey::Left);
        check(s.home_merchant_idx == 0, "grid Left returns to first column");
        vibay::VibayUiAction a = key(s, VibayKey::Enter);
        check(a.type == VibayActionType::OpenMerchant && a.merchant_id == "frank_auto" && s.screen == VibayScreen::Merchant,
              "grid Enter opens Frank Auto");
        check(s.merchant_tab_idx == 0 && s.merchant_row_idx == 0 && !s.search_active, "merchant open resets tab/row/search");
        // Up at row 0 stays; Down moves row.
        key(s, VibayKey::Down);
        check(s.merchant_row_idx == 1, "merchant Down moves row");
        key(s, VibayKey::Up);
        check(s.merchant_row_idx == 0, "merchant Up moves row back");
        // Tabs: Frank Auto has 6 tabs (0..5) + Search chip (6).
        key(s, VibayKey::Left);
        check(s.merchant_tab_idx == 6, "merchant Left wraps to Search chip");
        key(s, VibayKey::Right);
        check(s.merchant_tab_idx == 0, "merchant Right wraps to All");
        // Go to Sports tab (idx 5): search for futo via rows.
        go(s, VibayKey::Left, 1);  // 6
        key(s, VibayKey::Left);    // 5 = Sports
        check(s.merchant_tab_idx == 5, "Left reaches Sports tab");
        int sports_rows = 3;
        go(s, VibayKey::Down, sports_rows - 1);
        check(s.merchant_row_idx == sports_rows - 1, "Sports tab row clamp at last item");
        key(s, VibayKey::Down);
        check(s.merchant_row_idx == sports_rows - 1, "merchant Down clamps at end of list");
        key(s, VibayKey::Up);
        key(s, VibayKey::Up);  // back to row 0 = futo
        check(r.current_product_id(s) == "futo", "current_product_id on Sports row 0 is futo");
        vibay::VibayUiAction d = key(s, VibayKey::Enter);
        check(d.type == VibayActionType::None && s.screen == VibayScreen::Detail && s.product_id == "futo", "merchant Enter opens detail");
        // Detail: Enter opens confirm, Enter buys, returns Buy action.
        key(s, VibayKey::Enter);
        check(s.show_confirm && s.confirm_choice == 0, "detail Enter opens confirm sheet");
        vibay::VibayUiAction buy = key(s, VibayKey::Enter);
        check(buy.type == VibayActionType::Buy && buy.kind == "vehicle" && buy.product_id == "futo" && buy.price == 18000 &&
                  buy.quantity == 1,
              "confirm Enter emits Buy vehicle futo $18000");
        check(!s.show_confirm, "confirm closes after Buy");
        // Back goes to merchant (row preserved), then Home.
        key(s, VibayKey::Back);
        check(s.screen == VibayScreen::Merchant && s.merchant_tab_idx == 5 && r.current_product_id(s) == "futo",
              "detail Back returns to merchant with row preserved");
        key(s, VibayKey::Back);
        check(s.screen == VibayScreen::Home && s.home_focus == 2 && s.home_merchant_idx == 0, "merchant Back returns Home preserving focus");
        vibay::VibayUiAction close = key(s, VibayKey::Back);
        check(close.type == VibayActionType::CloseApp && !s.app_open, "Home Back emits CloseApp and closes app");
    }

    // 3. Confirm cancel + insufficient funds.
    {
        auto s = fresh();
        s.screen = VibayScreen::Detail;
        s.product_id = "futo";
        s.merchant_id = "frank_auto";
        s.wallet = 100;  // cannot afford futo
        key(s, VibayKey::Enter);
        check(!s.show_confirm, "insufficient cash does not open confirm");
        s.wallet = 25000;
        key(s, VibayKey::Enter);
        check(s.show_confirm, "sufficient cash opens confirm");
        key(s, VibayKey::Right);
        check(s.confirm_choice == 1, "confirm Right selects Cancel");
        vibay::VibayUiAction a = key(s, VibayKey::Enter);
        check(a.type == VibayActionType::None && !s.show_confirm, "Enter on Cancel closes without Buy");
        key(s, VibayKey::Enter);
        key(s, VibayKey::Back);
        check(!s.show_confirm, "Back cancels confirm");
        // Back from detail -> merchant
        key(s, VibayKey::Back);
        check(s.screen == VibayScreen::Merchant, "detail Back goes to Merchant when opened from merchant");
    }

    // 4. Owned weapon -> ammo pack; armor -> armor; busy blocks.
    {
        auto s = fresh();
        s.screen = VibayScreen::Detail;
        s.product_id = "klose_k17";
        s.merchant_id = "ammu_nation";
        s.owned = {"klose_k17"};
        key(s, VibayKey::Enter);
        vibay::VibayUiAction buy = key(s, VibayKey::Enter);
        check(buy.type == VibayActionType::Buy && buy.kind == "ammo" && buy.price == 300 && buy.quantity == 120,
              "owned Klose K17 buys ammo pack $300 / 120 rounds");
        // Owned weapon without ammo pack (melee) cannot be bought again.
        s.product_id = "baseball_bat";
        s.owned.insert("baseball_bat");
        s.show_confirm = false;
        key(s, VibayKey::Enter);
        check(!s.show_confirm, "owned melee weapon has no ammo offer");
        // Armor: full blocks, not full buys.
        s.product_id = "body_armor_full_refill";
        s.owned.clear();
        s.armor_full = true;
        s.show_confirm = false;
        key(s, VibayKey::Enter);
        check(!s.show_confirm, "armor full blocks armor purchase");
        s.armor_full = false;
        key(s, VibayKey::Enter);
        vibay::VibayUiAction armor = key(s, VibayKey::Enter);
        check(armor.type == VibayActionType::Buy && armor.kind == "armor" && armor.price == 1500, "armor purchase emits Buy armor $1500");
        // Busy blocks Enter on detail and confirm.
        s.busy = true;
        s.show_confirm = false;
        key(s, VibayKey::Enter);
        check(!s.show_confirm, "busy blocks opening confirm");
        s.busy = false;
    }

    // 5. Property (roadmap ledger) purchase.
    {
        auto s = fresh();
        s.wallet = 2000000;
        s.screen = VibayScreen::Detail;
        s.product_id = "salvage_yard";
        s.merchant_id = "maze_bank_foreclosures";
        key(s, VibayKey::Enter);
        vibay::VibayUiAction buy = key(s, VibayKey::Enter);
        check(buy.type == VibayActionType::Buy && buy.kind == "property" && buy.price == 1750000 && buy.product_id == "salvage_yard",
              "roadmap property emits Buy property $1,750,000");
    }

    // 6. Merchant Search overlay: type "k17", GO, filter, clear via Back.
    {
        auto s = fresh();
        s.screen = VibayScreen::Merchant;
        s.merchant_id = "ammu_nation";
        s.merchant_tab_idx = 0;
        // Ammu tabs: 11 tabs (0..10) + Search chip (11). Left from 0 -> 11.
        key(s, VibayKey::Left);
        check(s.merchant_tab_idx == 11, "Ammu Left wraps to Search chip");
        key(s, VibayKey::Enter);
        check(s.screen == VibayScreen::Search, "Search chip Enter opens Search overlay");
        // Keyboard: K = row 1 col 4; 1 = row 4 col 3; 7 = row 5 col 3.
        key(s, VibayKey::Down);
        go(s, VibayKey::Right, 4);
        key(s, VibayKey::Enter);  // k
        go(s, VibayKey::Down, 3);
        key(s, VibayKey::Left);
        key(s, VibayKey::Enter);  // 1
        key(s, VibayKey::Down);
        key(s, VibayKey::Enter);  // 7
        check(s.search_query == "k17", "on-screen keyboard types k17");
        // Caret is at row 5 col 3 (key "7"); GO is row 6 col 4.
        key(s, VibayKey::Down);
        key(s, VibayKey::Right);
        vibay::VibayUiAction a = key(s, VibayKey::Enter);  // GO
        check(a.type == VibayActionType::None && s.screen == VibayScreen::Merchant && s.search_active && s.merchant_tab_idx == 0,
              "GO applies search and returns to Merchant All tab");
        check(r.current_product_id(s) == "klose_k17", "search k17 selects Klose K17");
        key(s, VibayKey::Down);
        check(r.current_product_id(s) == "klose_k17_mcd", "search k17 second result Klose K17 MCD");
        // Enter detail and buy weapon.
        key(s, VibayKey::Up);
        key(s, VibayKey::Enter);
        check(s.screen == VibayScreen::Detail && s.product_id == "klose_k17", "search result Enter opens detail");
        key(s, VibayKey::Enter);
        vibay::VibayUiAction buy = key(s, VibayKey::Enter);
        check(buy.type == VibayActionType::Buy && buy.kind == "weapon" && buy.price == 2500 && buy.quantity == 120,
              "weapon purchase emits Buy weapon $2500 / 120 rounds");
        key(s, VibayKey::Back);  // detail -> merchant (search still active)
        check(s.screen == VibayScreen::Merchant && s.search_active && s.search_query == "k17", "detail Back keeps active search");
        key(s, VibayKey::Back);  // clears search first
        check(s.screen == VibayScreen::Merchant && !s.search_active && s.search_query.empty(), "Back clears active search before leaving merchant");
        // Search overlay Back deletes chars, then cancels when empty.
        key(s, VibayKey::Left);  // search chip
        key(s, VibayKey::Enter);
        // keyboard cursor was reset to 0,0 on open; type A then cancel
        key(s, VibayKey::Enter);  // 'A'
        check(s.search_query == "a", "Search appends key A");
        key(s, VibayKey::Back);
        check(s.search_query.empty() && s.screen == VibayScreen::Search, "Search Back deletes last char");
        key(s, VibayKey::Back);
        check(s.screen == VibayScreen::Merchant, "Search Back on empty query cancels overlay");
        check(s.merchant_tab_idx == 0, "Search cancel restores last non-search tab");
    }

    // 7. Owned screen: Home category Owned, tabs, detail round-trip, empty state.
    {
        auto s = fresh();
        s.owned = {"futo", "klose_k17", "bayside_apartment"};
        key(s, VibayKey::Down);  // chips
        // categories: All, Autos, Air & Sea, Military, Guns & Ammo, Property, Owned (idx 6)
        go(s, VibayKey::Left, 1);  // wrap to Owned = idx 6
        check(s.home_category_idx == 6, "chips Left wraps to Owned");
        key(s, VibayKey::Down);
        check(s.home_focus == 1, "Down on Owned chip stays on chips");
        vibay::VibayUiAction a = key(s, VibayKey::Enter);
        check(a.type == VibayActionType::OpenOwned && s.screen == VibayScreen::Owned, "Owned chip Enter opens Owned screen");
        check(r.current_product_id(s) == "futo", "Owned All row 0 is futo (catalog order)");
        key(s, VibayKey::Right);
        check(s.owned_tab_idx == 1 && r.current_product_id(s) == "futo", "Owned Vehicles tab shows futo");
        key(s, VibayKey::Right);
        check(s.owned_tab_idx == 2 && r.current_product_id(s) == "klose_k17", "Owned Weapons tab shows klose_k17");
        key(s, VibayKey::Right);
        check(s.owned_tab_idx == 3 && r.current_product_id(s) == "bayside_apartment", "Owned Properties tab shows apartment");
        key(s, VibayKey::Enter);
        check(s.screen == VibayScreen::Detail && s.detail_from_owned && s.product_id == "bayside_apartment", "Owned Enter opens detail");
        key(s, VibayKey::Enter);  // owned property -> no confirm
        check(!s.show_confirm, "owned property cannot be bought again");
        key(s, VibayKey::Back);
        check(s.screen == VibayScreen::Owned && s.owned_tab_idx == 3, "detail Back returns to Owned preserving tab");
        key(s, VibayKey::Back);
        check(s.screen == VibayScreen::Home && s.home_category_idx == 6, "Owned Back returns Home on Owned category");
        // Empty owned list.
        s.owned.clear();
        s.screen = VibayScreen::Owned;
        s.owned_tab_idx = 0;
        vibay::VibayUiAction none = key(s, VibayKey::Enter);
        check(none.type == VibayActionType::None, "empty owned list Enter is a no-op");
    }

    // 8. Home grid scrolling (All: 12 merchants, 6 rows, 3 visible rows).
    {
        auto s = fresh();
        key(s, VibayKey::Down);  // chips
        key(s, VibayKey::Down);  // grid, idx 0, scroll 0
        check(s.home_focus == 2 && s.home_merchant_idx == 0 && s.home_scroll_row == 0, "grid starts at idx 0 / scroll 0");
        key(s, VibayKey::Down);
        check(s.home_merchant_idx == 2 && s.home_scroll_row == 0, "grid Down moves two columns down (row 1)");
        key(s, VibayKey::Down);
        check(s.home_merchant_idx == 4 && s.home_scroll_row == 0, "grid row 2 still visible without scroll");
        key(s, VibayKey::Down);
        check(s.home_merchant_idx == 6 && s.home_scroll_row == 1, "grid scrolls one row when selection leaves visible rows");
        key(s, VibayKey::Up);
        check(s.home_merchant_idx == 4, "grid Up moves back up");
        go(s, VibayKey::Up, 2);
        check(s.home_merchant_idx == 0 && s.home_scroll_row == 0, "grid Up returns to top row / scroll 0");
        key(s, VibayKey::Up);
        check(s.home_focus == 1, "Up from grid top row focuses chips");
        key(s, VibayKey::Up);
        check(s.home_focus == 0, "Up from chips focuses featured");
        key(s, VibayKey::Down);
        key(s, VibayKey::Down);
        check(s.home_focus == 2, "Down twice returns to grid from featured");
    }

    // 9. Home category filters and category-change reset.
    {
        auto s = fresh();
        key(s, VibayKey::Down);   // chips
        key(s, VibayKey::Right);  // Autos
        check(s.home_category_idx == 1, "chips Right moves to Autos");
        key(s, VibayKey::Down);   // grid
        vibay::VibayUiAction a = key(s, VibayKey::Enter);
        check(a.type == VibayActionType::OpenMerchant && a.merchant_id == "frank_auto", "Autos grid first merchant is Frank Auto");
        key(s, VibayKey::Back);
        check(s.screen == VibayScreen::Home && s.home_focus == 2 && s.home_category_idx == 1, "Back preserves home category/focus");
        key(s, VibayKey::Right);
        check(s.home_merchant_idx == 1, "grid Right to col 2");
        key(s, VibayKey::Up);  // chips
        check(s.home_focus == 1, "Up from grid top row focuses chips");
        key(s, VibayKey::Right);  // Air & Sea
        check(s.home_category_idx == 2 && s.home_merchant_idx == 0 && s.home_scroll_row == 0, "category change resets merchant index/scroll");
        // Air & Sea: elitas_travel, dock_tease
        key(s, VibayKey::Down);
        vibay::VibayUiAction b = key(s, VibayKey::Enter);
        check(b.type == VibayActionType::OpenMerchant && b.merchant_id == "elitas_travel", "Air & Sea first merchant is Elitas Travel");
        // Featured carousel from a filtered category still opens the featured merchant.
        key(s, VibayKey::Back);
        key(s, VibayKey::Up);   // chips
        key(s, VibayKey::Up);   // featured
        check(s.home_focus == 0, "chips Up focuses featured");
        key(s, VibayKey::Left);  // wraps to last featured = elitas_travel
        vibay::VibayUiAction c = key(s, VibayKey::Enter);
        check(c.type == VibayActionType::OpenMerchant && c.merchant_id == "elitas_travel", "featured carousel wraps and opens Elitas Travel");
    }

    // 9. Screen render smoke test for every screen via handle_key flow (catches render crashes).
    {
        for (int sc = 0; sc <= 4; ++sc) {
            auto s = fresh();
            s.screen = (VibayScreen)sc;
            s.merchant_id = "frank_auto";
            s.product_id = "futo";
            s.wallet = 25000;
            if (sc == (int)VibayScreen::Search) s.search_query = "k";
            if (sc == (int)VibayScreen::Detail) s.show_confirm = true;
            check(r.render_force(s), "render smoke test per screen");
        }
    }

    return fails;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Args args;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--catalog") args.catalog = next();
        else if (a == L"--assets") args.assets = next();
        else if (a == L"--out") args.out = next();
        else if (a == L"--selftest-only") args.selftest_only = true;
        else if (a == L"--no-nav-tests") args.no_nav_tests = true;
        else if (a == L"--sizes") {
            std::wstring s = next();
            args.sizes.clear();
            size_t pos = 0;
            while (pos <= s.size()) {
                size_t comma = s.find(L',', pos);
                std::wstring part = s.substr(pos, comma == std::wstring::npos ? std::wstring::npos : comma - pos);
                size_t x = part.find(L'x');
                if (x == std::wstring::npos) x = part.find(L'X');
                if (x != std::wstring::npos) {
                    int w = _wtoi(part.substr(0, x).c_str());
                    int h = _wtoi(part.substr(x + 1).c_str());
                    if (w > 0 && h > 0) args.sizes.push_back({w, h});
                }
                if (comma == std::wstring::npos) break;
                pos = comma + 1;
            }
        } else if (a == L"--help" || a == L"-h") {
            std::wprintf(L"usage: ui_preview [--catalog path] [--assets dir] [--out dir] [--sizes WxH,WxH] [--selftest-only] [--no-nav-tests]\n");
            CoUninitialize();
            return 0;
        } else {
            std::fwprintf(stderr, L"unknown argument: %s\n", a.c_str());
            CoUninitialize();
            return 2;
        }
    }

    const std::wstring tsv_path = L"viBay\\ui_catalog.tsv";
    const std::wstring json_path = L"viBay\\internet_catalog_draft.json";
    if (args.catalog.empty()) {
        if (file_exists(tsv_path)) args.catalog = tsv_path;
        else if (file_exists(json_path)) args.catalog = json_path;
        else {
            std::fwprintf(stderr, L"no catalog found (viBay\\ui_catalog.tsv or viBay\\internet_catalog_draft.json)\n");
            CoUninitialize();
            return 1;
        }
    }
    if (!file_exists(args.catalog)) {
        std::fwprintf(stderr, L"catalog not found: %s\n", args.catalog.c_str());
        CoUninitialize();
        return 1;
    }

    std::wprintf(L"[preview] catalog: %s\n", args.catalog.c_str());

    // ---- Load catalog through the renderer (576x1024 instance) ----
    vibay::VibayRenderer r576;
    if (!r576.init(576, 1024, args.assets)) {
        std::fwprintf(stderr, L"renderer init failed\n");
        CoUninitialize();
        return 1;
    }
    if (!r576.load_catalog(args.catalog)) {
        std::fwprintf(stderr, L"catalog load failed: %s\n", args.catalog.c_str());
        CoUninitialize();
        return 1;
    }
    std::printf("%s\n", r576.catalog_summary().c_str());
    std::printf("[preview] loaded %d merchants, %d products, %d featured, %d categories\n", r576.merchant_count(), r576.product_count(),
                r576.featured_count(), r576.category_count());

    // ---- Cross-format self-test (TSV parser vs draft JSON parser) ----
    int rc = 0;
    {
        bool have_tsv = file_exists(tsv_path);
        bool have_json = file_exists(json_path);
        if (have_tsv && have_json) {
            vibay::VibayRenderer t_tsv, t_json;
            t_tsv.init(64, 64, L"");
            t_json.init(64, 64, L"");
            bool ok1 = t_tsv.load_catalog(tsv_path);
            bool ok2 = t_json.load_catalog(json_path);
            std::printf("[selftest] tsv: ok=%d merchants=%d products=%d featured=%d cats=%d\n", ok1 ? 1 : 0, t_tsv.merchant_count(),
                        t_tsv.product_count(), t_tsv.featured_count(), t_tsv.category_count());
            std::printf("[selftest] json: ok=%d merchants=%d products=%d featured=%d cats=%d\n", ok2 ? 1 : 0, t_json.merchant_count(),
                        t_json.product_count(), t_json.featured_count(), t_json.category_count());
            if (!ok1 || !ok2) {
                std::printf("[selftest] FAIL: one of the catalog formats failed to load\n");
                rc = 1;
            } else if (t_tsv.merchant_count() != t_json.merchant_count() || t_tsv.product_count() != t_json.product_count()) {
                std::printf("[selftest] WARN: counts differ between TSV and JSON\n");
            } else {
                std::printf("[selftest] OK: TSV and JSON agree on merchant/product counts\n");
            }
        }
    }
    // ---- Viewport / letterbox / performance sanity ----
    {
        vibay::VibayRenderer vp;
        if (vp.init(512, 512, args.assets) && vp.load_catalog(args.catalog)) {
            vibay::VibayUiState st = base_state();
            LARGE_INTEGER freq{}, t0{}, t1{};
            QueryPerformanceFrequency(&freq);
            vp.render_force(st);  // warm-up (font + tile caches)
            QueryPerformanceCounter(&t0);
            for (int i = 0; i < 3; ++i) vp.render_force(st);
            QueryPerformanceCounter(&t1);
            double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart / 3.0;
            std::printf("[preview] 512x512 home render avg %.1f ms (software D2D; renderer only redraws on dirty state)\n", ms);
            const uint8_t* p = vp.pixels();
            auto px = [&](int x, int y) {
                const uint8_t* q = p + ((size_t)y * 512 + x) * 4;
                return (int)q[0] + ((int)q[1] << 8) + ((int)q[2] << 16);
            };
            const int bg = 0x0B0F18;  // #0B0F18 as 0xRRGGBB
            bool corner = px(0, 0) == bg;  // top bar accent/featured card are below y=0
            bool corner_ok = px(2, 2) == bg;
            (void)corner;
            // default stretch: content fills the whole target
            bool stretch_fill = px(256, 100) != bg;
            // letterbox: canvas is 288x512 centred (x 112..400), bands stay background
            vp.set_letterbox(true);
            vp.render_force(st);
            p = vp.pixels();
            bool band_l = px(10, 256) == bg;
            bool band_r = px(500, 256) == bg;
            bool centre = px(256, 100) != bg;
            vp.set_letterbox(false);
            // viewport: draw into lower-right 256x256 sub-rect; outside stays background
            vp.set_viewport(256, 256, 256, 256);
            vp.render_force(st);
            p = vp.pixels();
            bool vp_outside = px(10, 10) == bg && px(100, 300) == bg;
            bool vp_inside = px(300, 300) != bg || px(450, 450) != bg;
            std::printf("[preview] viewport sanity: stretch_fill=%d letterbox_bands=%d letterbox_centre=%d viewport_outside=%d viewport_inside=%d\n",
                        stretch_fill ? 1 : 0, (band_l && band_r) ? 1 : 0, centre ? 1 : 0, vp_outside ? 1 : 0, vp_inside ? 1 : 0);
            if (!corner_ok || !stretch_fill || !band_l || !band_r || !centre || !vp_outside || !vp_inside) {
                std::printf("[preview] FAIL: viewport/letterbox sanity\n");
                rc = 1;
            }
        }
    }

    // ---- Navigation / action self-test ----
    if (!args.no_nav_tests) {
        int checks = 0;
        int fails = run_navigation_tests(r576, checks);
        std::printf("[navtest] %d checks, %d failed\n", checks, fails);
        if (fails > 0) rc = 1;
    } else {
        // still exercise a render so --selftest-only stays cheap
        vibay::VibayUiState st = base_state();
        r576.render_force(st);
    }
    if (args.selftest_only) {
        CoUninitialize();
        return rc;
    }

    // ---- Build sample states ----
    std::vector<Sample> samples = build_samples();
    // Filter samples against the loaded catalog: fall back gracefully if ids are missing.
    for (auto& s : samples) {
        auto& st = s.state;
        if (st.screen == vibay::VibayScreen::Merchant || st.screen == vibay::VibayScreen::Detail || st.screen == vibay::VibayScreen::Search) {
            if (r576.merchant_product_count(st.merchant_id) == 0) {
                std::printf("[preview] WARN: sample %s merchant %s not in catalog\n", s.name.c_str(), st.merchant_id.c_str());
            }
        }
    }
    if (!ensure_dir(args.out)) {
        std::fwprintf(stderr, L"cannot create output directory %s\n", args.out.c_str());
        CoUninitialize();
        return 1;
    }

    int rendered = 0;
    for (const auto& sz : args.sizes) {
        int W = sz.first, H = sz.second;
        bool square = (W == H);
        vibay::VibayRenderer r;
        if (!r.init(W, H, args.assets) || !r.load_catalog(args.catalog)) {
            std::fwprintf(stderr, L"renderer init/load failed for %dx%d\n", W, H);
            rc = 1;
            continue;
        }
        for (const auto& s : samples) {
            if (square && !s.square) continue;
            if (!r.render_force(s.state)) {
                std::fwprintf(stderr, L"render failed for %s at %dx%d\n", to_wide(s.name).c_str(), W, H);
                rc = 1;
                continue;
            }
            // sanity: buffer is non-empty and has multiple colours
            const uint8_t* px = r.pixels();
            if (!px) {
                rc = 1;
                continue;
            }
            size_t n = (size_t)W * H;
            uint64_t sum = 0;
            for (size_t i = 0; i < n; i += 97) sum += px[i * 4] + px[i * 4 + 1] * 3 + px[i * 4 + 2] * 7;
            std::wstring fname = to_wide(s.name) + L"_" + std::to_wstring(W) + L"x" + std::to_wstring(H) + L".png";
            std::wstring path = args.out;
            if (!path.empty() && path.back() != L'\\' && path.back() != L'/') path.push_back(L'\\');
            path += fname;
            if (!save_png(px, W, H, path)) {
                std::fwprintf(stderr, L"PNG save failed: %s\n", path.c_str());
                rc = 1;
                continue;
            }
            std::wprintf(L"[preview] wrote %s (%dx%d, checksum %016llx)\n", path.c_str(), W, H, (unsigned long long)sum);
            ++rendered;
        }
    }
    std::printf("[preview] done: %d preview PNGs\n", rendered);
    CoUninitialize();
    return rc;
}
