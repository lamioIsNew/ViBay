// viBay native UI renderer implementation (Direct2D 1.0 + DirectWrite + WIC).
// See ui_render.hpp for the public contract and calibration notes.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "ui_render.hpp"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vibay {

namespace {

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------
using Col = D2D1_COLOR_F;

inline Col hexcol(uint32_t v, float a = 1.0f) {
    return Col{((v >> 16) & 0xFF) / 255.0f, ((v >> 8) & 0xFF) / 255.0f, (v & 0xFF) / 255.0f, a};
}
inline Col mixc(Col a, Col b, float t) {
    return Col{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}
inline Col alphac(Col c, float a) {
    c.a = a;
    return c;
}
inline Col fade(Col c, float mul) {
    c.a *= mul;
    return c;
}
inline float luma(Col c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

const Col C_BG = hexcol(0x0B0F18);
const Col C_PANEL = hexcol(0x141B2A);
const Col C_PANEL2 = hexcol(0x1D2638);
const Col C_PANEL3 = hexcol(0x27334A);
const Col C_STROKE = hexcol(0x2B3750);
const Col C_TEXT = hexcol(0xF4F7FB);
const Col C_MUTED = hexcol(0x9AA7BC);
const Col C_TEAL = hexcol(0x00D1B5);
const Col C_PINK = hexcol(0xFF4D8D);
const Col C_GOLD = hexcol(0xFFC857);
const Col C_DANGER = hexcol(0xFF5C6C);
const Col C_SUCCESS = hexcol(0x33E0A1);
const Col C_DARK = hexcol(0x06121A);
const Col C_WHITE = Col{1, 1, 1, 1};
const Col C_CLEAR = Col{0, 0, 0, 0};

std::wstring widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::wstring widen(const char* s) { return widen(std::string(s ? s : "")); }

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

std::string money(int64_t v) {
    if (v < 0) return "$---";
    std::string d = std::to_string(v);
    std::string out;
    int c = 0;
    for (int i = (int)d.size() - 1; i >= 0; --i) {
        out.push_back(d[i]);
        if (++c % 3 == 0 && i > 0) out.push_back(',');
    }
    std::reverse(out.begin(), out.end());
    return "$" + out;
}

uint64_t parse_hex(const std::string& s) {
    const char* p = s.c_str();
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    return _strtoui64(p, nullptr, 16);
}

uint32_t parse_hex32(const std::string& s) { return (uint32_t)parse_hex(s); }

std::string title_case(const std::string& id) {
    static const std::unordered_map<std::string, std::string> special = {
        {"suvs", "SUVs"},
        {"smgs", "SMGs"},
        {"off_road", "Off-Road"},
        {"pickups_trucks", "Pickups & Trucks"},
        {"sports_classics", "Sports Classics"},
        {"ammo_armor", "Ammo & Armor"},
        {"heavy_weapons", "Heavy Weapons"},
        {"vehicles_land", "Cars & Bikes"},
        {"vehicles_air", "Aircraft"},
        {"vehicles_sea", "Boats"},
        {"weapons_civilian", "Guns & Ammo"},
        {"properties_residential", "Residential"},
        {"properties_business", "Business"},
        {"military", "Military"},
        {"bike", "Bike"},
        {"car", "Car"},
        {"sea", "Boat"},
        {"air", "Aircraft"},
        {"ground", "Ground"},
    };
    auto it = special.find(id);
    if (it != special.end()) return it->second;
    std::string out;
    bool cap = true;
    for (char c : id) {
        if (c == '_') {
            out.push_back(' ');
            cap = true;
        } else {
            char ch = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
            if (cap && ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
            out.push_back(ch);
            cap = false;
        }
    }
    return out;
}

Col parse_color_hex(const std::string& s, uint32_t fallback) {
    if (s.size() >= 7 && s[0] == '#') {
        uint32_t v = (uint32_t)parse_hex(s.substr(1));
        return hexcol(v);
    }
    return hexcol(fallback);
}

bool read_file_text(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > (64ll << 20)) {
        CloseHandle(h);
        return false;
    }
    out.resize((size_t)sz.QuadPart);
    DWORD got = 0;
    if (sz.QuadPart > 0) {
        if (!ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) || got != (DWORD)out.size()) {
            CloseHandle(h);
            return false;
        }
    }
    CloseHandle(h);
    return true;
}

// ---------------------------------------------------------------------------
// Minimal JSON parser (for viBay/internet_catalog_draft.json fallback)
// ---------------------------------------------------------------------------
struct JVal {
    enum class T { Null, Bool, Num, Str, Arr, Obj } t = T::Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<JVal> arr;
    std::vector<std::pair<std::string, JVal>> obj;

    const JVal* get(const char* k) const {
        if (t != T::Obj) return nullptr;
        for (const auto& kv : obj)
            if (kv.first == k) return &kv.second;
        return nullptr;
    }
    std::string s(const char* k, const std::string& def = "") const {
        const JVal* v = get(k);
        return (v && v->t == T::Str) ? v->str : def;
    }
    bool bo(const char* k, bool def = false) const {
        const JVal* v = get(k);
        return (v && v->t == T::Bool) ? v->b : def;
    }
    double n(const char* k, double def = 0) const {
        const JVal* v = get(k);
        return (v && v->t == T::Num) ? v->num : def;
    }
};

struct JParser {
    const std::string& s;
    size_t i = 0;
    bool ok = true;

    explicit JParser(const std::string& src) : s(src) {}

    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    }
    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out.push_back((char)cp);
        } else if (cp < 0x800) {
            out.push_back((char)(0xC0 | (cp >> 6)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back((char)(0xE0 | (cp >> 12)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            out.push_back((char)(0xF0 | (cp >> 18)));
            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }
    bool parse_string(std::string& out) {
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') return true;
            if (c == '\\') {
                if (i >= s.size()) return false;
                char e = s[i++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (i + 4 > s.size()) return false;
                        uint32_t cp = (uint32_t)strtoul(s.substr(i, 4).c_str(), nullptr, 16);
                        i += 4;
                        if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                            uint32_t lo = (uint32_t)strtoul(s.substr(i + 2, 4).c_str(), nullptr, 16);
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                i += 6;
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }
    bool parse_value(JVal& out, int depth = 0) {
        if (depth > 64) return false;
        ws();
        if (i >= s.size()) return false;
        char c = s[i];
        if (c == '{') {
            ++i;
            out.t = JVal::T::Obj;
            ws();
            if (i < s.size() && s[i] == '}') {
                ++i;
                return true;
            }
            while (i < s.size()) {
                ws();
                std::string key;
                if (!parse_string(key)) return false;
                ws();
                if (i >= s.size() || s[i] != ':') return false;
                ++i;
                JVal v;
                if (!parse_value(v, depth + 1)) return false;
                out.obj.emplace_back(std::move(key), std::move(v));
                ws();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == '}') {
                    ++i;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '[') {
            ++i;
            out.t = JVal::T::Arr;
            ws();
            if (i < s.size() && s[i] == ']') {
                ++i;
                return true;
            }
            while (i < s.size()) {
                JVal v;
                if (!parse_value(v, depth + 1)) return false;
                out.arr.push_back(std::move(v));
                ws();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == ']') {
                    ++i;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '"') {
            out.t = JVal::T::Str;
            return parse_string(out.str);
        }
        if (s.compare(i, 4, "true") == 0) {
            out.t = JVal::T::Bool;
            out.b = true;
            i += 4;
            return true;
        }
        if (s.compare(i, 5, "false") == 0) {
            out.t = JVal::T::Bool;
            out.b = false;
            i += 5;
            return true;
        }
        if (s.compare(i, 4, "null") == 0) {
            out.t = JVal::T::Null;
            i += 4;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            char* end = nullptr;
            out.t = JVal::T::Num;
            out.num = strtod(s.c_str() + i, &end);
            if (end == s.c_str() + i) return false;
            i = (size_t)(end - s.c_str());
            return true;
        }
        return false;
    }
};

// ---------------------------------------------------------------------------
// Catalog model
// ---------------------------------------------------------------------------
struct TabDef {
    std::string id, label;
};
struct MerchantDef {
    std::string id, name, kind, tagline, analog, color_hex, monogram;
    bool sponsored = false, featured = false;
    std::string featured_badge, featured_headline, featured_sub;
    std::vector<TabDef> tabs;
    int product_count = 0;
    int vehicles = 0, weapons = 0, armor = 0, properties = 0;
    Col color = hexcol(0x2F9E8F);
};
struct ProductDef {
    std::string id, kind, merchant, tab, tab_label, name, category, model, body_class, shot;
    uint64_t hash = 0;
    uint32_t joaat32 = 0;
    int64_t price = 0;
    int default_ammo = 0;
    int ammo_qty = 0;
    int64_t ammo_price = 0;
    bool is_aircraft = false, airport_access = false, verified = false, roadmap = false, poi_verified = false;
    bool consumable = false, in_game_tested = false, binary_verified = false, live_check = false;
    bool has_coords = false;
    float cx = 0, cy = 0, cz = 0;
};
struct FeaturedDef {
    std::string merchant_id, badge, headline, sub;
    bool sponsored = false;
};
struct CategoryDef {
    std::string id, label, description;
    std::vector<std::string> merchant_ids;
    bool special_owned = false;
};
struct CatalogDef {
    std::string title = "viBay";
    std::string subtitle = "Vice City's marketplace";
    std::vector<FeaturedDef> featured;
    std::vector<CategoryDef> categories;
    std::vector<MerchantDef> merchants;
    std::vector<ProductDef> products;
    std::unordered_map<std::string, int> merchant_idx;
    std::unordered_map<std::string, int> product_idx;

    void rebuild_index() {
        merchant_idx.clear();
        product_idx.clear();
        for (int i = 0; i < (int)merchants.size(); ++i) merchant_idx[merchants[i].id] = i;
        for (int i = 0; i < (int)products.size(); ++i) product_idx[products[i].id] = i;
        for (auto& m : merchants) {
            m.vehicles = m.weapons = m.armor = m.properties = 0;
        }
        for (auto& p : products) {
            auto it = merchant_idx.find(p.merchant);
            if (it == merchant_idx.end()) continue;
            MerchantDef& m = merchants[it->second];
            if (p.kind == "vehicle") ++m.vehicles;
            else if (p.kind == "weapon") ++m.weapons;
            else if (p.kind == "armor") ++m.armor;
            else if (p.kind == "property") ++m.properties;
            p.tab_label = title_case(p.tab);
            for (const auto& t : m.tabs) {
                if (t.id == p.tab) {
                    p.tab_label = t.label;
                    break;
                }
            }
        }
        for (auto& m : merchants) {
            m.product_count = m.vehicles + m.weapons + m.armor + m.properties;
            if (m.tabs.empty()) m.tabs.push_back({"all", "All"});
            bool has_all = false;
            for (const auto& t : m.tabs)
                if (t.id == "all") has_all = true;
            if (!has_all) m.tabs.insert(m.tabs.begin(), {"all", "All"});
            m.color = parse_color_hex(m.color_hex, 0x2F9E8F);
            if (m.monogram.empty()) {
                // derive two-letter monogram
                std::string mono;
                bool start = true;
                for (char c : m.name) {
                    if (c == ' ') {
                        start = true;
                        continue;
                    }
                    if (start) {
                        mono.push_back((char)toupper((unsigned char)c));
                        start = false;
                        if (mono.size() >= 2) break;
                    }
                }
                m.monogram = mono.empty() ? "VB" : mono;
            }
        }
        // Home categories and featured cards are supplied by the loader's home block or by
        // apply_default_home() (used for ui_catalog.tsv, which has no home records).
        // Resolve featured merchant ids that are unknown (ignore).
        featured.erase(std::remove_if(featured.begin(), featured.end(),
                                      [&](const FeaturedDef& f) { return merchant_idx.find(f.merchant_id) == merchant_idx.end(); }),
                       featured.end());
    }

    int add_merchant(const MerchantDef& m) {
        merchants.push_back(m);
        return (int)merchants.size() - 1;
    }
    void add_tab(const std::string& mid, const std::string& id, const std::string& label) {
        for (auto& m : merchants) {
            if (m.id == mid) {
                m.tabs.push_back({id, label});
                return;
            }
        }
    }
    void add_product(ProductDef p) { products.push_back(std::move(p)); }
};

inline std::string dash_empty(const std::string& s) { return s == "-" ? std::string() : s; }

// Fills the home-directory extras that ui_catalog.tsv does not carry (title, subtitle,
// featured order and category chips). Mirrors docs/CATALOG_PLAN.md section 2/3 and the
// draft JSON home block.
void apply_default_home(CatalogDef& out) {
    if (out.title.empty()) out.title = "viBay";
    if (out.subtitle.empty()) out.subtitle = "Vice City's marketplace";
    if (out.categories.empty()) {
        auto add = [&](const char* id, const char* label, const char* desc, std::vector<std::string> mids, bool owned) {
            CategoryDef c;
            c.id = id;
            c.label = label;
            c.description = desc;
            c.merchant_ids = std::move(mids);
            c.special_owned = owned;
            out.categories.push_back(std::move(c));
        };
        add("all", "All", "Every merchant", {}, false);
        add("autos", "Autos", "Cars, bikes & off-road",
            {"frank_auto", "sunshine_super_autos", "premium_deluxe_motorsport", "legendary_motorsport", "luxury_autos", "pedal_and_metal"},
            false);
        add("air_sea", "Air & Sea", "Planes, helicopters & boats", {"elitas_travel", "dock_tease"}, false);
        add("military", "Military", "Warstock vehicles & heavy weapons", {"warstock"}, false);
        add("guns", "Guns & Ammo", "Firearms, ammo & armor", {"ammu_nation"}, false);
        add("property", "Property", "Apartments, garages & businesses", {"dynasty_8", "maze_bank_foreclosures"}, false);
        add("owned", "Owned", "Your purchased items", {}, true);
    }
    if (out.featured.empty()) {
        static const char* order[] = {"frank_auto", "warstock", "ammu_nation", "dynasty_8", "elitas_travel"};
        auto push_featured = [&](const MerchantDef& m) {
            FeaturedDef f;
            f.merchant_id = m.id;
            f.badge = !m.featured_badge.empty() ? m.featured_badge : (m.sponsored ? "SPONSORED" : "FEATURED");
            f.headline = !m.featured_headline.empty() ? m.featured_headline : (m.name + " - " + m.tagline);
            f.sub = !m.featured_sub.empty() ? m.featured_sub : m.tagline;
            f.sponsored = m.sponsored || f.badge == "SPONSORED";
            out.featured.push_back(f);
        };
        for (const char* id : order) {
            auto it = out.merchant_idx.find(id);
            if (it != out.merchant_idx.end()) {
                const MerchantDef& m = out.merchants[it->second];
                if (m.featured || m.sponsored) push_featured(m);
            }
        }
        // any other flagged merchants not in the preferred order
        for (const auto& m : out.merchants) {
            if (!m.featured && !m.sponsored) continue;
            bool seen = false;
            for (const auto& f : out.featured)
                if (f.merchant_id == m.id) seen = true;
            if (!seen) push_featured(m);
        }
    }
}

// ---------------------------------------------------------------------------
// JSON catalog loader (draft schema vibay.internet_catalog.draft.v1)
// ---------------------------------------------------------------------------
bool load_catalog_json(const std::string& text, CatalogDef& cat) {
    JVal root;
    JParser jp(text);
    if (!jp.parse_value(root) || root.t != JVal::T::Obj) return false;
    CatalogDef out;
    const JVal* home = root.get("home");
    if (home) {
        if (!home->s("title").empty()) out.title = home->s("title");
        if (!home->s("subtitle").empty()) out.subtitle = home->s("subtitle");
        if (const JVal* feat = home->get("featured"); feat && feat->t == JVal::T::Arr) {
            for (const auto& f : feat->arr) {
                FeaturedDef d;
                d.merchant_id = f.s("merchant_id");
                d.badge = f.s("badge");
                d.sponsored = f.bo("sponsored");
                d.headline = f.s("headline");
                d.sub = f.s("sub");
                out.featured.push_back(d);
            }
        }
        if (const JVal* cats = home->get("categories"); cats && cats->t == JVal::T::Arr) {
            for (const auto& c : cats->arr) {
                CategoryDef d;
                d.id = c.s("id");
                d.label = c.s("label");
                d.description = c.s("description");
                if (const JVal* f = c.get("filter")) {
                    d.special_owned = (f->s("special") == "owned");
                    if (const JVal* ids = f->get("merchant_ids"); ids && ids->t == JVal::T::Arr) {
                        for (const auto& id : ids->arr)
                            if (id.t == JVal::T::Str) d.merchant_ids.push_back(id.str);
                    }
                }
                out.categories.push_back(d);
            }
        }
    }
    if (const JVal* ms = root.get("merchants"); ms && ms->t == JVal::T::Arr) {
        for (const auto& m : ms->arr) {
            MerchantDef d;
            d.id = m.s("id");
            d.name = m.s("name");
            d.kind = m.s("kind");
            d.tagline = m.s("tagline");
            d.analog = m.s("gta_v_analog");
            d.color_hex = m.s("color");
            d.monogram = m.s("monogram");
            d.sponsored = m.bo("sponsored");
            d.featured = m.bo("featured");
            d.featured_badge = m.s("featured_badge");
            d.featured_headline = m.s("featured_headline");
            d.featured_sub = m.s("featured_sub");
            if (const JVal* tabs = m.get("tabs"); tabs && tabs->t == JVal::T::Arr) {
                for (const auto& t : tabs->arr) d.tabs.push_back({t.s("id"), t.s("label")});
            }
            out.add_merchant(d);
        }
    }
    const JVal* products = root.get("products");
    if (!products || products->t != JVal::T::Obj) return false;
    auto add_kind = [&](const char* key, const char* kind) {
        const JVal* arr = products->get(key);
        if (!arr || arr->t != JVal::T::Arr) return;
        for (const auto& p : arr->arr) {
            ProductDef d;
            d.kind = kind;
            d.id = p.s("id");
            d.merchant = p.s("merchant");
            d.tab = p.s("tab");
            d.name = p.s("name");
            d.category = p.s("category");
            d.model = p.s("model");
            d.body_class = p.s("body_class");
            d.shot = p.s("shot");
            d.price = (int64_t)std::llround(p.n("price", 0));
            std::string hash = p.s("hash");
            if (hash.empty()) hash = p.s("item_hash");
            d.hash = parse_hex(hash);
            d.joaat32 = parse_hex32(p.s("joaat32"));
            d.default_ammo = (int)std::llround(p.n("default_ammo", 0));
            if (const JVal* ap = p.get("ammo_pack"); ap && ap->t == JVal::T::Obj) {
                d.ammo_qty = (int)std::llround(ap->n("qty", 0));
                d.ammo_price = (int64_t)std::llround(ap->n("price", 0));
            }
            d.is_aircraft = p.bo("is_aircraft");
            d.airport_access = p.bo("airport_access");
            d.verified = p.bo("verified");
            d.roadmap = p.bo("roadmap");
            d.poi_verified = p.bo("poi_verified");
            d.consumable = p.bo("consumable") || std::string(kind) == "armor";
            d.in_game_tested = p.bo("in_game_tested");
            d.binary_verified = p.bo("binary_verified");
            d.live_check = p.bo("live_check_recommended");
            if (const JVal* co = p.get("coords"); co && co->t == JVal::T::Obj) {
                d.has_coords = true;
                d.cx = (float)co->n("x", 0);
                d.cy = (float)co->n("y", 0);
                d.cz = (float)co->n("z", 0);
            }
            out.add_product(d);
        }
    };
    add_kind("vehicles", "vehicle");
    add_kind("weapons", "weapon");
    add_kind("armor", "armor");
    add_kind("properties", "property");
    if (out.merchants.empty() || out.products.empty()) return false;
    out.rebuild_index();
    apply_default_home(out);
    out.rebuild_index();
    cat = std::move(out);
    return true;
}

// ---------------------------------------------------------------------------
// TSV catalog loader.
//
// Canonical record-type TSV (generated by tools from the draft JSON; tab-separated,
// one record per line, '#' starts a comment line, empty fields allowed):
//   home      key value
//   category  id label description special_owned(0/1) merchant_ids(comma separated)
//   featured  merchant_id badge sponsored(0/1) headline sub
//   merchant  id name kind tagline analog color monogram sponsored featured badge headline sub
//             product_count vehicles weapons armor properties
//   tab       merchant_id tab_id label
//   product   kind id merchant tab name category model body_class price hash joaat32
//             default_ammo ammo_qty ammo_price shot is_aircraft airport_access verified roadmap
//             poi_verified consumable has_coords x y z flags
// Fields may escape tab/newline/backslash as \t \n \\.
// The loader also accepts a header row (first field "record" or "#record") mapping columns
// by name, so column order can vary between generators.
// ---------------------------------------------------------------------------
std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (c == '\t') {
            out.push_back(cur);
            cur.clear();
        } else if (c == '\\' && i + 1 < line.size()) {
            char n = line[++i];
            if (n == 't') cur.push_back('\t');
            else if (n == 'n') cur.push_back('\n');
            else if (n == 'r') cur.push_back('\r');
            else if (n == '\\') cur.push_back('\\');
            else {
                cur.push_back('\\');
                cur.push_back(n);
            }
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

bool load_catalog_tsv(const std::string& text, CatalogDef& cat) {
    CatalogDef out;
    std::unordered_map<std::string, int> col;
    bool have_record_col = false;
    bool have_header = false;
    size_t pos = 0;
    int line_no = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (nl == std::string::npos) pos = text.size() + 1;
        else pos = nl + 1;
        ++line_no;
        if (line.empty()) continue;
        if (line[0] == '#') {
            // comment, except an optional header row "#record\t..."
            if (line.rfind("#record\t", 0) == 0) {
                line = line.substr(1);
            } else {
                continue;
            }
        }
        auto f = split_tabs(line);
        if (f.empty()) continue;
        // Header auto-detection by column names.
        if (!have_header) {
            bool looks_header = (f[0] == "record" || f[0] == "type" || f[0] == "kind");
            if (looks_header) {
                for (int c = 0; c < (int)f.size(); ++c) col[lower_ascii(f[c])] = c;
                have_record_col = true;
                have_header = true;
                continue;
            }
            have_header = true;
        }
        auto field = [&](const char* name, int fallback_pos) -> std::string {
            if (have_record_col) {
                auto it = col.find(name);
                if (it != col.end()) {
                    int c = it->second;
                    return c < (int)f.size() ? f[c] : std::string();
                }
            }
            return fallback_pos >= 0 && fallback_pos < (int)f.size() ? f[fallback_pos] : std::string();
        };
        auto fieldi = [&](const char* name, int fallback_pos, int def = 0) -> int {
            std::string v = field(name, fallback_pos);
            return v.empty() ? def : atoi(v.c_str());
        };
        auto fieldb = [&](const char* name, int fallback_pos) -> bool {
            std::string v = field(name, fallback_pos);
            return v == "1" || lower_ascii(v) == "true" || lower_ascii(v) == "yes";
        };
        auto fieldf = [&](const char* name, int fallback_pos, float def = 0) -> float {
            std::string v = field(name, fallback_pos);
            return v.empty() ? def : (float)atof(v.c_str());
        };
        const std::string& rec = f[0];
        auto at = [&](int pos) -> std::string { return pos >= 0 && pos < (int)f.size() ? f[pos] : std::string(); };
        if (rec == "M") {
            // id, name, kind, tagline, color_hex, monogram, sponsored, featured,
            // featured_headline, featured_sub, featured_badge, tabs(id:label|...)
            MerchantDef d;
            d.id = at(1);
            d.name = at(2);
            d.kind = at(3);
            d.tagline = dash_empty(at(4));
            d.color_hex = at(5);
            d.monogram = at(6);
            d.sponsored = at(7) == "1";
            d.featured = at(8) == "1";
            d.featured_headline = dash_empty(at(9));
            d.featured_sub = dash_empty(at(10));
            d.featured_badge = dash_empty(at(11));
            std::string tabs = at(12);
            std::stringstream tss(tabs);
            std::string item;
            while (std::getline(tss, item, '|')) {
                if (item.empty()) continue;
                size_t colon = item.find(':');
                std::string tid = colon == std::string::npos ? item : item.substr(0, colon);
                std::string tlabel = colon == std::string::npos ? title_case(tid) : item.substr(colon + 1);
                if (!tid.empty()) d.tabs.push_back({tid, tlabel});
            }
            if (!d.id.empty()) out.add_merchant(d);
        } else if (rec == "V") {
            // id, merchant, tab, name, category(game_category), price, model, shot_or_dash,
            // body_class, is_aircraft, verified
            ProductDef d;
            d.kind = "vehicle";
            d.id = at(1);
            d.merchant = at(2);
            d.tab = at(3);
            d.name = at(4);
            d.category = at(5);
            d.price = (int64_t)strtoll(at(6).c_str(), nullptr, 10);
            d.model = at(7);
            d.shot = dash_empty(at(8));
            d.body_class = at(9);
            d.is_aircraft = at(10) == "1" || d.body_class == "air";
            d.airport_access = d.is_aircraft;
            d.verified = at(11) == "1";
            d.in_game_tested = !d.shot.empty();  // the 18 packaged shots are the live-tested vehicles
            d.live_check = d.verified && !d.in_game_tested;
            if (!d.id.empty()) out.add_product(d);
        } else if (rec == "W") {
            // id, merchant, tab, name, category, price, item_hash, default_ammo, ammo_price,
            // ammo_qty, verified
            ProductDef d;
            d.kind = "weapon";
            d.id = at(1);
            d.merchant = at(2);
            d.tab = at(3);
            d.name = at(4);
            d.category = at(5);
            d.price = (int64_t)strtoll(at(6).c_str(), nullptr, 10);
            d.hash = parse_hex(at(7));
            d.default_ammo = atoi(at(8).c_str());
            d.ammo_price = (int64_t)strtoll(at(9).c_str(), nullptr, 10);
            d.ammo_qty = atoi(at(10).c_str());
            d.verified = at(11) == "1";
            if (!d.id.empty()) out.add_product(d);
        } else if (rec == "A") {
            // id, merchant, tab, name, category, price, zones_csv, grant_hash, grant_signature
            ProductDef d;
            d.kind = "armor";
            d.id = at(1);
            d.merchant = at(2);
            d.tab = at(3);
            d.name = at(4);
            d.category = at(5);
            d.price = (int64_t)strtoll(at(6).c_str(), nullptr, 10);
            d.hash = parse_hex(at(8));
            d.consumable = true;
            d.verified = true;
            if (!d.id.empty()) out.add_product(d);
        } else if (rec == "P") {
            // id, merchant, tab, name, category, price, subtitle_desc, poi_hash_or_dash
            ProductDef d;
            d.kind = "property";
            d.id = at(1);
            d.merchant = at(2);
            d.tab = at(3);
            d.name = at(4);
            d.category = at(5);
            d.price = (int64_t)strtoll(at(6).c_str(), nullptr, 10);
            std::string desc = dash_empty(at(7));
            std::string poih = dash_empty(at(8));
            d.roadmap = desc.rfind("ROADMAP", 0) == 0;
            d.poi_verified = !poih.empty();
            d.verified = false;
            if (!d.id.empty()) out.add_product(d);
        } else if (rec == "home") {
            std::string key = field("key", 1), val = field("value", 2);
            if (key == "title") out.title = val;
            else if (key == "subtitle") out.subtitle = val;
        } else if (rec == "category" || rec == "home_category") {
            CategoryDef d;
            d.id = field("id", 1);
            d.label = field("label", 2);
            d.description = field("description", 3);
            d.special_owned = fieldb("special_owned", 4);
            std::string ids = field("merchant_ids", 5);
            std::stringstream ss(ids);
            std::string item;
            while (std::getline(ss, item, ',')) {
                if (!item.empty()) d.merchant_ids.push_back(item);
            }
            if (!d.id.empty()) out.categories.push_back(d);
        } else if (rec == "featured") {
            FeaturedDef d;
            d.merchant_id = field("merchant_id", 1);
            d.badge = field("badge", 2);
            d.sponsored = fieldb("sponsored", 3) || d.badge == "SPONSORED";
            d.headline = field("headline", 4);
            d.sub = field("sub", 5);
            if (!d.merchant_id.empty()) out.featured.push_back(d);
        } else if (rec == "merchant") {
            MerchantDef d;
            d.id = field("id", 1);
            d.name = field("name", 2);
            d.kind = field("kind", 3);
            d.tagline = field("tagline", 4);
            d.analog = field("gta_v_analog", 5);
            d.color_hex = field("color", 6);
            d.monogram = field("monogram", 7);
            d.sponsored = fieldb("sponsored", 8);
            d.featured = fieldb("featured", 9);
            d.featured_badge = field("featured_badge", 10);
            d.featured_headline = field("featured_headline", 11);
            d.featured_sub = field("featured_sub", 12);
            d.product_count = fieldi("product_count", 13);
            if (!d.id.empty()) out.add_merchant(d);
        } else if (rec == "tab" || rec == "merchant_tab") {
            std::string mid = field("merchant_id", 1);
            std::string id = field("tab_id", 2);
            if (id.empty()) id = field("id", 2);
            std::string label = field("label", 3);
            if (!mid.empty() && !id.empty()) out.add_tab(mid, id, label.empty() ? title_case(id) : label);
        } else if (rec == "product") {
            ProductDef d;
            d.kind = field("kind", 1);
            d.id = field("id", 2);
            d.merchant = field("merchant", 3);
            d.tab = field("tab", 4);
            d.name = field("name", 5);
            d.category = field("category", 6);
            d.model = field("model", 7);
            d.body_class = field("body_class", 8);
            d.price = (int64_t)strtoll(field("price", 9).c_str(), nullptr, 10);
            std::string hash = field("hash", 10);
            if (hash.empty()) hash = field("item_hash", 10);
            d.hash = parse_hex(hash);
            d.joaat32 = parse_hex32(field("joaat32", 11));
            d.default_ammo = fieldi("default_ammo", 12);
            d.ammo_qty = fieldi("ammo_qty", 13);
            d.ammo_price = (int64_t)strtoll(field("ammo_price", 14).c_str(), nullptr, 10);
            d.shot = field("shot", 15);
            d.is_aircraft = fieldb("is_aircraft", 16);
            d.airport_access = fieldb("airport_access", 17);
            d.verified = fieldb("verified", 18);
            d.roadmap = fieldb("roadmap", 19);
            d.poi_verified = fieldb("poi_verified", 20);
            d.consumable = fieldb("consumable", 21) || d.kind == "armor";
            d.has_coords = fieldb("has_coords", 22);
            d.cx = fieldf("x", 23);
            d.cy = fieldf("y", 24);
            d.cz = fieldf("z", 25);
            std::string flags = field("flags", 26);
            std::stringstream ss(flags);
            std::string fl;
            while (std::getline(ss, fl, ',')) {
                if (fl == "in_game_tested") d.in_game_tested = true;
                else if (fl == "binary_verified") d.binary_verified = true;
                else if (fl == "live_check") d.live_check = true;
                else if (fl == "verified") d.verified = true;
                else if (fl == "consumable") d.consumable = true;
            }
            if (!d.id.empty()) out.add_product(d);
        } else if (rec == "meta" || rec == "version" || rec == "schema") {
            // ignored metadata
        } else {
            // Unknown record types are ignored for forward compatibility.
        }
    }
    if (out.merchants.empty() && out.products.empty()) return false;
    out.rebuild_index();
    apply_default_home(out);
    // Resolve featured entries against the loaded merchants (ignore unknown ids).
    out.featured.erase(std::remove_if(out.featured.begin(), out.featured.end(),
                                      [&](const FeaturedDef& f) { return out.merchant_idx.find(f.merchant_id) == out.merchant_idx.end(); }),
                       out.featured.end());
    cat = std::move(out);
    return true;
}

// ---------------------------------------------------------------------------
// Geometry helpers
// ---------------------------------------------------------------------------
struct R {
    float x = 0, y = 0, w = 0, h = 0;
    float r() const { return x + w; }
    float b() const { return y + h; }
};
inline R rect(float x, float y, float w, float h) { return R{x, y, w, h}; }
inline R inset(R a, float dx, float dy) { return R{a.x + dx, a.y + dy, a.w - 2 * dx, a.h - 2 * dy}; }
inline D2D1_RECT_F d2r(R a) { return D2D1::RectF(a.x, a.y, a.x + a.w, a.y + a.h); }

template <class T>
struct Com {
    T* p = nullptr;
    Com() = default;
    ~Com() { reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    void reset() {
        if (p) {
            p->Release();
            p = nullptr;
        }
    }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

enum class Al { L, C, R };
enum class Va { T, M, B };

struct HintItem {
    std::string key;
    std::string label;
};

// FNV-1a state fingerprint
uint64_t hash_state(const VibayUiState& s) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    auto mixs = [&](const std::string& str) {
        mix(str.size());
        for (unsigned char c : str) mix(c);
    };
    mix(s.app_open ? 1 : 0);
    mix((uint64_t)s.screen);
    mix((uint64_t)s.home_category_idx);
    mix((uint64_t)s.home_featured_idx);
    mix((uint64_t)s.home_merchant_idx);
    mix((uint64_t)s.home_focus);
    mix((uint64_t)s.home_scroll_row);
    mixs(s.merchant_id);
    mix((uint64_t)s.merchant_tab_idx);
    mix((uint64_t)s.merchant_row_idx);
    mix((uint64_t)s.merchant_scroll);
    mix(s.search_active ? 1 : 0);
    mixs(s.search_query);
    mix((uint64_t)s.search_row);
    mix((uint64_t)s.search_col);
    mix((uint64_t)s.search_return_tab);
    mixs(s.product_id);
    mix(s.detail_from_owned ? 1 : 0);
    mix(s.show_confirm ? 1 : 0);
    mix((uint64_t)s.confirm_choice);
    mix((uint64_t)s.owned_tab_idx);
    mix((uint64_t)s.owned_row_idx);
    mix((uint64_t)s.owned_scroll);
    mix((uint64_t)s.wallet);
    mixs(s.status_text);
    mix((uint64_t)s.status_kind);
    mix((uint64_t)s.owned.size());
    for (const auto& o : s.owned) mixs(o);
    mix(s.busy ? 1 : 0);
    mix(s.armor_full ? 1 : 0);
    mixs(s.pending_id);
    return h;
}

}  // namespace

// ===========================================================================
// Impl
// ===========================================================================
struct VibayRenderer::Impl {
    // ---- target ----
    int width = 0, height = 0;
    std::wstring assets_dir;
    bool com_init = false;
    bool ready = false;
    HDC mem_dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ old_bmp = nullptr;
    uint8_t* bits = nullptr;
    Com<ID2D1Factory> d2d;
    Com<ID2D1DCRenderTarget> rt;
    Com<ID2D1SolidColorBrush> brush;
    Com<IDWriteFactory> dwrite;
    Com<IWICImagingFactory> wic;

    float vp_x = 0, vp_y = 0, vp_w = 0, vp_h = 0;
    bool vp_custom = false;
    bool letterbox = false;

    std::unordered_map<int, IDWriteTextFormat*> formats;
    std::unordered_map<int, IDWriteInlineObject*> ellipsis_signs;
    std::unordered_map<std::string, float> measure_cache;
    std::unordered_map<std::string, Com<ID2D1Bitmap>> image_cache;
    std::unordered_map<std::string, bool> image_missing;

    CatalogDef cat;
    bool cat_loaded = false;
    uint64_t catalog_rev = 0;

    uint64_t last_hash = 0;
    bool has_rendered = false;
    std::vector<VibayUiAction> actions;

    // ------------------------------------------------------------------
    // Lifetime
    // ------------------------------------------------------------------
    ~Impl() { shutdown(); }

    void shutdown() {
        for (auto& kv : formats) {
            if (kv.second) kv.second->Release();
        }
        formats.clear();
        for (auto& kv : ellipsis_signs) {
            if (kv.second) kv.second->Release();
        }
        ellipsis_signs.clear();
        image_cache.clear();
        image_missing.clear();
        measure_cache.clear();
        brush.reset();
        rt.reset();
        d2d.reset();
        dwrite.reset();
        wic.reset();
        if (mem_dc && old_bmp) {
            SelectObject(mem_dc, old_bmp);
            old_bmp = nullptr;
        }
        if (dib) {
            DeleteObject(dib);
            dib = nullptr;
        }
        if (mem_dc) {
            DeleteDC(mem_dc);
            mem_dc = nullptr;
        }
        bits = nullptr;
        if (com_init) {
            CoUninitialize();
            com_init = false;
        }
        ready = false;
        width = height = 0;
    }

    bool init(int w, int h, const std::wstring& assets) {
        shutdown();
        if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return false;
        width = w;
        height = h;
        assets_dir = assets;
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) com_init = true;

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = width;
        bi.bmiHeader.biHeight = -height;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        mem_dc = CreateCompatibleDC(nullptr);
        if (!mem_dc) {
            shutdown();
            return false;
        }
        void* pbits = nullptr;
        dib = CreateDIBSection(mem_dc, &bi, DIB_RGB_COLORS, &pbits, nullptr, 0);
        if (!dib || !pbits) {
            shutdown();
            return false;
        }
        bits = reinterpret_cast<uint8_t*>(pbits);
        old_bmp = SelectObject(mem_dc, dib);

        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
                                     reinterpret_cast<void**>(&d2d.p)))) {
            shutdown();
            return false;
        }
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f,
            D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
        if (FAILED(d2d->CreateDCRenderTarget(&props, &rt.p))) {
            shutdown();
            return false;
        }
        RECT rc{0, 0, width, height};
        if (FAILED(rt->BindDC(mem_dc, &rc))) {
            shutdown();
            return false;
        }
        if (FAILED(rt->CreateSolidColorBrush(C_WHITE, &brush.p))) {
            shutdown();
            return false;
        }
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(&dwrite.p)))) {
            shutdown();
            return false;
        }
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic.p)))) {
            // WIC is optional: no screenshots are loaded, procedural tiles are used.
            wic.reset();
        }
        vp_x = 0;
        vp_y = 0;
        vp_w = (float)width;
        vp_h = (float)height;
        vp_custom = false;
        letterbox = false;
        ready = true;
        last_hash = 0;
        return true;
    }

    // ------------------------------------------------------------------
    // Drawing primitives
    // ------------------------------------------------------------------
    IDWriteTextFormat* get_format(int px, bool bold, bool display) {
        int key = px * 16 + (bold ? 1 : 0) + (display ? 8 : 0);
        auto it = formats.find(key);
        if (it != formats.end()) return it->second;
        // In-phone readability without changing the game's upscaler settings: the phone
        // glass is only ~150 px wide at 1280x720, so the original 14-24 px logical text
        // collapsed to 3-6 screen pixels. Scale all text formats up inside the fixed
        // 864x1536 layout (rects clip/trim) while PhoneKit renders the surface at 1024px.
        const float font_px = (float)px * 1.42f;
        IDWriteTextFormat* f = nullptr;
        HRESULT hr = dwrite->CreateTextFormat(display ? L"Bahnschrift" : L"Segoe UI", nullptr,
                                              bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, font_px, L"en-us", &f);
        if (FAILED(hr) || !f) {
            hr = dwrite->CreateTextFormat(L"Segoe UI", nullptr, bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, font_px, L"en-us", &f);
            if (FAILED(hr) || !f) return nullptr;
        }
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        if (display) {
            f->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, font_px * 1.07f, font_px * 0.90f);
        } else {
            f->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, font_px * 1.26f, font_px * 0.96f);
        }
        formats[key] = f;
        return f;
    }

    IDWriteInlineObject* get_ellipsis(int px, bool bold, bool display) {
        int key = px * 16 + (bold ? 1 : 0) + (display ? 8 : 0);
        auto it = ellipsis_signs.find(key);
        if (it != ellipsis_signs.end()) return it->second;
        IDWriteTextFormat* f = get_format(px, bold, display);
        IDWriteInlineObject* sign = nullptr;
        if (f && FAILED(dwrite->CreateEllipsisTrimmingSign(f, &sign))) sign = nullptr;
        ellipsis_signs[key] = sign;
        return sign;
    }

    float measure(const std::string& s, int px, bool bold, bool display) {
        if (s.empty()) return 0;
        int key = px * 16 + (bold ? 1 : 0) + (display ? 8 : 0);
        std::string ck = std::to_string(key) + "|" + s;
        auto it = measure_cache.find(ck);
        if (it != measure_cache.end()) return it->second;
        IDWriteTextFormat* f = get_format(px, bold, display);
        if (!f) return 0;
        std::wstring w = widen(s);
        Com<IDWriteTextLayout> lay;
        float width = 0;
        if (SUCCEEDED(dwrite->CreateTextLayout(w.c_str(), (UINT32)w.size(), f, 8192.0f, 400.0f, &lay.p)) && lay) {
            lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TEXT_METRICS m{};
            lay->GetMetrics(&m);
            width = m.widthIncludingTrailingWhitespace;
        }
        if (measure_cache.size() > 8192) measure_cache.clear();
        measure_cache[ck] = width;
        return width;
    }
    float measure_w(const std::wstring& s, int px, bool bold, bool display) {
        // narrow wstring for cache key
        std::string tmp;
        for (wchar_t c : s) tmp.push_back(c < 128 ? (char)c : '?');
        if (s.size() != tmp.size()) tmp += "#w";
        return measure(tmp, px, bold, display);
    }

    void text(const std::string& s, R r, int px, bool bold, bool display, Col c, Al al = Al::L, Va va = Va::T,
              int max_lines = 1) {
        if (s.empty() || r.w <= 0 || r.h <= 0) return;
        IDWriteTextFormat* f = get_format(px, bold, display);
        if (!f) return;
        std::wstring w = widen(s);
        Com<IDWriteTextLayout> lay;
        if (FAILED(dwrite->CreateTextLayout(w.c_str(), (UINT32)w.size(), f, r.w, r.h, &lay.p)) || !lay) return;
        lay->SetWordWrapping(max_lines > 1 ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        lay->SetTrimming(&tr, get_ellipsis(px, bold, display));
        DWRITE_TEXT_METRICS m{};
        lay->GetMetrics(&m);
        float dx = r.x;
        if (al == Al::C) dx += (r.w - m.width) * 0.5f;
        else if (al == Al::R) dx += r.w - m.width;
        float dy = r.y;
        if (va == Va::M) dy += (r.h - m.height) * 0.5f;
        else if (va == Va::B) dy += r.h - m.height;
        brush->SetColor(c);
        rt->DrawTextLayout(D2D1::Point2F(dx, dy), lay.p, brush.p, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void fill_rect(R r, Col c) {
        brush->SetColor(c);
        rt->FillRectangle(d2r(r), brush.p);
    }
    void fill_round(R r, float rad, Col c) {
        if (r.w <= 0 || r.h <= 0) return;
        float mx = std::min(r.w, r.h) * 0.5f;
        rad = clampf(rad, 0, mx);
        brush->SetColor(c);
        rt->FillRoundedRectangle(D2D1::RoundedRect(d2r(r), rad, rad), brush.p);
    }
    void stroke_round(R r, float rad, Col c, float sw) {
        if (r.w <= 0 || r.h <= 0) return;
        float mx = std::min(r.w, r.h) * 0.5f;
        rad = clampf(rad, 0, mx);
        brush->SetColor(c);
        rt->DrawRoundedRectangle(D2D1::RoundedRect(d2r(r), rad, rad), brush.p, sw);
    }
    void stroke_circle(float cx, float cy, float rad, Col c, float sw) {
        brush->SetColor(c);
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), brush.p, sw);
    }
    void fill_circle(float cx, float cy, float rad, Col c) {
        brush->SetColor(c);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), brush.p);
    }
    void hline(float x1, float x2, float y, Col c, float sw = 1.0f) {
        brush->SetColor(c);
        rt->DrawLine(D2D1::Point2F(x1, y), D2D1::Point2F(x2, y), brush.p, sw);
    }
    void vline(float x, float y1, float y2, Col c, float sw = 1.0f) {
        brush->SetColor(c);
        rt->DrawLine(D2D1::Point2F(x, y1), D2D1::Point2F(x, y2), brush.p, sw);
    }
    // mode: 0 horizontal, 1 vertical, 2 diagonal (top-left -> bottom-right)
    void grad_round(R r, float rad, Col c0, Col c1, int mode = 1) {
        if (r.w <= 0 || r.h <= 0) return;
        float mx = std::min(r.w, r.h) * 0.5f;
        rad = clampf(rad, 0, mx);
        D2D1_GRADIENT_STOP stops[2] = {{0.0f, c0}, {1.0f, c1}};
        Com<ID2D1GradientStopCollection> coll;
        if (FAILED(rt->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &coll.p))) return;
        D2D1_POINT_2F p0{D2D1::Point2F(r.x, r.y)}, p1;
        if (mode == 0) p1 = D2D1::Point2F(r.r(), r.y);
        else if (mode == 1) p1 = D2D1::Point2F(r.x, r.b());
        else p1 = D2D1::Point2F(r.r(), r.b());
        Com<ID2D1LinearGradientBrush> gb;
        if (FAILED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p0, p1), coll.p, &gb.p))) return;
        rt->FillRoundedRectangle(D2D1::RoundedRect(d2r(r), rad, rad), gb.p);
    }
    void grad_rect(R r, Col c0, Col c1, int mode = 1) { grad_round(r, 0.0f, c0, c1, mode); }

    void push_round_clip(R r, float rad) {
        if (!d2d) return;
        float mx = std::min(r.w, r.h) * 0.5f;
        rad = clampf(rad, 0, mx);
        Com<ID2D1RoundedRectangleGeometry> geo;
        if (FAILED(d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(d2r(r), rad, rad), &geo.p))) {
            rt->PushAxisAlignedClip(d2r(r), D2D1_ANTIALIAS_MODE_ALIASED);
            return;
        }
        D2D1_LAYER_PARAMETERS lp = D2D1::LayerParameters(D2D1::InfiniteRect(), geo.p, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                         D2D1::IdentityMatrix(), 1.0f, nullptr, D2D1_LAYER_OPTIONS_NONE);
        rt->PushLayer(&lp, nullptr);
    }
    void pop_clip() { rt->PopLayer(); }

    // ------------------------------------------------------------------
    // Images (WIC -> D2D bitmap, cached)
    // ------------------------------------------------------------------
    ID2D1Bitmap* get_image(const std::string& id) {
        if (id.empty() || !wic) return nullptr;
        auto it = image_cache.find(id);
        if (it != image_cache.end()) return it->second.p;
        if (image_missing.count(id)) return nullptr;
        auto try_path = [&](const std::wstring& p) -> ID2D1Bitmap* {
            Com<IWICBitmapDecoder> dec;
            if (FAILED(wic->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec.p)) || !dec)
                return nullptr;
            Com<IWICBitmapFrameDecode> frame;
            if (FAILED(dec->GetFrame(0, &frame.p)) || !frame) return nullptr;
            Com<IWICFormatConverter> conv;
            if (FAILED(wic->CreateFormatConverter(&conv.p)) || !conv) return nullptr;
            if (FAILED(conv->Initialize(frame.p, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                        WICBitmapPaletteTypeCustom)))
                return nullptr;
            ID2D1Bitmap* bmp = nullptr;
            if (FAILED(rt->CreateBitmapFromWicBitmap(conv.p, nullptr, &bmp)) || !bmp) return nullptr;
            return bmp;
        };
        std::wstring wid = widen(id);
        ID2D1Bitmap* bmp = nullptr;
        if (!assets_dir.empty()) {
            std::wstring base = assets_dir;
            if (base.back() != L'\\' && base.back() != L'/') base.push_back(L'\\');
            bmp = try_path(base + L"shots\\" + wid + L".png");
            if (!bmp) bmp = try_path(base + L"screenshots\\" + wid + L".png");
            if (!bmp) bmp = try_path(base + wid + L".png");
        }
        if (!bmp) {
            image_missing[id] = true;
            image_cache[id].p = nullptr;
            return nullptr;
        }
        image_cache[id].p = bmp;
        return bmp;
    }

    void layer_draw_bitmap_cover(ID2D1Bitmap* bmp, R dst) {
        D2D1_SIZE_F sz = bmp->GetSize();
        if (sz.width <= 0 || sz.height <= 0 || dst.w <= 0 || dst.h <= 0) return;
        float da = dst.w / dst.h, sa = sz.width / sz.height;
        D2D1_RECT_F src;
        if (sa > da) {
            float cw = sz.height * da;
            float ox = (sz.width - cw) * 0.5f;
            src = D2D1::RectF(ox, 0, ox + cw, sz.height);
        } else {
            float ch = sz.width / da;
            float oy = (sz.height - ch) * 0.5f;
            src = D2D1::RectF(0, oy, sz.width, oy + ch);
        }
        rt->DrawBitmap(bmp, d2r(dst), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
    }

    // ------------------------------------------------------------------
    // High level widgets
    // ------------------------------------------------------------------
    static const MerchantDef* merchant_by_id(const CatalogDef& c, const std::string& id) {
        auto it = c.merchant_idx.find(id);
        return it == c.merchant_idx.end() ? nullptr : &c.merchants[it->second];
    }
    const ProductDef* product_by_id(const std::string& id) const {
        auto it = cat.product_idx.find(id);
        return it == cat.product_idx.end() ? nullptr : &cat.products[it->second];
    }
    bool is_owned(const VibayUiState& s, const ProductDef& p) const { return s.owned.count(p.id) > 0; }

    std::string merchant_counts_text(const MerchantDef& m) const {
        std::vector<std::string> parts;
        if (m.vehicles > 0) parts.push_back(std::to_string(m.vehicles) + (m.vehicles == 1 ? " vehicle" : " vehicles"));
        if (m.weapons > 0) parts.push_back(std::to_string(m.weapons) + (m.weapons == 1 ? " weapon" : " weapons"));
        if (m.armor > 0) parts.push_back(std::to_string(m.armor) + " armor");
        if (m.properties > 0) parts.push_back(std::to_string(m.properties) + (m.properties == 1 ? " property" : " properties"));
        std::string out;
        for (size_t i = 0; i < parts.size(); ++i) {
            if (i) out += " " + std::string("\xE2\x80\xA2") + " ";
            out += parts[i];
        }
        return out;
    }

    Col contrast_text(Col bg) const { return luma(bg) > 0.58f ? Col{0.03f, 0.06f, 0.10f, 1.0f} : C_WHITE; }

    float pill(const std::string& label, float x, float y, int px, bool bold, bool display, Col bg, Col fg, float padx = 18,
               float h = 40, Col strokeCol = C_CLEAR, float strokeW = 0, float fixed_w = -1) {
        float w = fixed_w > 0 ? fixed_w : measure(label, px, bold, display) + padx * 2;
        R r = rect(x, y, w, h);
        if (bg.a > 0) fill_round(r, h * 0.5f, bg);
        if (strokeW > 0 && strokeCol.a > 0) stroke_round(r, h * 0.5f, strokeCol, strokeW);
        text(label, inset(r, 8, 0), px, bold, display, fg, Al::C, Va::M, 1);
        return w;
    }

    void monogram_tile(R r, float rad, Col color, const std::string& mono, int px) {
        grad_round(r, rad, mixc(color, C_WHITE, 0.12f), mixc(color, hexcol(0x000000), 0.18f), 2);
        text(mono, r, px, true, true, contrast_text(color), Al::C, Va::M, 1);
    }

    // Procedural art tile: merchant-colour gradient (+ per-product accent), soft rings,
    // monogram, caption, accent bar. Caption sits bottom-left on small tiles and bottom-right
    // on hero tiles (bottom-left is occupied by the merchant chip overlay).
    void procedural_art(R r, float rad, Col color, const std::string& mono, int mono_px, const std::string& caption,
                        bool big, uint32_t variant = 0) {
        // subtle per-product colour variation so long lists of monogram tiles do not look identical
        Col accent = color;
        if (variant != 0) {
            static const Col extras[4] = {C_TEAL, C_PINK, C_GOLD, hexcol(0xB787FF)};
            accent = mixc(color, extras[variant % 4], 0.24f);
        }
        grad_round(r, rad, mixc(accent, C_BG, 0.20f), mixc(accent, hexcol(0x050810), 0.84f), 2 + (variant % 2 == 0 ? 0 : 0));
        push_round_clip(r, rad);
        // decorative rings
        float ring_shift = (variant % 3 == 0) ? 0.0f : ((variant % 3 == 1) ? 0.04f : -0.03f);
        stroke_circle(r.x + r.w * (0.86f + ring_shift), r.y + r.h * 0.16f, r.h * 0.52f, Col{1, 1, 1, 0.10f}, big ? 3.0f : 2.0f);
        stroke_circle(r.x + r.w * 0.10f, r.y + r.h * 0.96f, r.h * 0.60f, Col{1, 1, 1, 0.07f}, big ? 3.0f : 2.0f);
        fill_circle(r.x + r.w * (0.86f + ring_shift), r.y + r.h * 0.16f, r.h * 0.16f, fade(accent, 0.38f));
        // big monogram
        float ty = r.y + r.h * 0.5f - (caption.empty() ? 0.0f : mono_px * (big ? 0.18f : 0.24f));
        text(mono, rect(r.x, ty - mono_px * 0.72f, r.w, mono_px * 1.44f), mono_px, true, true, Col{1, 1, 1, 0.94f}, Al::C,
             Va::M, 1);
        if (!caption.empty()) {
            if (big) {
                float tw = measure(caption, 26, true, false);
                float capy = r.b() - 64.0f;
                float tx = r.r() - 30.0f - tw;
                fill_round(rect(tx - 22.0f, capy, 8.0f, 40.0f), 4.0f, C_TEAL);
                text(caption, rect(tx, capy - 4.0f, tw + 8.0f, 50.0f), 26, true, false, Col{1, 1, 1, 0.90f}, Al::L, Va::M, 1);
            } else {
                float capy = r.b() - 40.0f;
                fill_round(rect(r.x + 14.0f, capy, 6.0f, 24.0f), 3.0f, C_TEAL);
                text(caption, rect(r.x + 28.0f, capy - 4.0f, r.w - 48.0f, 34.0f), 15, true, false, Col{1, 1, 1, 0.86f}, Al::L,
                     Va::M, 1);
            }
        }
        pop_clip();
    }

    std::string product_monogram(const ProductDef& p, const MerchantDef& m) const {
        if (p.kind == "weapon" || (p.kind == "armor")) {
            static const std::unordered_map<std::string, std::string> codes = {
                {"pistols", "PST"}, {"revolvers", "REV"}, {"smgs", "SMG"}, {"shotguns", "SG"},  {"rifles", "RFL"},
                {"snipers", "SNP"}, {"melee", "MEL"},   {"explosives", "EXP"}, {"special", "SPC"}, {"heavy_weapons", "HVY"},
                {"ammo_armor", "ARM"}, {"armor", "ARM"},
            };
            auto it = codes.find(p.tab);
            if (it != codes.end()) return it->second;
            return m.monogram;
        }
        return m.monogram;
    }

    std::string product_caption(const ProductDef& p) const {
        if (p.kind == "vehicle") return title_case(p.body_class.empty() ? p.category : p.body_class);
        if (p.kind == "weapon") return title_case(p.tab);
        if (p.kind == "armor") return "Body Armor";
        if (p.kind == "property") return title_case(p.category);
        return "";
    }

    // Draws product art into dst: screenshot cover-fit when available, else procedural tile.
    void draw_product_art(const ProductDef& p, const MerchantDef& m, R dst, float rad, bool hero) {
        ID2D1Bitmap* bmp = get_image(p.id);
        if (bmp) {
            push_round_clip(dst, rad);
            layer_draw_bitmap_cover(bmp, dst);
            if (hero) {
                D2D1_GRADIENT_STOP stops[2] = {{0.45f, Col{0, 0, 0, 0}}, {1.0f, Col{0.02f, 0.03f, 0.06f, 0.78f}}};
                Com<ID2D1GradientStopCollection> coll;
                if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &coll.p))) {
                    Com<ID2D1LinearGradientBrush> gb;
                    D2D1_POINT_2F p0 = D2D1::Point2F(dst.x, dst.y), p1 = D2D1::Point2F(dst.x, dst.b());
                    if (SUCCEEDED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p0, p1), coll.p, &gb.p))) {
                        rt->FillRectangle(d2r(dst), gb.p);
                    }
                }
            }
            pop_clip();
            return;
        }
        float mono_px = hero ? 172.0f : std::max(26.0f, dst.h * 0.40f);
        uint32_t vh = 2166136261u;
        for (unsigned char c : p.id) vh = (vh ^ c) * 16777619u;
        procedural_art(dst, rad, m.color, product_monogram(p, m), (int)mono_px, product_caption(p), hero, vh);
    }

    // ---- footer -------------------------------------------------------
    float hints_width(const std::vector<HintItem>& hints, int label_px = 19) {
        float total = 0;
        for (size_t i = 0; i < hints.size(); ++i) {
            float kw = measure(hints[i].key, 16, true, false) + 22.0f;
            float lw = measure(hints[i].label, label_px, false, false);
            total += kw + 8.0f + lw;
            if (i + 1 < hints.size()) total += 22.0f;
        }
        return total;
    }

    float draw_hints(float right_x, float y, const std::vector<HintItem>& hints, int label_px = 19) {
        float total = hints_width(hints, label_px);
        float x = right_x - total;
        float start = x;
        for (const auto& h : hints) {
            float kw = measure(h.key, 16, true, false) + 22.0f;
            R kr = rect(x, y, kw, 34);
            fill_round(kr, 10, C_PANEL2);
            stroke_round(kr, 10, C_STROKE, 1.5f);
            text(h.key, kr, 16, true, false, Col{0.84f, 0.89f, 0.95f, 1.0f}, Al::C, Va::M, 1);
            x += kw + 8.0f;
            float lw = measure(h.label, label_px, false, false);
            text(h.label, rect(x, y, lw + 6, 34), label_px, false, false, C_MUTED, Al::L, Va::M, 1);
            x += lw + 22.0f;
        }
        return start;
    }

    static std::vector<HintItem> home_hints() {
        return {{"UP/DN", "Move"}, {"L/R", "Switch"}, {"ENTER", "Open"}, {"R/BKSP", "Close"}};
    }
    static std::vector<HintItem> merchant_hints() {
        return {{"UP/DN", "Move"}, {"L/R", "Tabs"}, {"ENTER", "Details"}, {"BKSP", "Back"}};
    }
    static std::vector<HintItem> detail_hints() {
        return {{"ENTER", "Buy"}, {"BKSP", "Back"}};
    }
    static std::vector<HintItem> owned_hints() {
        return {{"UP/DN", "Move"}, {"L/R", "Tabs"}, {"ENTER", "Details"}, {"BKSP", "Back"}};
    }
    static std::vector<HintItem> search_hints() {
        return {{"ARROWS", "Move"}, {"ENTER", "Type"}, {"BKSP", "Delete"}};
    }
    static std::vector<HintItem> confirm_hints() {
        return {{"L/R", "Choose"}, {"ENTER", "Confirm"}, {"BKSP", "Cancel"}};
    }

    // Two-row footer inside y=1440..1536: status/receipt line on top (full width), key
    // hint pills on the bottom row (right aligned). Keeps long receipt messages readable.
    void draw_footer(const VibayUiState& s, const std::string& default_status, const std::vector<HintItem>& hints) {
        hline(36, 828, 1440, fade(C_STROKE, 0.7f), 1.5f);
        std::string status = s.status_text.empty() ? default_status : s.status_text;
        if (!status.empty()) {
            Col sc = C_MUTED;
            if (!s.status_text.empty()) {
                if (s.status_kind == 1) sc = C_TEAL;
                else if (s.status_kind == 2) sc = C_SUCCESS;
                else if (s.status_kind == 3) sc = C_DANGER;
                else sc = Col{0.82f, 0.87f, 0.93f, 1.0f};
            }
            fill_circle(43.0f, 1465.0f, 5.0f, s.status_text.empty() ? fade(C_TEAL, 0.8f) : sc);
            text(status, rect(57.0f, 1449.0f, 771.0f, 32.0f), 20, false, false, sc, Al::L, Va::M, 1);
        }
        draw_hints(828.0f, 1484.0f, hints);
    }

    void draw_wallet_pill(R r, int64_t wallet, int px_amount = 26, int px_label = 16) {
        fill_round(r, 24.0f, Col{0.075f, 0.098f, 0.145f, 0.92f});
        stroke_round(r, 24.0f, C_STROKE, 1.5f);
        std::string amt = wallet < 0 ? "$---" : money(wallet);
        float aw = measure(amt, px_amount, true, true);
        float lw = measure("CASH", px_label, true, false);
        float content_w = 12 + 10 + lw + 12 + aw;
        float cx = r.x + (r.w - content_w) * 0.5f;
        fill_circle(cx + 6.0f, r.y + r.h * 0.5f, 5.0f, C_TEAL);
        text("CASH", rect(cx + 22.0f, r.y, lw + 4, r.h), px_label, true, false, C_MUTED, Al::L, Va::M, 1);
        text(amt, rect(cx + 22.0f + lw + 12.0f, r.y, aw + 6, r.h), px_amount, true, true, wallet < 0 ? C_MUTED : C_GOLD, Al::L,
             Va::M, 1);
    }

    // ==================================================================
    // HOME
    // ==================================================================
    void draw_featured_card(const FeaturedDef& f, const MerchantDef& m, R card, bool focused) {
        grad_round(card, 28.0f, mixc(m.color, C_BG, 0.24f), mixc(m.color, hexcol(0x050810), 0.86f), 2);
        push_round_clip(card, 28.0f);
        stroke_circle(card.x + card.w - 40.0f, card.y + 26.0f, 190.0f, Col{1, 1, 1, 0.08f}, 2.5f);
        stroke_circle(card.x + card.w + 30.0f, card.y + card.h + 20.0f, 150.0f, Col{1, 1, 1, 0.06f}, 2.5f);
        // accent glow behind monogram
        fill_circle(card.x + card.w - 82.0f, card.y + card.h - 144.0f, 96.0f, fade(m.color, 0.30f));
        pop_clip();
        stroke_round(card, 28.0f, focused ? Col{1, 1, 1, 0.20f} : Col{1, 1, 1, 0.10f}, 2.0f);

        // badge
        if (f.sponsored || f.badge == "SPONSORED") {
            pill(f.badge.empty() ? "SPONSORED" : f.badge, card.x + 32.0f, card.y + 28.0f, 17, true, false, C_GOLD, C_DARK, 16.0f, 38.0f);
        } else {
            pill(f.badge.empty() ? "FEATURED" : f.badge, card.x + 32.0f, card.y + 28.0f, 17, true, false, Col{1, 1, 1, 0.16f}, C_WHITE,
                 16.0f, 38.0f, Col{1, 1, 1, 0.28f}, 1.5f);
        }
        // headline (2 lines)
        text(f.headline, rect(card.x + 32.0f, card.y + 86.0f, card.w - 64.0f, 116.0f), 38, true, true, C_WHITE, Al::L, Va::T, 2);
        // sub (2 lines) on the left of the monogram
        text(f.sub, rect(card.x + 32.0f, card.y + 210.0f, card.w - 64.0f - 138.0f, 64.0f), 22, false, false,
             Col{1, 1, 1, 0.80f}, Al::L, Va::T, 2);
        // mini monogram tile
        R tile = rect(card.x + card.w - 134.0f, card.y + 196.0f, 102.0f, 102.0f);
        fill_round(tile, 28.0f, Col{1, 1, 1, 0.14f});
        monogram_tile(inset(tile, 5, 5), 24.0f, m.color, m.monogram, 46);
        // CTA
        float cta_y = card.y + card.h - 78.0f;
        float cw = pill("ENTER  " + std::string("\xE2\x80\xA2") + "  Open store", card.x + 32.0f, cta_y, 21, true, false, C_WHITE, C_DARK,
                        24.0f, 50.0f);
        (void)cw;
        text("L/R  Browse featured", rect(card.x + 32.0f + cw + 18.0f, cta_y, 240.0f, 50.0f), 18, false, false,
             Col{1, 1, 1, 0.72f}, Al::L, Va::M, 1);
        // carousel dots (drawn by caller)
    }

    void draw_carousel_dots(const VibayUiState& s, float right_x, float y) {
        int n = (int)cat.featured.size();
        if (n <= 0) return;
        int active = clampi(s.home_featured_idx, 0, n - 1);
        float x = right_x;
        for (int i = n - 1; i >= 0; --i) {
            if (i == active) {
                x -= 30.0f;
                fill_round(rect(x, y, 30.0f, 9.0f), 4.5f, C_WHITE);
                x -= 9.0f;
            } else {
                x -= 9.0f;
                fill_circle(x + 4.5f, y + 4.5f, 4.5f, Col{1, 1, 1, 0.35f});
                x -= 9.0f;
            }
        }
    }

    std::vector<int> merchants_for_category(int cat_idx) const {
        std::vector<int> out;
        if (cat.categories.empty()) return out;
        cat_idx = clampi(cat_idx, 0, (int)cat.categories.size() - 1);
        const CategoryDef& c = cat.categories[cat_idx];
        if (c.special_owned) return out;
        if (c.merchant_ids.empty()) {
            for (int i = 0; i < (int)cat.merchants.size(); ++i) out.push_back(i);
            return out;
        }
        for (const auto& id : c.merchant_ids) {
            auto it = cat.merchant_idx.find(id);
            if (it != cat.merchant_idx.end()) out.push_back(it->second);
        }
        return out;
    }

    bool category_is_owned(int cat_idx) const {
        if (cat.categories.empty()) return false;
        cat_idx = clampi(cat_idx, 0, (int)cat.categories.size() - 1);
        return cat.categories[cat_idx].special_owned;
    }

    void draw_home(const VibayUiState& s) {
        const int n_cats = (int)cat.categories.size();
        int cat_idx = clampi(s.home_category_idx, 0, std::max(0, n_cats - 1));
        bool owned_cat = category_is_owned(cat_idx);

        // ---- top bar ----
        float title_y = 22.0f;
        float w_vi = measure("vi", 60, true, true);
        text("vi", rect(36.0f, title_y, w_vi + 8.0f, 74.0f), 60, true, true, C_TEAL, Al::L, Va::M, 1);
        text("Bay", rect(36.0f + w_vi - 2.0f, title_y, 260.0f, 74.0f), 60, true, true, C_TEXT, Al::L, Va::M, 1);
        text(cat.subtitle.empty() ? "Vice City's marketplace" : cat.subtitle, rect(38.0f, 100.0f, 420.0f, 34.0f), 22, false, false,
             C_MUTED, Al::L, Va::M, 1);
        // live dot + tagline right of subtitle
        fill_circle(470.0f, 117.0f, 5.0f, C_TEAL);
        text("ONLINE", rect(484.0f, 100.0f, 90.0f, 34.0f), 15, true, false, Col{0.55f, 0.86f, 0.80f, 1.0f}, Al::L, Va::M, 1);
        draw_wallet_pill(rect(828.0f - 242.0f, 42.0f, 242.0f, 62.0f), s.wallet, 26, 16);
        // accent underline
        grad_round(rect(36.0f, 151.0f, 792.0f, 4.0f), 2.0f, C_TEAL, C_PINK, 0);

        // ---- featured carousel ----
        float cy = 176.0f, ch = 356.0f, cw = 752.0f, gap = 24.0f;
        int nf = (int)cat.featured.size();
        if (nf > 0) {
            int fi = clampi(s.home_featured_idx, 0, nf - 1);
            // peek of the next card
            int ni = (fi + 1) % nf;
            if (nf > 1) {
                const MerchantDef* nm = merchant_by_id(cat, cat.featured[ni].merchant_id);
                if (nm) {
                    R peek = rect(36.0f + cw + gap, cy, cw, ch);
                    grad_round(peek, 28.0f, mixc(nm->color, C_BG, 0.24f), mixc(nm->color, hexcol(0x050810), 0.86f), 2);
                    stroke_round(peek, 28.0f, Col{1, 1, 1, 0.10f}, 2.0f);
                }
            }
            const FeaturedDef& f = cat.featured[fi];
            const MerchantDef* m = merchant_by_id(cat, f.merchant_id);
            if (m) {
                R card = rect(36.0f, cy, cw, ch);
                draw_featured_card(f, *m, card, s.home_focus == 0);
                draw_carousel_dots(s, card.r() - 32.0f, card.b() - 42.0f);
            }
        } else {
            R card = rect(36.0f, cy, cw, ch);
            fill_round(card, 28.0f, C_PANEL);
            stroke_round(card, 28.0f, C_STROKE, 2.0f);
            text("Welcome to viBay", rect(card.x + 32.0f, card.y + 96.0f, card.w - 64.0f, 70.0f), 40, true, true, C_WHITE, Al::L, Va::T, 2);
            text("Vice City's multi-merchant marketplace.", rect(card.x + 32.0f, card.y + 176.0f, card.w - 64.0f, 40.0f), 23, false, false,
                 C_MUTED, Al::L, Va::T, 2);
        }

        // ---- category chips ----
        {
            float chips_h = 104.0f, chip_y = 560.0f, chip_h = 68.0f, chip_gap = 12.0f, padx = 26.0f;
            float x = 36.0f;
            std::vector<float> xs(n_cats, 0), ws(n_cats, 0);
            for (int i = 0; i < n_cats; ++i) {
                const std::string& lb = cat.categories[i].label;
                ws[i] = measure(lb, 25, true, true) + padx * 2.0f;
                xs[i] = x;
                x += ws[i] + chip_gap;
            }
            // keep selected chip visible
            float sel_l = n_cats ? xs[cat_idx] : 36.0f;
            float sel_r = sel_l + (n_cats ? ws[cat_idx] : 0.0f);
            float scroll = 0.0f;
            if (sel_r > 828.0f) scroll = sel_r - 828.0f;
            if (sel_l - scroll < 36.0f) scroll = sel_l - 36.0f;
            if (scroll < 0.0f) scroll = 0.0f;
            if (n_cats > 0 && x - chip_gap - scroll < 828.0f) scroll = std::max(0.0f, x - chip_gap - 828.0f);
            rt->PushAxisAlignedClip(d2r(rect(36.0f, 536.0f, 792.0f, 128.0f)), D2D1_ANTIALIAS_MODE_ALIASED);
            bool overflow = (x - chip_gap - 36.0f) > 792.0f;
            for (int i = 0; i < n_cats; ++i) {
                bool sel = (i == cat_idx);
                bool focus = s.home_focus == 1;
                R cr = rect(xs[i] - scroll, chip_y, ws[i], chip_h);
                if (sel) {
                    grad_round(cr, chip_h * 0.5f, mixc(C_TEAL, C_WHITE, 0.10f), C_TEAL, 0);
                    if (focus) stroke_round(inset(cr, -3, -3), chip_h * 0.5f + 3.0f, Col{1, 1, 1, 0.55f}, 2.0f);
                    text(cat.categories[i].label, cr, 25, true, true, C_DARK, Al::C, Va::M, 1);
                } else {
                    fill_round(cr, chip_h * 0.5f, focus ? C_PANEL2 : C_PANEL);
                    stroke_round(cr, chip_h * 0.5f, focus ? Col{0.36f, 0.47f, 0.66f, 1.0f} : C_STROKE, 1.5f);
                    if (cat.categories[i].special_owned) {
                        // small green dot for Owned chip
                        float tw = measure(cat.categories[i].label, 25, true, true);
                        float tx = cr.x + (cr.w - tw) * 0.5f;
                        fill_circle(tx - 12.0f, cr.y + cr.h * 0.5f, 5.0f, C_SUCCESS);
                    }
                    text(cat.categories[i].label, cr, 25, true, true, Col{0.82f, 0.87f, 0.93f, 1.0f}, Al::C, Va::M, 1);
                }
            }
            if (overflow) {
                if (scroll > 0.5f) grad_rect(rect(36.0f, 536.0f, 52.0f, 128.0f), C_BG, C_CLEAR, 0);
                float content_right = (x - chip_gap) - scroll;
                if (content_right > 828.0f) grad_rect(rect(828.0f - 52.0f, 536.0f, 52.0f, 128.0f), C_CLEAR, C_BG, 0);
            }
            rt->PopAxisAlignedClip();
        }

        // ---- content: owned summary or merchant grid ----
        std::string default_status;
        if (owned_cat) {
            // Owned summary panel
            R panel = rect(36.0f, 668.0f, 792.0f, 420.0f);
            grad_round(panel, 30.0f, mixc(C_TEAL, C_BG, 0.68f), C_PANEL, 2);
            stroke_round(panel, 30.0f, s.home_focus == 1 ? Col{0.0f, 0.82f, 0.71f, 0.85f} : C_STROKE, s.home_focus == 1 ? 3.0f : 2.0f);
            push_round_clip(panel, 30.0f);
            stroke_circle(panel.x + panel.w - 30.0f, panel.y + 20.0f, 150.0f, Col{1, 1, 1, 0.07f}, 3.0f);
            pop_clip();
            R mono = rect(panel.x + 36.0f, panel.y + 38.0f, 92.0f, 92.0f);
            fill_round(mono, 26.0f, C_TEAL);
            text("MY", mono, 42, true, true, C_DARK, Al::C, Va::M, 1);
            text("Your viBay garage", rect(panel.x + 150.0f, panel.y + 42.0f, 560.0f, 54.0f), 38, true, true, C_WHITE, Al::L, Va::M, 1);
            int owned_n = (int)s.owned.size();
            std::string cnt = owned_n == 0 ? "Nothing owned yet." : (std::to_string(owned_n) + (owned_n == 1 ? " item owned" : " items owned"));
            text(cnt, rect(panel.x + 152.0f, panel.y + 98.0f, 560.0f, 32.0f), 22, false, false, Col{0.75f, 0.92f, 0.89f, 1.0f}, Al::L, Va::M, 1);
            // list up to 3 owned items
            if (owned_n > 0) {
                int shown = 0;
                for (const auto& id : s.owned) {
                    const ProductDef* p = product_by_id(id);
                    if (!p) continue;
                    std::string nm = p->name;
                    float y = panel.y + 170.0f + shown * 52.0f;
                    fill_round(rect(panel.x + 36.0f, y, panel.w - 72.0f, 42.0f), 14.0f, Col{1, 1, 1, 0.06f});
                    const MerchantDef* m = merchant_by_id(cat, p->merchant);
                    fill_circle(panel.x + 58.0f, y + 21.0f, 7.0f, m ? m->color : C_TEAL);
                    text(nm, rect(panel.x + 78.0f, y, 480.0f, 42.0f), 21, false, false, C_TEXT, Al::L, Va::M, 1);
                    text(money(p->price), rect(panel.x + panel.w - 230.0f, y, 194.0f, 42.0f), 21, true, true, C_GOLD, Al::R, Va::M, 1);
                    if (++shown >= 3) break;
                }
            }
            float cta_y = panel.y + panel.h - 86.0f;
            pill("ENTER  " + std::string("\xE2\x80\xA2") + "  Open Owned", panel.x + 36.0f, cta_y, 22, true, false, C_WHITE, C_DARK, 26.0f, 54.0f);
            text("Vehicles, weapons and property you own", rect(panel.x + 330.0f, cta_y, 430.0f, 54.0f), 19, false, false,
                 Col{0.80f, 0.87f, 0.93f, 0.9f}, Al::L, Va::M, 1);
            default_status = "Owned items are stored in your viBay ledger";
        } else {
            std::vector<int> list = merchants_for_category(cat_idx);
            int n = (int)list.size();
            if (n == 0) {
                R panel = rect(36.0f, 668.0f, 792.0f, 260.0f);
                fill_round(panel, 28.0f, C_PANEL);
                stroke_round(panel, 28.0f, C_STROKE, 2.0f);
                text("No merchants in this category.", rect(panel.x, panel.y + 96.0f, panel.w, 44.0f), 28, true, true, C_TEXT, Al::C, Va::M, 1);
                text("Choose another category above.", rect(panel.x, panel.y + 146.0f, panel.w, 34.0f), 21, false, false, C_MUTED, Al::C, Va::M, 1);
            } else {
                int sel = clampi(s.home_merchant_idx, 0, n - 1);
                int rows = (n + 1) / 2;
                const int visible_rows = 3;
                int top = clampi(s.home_scroll_row, 0, std::max(0, rows - visible_rows));
                int sel_row = sel / 2;
                if (sel_row < top) top = sel_row;
                if (sel_row > top + visible_rows - 1) top = sel_row - (visible_rows - 1);
                top = clampi(top, 0, std::max(0, rows - visible_rows));
                float x0 = 36.0f, y0 = 668.0f, tw = 384.0f, th = 236.0f, gx = 22.0f, gy = 22.0f;
                for (int vr = 0; vr < visible_rows; ++vr) {
                    int row = top + vr;
                    if (row >= rows) break;
                    for (int col = 0; col < 2; ++col) {
                        int i = row * 2 + col;
                        if (i >= n) break;
                        const MerchantDef& m = cat.merchants[list[i]];
                        bool focused = (s.home_focus == 2 && i == sel);
                        R t = rect(x0 + col * (tw + gx), y0 + vr * (th + gy), tw, th);
                        if (focused) {
                            fill_round(t, 24.0f, mixc(C_PANEL2, m.color, 0.10f));
                            grad_round(rect(t.x + 2, t.y + 2, t.w - 4, 96.0f), 22.0f, fade(m.color, 0.20f), C_CLEAR, 1);
                        } else {
                            fill_round(t, 24.0f, C_PANEL);
                        }
                        stroke_round(t, 24.0f, focused ? C_TEAL : C_STROKE, focused ? 3.5f : 1.5f);
                        // monogram
                        monogram_tile(rect(t.x + 20.0f, t.y + 20.0f, 64.0f, 64.0f), 18.0f, m.color, m.monogram, 27);
                        // mini badge
                        if (m.sponsored) {
                            float bw = measure("SPONSORED", 13, true, false) + 20.0f;
                            pill("SPONSORED", t.r() - 20.0f - bw, t.y + 26.0f, 13, true, false, fade(C_GOLD, 0.18f), C_GOLD, 10.0f, 26.0f);
                        } else if (m.featured) {
                            float bw = measure("FEATURED", 13, true, false) + 20.0f;
                            pill("FEATURED", t.r() - 20.0f - bw, t.y + 26.0f, 13, true, false, fade(C_TEAL, 0.16f), C_TEAL, 10.0f, 26.0f);
                        }
                        text(m.name, rect(t.x + 20.0f, t.y + 92.0f, t.w - 40.0f, 38.0f), 26, true, true, C_TEXT, Al::L, Va::M, 1);
                        text(m.tagline, rect(t.x + 20.0f, t.y + 132.0f, t.w - 40.0f, 52.0f), 19, false, false, C_MUTED, Al::L, Va::T, 2);
                        text(merchant_counts_text(m), rect(t.x + 20.0f, t.y + 190.0f, t.w - 120.0f, 30.0f), 18, false, false,
                             Col{0.72f, 0.78f, 0.88f, 1.0f}, Al::L, Va::M, 1);
                        text("OPEN \xE2\x80\xBA", rect(t.r() - 118.0f, t.y + 190.0f, 98.0f, 30.0f), 17, true, false, focused ? C_WHITE : C_TEAL,
                             Al::R, Va::M, 1);
                    }
                }
                // scrollbar
                float track_y = 668.0f, track_h = 752.0f;
                fill_round(rect(840.0f, track_y, 6.0f, track_h), 3.0f, fade(C_PANEL2, 0.9f));
                if (rows > visible_rows) {
                    float thumb_h = std::max(70.0f, track_h * (float)visible_rows / (float)rows);
                    float max_top = (float)(rows - visible_rows);
                    float ty = track_y + (track_h - thumb_h) * (max_top > 0 ? (float)top / max_top : 0.0f);
                    fill_round(rect(840.0f, ty, 6.0f, thumb_h), 3.0f, C_TEAL);
                }
                int first = top * 2 + 1;
                int last = std::min(n, (top + visible_rows) * 2);
                default_status = std::to_string(n) + " merchants " + std::string("\xE2\x80\xA2") + " showing " + std::to_string(first) + "-" +
                                 std::to_string(last);
            }
        }
        draw_footer(s, default_status, home_hints());
    }

    // ==================================================================
    // Product row (shared by Merchant + Owned)
    // ==================================================================
    std::string product_meta_line(const ProductDef& p) const {
        std::string bullet = " " + std::string("\xE2\x80\xA2") + " ";
        if (p.kind == "vehicle") {
            return title_case(p.tab_label.empty() ? p.tab : p.tab_label) + bullet + title_case(p.body_class.empty() ? p.category : p.body_class);
        }
        if (p.kind == "weapon") {
            std::string s = title_case(p.tab_label.empty() ? p.tab : p.tab_label);
            if (p.default_ammo > 0) s += bullet + std::to_string(p.default_ammo) + " rounds";
            return s;
        }
        if (p.kind == "armor") return "Ammo & Armor" + bullet + "6 body zones";
        if (p.kind == "property") {
            std::string s = title_case(p.category);
            s += bullet + (p.poi_verified ? "POI verified" : "Planned location");
            return s;
        }
        return title_case(p.category);
    }

    void draw_third_line(const ProductDef& p, bool owned, float x, float y, float w) {
        if (p.kind == "vehicle") {
            if (p.in_game_tested)
                pill("IN-GAME TESTED", x, y, 14, true, false, fade(C_SUCCESS, 0.15f), C_SUCCESS, 12.0f, 30.0f);
            else if (p.binary_verified)
                pill("BINARY VERIFIED", x, y, 14, true, false, fade(C_TEAL, 0.15f), C_TEAL, 12.0f, 30.0f);
            else
                pill("CATALOG VERIFIED", x, y, 14, true, false, C_PANEL2, Col{0.67f, 0.74f, 0.85f, 1.0f}, 12.0f, 30.0f);
        } else if (p.kind == "weapon") {
            std::string t;
            if (owned) {
                t = p.ammo_qty > 0 ? std::string("In your inventory ") + "\xE2\x80\xA2" + " ammo pack available"
                                   : std::string("In your inventory ") + "\xE2\x80\xA2" + " melee, no ammo needed";
            } else {
                t = p.default_ammo > 0 ? std::to_string(p.default_ammo) + " rounds included on first grant" : "Melee weapon " + std::string("\xE2\x80\xA2") + " no ammo";
            }
            text(t, rect(x, y, w, 30.0f), 17, false, false, Col{0.66f, 0.73f, 0.84f, 1.0f}, Al::L, Va::M, 1);
        } else if (p.kind == "armor") {
            text("Refills all 6 armor zones to max", rect(x, y, w, 30.0f), 17, false, false, Col{0.66f, 0.73f, 0.84f, 1.0f}, Al::L,
                 Va::M, 1);
        } else if (p.kind == "property") {
            if (p.roadmap)
                pill("ROADMAP", x, y, 14, true, false, fade(C_PINK, 0.16f), C_PINK, 12.0f, 30.0f);
            else
                pill("LEDGER OWNERSHIP", x, y, 14, true, false, fade(C_GOLD, 0.16f), C_GOLD, 12.0f, 30.0f);
        }
    }

    void draw_product_row(R r, const ProductDef& p, const MerchantDef& m, bool selected, bool owned) {
        if (selected) {
            fill_round(r, 22.0f, mixc(C_PANEL2, m.color, 0.07f));
            stroke_round(r, 22.0f, C_TEAL, 3.0f);
            fill_round(rect(r.x + 10.0f, r.y + 26.0f, 6.0f, r.h - 52.0f), 3.0f, C_TEAL);
        } else {
            fill_round(r, 22.0f, C_PANEL);
            stroke_round(r, 22.0f, C_STROKE, 1.5f);
        }
        // thumb
        R th = rect(r.x + 28.0f, r.y + 18.0f, 232.0f, 164.0f);
        draw_product_art(p, m, th, 18.0f, false);
        // text column
        float tx = r.x + 28.0f + 232.0f + 22.0f;
        float rw = 150.0f;
        float rx = r.r() - 22.0f;  // right edge for right block
        float tw = (rx - rw - 14.0f) - tx;
        text(p.name, rect(tx, r.y + 26.0f, tw, 40.0f), 28, true, true, C_TEXT, Al::L, Va::M, 1);
        text(product_meta_line(p), rect(tx, r.y + 72.0f, tw, 30.0f), 19, false, false, C_MUTED, Al::L, Va::M, 1);
        draw_third_line(p, owned, tx, r.y + 110.0f, tw);
        // right block: price
        text(money(p.price), rect(rx - 190.0f, r.y + 24.0f, 190.0f, 44.0f), 30, true, true, C_GOLD, Al::R, Va::M, 1);
        // state pill
        std::string label;
        Col bg = C_PANEL2, fg = Col{0.75f, 0.81f, 0.90f, 1.0f};
        if (p.kind == "armor") {
            label = "ARMOR";
            bg = fade(C_TEAL, 0.15f);
            fg = C_TEAL;
        } else if (owned) {
            label = "OWNED";
            bg = fade(C_SUCCESS, 0.16f);
            fg = C_SUCCESS;
        } else if (p.kind == "vehicle") {
            label = "FOR SALE";
            bg = fade(C_TEAL, 0.13f);
            fg = C_TEAL;
        } else if (p.kind == "weapon") {
            label = "WEAPON";
            bg = fade(C_TEAL, 0.13f);
            fg = C_TEAL;
        } else if (p.kind == "property") {
            if (p.roadmap) {
                label = "ROADMAP";
                bg = fade(C_PINK, 0.16f);
                fg = C_PINK;
            } else {
                label = "LEDGER";
                bg = fade(C_GOLD, 0.15f);
                fg = C_GOLD;
            }
        }
        float pw = measure(label, 15, true, false) + 26.0f;
        pill(label, rx - pw, r.y + 82.0f, 15, true, false, bg, fg, 13.0f, 34.0f);
        // sub info under pill
        std::string sub;
        if (p.kind == "weapon") {
            if (p.ammo_qty > 0) sub = "Ammo pack " + money(p.ammo_price);
            else sub = "No ammo";
        } else if (p.kind == "vehicle") {
            sub = p.body_class == "air" ? "Airport access" : (p.body_class == "sea" ? "Water delivery" : "Instant delivery");
        } else if (p.kind == "property") {
            sub = p.roadmap ? "Ledger only" : "Per-save ledger";
        } else if (p.kind == "armor") {
            sub = "6 zones";
        }
        if (!sub.empty()) {
            text(sub, rect(rx - 200.0f, r.y + 126.0f, 200.0f, 28.0f), 16, false, false, C_MUTED, Al::R, Va::M, 1);
        }
    }

    // ==================================================================
    // Product filtering
    // ==================================================================
    bool search_match(const ProductDef& p, const MerchantDef& m, const std::string& q) const {
        if (q.empty()) return true;
        std::string hay = lower_ascii(p.name + " " + p.model + " " + p.id + " " + p.category + " " + p.tab + " " +
                                      p.tab_label + " " + p.merchant + " " + m.name + " " + m.analog + " " +
                                      p.body_class + " " + p.kind);
        return hay.find(q) != std::string::npos;
    }

    std::vector<int> products_for_merchant(const MerchantDef& m, int tab_idx, bool search_active,
                                           const std::string& query) const {
        std::vector<int> out;
        std::string tab_id;
        bool search_tab = false;
        std::string q = lower_ascii(query);
        bool do_search = search_active && !q.empty();
        if (tab_idx >= (int)m.tabs.size()) {
            search_tab = true;
        } else {
            tab_id = m.tabs[clampi(tab_idx, 0, (int)m.tabs.size() - 1)].id;
        }
        for (int i = 0; i < (int)cat.products.size(); ++i) {
            const ProductDef& p = cat.products[i];
            if (p.merchant != m.id) continue;
            if (do_search) {
                if (!search_match(p, m, q)) continue;
            } else if (!search_tab && tab_id != "all" && p.tab != tab_id) {
                continue;
            }
            out.push_back(i);
        }
        return out;
    }

    std::vector<int> owned_products(int tab_idx, const std::set<std::string>& owned) const {
        std::vector<int> out;
        for (int i = 0; i < (int)cat.products.size(); ++i) {
            const ProductDef& p = cat.products[i];
            if (p.kind == "armor") continue;
            if (!owned.count(p.id)) continue;
            if (tab_idx == 1 && p.kind != "vehicle") continue;
            if (tab_idx == 2 && p.kind != "weapon") continue;
            if (tab_idx == 3 && p.kind != "property") continue;
            out.push_back(i);
        }
        return out;
    }

    // ==================================================================
    // MERCHANT
    // ==================================================================
    void draw_top_header_gradient(Col color) {
        grad_rect(rect(0, 0, 864.0f, 204.0f), fade(mixc(color, C_BG, 0.30f), 0.90f), fade(C_BG, 0.0f), 1);
    }

    void draw_header_row(const VibayUiState& s, const std::string& title, Col color, const std::string& mono,
                         const std::string& subline, const std::string& badge, bool badge_sponsored) {
        draw_top_header_gradient(color);
        // row A: back pill + wallet
        R back = rect(36.0f, 24.0f, 112.0f, 46.0f);
        fill_round(back, 23.0f, Col{0.09f, 0.12f, 0.18f, 0.86f});
        stroke_round(back, 23.0f, C_STROKE, 1.5f);
        text("BACK", back, 17, true, false, Col{0.82f, 0.87f, 0.93f, 1.0f}, Al::C, Va::M, 1);
        draw_wallet_pill(rect(828.0f - 212.0f, 24.0f, 212.0f, 46.0f), s.wallet, 23, 15);
        // row B: monogram + title + subline
        monogram_tile(rect(36.0f, 86.0f, 72.0f, 72.0f), 20.0f, color, mono, 30);
        text(title, rect(124.0f, 82.0f, 704.0f, 50.0f), 38, true, true, C_WHITE, Al::L, Va::M, 1);
        float sx = 126.0f;
        float sw = measure(subline, 21, false, false);
        text(subline, rect(sx, 134.0f, sw + 8.0f, 30.0f), 21, false, false, Col{0.72f, 0.79f, 0.88f, 1.0f}, Al::L, Va::M, 1);
        sx += sw + 14.0f;
        if (!badge.empty()) {
            if (badge_sponsored)
                pill(badge, sx, 133.0f, 14, true, false, C_GOLD, C_DARK, 12.0f, 30.0f);
            else
                pill(badge, sx, 133.0f, 14, true, false, Col{1, 1, 1, 0.16f}, C_WHITE, 12.0f, 30.0f, Col{1, 1, 1, 0.25f}, 1.0f);
        }
    }

    void draw_chip_tabs(const std::vector<std::string>& labels, int active, float y, bool active_is_search, int* out_rect_count = nullptr) {
        const float x_left = 36.0f, x_right = 828.0f, h = 62.0f, padx = 24.0f, gap = 10.0f;
        int n = (int)labels.size();
        if (n == 0) return;
        active = clampi(active, 0, n - 1);
        std::vector<float> ws(n, 0), xs(n, 0);
        float x = 36.0f;
        for (int i = 0; i < n; ++i) {
            ws[i] = measure(labels[i], 22, true, true) + padx * 2.0f;
            xs[i] = x;
            x += ws[i] + gap;
        }
        float total = x - gap - x_left;
        float scroll = 0.0f;
        float sel_l = xs[active], sel_r = xs[active] + ws[active];
        if (sel_r > x_right) scroll = sel_r - x_right;
        if (sel_l - scroll < x_left) scroll = sel_l - x_left;
        if (scroll < 0) scroll = 0;
        float max_scroll = std::max(0.0f, total - (x_right - x_left));
        if (scroll > max_scroll) scroll = max_scroll;
        if (out_rect_count) *out_rect_count = n;
        rt->PushAxisAlignedClip(d2r(rect(30.0f, y - 8.0f, 798.0f, h + 16.0f)), D2D1_ANTIALIAS_MODE_ALIASED);
        for (int i = 0; i < n; ++i) {
            R cr = rect(xs[i] - scroll, y, ws[i], h);
            bool sel = (i == active);
            bool is_search = active_is_search && i == n - 1;
            if (sel) {
                if (is_search) {
                    fill_round(cr, h * 0.5f, C_PANEL2);
                    stroke_round(cr, h * 0.5f, C_TEAL, 2.5f);
                    text(labels[i], cr, 22, true, true, C_TEAL, Al::C, Va::M, 1);
                } else {
                    grad_round(cr, h * 0.5f, mixc(C_TEAL, C_WHITE, 0.10f), C_TEAL, 0);
                    text(labels[i], cr, 22, true, true, C_DARK, Al::C, Va::M, 1);
                }
            } else {
                fill_round(cr, h * 0.5f, is_search ? C_PANEL : C_PANEL2);
                stroke_round(cr, h * 0.5f, is_search ? fade(C_TEAL, 0.55f) : C_STROKE, 1.5f);
                text(labels[i], cr, 22, true, true, is_search ? C_TEAL : Col{0.82f, 0.87f, 0.93f, 1.0f}, Al::C, Va::M, 1);
            }
        }
        if (total > (x_right - x_left)) {
            if (scroll > 0.5f) grad_rect(rect(30.0f, y - 8.0f, 62.0f, h + 16.0f), C_BG, C_CLEAR, 0);
            float content_right = (x - gap) - scroll;
            if (content_right > x_right) grad_rect(rect(x_right - 58.0f, y - 8.0f, 58.0f, h + 16.0f), C_CLEAR, C_BG, 0);
        }
        rt->PopAxisAlignedClip();
    }

    void draw_subbar(const std::string& left, int first, int last, int total) {
        text(left, rect(36.0f, 304.0f, 520.0f, 40.0f), 20, false, false, C_MUTED, Al::L, Va::M, 1);
        // progress bar on the right
        float bx = 600.0f, bw = 228.0f, by = 322.0f, bh = 6.0f;
        fill_round(rect(bx, by, bw, bh), 3.0f, C_PANEL2);
        if (total > 0) {
            float f0 = (float)(first - 1) / total;
            float f1 = (float)last / total;
            float x0 = bx + bw * clampf(f0, 0, 1);
            float x1 = bx + bw * clampf(f1, 0, 1);
            if (x1 - x0 < 8.0f) x1 = std::min(bx + bw, x0 + 8.0f);
            fill_round(rect(x0, by, x1 - x0, bh), 3.0f, C_TEAL);
        }
    }

    void draw_merchant(const VibayUiState& s) {
        const MerchantDef* mp = merchant_by_id(cat, s.merchant_id);
        if (!mp) {
            draw_home(s);
            return;
        }
        const MerchantDef& m = *mp;
        int tab_count = (int)m.tabs.size();
        int sel_tab = clampi(s.merchant_tab_idx, 0, tab_count);  // tab_count == Search chip
        bool on_search_chip = (sel_tab >= tab_count);
        std::string badge = m.sponsored ? "SPONSORED" : (m.featured ? "FEATURED" : (m.featured_badge.empty() ? "" : m.featured_badge));
        if (badge.empty() && m.featured_badge.size()) badge = m.featured_badge;
        draw_header_row(s, m.name, m.color, m.monogram, merchant_counts_text(m), badge, m.sponsored || badge == "SPONSORED");

        // tabs
        std::vector<std::string> labels;
        labels.reserve(tab_count + 1);
        for (const auto& t : m.tabs) labels.push_back(t.label);
        labels.push_back("Search");
        draw_chip_tabs(labels, sel_tab, 212.0f, true);

        // list
        std::vector<int> list = products_for_merchant(m, sel_tab, s.search_active, s.search_query);
        int n = (int)list.size();
        int row = n > 0 ? clampi(s.merchant_row_idx, 0, n - 1) : 0;
        const int visible = 5;
        int top = clampi(s.merchant_scroll, 0, std::max(0, n - visible));
        if (row < top) top = row;
        if (row > top + visible - 1) top = row - (visible - 1);
        top = clampi(top, 0, std::max(0, n - visible));

        std::string subleft;
        if (s.search_active && !s.search_query.empty()) {
            subleft = "Search \"" + s.search_query + "\" " + std::string("\xE2\x80\x94") + " " + std::to_string(n) + " of " +
                      std::to_string(m.product_count) + " items";
        } else if (on_search_chip && !s.search_active) {
            subleft = "Press ENTER to search " + m.name;
        } else if (n > 0) {
            subleft = "Showing " + std::to_string(top + 1) + "-" + std::to_string(std::min(n, top + visible)) + " of " + std::to_string(n);
        } else {
            subleft = "No items";
        }
        draw_subbar(subleft, n > 0 ? top + 1 : 0, std::min(n, top + visible), n);

        const float ly = 360.0f, rh = 200.0f, rgap = 14.0f, lh = 1056.0f;
        if (n == 0) {
            R panel = rect(36.0f, ly, 792.0f, 320.0f);
            fill_round(panel, 28.0f, C_PANEL);
            stroke_round(panel, 28.0f, C_STROKE, 2.0f);
            std::string title = (s.search_active && !s.search_query.empty()) ? ("No matches for \"" + s.search_query + "\".") : "Nothing here yet.";
            text(title, rect(panel.x, panel.y + 100.0f, panel.w, 46.0f), 30, true, true, C_TEXT, Al::C, Va::M, 1);
            text(s.search_active ? "Press BACK to clear search." : "Try another tab.", rect(panel.x, panel.y + 152.0f, panel.w, 36.0f), 22, false, false,
                 C_MUTED, Al::C, Va::M, 1);
        } else {
            rt->PushAxisAlignedClip(d2r(rect(30.0f, ly - 4.0f, 810.0f, lh + 8.0f)), D2D1_ANTIALIAS_MODE_ALIASED);
            for (int vr = 0; vr < visible; ++vr) {
                int i = top + vr;
                if (i >= n) break;
                const ProductDef& p = cat.products[list[i]];
                const MerchantDef* pm = merchant_by_id(cat, p.merchant);
                R rr = rect(36.0f, ly + vr * (rh + rgap), 792.0f, rh);
                bool selected = (i == row) && s.screen == VibayScreen::Merchant && !s.show_confirm;
                draw_product_row(rr, p, pm ? *pm : m, selected, is_owned(s, p));
            }
            rt->PopAxisAlignedClip();
            // scrollbar
            float sb_y = ly, sb_h = lh;
            fill_round(rect(840.0f, sb_y, 6.0f, sb_h), 3.0f, fade(C_PANEL2, 0.9f));
            if (n > visible) {
                float thumb_h = std::max(70.0f, sb_h * (float)visible / (float)n);
                float ty = sb_y + (sb_h - thumb_h) * ((float)top / (float)(n - visible));
                fill_round(rect(840.0f, ty, 6.0f, thumb_h), 3.0f, C_TEAL);
            }
        }
        draw_footer(s, "Secure checkout " + std::string("\xE2\x80\xA2") + " prices in cash", merchant_hints());
    }

    // ==================================================================
    // Product offer resolution
    // ==================================================================
    struct Offer {
        bool valid = false;
        bool insufficient = false;
        int64_t need = 0;
        std::string kind;
        int64_t price = 0;
        int quantity = 0;
        std::string button_label;
        std::string warning;
        std::string price_note;
    };

    Offer resolve_offer(const VibayUiState& s, const ProductDef& p) const {
        Offer o;
        bool owned = is_owned(s, p);
        std::string bullet = " " + std::string("\xE2\x80\xA2") + " ";
        if (p.kind == "vehicle" || p.kind == "property") {
            if (owned) return o;
            o.valid = true;
            o.kind = p.kind;
            o.price = p.price;
            o.quantity = 1;
            if (p.kind == "vehicle") {
                o.button_label = "ENTER   Buy now \xE2\x80\x94 " + money(p.price);
                o.warning = p.body_class == "air"
                                ? "Aircraft will be delivered immediately and marked as owned. Airport restricted-area incidents are suppressed while flying an owned aircraft."
                                : (p.body_class == "sea"
                                       ? "Watercraft will be delivered in front of you \xE2\x80\x94 best purchased near water. It will be marked as owned."
                                       : "Vehicle will be delivered immediately and marked as owned. No wanted level for driving it.");
            } else {
                o.button_label = "ENTER   Buy property \xE2\x80\x94 " + money(p.price);
                o.warning = "viBay ledger purchase \xE2\x80\x94 recorded in your save. In-game property ownership is not simulated.";
                o.price_note = "Ledger purchase " + bullet + " recorded in your viBay save";
            }
        } else if (p.kind == "weapon") {
            if (owned) {
                if (p.ammo_qty <= 0 || p.ammo_price <= 0) return o;
                o.valid = true;
                o.kind = "ammo";
                o.price = p.ammo_price;
                o.quantity = p.ammo_qty;
                o.button_label = "ENTER   Buy ammo \xE2\x80\x94 " + money(p.ammo_price);
                o.warning = "Ammo pack adds " + std::to_string(p.ammo_qty) + " rounds to your owned " + p.name + ".";
                o.price_note = "Consumable " + bullet + " added to your inventory";
            } else {
                o.valid = true;
                o.kind = "weapon";
                o.price = p.price;
                o.quantity = p.default_ammo > 0 ? p.default_ammo : 1;
                o.button_label = "ENTER   Buy weapon \xE2\x80\x94 " + money(p.price);
                if (p.tab == "melee") {
                    o.warning = "Melee weapon is added to your inventory. Carry limits apply; the payment is refunded automatically if the grant fails.";
                    o.price_note = "Delivered to your weapon inventory " + bullet + " ready to use";
                } else {
                    o.warning = "Weapon is added to your inventory and fills its carry slot. Initial grant includes " +
                                std::to_string(p.default_ammo) + " rounds. Carry limits apply.";
                    o.price_note = "Delivered to your weapon inventory " + bullet + " ready to use";
                }
            }
        } else if (p.kind == "armor") {
            if (s.armor_full) return o;
            o.valid = true;
            o.kind = "armor";
            o.price = p.price;
            o.quantity = 1;
            o.button_label = "ENTER   Buy armor \xE2\x80\x94 " + money(p.price);
            o.warning = "Refills all 6 body armor zones to max. Requires a body armor garment equipped; rejected with no charge when no body armor is worn or armor is already full.";
            o.price_note = "Consumable " + bullet + " 6 body armor zones refilled";
        }
        if (o.valid && s.wallet >= 0 && s.wallet < o.price) {
            o.insufficient = true;
            o.need = o.price - s.wallet;
        }
        return o;
    }

    std::string product_note(const VibayUiState& s, const ProductDef& p) const {
        bool owned = is_owned(s, p);
        std::string bullet = " " + std::string("\xE2\x80\xA2") + " ";
        if (p.kind == "vehicle") {
            std::string note;
            std::string verif = p.in_game_tested
                                    ? "In-game tested on GTA VI 1.0.2.1."
                                    : (p.binary_verified ? "Binary-verified model in the 1.0.2.1 executable."
                                                         : "Catalog-verified 1.0.2.1 model; streamed on first purchase.");
            if (p.is_aircraft) {
                note = "Owned aircraft: airport restricted-area incidents are suppressed while you are inside Vice City International Airport (LAW::_DISABLE_INCIDENTS_THIS_FRAME while in the owned aircraft inside the airport bounds). " + verif;
            } else if (p.body_class == "sea") {
                note = "Boats and watercraft are delivered 7 m in front of you " + std::string("\xE2\x80\x94") + " best purchased near water. Owned watercraft are marked non-stolen. " + verif;
            } else if (p.body_class == "bike") {
                note = "Delivered to your location and marked as owned " + std::string("\xE2\x80\x94") + " no wanted level for riding a vehicle you bought. " + verif;
            } else {
                note = "Delivered to your location and marked as owned " + std::string("\xE2\x80\x94") + " no wanted level for driving a vehicle you bought. " + verif;
            }
            return note;
        }
        if (p.kind == "weapon") {
            if (owned) {
                if (p.ammo_qty > 0)
                    return "OWNED " + std::string("\xE2\x80\x94") + " this weapon is in your inventory. Buy an ammo pack (" + std::to_string(p.ammo_qty) +
                           " rounds) for " + money(p.ammo_price) + ". The pack adds up to " + std::to_string(p.ammo_qty) +
                           " rounds to the owned weapon, capped at the game's reserve limit.";
                return "OWNED " + std::string("\xE2\x80\x94") + " melee weapon in your inventory. Melee weapons do not use ammunition.";
            }
            if (p.tab == "melee")
                return "Melee weapon added to your weapon inventory on purchase. Carry limits: 2 longarms, 2 shortarms and 1 class-1 weapon. On grant failure the payment is refunded automatically.";
            return "Added to your weapon inventory (fills its carry slot). First grant includes " + std::to_string(p.default_ammo) +
                   " rounds. Carry limits: 2 longarms, 2 shortarms and 1 class-1 weapon. On grant failure the payment is refunded automatically.";
        }
        if (p.kind == "armor") {
            return std::string("Refills all 6 body armor zones to max (head, torso, arms, legs). GTA VI body armor lives in equipped wardrobe armor garments; this refill requires a body armor garment to be equipped, and is rejected with no charge when none is worn or armor is already full.") +
                   (s.armor_full ? " Your armor is currently full." : "");
        }
        if (p.kind == "property") {
            std::string note = "viBay ledger ownership. In-game property ownership is not simulated; viBay records this purchase in your save (ViBayLedger blob, per story save).";
            if (p.roadmap) note += " Planned business " + std::string("\xE2\x80\x94") + " ledger purchase only.";
            if (p.poi_verified) note += " Named location verified in the GTA VI world POI catalog.";
            return note;
        }
        return "";
    }

    void info_row(float x, float y, float w, const std::string& label, const std::string& value, bool separator) {
        text(label, rect(x, y, 178.0f, 40.0f), 20, false, false, C_MUTED, Al::L, Va::M, 1);
        text(value, rect(x + 190.0f, y, w - 190.0f, 40.0f), 22, false, true, C_TEXT, Al::L, Va::M, 1);
        if (separator) hline(x, x + w, y + 46.0f, fade(C_STROKE, 0.7f), 1.2f);
    }

    void draw_detail(const VibayUiState& s) {
        const ProductDef* pp = product_by_id(s.product_id);
        if (!pp) {
            draw_home(s);
            return;
        }
        const ProductDef& p = *pp;
        const MerchantDef* mp = merchant_by_id(cat, p.merchant);
        const MerchantDef& m = mp ? *mp : cat.merchants[0];
        bool owned = is_owned(s, p);
        Offer offer = resolve_offer(s, p);
        bool processing = s.busy && (s.pending_id.empty() || s.pending_id == p.id);

        // ---- hero ----
        R hero = rect(24.0f, 24.0f, 816.0f, 452.0f);
        draw_product_art(p, m, hero, 30.0f, true);
        // back pill overlay
        R back = rect(48.0f, 48.0f, 112.0f, 46.0f);
        fill_round(back, 23.0f, Col{0.035f, 0.05f, 0.08f, 0.74f});
        stroke_round(back, 23.0f, Col{1, 1, 1, 0.20f}, 1.5f);
        text("BACK", back, 17, true, false, C_WHITE, Al::C, Va::M, 1);
        // state pill overlay
        {
            std::string st; Col bg = C_PANEL2, fg = C_WHITE;
            if (p.kind == "armor") {
                st = s.armor_full ? "ARMOR FULL" : "SERVICE";
                bg = s.armor_full ? fade(C_GOLD, 0.9f) : fade(C_TEAL, 0.9f);
                fg = C_DARK;
            } else if (owned) {
                st = "OWNED";
                bg = C_SUCCESS;
                fg = C_DARK;
            } else if (p.kind == "vehicle") {
                st = "FOR SALE";
                bg = fade(C_TEAL, 0.92f);
                fg = C_DARK;
            } else if (p.kind == "weapon") {
                st = "FOR SALE";
                bg = fade(C_TEAL, 0.92f);
                fg = C_DARK;
            } else if (p.roadmap) {
                st = "ROADMAP";
                bg = C_PINK;
                fg = C_DARK;
            } else {
                st = "LEDGER";
                bg = C_GOLD;
                fg = C_DARK;
            }
            float pw = measure(st, 17, true, false) + 34.0f;
            pill(st, hero.r() - 24.0f - pw, 48.0f, 17, true, false, bg, fg, 17.0f, 42.0f);
        }
        // merchant chip bottom-left of hero
        if (true) {
            std::string mlabel = m.name;
            float mw = measure(mlabel, 20, true, false) + 66.0f;
            R chip = rect(48.0f, hero.b() - 76.0f, mw, 50.0f);
            fill_round(chip, 25.0f, Col{0.035f, 0.05f, 0.08f, 0.74f});
            stroke_round(chip, 25.0f, Col{1, 1, 1, 0.16f}, 1.5f);
            monogram_tile(rect(chip.x + 7.0f, chip.y + 7.0f, 36.0f, 36.0f), 12.0f, m.color, m.monogram, 15);
            text(mlabel, rect(chip.x + 52.0f, chip.y, chip.w - 62.0f, chip.h), 20, true, false, C_WHITE, Al::L, Va::M, 1);
        }

        // ---- title ----
        text(p.name, rect(36.0f, 492.0f, 792.0f, 102.0f), 42, true, true, C_TEXT, Al::L, Va::T, 2);

        // ---- chips ----
        {
            struct Chip { std::string t; Col bg, fg; Col sc; float sw; };
            std::vector<Chip> chips;
            chips.push_back({m.name, fade(m.color, 0.24f), C_MIX_WHITE(m.color), fade(m.color, 0.55f), 1.2f});
            chips.push_back({title_case(p.tab_label.empty() ? p.tab : p.tab_label), C_PANEL2, Col{0.85f, 0.90f, 0.96f, 1.0f}, C_STROKE, 1.2f});
            if (p.kind == "vehicle") {
                chips.push_back({title_case(p.body_class), C_PANEL2, Col{0.85f, 0.90f, 0.96f, 1.0f}, C_STROKE, 1.2f});
                if (p.is_aircraft) chips.push_back({"AIRPORT ACCESS", fade(C_TEAL, 0.16f), C_TEAL, fade(C_TEAL, 0.45f), 1.2f});
            }
            if (p.kind == "vehicle") {
                if (p.in_game_tested) chips.push_back({"IN-GAME TESTED", fade(C_SUCCESS, 0.15f), C_SUCCESS, fade(C_SUCCESS, 0.4f), 1.2f});
                else if (p.binary_verified) chips.push_back({"VERIFIED", fade(C_TEAL, 0.15f), C_TEAL, fade(C_TEAL, 0.4f), 1.2f});
                else chips.push_back({"CATALOG VERIFIED", C_PANEL2, C_MUTED, C_STROKE, 1.2f});
            } else if (p.kind == "weapon") {
                if (owned) {
                    chips.push_back({"OWNED", fade(C_SUCCESS, 0.15f), C_SUCCESS, fade(C_SUCCESS, 0.4f), 1.2f});
                    if (p.ammo_qty > 0) chips.push_back({"AMMO PACK", fade(C_TEAL, 0.15f), C_TEAL, fade(C_TEAL, 0.4f), 1.2f});
                } else {
                    chips.push_back({"GRANT VERIFIED", fade(C_TEAL, 0.15f), C_TEAL, fade(C_TEAL, 0.4f), 1.2f});
                }
            } else if (p.kind == "property") {
                if (p.roadmap) chips.push_back({"ROADMAP", fade(C_PINK, 0.16f), C_PINK, fade(C_PINK, 0.45f), 1.2f});
                chips.push_back({"LEDGER OWNERSHIP", fade(C_GOLD, 0.16f), C_GOLD, fade(C_GOLD, 0.45f), 1.2f});
            } else if (p.kind == "armor") {
                chips.push_back({"6-ZONE REFILL", fade(C_TEAL, 0.15f), C_TEAL, fade(C_TEAL, 0.4f), 1.2f});
            }
            float cx = 36.0f, cy = 604.0f;
            for (const auto& c : chips) {
                float cw = measure(c.t, 17, true, false) + 28.0f;
                if (cx + cw > 828.0f) {
                    cx = 36.0f;
                    cy += 46.0f;
                    if (cy > 700.0f) break;
                }
                R cr = rect(cx, cy, cw, 38.0f);
                fill_round(cr, 19.0f, c.bg);
                stroke_round(cr, 19.0f, c.sc, c.sw);
                text(c.t, cr, 17, true, false, c.fg, Al::C, Va::M, 1);
                cx += cw + 10.0f;
            }
        }

        // ---- info panel ----
        R info = rect(36.0f, 712.0f, 792.0f, 448.0f);
        fill_round(info, 28.0f, C_PANEL);
        stroke_round(info, 28.0f, C_STROKE, 1.5f);
        text("DETAILS", rect(info.x + 30.0f, info.y + 20.0f, 200.0f, 26.0f), 15, true, false, C_TEAL, Al::L, Va::M, 1);
        float ix = info.x + 30.0f, iw = info.w - 60.0f, iy = info.y + 56.0f;
        std::string bullet = " " + std::string("\xE2\x80\xA2") + " ";
        if (p.kind == "vehicle") {
            info_row(ix, iy, iw, "Category", title_case(p.tab_label.empty() ? p.tab : p.tab_label), true);
            info_row(ix, iy + 52.0f, iw, "Class", title_case(p.body_class), true);
            info_row(ix, iy + 104.0f, iw, "Delivery", "Delivered to your location", false);
        } else if (p.kind == "weapon") {
            info_row(ix, iy, iw, "Category", title_case(p.tab_label.empty() ? p.tab : p.tab_label), true);
            info_row(ix, iy + 52.0f, iw, "Includes",
                     p.tab == "melee" ? std::string("Melee weapon " + bullet + " no ammo required")
                                      : (p.default_ammo > 0 ? std::to_string(p.default_ammo) + " rounds on first grant" : std::string("No ammunition")),
                     true);
            info_row(ix, iy + 104.0f, iw, "Ammo pack", p.ammo_qty > 0 ? std::to_string(p.ammo_qty) + " rounds " + std::string("\xE2\x80\x94") + " " + money(p.ammo_price) : "None", false);
        } else if (p.kind == "armor") {
            info_row(ix, iy, iw, "Service", "Full 6-zone body armor refill", true);
            info_row(ix, iy + 52.0f, iw, "Coverage", "Head, torso, arms and legs", true);
            info_row(ix, iy + 104.0f, iw, "Availability", s.armor_full ? "Armor already full" : "Available now", false);
        } else if (p.kind == "property") {
            info_row(ix, iy, iw, "Type", title_case(p.category), true);
            info_row(ix, iy + 52.0f, iw, "Location", p.poi_verified ? "Verified GTA VI location" : "Planned location (no POI)", true);
            std::string coords = p.has_coords ? (std::to_string((int)std::lround(p.cx)) + ", " + std::to_string((int)std::lround(p.cy)) + ", " +
                                                 std::to_string((int)std::lround(p.cz)))
                                              : (p.poi_verified ? "POI verified in world catalog" : "Not mapped");
            info_row(ix, iy + 104.0f, iw, "Coordinates", coords, false);
        }
        // note box
        R note = rect(info.x + 24.0f, info.y + 244.0f, info.w - 48.0f, info.h - 268.0f);
        fill_round(note, 20.0f, C_PANEL2);
        stroke_round(note, 20.0f, fade(C_STROKE, 0.8f), 1.2f);
        text(product_note(s, p), rect(note.x + 22.0f, note.y + 16.0f, note.w - 44.0f, note.h - 32.0f), 20, false, false,
             Col{0.80f, 0.86f, 0.93f, 1.0f}, Al::L, Va::T, 4);

        // ---- price / action ----
        // The big price is the amount that ENTER will charge: ammo pack price for an owned
        // weapon, otherwise the product price.
        bool price_is_offer = offer.valid && offer.kind == "ammo";
        int64_t shown_price = price_is_offer ? offer.price : p.price;
        std::string price_label = price_is_offer ? "AMMO PACK PRICE" : "PRICE";
        text(price_label, rect(36.0f, 1172.0f, 260.0f, 24.0f), 15, true, false, C_MUTED, Al::L, Va::M, 1);
        text(money(shown_price), rect(36.0f, 1192.0f, 380.0f, 68.0f), 54, true, true, C_GOLD, Al::L, Va::M, 1);
        // wallet lines (right)
        {
            std::string l1, l2;
            if (s.wallet < 0) {
                l1 = "Wallet balance unavailable";
                l2 = "Purchase will be validated by the store";
            } else if (offer.valid && !offer.insufficient) {
                l1 = "Wallet " + money(s.wallet) + "  \xE2\x86\x92  " + money(s.wallet - offer.price) + " after purchase";
                l2 = "Cash on hand " + std::string("\xE2\x80\xA2") + " instant checkout";
            } else if (offer.valid && offer.insufficient) {
                l1 = "Wallet " + money(s.wallet) + "  \xE2\x80\xA2  short by " + money(offer.need);
                l2 = "Add cash or choose another item";
            } else if (owned) {
                l1 = "Wallet " + money(s.wallet);
                l2 = "Already owned " + std::string("\xE2\x80\xA2") + " no payment due";
            } else if (p.kind == "armor" && s.armor_full) {
                l1 = "Wallet " + money(s.wallet);
                l2 = "Armor is already full";
            } else {
                l1 = "Wallet " + money(s.wallet);
                l2 = "";
            }
            text(l1, rect(380.0f, 1200.0f, 448.0f, 32.0f), 21, false, false, offer.insufficient ? C_GOLD : Col{0.82f, 0.87f, 0.93f, 1.0f},
                 Al::R, Va::M, 1);
            text(l2, rect(380.0f, 1232.0f, 448.0f, 28.0f), 18, false, false, C_MUTED, Al::R, Va::M, 1);
        }
        // button
        R btn = rect(36.0f, 1278.0f, 792.0f, 104.0f);
        if (processing) {
            grad_round(btn, 26.0f, mixc(C_TEAL, C_PANEL2, 0.45f), mixc(C_TEAL, C_PANEL2, 0.62f), 0);
            text("PROCESSING\xE2\x80\xA6", inset(btn, 20, 0), 31, true, true, Col{0.86f, 0.95f, 0.94f, 1.0f}, Al::C, Va::M, 1);
        } else if (!offer.valid) {
            if (p.kind == "armor" && s.armor_full) {
                fill_round(btn, 26.0f, C_PANEL2);
                stroke_round(btn, 26.0f, fade(C_GOLD, 0.7f), 2.5f);
                text("ARMOR ALREADY FULL", inset(btn, 20, 0), 30, true, true, C_GOLD, Al::C, Va::M, 1);
            } else {
                fill_round(btn, 26.0f, fade(C_SUCCESS, 0.12f));
                stroke_round(btn, 26.0f, fade(C_SUCCESS, 0.7f), 2.5f);
                text("OWNED  \xE2\x80\x94  in your collection", inset(btn, 20, 0), 30, true, true, C_SUCCESS, Al::C, Va::M, 1);
            }
        } else if (offer.insufficient) {
            fill_round(btn, 26.0f, C_PANEL2);
            stroke_round(btn, 26.0f, fade(C_DANGER, 0.85f), 2.5f);
            text("INSUFFICIENT CASH \xE2\x80\x94 need " + money(offer.need) + " more", inset(btn, 20, 0), 27, true, true, C_DANGER,
                 Al::C, Va::M, 1);
        } else {
            grad_round(btn, 26.0f, mixc(C_TEAL, C_WHITE, 0.14f), mixc(C_TEAL, hexcol(0x00A98F), 0.35f), 0);
            stroke_round(btn, 26.0f, Col{1, 1, 1, 0.22f}, 1.5f);
            text(offer.button_label, inset(btn, 20, 0), 31, true, true, C_DARK, Al::C, Va::M, 1);
        }
        std::string action_caption = offer.price_note;
        if (action_caption.empty()) {
            if (owned && p.kind == "vehicle")
                action_caption = p.is_aircraft ? ("Owned aircraft" + bullet + "enter it in the world to claim airport access")
                                               : ("Owned vehicle" + bullet + "marked non-stolen in your session");
            else if (owned && p.kind == "property")
                action_caption = "Ledger purchase" + bullet + "recorded in your viBay save";
            else if (owned && p.kind == "weapon")
                action_caption = "Owned weapon" + bullet + "in your inventory";
            else if (p.kind == "armor" && s.armor_full)
                action_caption = "Refill unavailable while your armor is full";
            else
                action_caption = "Secure checkout" + bullet + "viBay Buyer Protection";
        }
        text(action_caption, rect(36.0f, 1392.0f, 792.0f, 28.0f), 17, false, false, C_MUTED, Al::C, Va::M, 1);

        bool can_buy = offer.valid && !offer.insufficient && !processing;
        if (can_buy) draw_footer(s, "", detail_hints());
        else draw_footer(s, "", {{"BKSP", "Back"}});

        if (s.show_confirm) draw_confirm_sheet(s, p, m, offer);
    }

    static Col C_MIX_WHITE(Col c) { return mixc(c, Col{1, 1, 1, 1}, 0.62f); }

    void draw_confirm_sheet(const VibayUiState& s, const ProductDef& p, const MerchantDef& m, const Offer& offer) {
        (void)m;
        // scrim
        fill_rect(rect(0, 0, 864.0f, 1536.0f), Col{0, 0, 0, 0.62f});
        const float sy = 852.0f;
        R sheet = rect(0.0f, sy, 864.0f, 1536.0f - sy);
        rt->PushAxisAlignedClip(d2r(rect(0, sy - 40.0f, 864.0f, 1536.0f - sy + 40.0f)), D2D1_ANTIALIAS_MODE_ALIASED);
        R sheet_r = rect(0.0f, sy, 864.0f, 760.0f);
        fill_round(sheet_r, 40.0f, C_PANEL);
        stroke_round(sheet_r, 40.0f, fade(C_STROKE, 0.9f), 1.5f);
        rt->PopAxisAlignedClip();
        // handle
        fill_round(rect(400.0f, sy + 16.0f, 64.0f, 6.0f), 3.0f, Col{1, 1, 1, 0.22f});
        // title
        text("Confirm purchase", rect(44.0f, sy + 40.0f, 500.0f, 50.0f), 36, true, true, C_TEXT, Al::L, Va::M, 1);
        text("viBay Checkout", rect(560.0f, sy + 40.0f, 260.0f, 50.0f), 18, true, false, C_TEAL, Al::R, Va::M, 1);
        text(p.name + "  " + std::string("\xE2\x80\xA2") + "  " + m.name, rect(44.0f, sy + 96.0f, 776.0f, 36.0f), 24, false, false, C_MUTED,
             Al::L, Va::M, 1);
        // price / wallet card
        R card = rect(44.0f, sy + 148.0f, 776.0f, 140.0f);
        fill_round(card, 22.0f, C_PANEL2);
        stroke_round(card, 22.0f, fade(C_STROKE, 0.9f), 1.2f);
        text("Price", rect(card.x + 24.0f, card.y + 12.0f, 200.0f, 56.0f), 21, false, false, C_MUTED, Al::L, Va::M, 1);
        text(money(offer.price), rect(card.x + 300.0f, card.y + 8.0f, card.w - 324.0f, 64.0f), 40, true, true, C_GOLD, Al::R, Va::M, 1);
        hline(card.x + 24.0f, card.r() - 24.0f, card.y + 72.0f, fade(C_STROKE, 0.8f), 1.2f);
        text("Wallet after purchase", rect(card.x + 24.0f, card.y + 80.0f, 300.0f, 50.0f), 21, false, false, C_MUTED, Al::L, Va::M, 1);
        std::string wline;
        Col wcol = C_WHITE;
        if (s.wallet < 0) {
            wline = "$---  \xE2\x86\x92  $---";
            wcol = C_MUTED;
        } else if (s.wallet >= offer.price) {
            wline = money(s.wallet) + "  \xE2\x86\x92  " + money(s.wallet - offer.price);
        } else {
            wline = money(s.wallet) + "  (short " + money(offer.price - s.wallet) + ")";
            wcol = C_DANGER;
        }
        text(wline, rect(card.x + 300.0f, card.y + 80.0f, card.w - 324.0f, 50.0f), 25, true, true, wcol, Al::R, Va::M, 1);
        // warning / note
        std::string note = offer.warning;
        Col ncol = Col{0.80f, 0.86f, 0.93f, 1.0f};
        if (offer.valid && offer.insufficient) {
            note = "Not enough cash \xE2\x80\x94 you need " + money(offer.need) + " more. Add cash and try again.";
            ncol = C_DANGER;
        } else if (s.busy) {
            note = "PROCESSING\xE2\x80\xA6 Your order is pending. Do not submit another purchase.";
            ncol = C_TEAL;
        }
        text(note, rect(44.0f, sy + 306.0f, 776.0f, 64.0f), 20, false, false, ncol, Al::L, Va::T, 2);
        // buttons
        float by = sy + 392.0f, bh = 92.0f;
        R b_confirm = rect(44.0f, by, 396.0f, bh);
        R b_cancel = rect(456.0f, by, 364.0f, bh);
        bool sel_confirm = s.confirm_choice == 0;
        bool sel_cancel = s.confirm_choice != 0;
        // confirm
        {
            Col bg0 = sel_confirm ? mixc(C_TEAL, C_WHITE, 0.10f) : fade(C_TEAL, 0.14f);
            Col bg1 = sel_confirm ? mixc(C_TEAL, hexcol(0x00A98F), 0.30f) : fade(C_TEAL, 0.20f);
            grad_round(b_confirm, 24.0f, bg0, bg1, 0);
            stroke_round(b_confirm, 24.0f, sel_confirm ? Col{1, 1, 1, 0.35f} : fade(C_TEAL, 0.45f), sel_confirm ? 2.5f : 1.5f);
            text(s.busy ? "PROCESSING\xE2\x80\xA6" : "ENTER   Confirm", inset(b_confirm, 14, 0), 28, true, true,
                 sel_confirm ? C_DARK : Col{0.45f, 0.88f, 0.83f, 1.0f}, Al::C, Va::M, 1);
        }
        // cancel
        {
            fill_round(b_cancel, 24.0f, sel_cancel ? C_PANEL3 : C_PANEL2);
            stroke_round(b_cancel, 24.0f, sel_cancel ? Col{1, 1, 1, 0.55f} : fade(C_STROKE, 0.9f), sel_cancel ? 2.5f : 1.5f);
            text("BACK   Cancel", inset(b_cancel, 14, 0), 27, true, true, sel_cancel ? C_WHITE : C_MUTED, Al::C, Va::M, 1);
        }
        // hints + footer inside sheet
        float hw = hints_width(confirm_hints(), 19);
        draw_hints(432.0f + hw * 0.5f, sy + 514.0f, confirm_hints(), 19);
        hline(44.0f, 820.0f, sy + 584.0f, fade(C_STROKE, 0.7f), 1.2f);
        text("Payments processed by Maze Bank  " + std::string("\xE2\x80\xA2") + "  viBay Buyer Protection", rect(44.0f, sy + 602.0f, 776.0f, 34.0f),
             18, false, false, C_MUTED, Al::C, Va::M, 1);
    }

    // ==================================================================
    // OWNED
    // ==================================================================
    void draw_owned(const VibayUiState& s) {
        std::vector<int> list = owned_products(s.owned_tab_idx, s.owned);
        int n = (int)list.size();
        int tab = clampi(s.owned_tab_idx, 0, 3);
        std::string sub = n == 0 ? "No items yet" : (std::to_string(n) + (n == 1 ? " item" : " items"));
        draw_header_row(s, "Owned", C_TEAL, "MY", sub, "", false);
        // header uses MY tile; title "Owned"
        std::vector<std::string> tabs = {"All", "Vehicles", "Weapons", "Properties"};
        draw_chip_tabs(tabs, tab, 212.0f, false);

        int row = n > 0 ? clampi(s.owned_row_idx, 0, n - 1) : 0;
        const int visible = 5;
        int top = clampi(s.owned_scroll, 0, std::max(0, n - visible));
        if (row < top) top = row;
        if (row > top + visible - 1) top = row - (visible - 1);
        top = clampi(top, 0, std::max(0, n - visible));
        std::string subleft = n > 0 ? "Showing " + std::to_string(top + 1) + "-" + std::to_string(std::min(n, top + visible)) + " of " +
                                          std::to_string(n)
                                    : "Nothing owned yet";
        draw_subbar(subleft, n > 0 ? top + 1 : 0, std::min(n, top + visible), n);

        const float ly = 360.0f, rh = 200.0f, rgap = 14.0f, lh = 1056.0f;
        if (n == 0) {
            R panel = rect(36.0f, ly, 792.0f, 380.0f);
            grad_round(panel, 28.0f, mixc(C_TEAL, C_BG, 0.76f), C_PANEL, 2);
            stroke_round(panel, 28.0f, C_STROKE, 2.0f);
            R ring = rect(panel.x + panel.w * 0.5f - 50.0f, panel.y + 58.0f, 100.0f, 100.0f);
            fill_circle(ring.x + 50.0f, ring.y + 50.0f, 50.0f, fade(C_TEAL, 0.14f));
            stroke_circle(ring.x + 50.0f, ring.y + 50.0f, 46.0f, fade(C_TEAL, 0.65f), 3.0f);
            text("MY", ring, 36, true, true, C_TEAL, Al::C, Va::M, 1);
            text("You don't own anything yet.", rect(panel.x, panel.y + 188.0f, panel.w, 46.0f), 32, true, true, C_TEXT, Al::C, Va::M, 1);
            text("Browse merchants on Home to buy vehicles, weapons or property.", rect(panel.x + 40.0f, panel.y + 242.0f, panel.w - 80.0f, 36.0f),
                 22, false, false, C_MUTED, Al::C, Va::M, 1);
            text("Owned items appear here and stay marked in every merchant list.", rect(panel.x + 40.0f, panel.y + 282.0f, panel.w - 80.0f, 34.0f),
                 19, false, false, fade(C_MUTED, 0.8f), Al::C, Va::M, 1);
        } else {
            rt->PushAxisAlignedClip(d2r(rect(30.0f, ly - 4.0f, 810.0f, lh + 8.0f)), D2D1_ANTIALIAS_MODE_ALIASED);
            for (int vr = 0; vr < visible; ++vr) {
                int i = top + vr;
                if (i >= n) break;
                const ProductDef& p = cat.products[list[i]];
                const MerchantDef* pm = merchant_by_id(cat, p.merchant);
                R rr = rect(36.0f, ly + vr * (rh + rgap), 792.0f, rh);
                bool selected = (i == row) && s.screen == VibayScreen::Owned;
                draw_product_row(rr, p, pm ? *pm : cat.merchants[0], selected, true);
            }
            rt->PopAxisAlignedClip();
            fill_round(rect(840.0f, ly, 6.0f, lh), 3.0f, fade(C_PANEL2, 0.9f));
            if (n > visible) {
                float thumb_h = std::max(70.0f, lh * (float)visible / (float)n);
                float ty = ly + (lh - thumb_h) * ((float)top / (float)(n - visible));
                fill_round(rect(840.0f, ty, 6.0f, thumb_h), 3.0f, C_TEAL);
            }
        }
        draw_footer(s, "Owned items come from the viBay ledger and live inventory checks", owned_hints());
    }

    // ==================================================================
    // SEARCH overlay
    // ==================================================================
    static const std::vector<std::vector<std::string>>& search_keys() {
        static const std::vector<std::vector<std::string>> keys = {
            {"A", "B", "C", "D", "E", "F"},       {"G", "H", "I", "J", "K", "L"},       {"M", "N", "O", "P", "Q", "R"},
            {"S", "T", "U", "V", "W", "X"},       {"Y", "Z", "0", "1", "2", "3"},       {"4", "5", "6", "7", "8", "9"},
            {"SPACE", "-", ".", "DEL", "GO", "CLR"},
        };
        return keys;
    }

    void draw_search(const VibayUiState& s) {
        const MerchantDef* mp = merchant_by_id(cat, s.merchant_id);
        const MerchantDef& m = mp ? *mp : cat.merchants[0];
        draw_top_header_gradient(m.color);
        text("Search", rect(36.0f, 28.0f, 400.0f, 64.0f), 46, true, true, C_TEXT, Al::L, Va::M, 1);
        text(m.name, rect(38.0f, 90.0f, 560.0f, 34.0f), 23, false, false, C_MUTED, Al::L, Va::M, 1);
        // BACK pill top-right
        R back = rect(828.0f - 112.0f, 36.0f, 112.0f, 46.0f);
        fill_round(back, 23.0f, Col{0.09f, 0.12f, 0.18f, 0.86f});
        stroke_round(back, 23.0f, C_STROKE, 1.5f);
        text("BACK", back, 17, true, false, Col{0.82f, 0.87f, 0.93f, 1.0f}, Al::C, Va::M, 1);
        draw_wallet_pill(rect(828.0f - 112.0f - 16.0f - 200.0f, 36.0f, 200.0f, 46.0f), s.wallet, 23, 15);

        // query box
        R qb = rect(36.0f, 138.0f, 792.0f, 96.0f);
        fill_round(qb, 24.0f, C_PANEL2);
        stroke_round(qb, 24.0f, C_TEAL, 2.5f);
        text("SEARCH", rect(qb.x + 26.0f, qb.y + 10.0f, 200.0f, 24.0f), 14, true, false, C_TEAL, Al::L, Va::M, 1);
        if (s.search_query.empty()) {
            text("Type a name, model or category", rect(qb.x + 26.0f, qb.y + 36.0f, qb.w - 150.0f, 48.0f), 28, false, false,
                 fade(C_MUTED, 0.75f), Al::L, Va::M, 1);
        } else {
            float qw = measure(s.search_query, 32, true, true);
            text(s.search_query, rect(qb.x + 26.0f, qb.y + 34.0f, qw + 10.0f, 48.0f), 32, true, true, C_TEXT, Al::L, Va::M, 1);
            // caret
            fill_round(rect(qb.x + 26.0f + qw + 6.0f, qb.y + 38.0f, 4.0f, 40.0f), 2.0f, C_TEAL);
        }
        if (!s.search_query.empty()) {
            pill("CLEAR", qb.r() - 26.0f - 96.0f, qb.y + 28.0f, 16, true, false, fade(C_GOLD, 0.16f), C_GOLD, 14.0f, 40.0f, fade(C_GOLD, 0.4f), 1.2f, 96.0f);
        }

        // live results
        std::string q = lower_ascii(s.search_query);
        std::vector<int> matches;
        for (int i = 0; i < (int)cat.products.size(); ++i) {
            const ProductDef& p = cat.products[i];
            if (p.merchant != m.id) continue;
            if (search_match(p, m, q)) matches.push_back(i);
        }
        R res = rect(36.0f, 250.0f, 792.0f, 274.0f);
        fill_round(res, 24.0f, C_PANEL);
        stroke_round(res, 24.0f, C_STROKE, 1.5f);
        std::string hdr = q.empty() ? "TOP RESULTS" : (std::to_string(matches.size()) + (matches.size() == 1 ? " MATCH" : " MATCHES"));
        text(hdr, rect(res.x + 24.0f, res.y + 14.0f, 400.0f, 24.0f), 14, true, false, C_TEAL, Al::L, Va::M, 1);
        text(std::to_string(m.product_count) + " products in " + m.name, rect(res.x + 300.0f, res.y + 14.0f, res.w - 324.0f, 24.0f), 16, false, false,
             C_MUTED, Al::R, Va::M, 1);
        if (matches.empty()) {
            std::string msg = q.empty() ? "Search by name, model, category or tab."
                                        : ("No matches for \"" + s.search_query + "\" in " + m.name + ".");
            text(msg, rect(res.x + 24.0f, res.y + 96.0f, res.w - 48.0f, 44.0f), 26, true, true, C_TEXT, Al::C, Va::M, 1);
            text(q.empty() ? "Try \"k17\", \"pistol\" or \"sports\"." : "Edit the query or press GO to close.", rect(res.x + 24.0f, res.y + 148.0f, res.w - 48.0f, 34.0f),
                 20, false, false, C_MUTED, Al::C, Va::M, 1);
        } else {
            int shown = std::min(3, (int)matches.size());
            for (int k = 0; k < shown; ++k) {
                const ProductDef& p = cat.products[matches[k]];
                float ry = res.y + 50.0f + k * 70.0f;
                if (k > 0) hline(res.x + 24.0f, res.r() - 24.0f, ry - 8.0f, fade(C_STROKE, 0.6f), 1.0f);
                monogram_tile(rect(res.x + 24.0f, ry, 50.0f, 50.0f), 14.0f, m.color, product_monogram(p, m), 15);
                text(p.name, rect(res.x + 90.0f, ry + 1.0f, res.w - 90.0f - 190.0f, 28.0f), 24, true, true, C_TEXT, Al::L, Va::M, 1);
                text(product_meta_line(p), rect(res.x + 90.0f, ry + 27.0f, res.w - 90.0f - 190.0f, 24.0f), 17, false, false, C_MUTED, Al::L,
                     Va::M, 1);
                text(money(p.price), rect(res.r() - 190.0f, ry, 166.0f, 50.0f), 23, true, true, C_GOLD, Al::R, Va::M, 1);
            }
            if ((int)matches.size() > shown) {
                text("+" + std::to_string(matches.size() - shown) + " more " + std::string("\xE2\x80\x94") + " press GO to see all",
                     rect(res.x + 24.0f, res.b() - 30.0f, res.w - 48.0f, 24.0f), 16, false, false, C_MUTED, Al::R, Va::M, 1);
            }
        }

        // keyboard grid
        const auto& keys = search_keys();
        int cols = 6, rows = 7;
        float x0 = 36.0f, y0 = 552.0f, cw = 124.0f, ch = 102.0f, gap = 12.0f;
        int cur_r = clampi(s.search_row, 0, rows - 1), cur_c = clampi(s.search_col, 0, cols - 1);
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const std::string& k = keys[r][c];
                R kr = rect(x0 + c * (cw + gap), y0 + r * (ch + gap), cw, ch);
                bool sel = (r == cur_r && c == cur_c);
                bool special = k == "DEL" || k == "GO" || k == "CLR" || k == "SPACE";
                Col accent = C_PANEL2;
                if (k == "GO") accent = C_TEAL;
                else if (k == "DEL") accent = C_DANGER;
                else if (k == "CLR") accent = C_GOLD;
                else if (k == "SPACE") accent = C_PANEL2;
                if (sel) {
                    if (k == "GO") fill_round(kr, 20.0f, C_TEAL);
                    else if (k == "DEL") fill_round(kr, 20.0f, C_DANGER);
                    else if (k == "CLR") fill_round(kr, 20.0f, C_GOLD);
                    else fill_round(kr, 20.0f, C_TEAL);
                    stroke_round(kr, 20.0f, Col{1, 1, 1, 0.55f}, 3.0f);
                    Col fg = C_DARK;
                    if (k == "SPACE") {
                        fg = C_DARK;
                    }
                    int px = (k.size() == 1) ? 36 : (k == "SPACE" ? 21 : 23);
                    text(k, kr, px, true, true, fg, Al::C, Va::M, 1);
                } else if (special) {
                    Col bg = k == "GO" ? fade(C_TEAL, 0.18f) : (k == "DEL" ? fade(C_DANGER, 0.16f) : fade(C_GOLD, 0.15f));
                    Col fg = k == "GO" ? C_TEAL : (k == "DEL" ? C_DANGER : (k == "CLR" ? C_GOLD : Col{0.85f, 0.90f, 0.96f, 1.0f}));
                    Col bg2 = k == "SPACE" ? C_PANEL : bg;
                    fill_round(kr, 20.0f, bg2);
                    stroke_round(kr, 20.0f, k == "SPACE" ? C_STROKE : fade(fg, 0.45f), 1.5f);
                    text(k, kr, k == "SPACE" ? 21 : 23, true, true, fg, Al::C, Va::M, 1);
                } else {
                    fill_round(kr, 20.0f, C_PANEL);
                    stroke_round(kr, 20.0f, C_STROKE, 1.5f);
                    text(k, kr, 36, true, true, C_TEXT, Al::C, Va::M, 1);
                }
            }
        }
        draw_footer(s, "On-screen keyboard " + std::string("\xE2\x80\xA2") + " press GO to apply the search", search_hints());
    }

    // ==================================================================
    // Render entry
    // ==================================================================
    bool render_state(const VibayUiState& s, bool force) {
        if (!ready || !rt || !brush) return false;
        uint64_t h = hash_state(s) ^ (catalog_rev * 0x9E3779B97F4A7C15ull);
        if (!force && has_rendered && h == last_hash) return true;
        RECT rc{0, 0, width, height};
        if (FAILED(rt->BindDC(mem_dc, &rc))) return false;
        rt->BeginDraw();
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
        rt->Clear(C_BG);
        float vx = vp_x, vy = vp_y, vw = vp_w, vh = vp_h;
        float sx = 1, sy = 1, ox = vx, oy = vy;
        if (letterbox) {
            float sc = std::min(vw / 864.0f, vh / 1536.0f);
            sx = sy = sc;
            ox = vx + (vw - 864.0f * sc) * 0.5f;
            oy = vy + (vh - 1536.0f * sc) * 0.5f;
        } else {
            sx = vw / 864.0f;
            sy = vh / 1536.0f;
        }
        rt->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(ox, oy));
        rt->PushAxisAlignedClip(d2r(rect(0, 0, 864.0f, 1536.0f)), D2D1_ANTIALIAS_MODE_ALIASED);
        if (s.app_open && cat_loaded) {
            switch (s.screen) {
                case VibayScreen::Home: draw_home(s); break;
                case VibayScreen::Merchant: draw_merchant(s); break;
                case VibayScreen::Detail: draw_detail(s); break;
                case VibayScreen::Owned: draw_owned(s); break;
                case VibayScreen::Search: draw_search(s); break;
            }
        } else if (s.app_open && !cat_loaded) {
            text("viBay", rect(0, 680.0f, 864.0f, 90.0f), 64, true, true, C_TEXT, Al::C, Va::M, 1);
            text("Catalog not loaded", rect(0, 770.0f, 864.0f, 40.0f), 24, false, false, C_MUTED, Al::C, Va::M, 1);
        }
        rt->PopAxisAlignedClip();
        HRESULT hr = rt->EndDraw();
        last_hash = h;
        has_rendered = true;
        return SUCCEEDED(hr);
    }

    // ==================================================================
    // Navigation
    // ==================================================================
    VibayUiAction emit(const VibayUiAction& a) {
        actions.push_back(a);
        return a;
    }

    void ensure_home_scroll(VibayUiState& s, int n) {
        if (n <= 0) {
            s.home_merchant_idx = 0;
            s.home_scroll_row = 0;
            return;
        }
        s.home_merchant_idx = clampi(s.home_merchant_idx, 0, n - 1);
        int rows = (n + 1) / 2;
        int sel_row = s.home_merchant_idx / 2;
        int top = s.home_scroll_row;
        if (sel_row < top) top = sel_row;
        if (sel_row > top + 2) top = sel_row - 2;
        top = clampi(top, 0, std::max(0, rows - 3));
        s.home_scroll_row = top;
    }

    void ensure_list_scroll(int row, int n, int visible, int& scroll) {
        if (n <= 0) {
            scroll = 0;
            return;
        }
        if (row < scroll) scroll = row;
        if (row > scroll + visible - 1) scroll = row - (visible - 1);
        scroll = clampi(scroll, 0, std::max(0, n - visible));
    }

    void open_merchant(VibayUiState& s, const std::string& mid, VibayUiAction& out) {
        s.merchant_id = mid;
        s.screen = VibayScreen::Merchant;
        s.merchant_tab_idx = 0;
        s.merchant_row_idx = 0;
        s.merchant_scroll = 0;
        s.search_active = false;
        s.search_query.clear();
        s.search_return_tab = 0;
        s.show_confirm = false;
        s.confirm_choice = 0;
        out.type = VibayActionType::OpenMerchant;
        out.merchant_id = mid;
    }

    VibayUiAction handle_search_key(VibayUiState& s, VibayKey key) {
        VibayUiAction act;
        const auto& keys = search_keys();
        int rows = (int)keys.size(), cols = (int)keys[0].size();
        s.search_row = clampi(s.search_row, 0, rows - 1);
        s.search_col = clampi(s.search_col, 0, cols - 1);
        switch (key) {
            case VibayKey::Up: s.search_row = clampi(s.search_row - 1, 0, rows - 1); return act;
            case VibayKey::Down: s.search_row = clampi(s.search_row + 1, 0, rows - 1); return act;
            case VibayKey::Left: s.search_col = clampi(s.search_col - 1, 0, cols - 1); return act;
            case VibayKey::Right: s.search_col = clampi(s.search_col + 1, 0, cols - 1); return act;
            case VibayKey::Back: {
                if (!s.search_query.empty()) s.search_query.pop_back();
                else {
                    s.screen = VibayScreen::Merchant;
                    s.merchant_tab_idx = clampi(s.search_return_tab, 0, std::max(0, (int)(merchant_by_id(cat, s.merchant_id) ? merchant_by_id(cat, s.merchant_id)->tabs.size() : 1) - 1));
                    s.merchant_row_idx = 0;
                    s.merchant_scroll = 0;
                }
                return act;
            }
            case VibayKey::Enter: {
                const std::string& k = keys[s.search_row][s.search_col];
                if (k == "GO") {
                    if (!s.search_query.empty()) s.search_active = true;
                    s.screen = VibayScreen::Merchant;
                    s.merchant_tab_idx = 0;
                    s.merchant_row_idx = 0;
                    s.merchant_scroll = 0;
                    s.search_row = 0;
                    s.search_col = 0;
                } else if (k == "DEL") {
                    if (!s.search_query.empty()) s.search_query.pop_back();
                } else if (k == "CLR") {
                    s.search_query.clear();
                } else if (k == "SPACE") {
                    if (s.search_query.size() < 40) s.search_query.push_back(' ');
                } else {
                    if (s.search_query.size() < 40) s.search_query.push_back((char)tolower((unsigned char)k[0]));
                }
                return act;
            }
        }
        return act;
    }

    VibayUiAction handle_key(VibayUiState& s, VibayKey key) {
        VibayUiAction act;
        if (!s.app_open) return act;

        if (s.screen == VibayScreen::Search) return handle_search_key(s, key);

        const MerchantDef* cur_merchant = merchant_by_id(cat, s.merchant_id);

        // ---- confirm sheet modal ----
        if (s.show_confirm) {
            switch (key) {
                case VibayKey::Left:
                case VibayKey::Right:
                case VibayKey::Up:
                case VibayKey::Down:
                    s.confirm_choice = s.confirm_choice == 0 ? 1 : 0;
                    return act;
                case VibayKey::Back:
                    s.show_confirm = false;
                    s.confirm_choice = 0;
                    return act;
                case VibayKey::Enter: {
                    if (s.busy) return act;
                    if (s.confirm_choice != 0) {
                        s.show_confirm = false;
                        s.confirm_choice = 0;
                        return act;
                    }
                    const ProductDef* p = product_by_id(s.product_id);
                    if (!p) {
                        s.show_confirm = false;
                        return act;
                    }
                    Offer offer = resolve_offer(s, *p);
                    if (!offer.valid || offer.insufficient) {
                        s.show_confirm = false;
                        s.confirm_choice = 0;
                        return act;
                    }
                    s.show_confirm = false;
                    s.confirm_choice = 0;
                    act.type = VibayActionType::Buy;
                    act.product_id = p->id;
                    act.merchant_id = p->merchant;
                    act.kind = offer.kind;
                    act.price = offer.price;
                    act.quantity = offer.quantity;
                    return emit(act);
                }
            }
            return act;
        }

        switch (s.screen) {
            case VibayScreen::Home: {
                int n_cats = (int)cat.categories.size();
                if (n_cats <= 0) {
                    if (key == VibayKey::Back) {
                        s.app_open = false;
                        act.type = VibayActionType::CloseApp;
                        return emit(act);
                    }
                    return act;
                }
                s.home_category_idx = clampi(s.home_category_idx, 0, n_cats - 1);
                bool owned_cat = category_is_owned(s.home_category_idx);
                std::vector<int> list = merchants_for_category(s.home_category_idx);
                int n = (int)list.size();
                int nf = (int)cat.featured.size();
                s.home_focus = clampi(s.home_focus, 0, 2);
                if (owned_cat && s.home_focus == 2) s.home_focus = 1;
                if (n == 0 && s.home_focus == 2 && !owned_cat) s.home_focus = 1;
                if (s.home_focus == 0 && nf == 0) s.home_focus = 1;
                if (s.home_focus == 2) ensure_home_scroll(s, n);

                switch (key) {
                    case VibayKey::Up:
                        if (s.home_focus == 0) {
                        } else if (s.home_focus == 1) {
                            if (nf > 0) s.home_focus = 0;
                        } else {
                            if (s.home_merchant_idx / 2 == 0) s.home_focus = 1;
                            else {
                                s.home_merchant_idx = clampi(s.home_merchant_idx - 2, 0, n - 1);
                                ensure_home_scroll(s, n);
                            }
                        }
                        break;
                    case VibayKey::Down:
                        if (s.home_focus == 0) {
                            s.home_focus = 1;
                        } else if (s.home_focus == 1) {
                            if (owned_cat) {
                                // Enter opens Owned; Down is a no-op on the Owned chip.
                            } else if (n > 0) {
                                s.home_focus = 2;
                                ensure_home_scroll(s, n);
                            }
                        } else {
                            if (s.home_merchant_idx + 2 < n) {
                                s.home_merchant_idx += 2;
                                ensure_home_scroll(s, n);
                            }
                        }
                        break;
                    case VibayKey::Left:
                        if (s.home_focus == 0) {
                            if (nf > 0) s.home_featured_idx = (clampi(s.home_featured_idx, 0, nf - 1) - 1 + nf) % nf;
                        } else if (s.home_focus == 1) {
                            s.home_category_idx = (s.home_category_idx - 1 + n_cats) % n_cats;
                            s.home_merchant_idx = 0;
                            s.home_scroll_row = 0;
                            if (category_is_owned(s.home_category_idx)) s.home_focus = 1;
                            else if (s.home_focus == 2) ensure_home_scroll(s, (int)merchants_for_category(s.home_category_idx).size());
                        } else {
                            int col = s.home_merchant_idx % 2;
                            if (col == 1) s.home_merchant_idx = clampi(s.home_merchant_idx - 1, 0, n - 1);
                            ensure_home_scroll(s, n);
                        }
                        break;
                    case VibayKey::Right:
                        if (s.home_focus == 0) {
                            if (nf > 0) s.home_featured_idx = (clampi(s.home_featured_idx, 0, nf - 1) + 1) % nf;
                        } else if (s.home_focus == 1) {
                            s.home_category_idx = (s.home_category_idx + 1) % n_cats;
                            s.home_merchant_idx = 0;
                            s.home_scroll_row = 0;
                            if (category_is_owned(s.home_category_idx)) s.home_focus = 1;
                            else ensure_home_scroll(s, (int)merchants_for_category(s.home_category_idx).size());
                        } else {
                            int col = s.home_merchant_idx % 2;
                            if (col == 0 && s.home_merchant_idx + 1 < n) s.home_merchant_idx += 1;
                            ensure_home_scroll(s, n);
                        }
                        break;
                    case VibayKey::Enter:
                        if (s.home_focus == 0) {
                            if (nf > 0) {
                                int fi = clampi(s.home_featured_idx, 0, nf - 1);
                                const FeaturedDef& f = cat.featured[fi];
                                if (merchant_by_id(cat, f.merchant_id)) open_merchant(s, f.merchant_id, act);
                            }
                        } else if (s.home_focus == 1) {
                            if (owned_cat) {
                                s.screen = VibayScreen::Owned;
                                s.owned_tab_idx = 0;
                                s.owned_row_idx = 0;
                                s.owned_scroll = 0;
                                act.type = VibayActionType::OpenOwned;
                                return emit(act);
                            }
                            if (n > 0) {
                                s.home_focus = 2;
                                ensure_home_scroll(s, n);
                            }
                        } else {
                            if (n > 0) {
                                s.home_merchant_idx = clampi(s.home_merchant_idx, 0, n - 1);
                                const MerchantDef& m = cat.merchants[list[s.home_merchant_idx]];
                                open_merchant(s, m.id, act);
                            }
                        }
                        break;
                    case VibayKey::Back:
                        s.app_open = false;
                        act.type = VibayActionType::CloseApp;
                        return emit(act);
                }
                return act;
            }
            case VibayScreen::Merchant: {
                if (!cur_merchant) {
                    s.screen = VibayScreen::Home;
                    return act;
                }
                const MerchantDef& m = *cur_merchant;
                int tab_count = (int)m.tabs.size();
                s.merchant_tab_idx = clampi(s.merchant_tab_idx, 0, tab_count);
                auto list = products_for_merchant(m, s.merchant_tab_idx, s.search_active, s.search_query);
                int n = (int)list.size();
                if (n > 0) s.merchant_row_idx = clampi(s.merchant_row_idx, 0, n - 1);
                else s.merchant_row_idx = 0;
                ensure_list_scroll(s.merchant_row_idx, n, 5, s.merchant_scroll);
                switch (key) {
                    case VibayKey::Left: {
                        s.merchant_tab_idx = (s.merchant_tab_idx - 1 + tab_count + 1) % (tab_count + 1);
                        if (s.merchant_tab_idx < tab_count) s.search_return_tab = s.merchant_tab_idx;
                        s.merchant_row_idx = 0;
                        s.merchant_scroll = 0;
                        break;
                    }
                    case VibayKey::Right: {
                        s.merchant_tab_idx = (s.merchant_tab_idx + 1) % (tab_count + 1);
                        if (s.merchant_tab_idx < tab_count) s.search_return_tab = s.merchant_tab_idx;
                        s.merchant_row_idx = 0;
                        s.merchant_scroll = 0;
                        break;
                    }
                    case VibayKey::Up:
                        if (n > 0) s.merchant_row_idx = clampi(s.merchant_row_idx - 1, 0, n - 1);
                        ensure_list_scroll(s.merchant_row_idx, n, 5, s.merchant_scroll);
                        break;
                    case VibayKey::Down:
                        if (n > 0) s.merchant_row_idx = clampi(s.merchant_row_idx + 1, 0, n - 1);
                        ensure_list_scroll(s.merchant_row_idx, n, 5, s.merchant_scroll);
                        break;
                    case VibayKey::Enter:
                        if (s.merchant_tab_idx >= tab_count) {
                            s.screen = VibayScreen::Search;
                            s.search_row = 0;
                            s.search_col = 0;
                        } else if (n > 0) {
                            const ProductDef& p = cat.products[list[s.merchant_row_idx]];
                            s.product_id = p.id;
                            s.detail_from_owned = false;
                            s.screen = VibayScreen::Detail;
                            s.show_confirm = false;
                            s.confirm_choice = 0;
                        }
                        break;
                    case VibayKey::Back:
                        if (s.search_active) {
                            s.search_active = false;
                            s.search_query.clear();
                            s.merchant_tab_idx = 0;
                            s.search_return_tab = 0;
                            s.merchant_row_idx = 0;
                            s.merchant_scroll = 0;
                        } else {
                            s.screen = VibayScreen::Home;
                        }
                        break;
                }
                return act;
            }
            case VibayScreen::Detail: {
                const ProductDef* p = product_by_id(s.product_id);
                switch (key) {
                    case VibayKey::Enter:
                        if (p && !s.busy) {
                            Offer offer = resolve_offer(s, *p);
                            if (offer.valid && !offer.insufficient) {
                                s.show_confirm = true;
                                s.confirm_choice = 0;
                            }
                        }
                        break;
                    case VibayKey::Back:
                        s.show_confirm = false;
                        s.confirm_choice = 0;
                        s.screen = s.detail_from_owned ? VibayScreen::Owned : VibayScreen::Merchant;
                        break;
                    default:
                        break;
                }
                return act;
            }
            case VibayScreen::Owned: {
                int tab = clampi(s.owned_tab_idx, 0, 3);
                auto list = owned_products(tab, s.owned);
                int n = (int)list.size();
                if (n > 0) s.owned_row_idx = clampi(s.owned_row_idx, 0, n - 1);
                else s.owned_row_idx = 0;
                ensure_list_scroll(s.owned_row_idx, n, 5, s.owned_scroll);
                switch (key) {
                    case VibayKey::Left:
                        s.owned_tab_idx = (tab - 1 + 4) % 4;
                        s.owned_row_idx = 0;
                        s.owned_scroll = 0;
                        break;
                    case VibayKey::Right:
                        s.owned_tab_idx = (tab + 1) % 4;
                        s.owned_row_idx = 0;
                        s.owned_scroll = 0;
                        break;
                    case VibayKey::Up:
                        if (n > 0) s.owned_row_idx = clampi(s.owned_row_idx - 1, 0, n - 1);
                        ensure_list_scroll(s.owned_row_idx, n, 5, s.owned_scroll);
                        break;
                    case VibayKey::Down:
                        if (n > 0) s.owned_row_idx = clampi(s.owned_row_idx + 1, 0, n - 1);
                        ensure_list_scroll(s.owned_row_idx, n, 5, s.owned_scroll);
                        break;
                    case VibayKey::Enter:
                        if (n > 0) {
                            const ProductDef& p = cat.products[list[s.owned_row_idx]];
                            s.product_id = p.id;
                            s.detail_from_owned = true;
                            s.screen = VibayScreen::Detail;
                            s.show_confirm = false;
                            s.confirm_choice = 0;
                        }
                        break;
                    case VibayKey::Back:
                        s.screen = VibayScreen::Home;
                        break;
                }
                return act;
            }
            case VibayScreen::Search:
                return handle_search_key(s, key);
        }
        return act;
    }

    // ------------------------------------------------------------------
    // Store view sync
    // ------------------------------------------------------------------
    static bool sync_store_view(VibayUiState& dst, const VibayUiState& src) {
        bool changed = false;
        if (dst.wallet != src.wallet) {
            dst.wallet = src.wallet;
            changed = true;
        }
        if (dst.status_text != src.status_text || dst.status_kind != src.status_kind) {
            dst.status_text = src.status_text;
            dst.status_kind = src.status_kind;
            changed = true;
        }
        if (dst.owned != src.owned) {
            dst.owned = src.owned;
            changed = true;
        }
        if (dst.busy != src.busy) {
            dst.busy = src.busy;
            changed = true;
        }
        if (dst.armor_full != src.armor_full) {
            dst.armor_full = src.armor_full;
            changed = true;
        }
        if (dst.pending_id != src.pending_id) {
            dst.pending_id = src.pending_id;
            changed = true;
        }
        return changed;
    }

    static void reset_navigation(VibayUiState& s) {
        s.screen = VibayScreen::Home;
        s.home_category_idx = 0;
        s.home_featured_idx = 0;
        s.home_merchant_idx = 0;
        s.home_focus = 0;
        s.home_scroll_row = 0;
        s.merchant_id.clear();
        s.merchant_tab_idx = 0;
        s.merchant_row_idx = 0;
        s.merchant_scroll = 0;
        s.search_active = false;
        s.search_query.clear();
        s.search_row = 0;
        s.search_col = 0;
        s.search_return_tab = 0;
        s.product_id.clear();
        s.detail_from_owned = false;
        s.show_confirm = false;
        s.confirm_choice = 0;
        s.owned_tab_idx = 0;
        s.owned_row_idx = 0;
        s.owned_scroll = 0;
    }
};

// ===========================================================================
// VibayRenderer public forwarding
// ===========================================================================
VibayRenderer::VibayRenderer() : impl_(new Impl()) {}
VibayRenderer::~VibayRenderer() = default;

bool VibayRenderer::init(int width, int height, const std::wstring& assets_dir) { return impl_->init(width, height, assets_dir); }
void VibayRenderer::shutdown() { impl_->shutdown(); }
bool VibayRenderer::ready() const { return impl_->ready; }

void VibayRenderer::set_viewport(float x, float y, float w, float h) {
    if (w <= 0 || h <= 0) {
        reset_viewport();
        return;
    }
    impl_->vp_x = x;
    impl_->vp_y = y;
    impl_->vp_w = w;
    impl_->vp_h = h;
    impl_->vp_custom = true;
    impl_->has_rendered = false;
}
void VibayRenderer::reset_viewport() {
    impl_->vp_x = 0;
    impl_->vp_y = 0;
    impl_->vp_w = (float)impl_->width;
    impl_->vp_h = (float)impl_->height;
    impl_->vp_custom = false;
    impl_->has_rendered = false;
}
void VibayRenderer::set_letterbox(bool enabled) {
    impl_->letterbox = enabled;
    impl_->has_rendered = false;
}
bool VibayRenderer::letterbox() const { return impl_->letterbox; }

bool VibayRenderer::load_catalog(const std::wstring& path) {
    std::string text;
    if (!read_file_text(path, text)) return false;
    // strip UTF-8 BOM
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text.erase(0, 3);
    size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return false;
    CatalogDef out;
    bool ok = false;
    if (text[first] == '{' || text[first] == '[') ok = load_catalog_json(text, out);
    else ok = load_catalog_tsv(text, out);
    if (!ok) return false;
    impl_->cat = std::move(out);
    impl_->cat_loaded = true;
    ++impl_->catalog_rev;
    impl_->measure_cache.clear();
    impl_->image_cache.clear();
    impl_->image_missing.clear();
    impl_->has_rendered = false;
    return true;
}
bool VibayRenderer::catalog_loaded() const { return impl_->cat_loaded; }
int VibayRenderer::merchant_count() const { return (int)impl_->cat.merchants.size(); }
int VibayRenderer::product_count() const { return (int)impl_->cat.products.size(); }
int VibayRenderer::featured_count() const { return (int)impl_->cat.featured.size(); }
int VibayRenderer::category_count() const { return (int)impl_->cat.categories.size(); }
int VibayRenderer::merchant_product_count(const std::string& merchant_id) const {
    int n = 0;
    for (const auto& p : impl_->cat.products)
        if (p.merchant == merchant_id) ++n;
    return n;
}

bool VibayRenderer::render(const VibayUiState& state) { return impl_->render_state(state, false); }
bool VibayRenderer::render_force(const VibayUiState& state) { return impl_->render_state(state, true); }
const uint8_t* VibayRenderer::pixels() const { return impl_->bits; }
int VibayRenderer::width() const { return impl_->width; }
int VibayRenderer::height() const { return impl_->height; }
int VibayRenderer::stride() const { return impl_->width * 4; }
bool VibayRenderer::dirty() const { return !impl_->has_rendered; }
bool VibayRenderer::state_changed(const VibayUiState& state) const {
    uint64_t h = hash_state(state) ^ (impl_->catalog_rev * 0x9E3779B97F4A7C15ull);
    return !impl_->has_rendered || h != impl_->last_hash;
}
void VibayRenderer::mark_dirty() { impl_->has_rendered = false; }

VibayUiAction VibayRenderer::handle_key(VibayUiState& state, VibayKey key) { return impl_->handle_key(state, key); }
bool VibayRenderer::take_action(VibayUiAction& out) {
    if (impl_->actions.empty()) return false;
    out = impl_->actions.front();
    impl_->actions.erase(impl_->actions.begin());
    return true;
}
std::string VibayRenderer::current_product_id(const VibayUiState& state) const {
    Impl& im = *impl_;
    if (state.screen == VibayScreen::Detail || state.show_confirm) return state.product_id;
    if (state.screen == VibayScreen::Merchant) {
        const MerchantDef* m = Impl::merchant_by_id(im.cat, state.merchant_id);
        if (!m) return "";
        int tab_count = (int)m->tabs.size();
        int tab = clampi(state.merchant_tab_idx, 0, tab_count);
        auto list = im.products_for_merchant(*m, tab, state.search_active, state.search_query);
        if (list.empty()) return "";
        return im.cat.products[list[clampi(state.merchant_row_idx, 0, (int)list.size() - 1)]].id;
    }
    if (state.screen == VibayScreen::Owned) {
        auto list = im.owned_products(state.owned_tab_idx, state.owned);
        if (list.empty()) return "";
        return im.cat.products[list[clampi(state.owned_row_idx, 0, (int)list.size() - 1)]].id;
    }
    return "";
}
std::string VibayRenderer::current_merchant_id(const VibayUiState& state) const {
    Impl& im = *impl_;
    if (state.screen == VibayScreen::Detail && !state.product_id.empty()) {
        const ProductDef* p = im.product_by_id(state.product_id);
        if (p) return p->merchant;
    }
    if (state.screen == VibayScreen::Home) {
        if (!im.cat.categories.empty()) {
            int ci = clampi(state.home_category_idx, 0, (int)im.cat.categories.size() - 1);
            auto list = im.merchants_for_category(ci);
            if (!list.empty()) return im.cat.merchants[list[clampi(state.home_merchant_idx, 0, (int)list.size() - 1)]].id;
        }
        return "";
    }
    if (state.screen == VibayScreen::Owned) return "";
    return state.merchant_id;
}
bool VibayRenderer::is_app_open(const VibayUiState& state) const { return state.app_open; }
void VibayRenderer::reset_navigation(VibayUiState& state) const { Impl::reset_navigation(state); }
bool VibayRenderer::sync_store_view(VibayUiState& dst, const VibayUiState& src) { return Impl::sync_store_view(dst, src); }
std::string VibayRenderer::catalog_summary() const {
    if (!impl_->cat_loaded) return "catalog: <not loaded>";
    std::string s = "catalog: " + std::to_string(impl_->cat.merchants.size()) + " merchants, " +
                    std::to_string(impl_->cat.products.size()) + " products, " + std::to_string(impl_->cat.featured.size()) +
                    " featured, " + std::to_string(impl_->cat.categories.size()) + " categories";
    for (const auto& m : impl_->cat.merchants)
        s += "\n  " + m.id + ": " + std::to_string(m.product_count) + " (" + std::to_string(m.tabs.size()) + " tabs)";
    return s;
}

}  // namespace vibay
