# viBay Internet Catalog & Portrait Phone UX Plan

**Target:** GTA VI Xbox Series `1.0.2.1`, runner `larp-more-better v0.6.3` / VODKA `v0.7.7`, VISE `0.8.0`.
**Companion data:** [`viBay/internet_catalog_draft.json`](../viBay/internet_catalog_draft.json) (valid JSON; 12 merchants, 213 vehicles, 78 weapons, 1 armor service, 39 properties).
**Scope of this document:** plan only. This subagent did not edit `scripts/`, `native/`, `tools/`, `.gitignore`, `docs/PHASE2_VIBAY.md`, `docs/MF_STRUCTURE.md` or `AGENTS.md`, did not run the game and did not change runner installs.

## 1. Goals, constraints and evidence

viBay becomes a GTA V "Internet"-style multi-merchant marketplace rendered inside the GTA VI phone in portrait:

- Directory home with **sponsored/featured merchant cards + category chips + merchant grid**; each merchant has tabs, optional search and product detail.
- Merchants only (no person-to-person listings, no player classifieds).
- Everything GTA V's internet stores sell: **vehicles** (land, sea, air, military), **weapons + ammo + armor** (Ammu-Nation and Warstock), **properties/businesses** (apartments, garages, warehouses, commercial sites and GTA V-style businesses). **Mansions are explicitly postponed and not listed.**
- Only existing base-game vehicle/weapon assets and existing game natives. No vehicle/art assets are added by this plan.
- No WebView and no expensive runtime; immediate-mode native renderer only (`vise.ui` HUD primitives clipped to the phone screen rect for now, and an adapter-shaped layout for the future native phone render target).

### 1.1 Sources used

| Source | What it proves |
|---|---|
| `scripts/lib/mf_config.luau` L36-89 | Existing 18 live-validated vehicles/hashes/prices, wallet item/pathset constants, airport bounds, phone rect. |
| `docs/PHASE2_VIBAY.md` | Live Phase 2 flow: `VISE::_CREATE_VEHICLE`, wallet spend/verify, ownership claims, airport suppression. |
| `VISE repo: plugins/vise-menu/src/vehicle_catalog.hpp` L66-423 | VISE's verified 329-vehicle 1.0.2.1 catalog across 25 categories, display names and `mm3_lo64` hashes. |
| `VISE repo: docs/re-deep/scarlett-1.0.2.1-assets.json` (`vehicles.catalog[]`, 329 entries) | `model`, `mm3_lo64`, `joaat32`, `display_name`, `category`, `binary_verified` (86 directly proven in `game_scarlett_master.exe`; 0/329 hash mismatches per `scarlett-1.0.2.1-assets.md`). Also lists 5 legacy GTA V extras (`comet`, `fbi`, `hydra`, `insurgent`, `insurgent2`) that are **not** part of the 329 and are excluded. |
| `VISE repo: plugins/vise-menu/src/weapon_catalog.hpp` L18-152 | 117 GTA VI 1.0.2.1 32-bit weapon keys validated via `IS_WEAPON_VALID` and granted via Scarlett's weapon inventory transaction, with categories and default ammo. |
| `VISE repo: docs/re-shards/combat-weapons-law-1.0.2.1.md` L120-187 | `weaponspec_*` JOAAT32 identifiers and display names (53 of the 78 selected match both this table and `weapon_catalog.hpp`; 0 mismatches). |
| `VISE repo: docs/re-deep/inventory-weapons-combat-1.0.2.1.md` | Carry limits (2 longarms, 2 shortarms, 1 class-1; clamp 50), currency items/pathset buckets, ammo/refill ABI, `SET_AMMO_IN_CLIP` Guid* trap. |
| `VISE repo: docs/re-deep/law-peds-world-1.0.2.1.md` L23, L217-236 | 6-zone body armor natives; `SET_PED_ARMOUR` is an expiry-timer trap, not armor. |
| `VISE repo: docs/luau-cookbook.md` L1238-1309, L1528-1544, L1611-1685 | `VISE::_CREATE_VEHICLE`, `VISE::_GIVE_ITEM_TO_PED`, `VISE::_ADD_CASH`, `vise.gameui.save_get/save_set`. |
| `VISE repo: core/src/item_give.cpp` L71-157 | `_GIVE_ITEM_TO_PED` behavior: 10-cell `_GIVE_WEAPON_TO_PED_WITH_OPTIONS` (`0xF6B90B9A3B4F8493`), count 1..65535, fit 0..3, async task pin, returns 1 accepted / 0 refused. |
| `VISE repo: plugins/vise-menu/src/trainer.cpp` L5021-5050, L5343-5381; `plugins/vise-menu/src/protagonist_stats.hpp` L196-215 | Live-tested weapon grant + ammo pattern and 6-zone armor refill pattern. |
| `VISE repo: docs/ui/phone.md` L297-322; `VISE repo: sdk/luau/vise.d.luau` L7390-7499, L7836-7853; `scripts/lib/phone_app.luau` | Phone tile/launch/rect APIs, overlay primitives (`draw_rect`, `draw_rect_outline`, `draw_text`, `draw_image`, `measure_text`, `push_clip_rect`), 20,000 loop-step budget per HUD callback, single default font unless `load_font` TTF is loaded, prompt API. |
| `VISE repo: docs/re-deep/phone-3d-apps-1.0.2.1.md` | Reference for the future 512x512 phone render-target Path B. |
| `VISE repo: plugins/vise-menu/src/world_poi_catalog.hpp` L54-80 + named places | 26 named `poi_cat_properties` POIs (apartments, garages, storage, commercial businesses) and `Ivy Apartment Homes` with label hashes and coordinates. |
| `runner profile: bin/profiles/natives.1.0.2.1.json` (6,829 natives) + `docs/re-shards/graphics-script-tasks-1.0.2.1.md` | Exact 1.0.2.1 names/hashes/RVAs for weapon, armor, currency and estate getters. |

### 1.2 Verification tiers in the draft JSON

Every product entry has `verified`. Read it with `verification` / flags:

| Tier | Meaning |
|---|---|
| `in_game_tested` (vehicles, 18) | Already purchased/spawned/owned in the existing MoreFun Phase 2 flow and/or live-validated in `mf_config.luau`. |
| `catalog_binary_verified` (vehicles, 46 of the selected 213) | In the 329 catalog **and** directly proven inside `game_scarlett_master.exe` (`binary_verified: true` in `scarlett-1.0.2.1-assets.json`). |
| `catalog_mm3_verified` (vehicles, 149 of the selected 213) | In the 329 1.0.2.1 catalog (`vehicles.tsv` / GXT spec / VISE menu catalog; hash algorithm recomputed with 0/329 mismatches), but not directly in `.exe`. `live_check_recommended: true`; verify on first live test with `REQUEST_MODEL`/`HAS_MODEL_LOADED` and `VISE::_CREATE_VEHICLE`. |
| `vise_weapon_catalog_is_weapon_valid` (weapons, 78) | Key comes from VISE's 117-key list validated with `IS_WEAPON_VALID`; 53 also have a binary-verified `weaponspec_*` JOAAT32 identifier. `live_grant_tested_by_morefun: false` until the main agent tests `VISE::_GIVE_ITEM_TO_PED` live. |
| `vise_1.0.2.1_native_documented` (armor service) | Native + ABI documented/used by VISE Menu; still test live. |
| `mod_ledger_only_game_native_ownership_unverified` (properties, 39) | **`verified: false`**: no verified game-native purchase/ownership path. `poi_verified: true` only means the named location exists in VISE's world POI catalog. |

**Rule:** never invent a hash or GTA V name that is not in these sources. Unverified candidates (e.g. a GTA V-style minigun key) are excluded and flagged in §5.4 with a live verification recipe.

---

## 2. Merchant directory (GTA V internet stores adapted for GTA VI)

12 merchants. Names keep GTA V references where the analog is famous (Legendary Motorsport, Elitas Travel, Dock Tease, Warstock Cache & Carry, Ammu-Nation, Dynasty 8, Maze Bank Foreclosures, Premium Deluxe Motorsport) and use VI-style names where the GTA V store was generic or budget (Frank Auto, Sunshine Super Autos, Luxury Autos, Pedal & Metal kept for bikes).

| Merchant | GTA V analog / reference | Kind | Tabs | Products | Feature |
|---|---|---|---|---|---|
| **Frank Auto** (`frank_auto`) | Southern San Andreas Super Autos + general dealership (GTA V budget/new & used cars) | `vehicles_land` | All, Compacts, Sedans, SUVs, Muscle, Sports | 31 veh, $9,000–$65,000 | SPONSORED, FEATURED |
| **Sunshine Super Autos** (`sunshine_super_autos`) | Southern San Andreas Super Autos (budget, off-road, vans, utility) | `vehicles_land` | All, Off-Road, Pickups, Vans, Classics, Budget Sports, Work | 46 veh, $15,000–$210,000 | — |
| **Premium Deluxe Motorsport** (`premium_deluxe_motorsport`) | Premium Deluxe Motorsport (GTA V story dealership) | `vehicles_land` | All, Sports, Coupes, SUVs | 33 veh, $65,000–$230,000 | — |
| **Legendary Motorsport** (`legendary_motorsport`) | Legendary Motorsport (GTA V luxury/super store) | `vehicles_land` | All, Super, Sports, Sports Classics | 13 veh, $95,000–$2,750,000 | — |
| **Luxury Autos** (`luxury_autos`) | Luxury Autos (GTA Online premium showroom) | `vehicles_land` | All, Super, Luxury | 6 veh, $240,000–$2,850,000 | — |
| **Pedal & Metal** (`pedal_and_metal`) | Pedal & Metal (GTA V bikes & bicycles) | `vehicles_land` | All, Motorcycles, Bicycles | 27 veh, $900–$62,000 | — |
| **Elitas Travel** (`elitas_travel`) | Elitas Travel (GTA V aircraft) | `vehicles_air` | All, Planes, Helicopters | 17 veh, $260,000–$2,400,000 | FEATURED |
| **Dock Tease** (`dock_tease`) | Dock Tease (GTA V boats/watercraft) | `vehicles_sea` | All, Boats, Watercraft | 31 veh, $6,000–$720,000 | — |
| **Warstock Cache & Carry** (`warstock`) | Warstock Cache & Carry (GTA V military vehicles + weapons) | `military` | All, Vehicles, Aircraft, Heavy Weapons, Explosives | 9 veh, 8 wpn, $1,650,000–$6,500,000 | SPONSORED, FEATURED |
| **Ammu-Nation** (`ammu_nation`) | Ammu-Nation / Ammu-Nation Online (GTA V civilian firearms, ammo & armor) | `weapons_civilian` | All, Pistols, Revolvers, SMGs, Shotguns, Rifles, Snipers, Melee, Explosives, Special, Ammo & Armor | 70 wpn, 1 armor | SPONSORED, FEATURED |
| **Dynasty 8** (`dynasty_8`) | Dynasty 8 / Dynasty 8 Real Estate (GTA V apartments & garages; mansions postponed) | `properties_residential` | All, Apartments, Garages | 17 prop | FEATURED |
| **Maze Bank Foreclosures** (`maze_bank_foreclosures`) | Maze Bank Foreclosures (GTA V businesses, warehouses & foreclosures; mansions postponed) | `properties_business` | All, Warehouses, Commercial, Businesses | 22 prop | — |

Home-screen featured/sponsored order: **Frank Auto** (SPONSORED), **Warstock Cache & Carry** (SPONSORED), **Ammu-Nation** (SPONSORED), **Dynasty 8** (FEATURED), **Elitas Travel** (FEATURED).

---

## 3. Portrait phone UX / layout specification

### 3.1 Canvas, adapter and style

| Item | Spec |
|---|---|
| Logical canvas | **864 x 1536** (portrait 9:16). All coordinates below are logical units. |
| Current renderer | VISE 0.8.0 in-game DX12 overlay clipped to `vise.gameui.phone.screen_rect()` (`0.775,0.445,0.175,0.485` => **336 x 524 px** at 1920x1080). Scale uniformly with `u = min(w/864, h/1536)` (≈0.341 at 1080p), centre horizontally, fill leftover side bands with app background. Do not stretch text/images non-uniformly. |
| Future renderer | Native phone 512x512 RT Path B (`docs/re-deep/phone-3d-apps-1.0.2.1.md`). Keep a single `draw(adapter, rect)` layer; overlay and RT adapters consume the same logical scene. |
| Palette | bg `#0B0F18`, panel `#141B2A`, panel-2 `#1D2638`, stroke `#2B3750`, text `#F4F7FB`, muted `#9AA7BC`, accent teal `#00D1B5`, hot pink `#FF4D8D`, gold `#FFC857`, danger `#FF5C6C`, success `#33E0A1`. Merchant colors come from JSON (`color`). |
| Corners / borders | Cards radius 24 logical, rows 18, chips 999 (pill); 2-3 logical unit borders. |
| Typography | `vise.ui.draw_text` without `load_font` uses VISE's single default font size. For proper hierarchy, bundle an OFL-licensed TTF under `scripts/vibay/fonts/` and load **three** handles: `title 20px`, `body 13px`, `micro 11px` physical (on 1080p overlay); measure with `measure_text` and ellipsize. If no font file is acceptable, ship MVP with the default font and tune row heights around its fixed size. |
| Images | Reuse the 18 existing in-game PNG shots (`vibay/shots/<id>.png`, loaded with `vise.ui.draw_image`, cached by VISE). All other products draw a procedural tile: merchant color rounded rect + monogram/category glyph text (no new art assets). Always check `draw_image` return / `shot != null`; fall back to the procedural tile. |
| Input | `vise.input.just_pressed` (keyboard) and `vise.input.pad_just_pressed` (gamepad) **in tick**; render callback only reads UI state and draws. No game natives inside `on_hud`. |

### 3.2 Screen flow

```
Home (directory)
 ├─ category chip ──> filters merchant grid / Owned screen
 ├─ featured card ──> Merchant page
 └─ merchant tile ──> Merchant page
Merchant page
 ├─ tabs (LEFT/RIGHT)  ├─ Search chip -> Search keyboard -> filtered list
 ├─ row (ENTER) ──────> Product detail
 └─ BACKSPACE/B ──────> Home
Product detail
 ├─ ENTER/A = Buy / Buy Ammo / Owned(disabled)
 │    └─ Confirm sheet (ENTER confirm, BACKSPACE/B cancel)
 │         └─ PROCESSING -> PURCHASED / FAILED / refresh OWNED
 └─ BACKSPACE/B ──────> Merchant page (focused row preserved)
```

Global rule for `BACKSPACE/B`: cancel modal/keyboard first, else previous screen; at Home it closes the viBay app (phone stays open, same as today).

### 3.3 Screen layouts (logical 864 x 1536 unless noted)

**Common chrome**
- Outer padding `36`, bottom footer bar `h=96` at `y=1440` (status/receipt line + key hints).
- Header uses merchant color accent bar 6 high; wallet chip always top-right during browsing: `$12,345` (from store view; `$---` if unreadable).

**A. Home / Directory**
1. **Top bar** `y=0..156`: "viBay" title left, subtitle "Vice City's marketplace" under it, wallet chip right (`CASH $…`). Accent underline 4 high at `y=152`.
2. **Featured carousel** `y=172..532` (`h=360`): card width 760, gap 24, peek of next card; shows badge pill (`SPONSORED` gold / `FEATURED` muted), merchant name, headline, 1-line sub, mini monogram tile + "ENTER Open". LEFT/RIGHT moves one card when focus is in carousel.
3. **Category chips** `y=548..652` (`h=104`): horizontal pills from `home.categories`: All, Autos, Air & Sea, Military, Guns & Ammo, Property, Owned. Selected pill = accent teal; others panel-2. Horizontal scroll if overflow. DOWN from chips returns to merchant grid; UP from top row of grid focuses chips.
4. **Merchant grid** `y=668..1432`: 2 columns x 3 visible rows (tile `384 x 232`, gap 24; 6 tiles visible, continuous row-wise scroll). Tile content: 64x64 monogram rounded square in merchant color, merchant name, 2-line tagline (ellipsized), product count, optional `SPONSORED` mini-badge. Focused tile = 3-unit accent outline + slightly lighter fill. Scroll indicator: "1–6 of 12" + thin bar on right. UP/DOWN moves row by row (scrolls when crossing visible window); LEFT/RIGHT changes column; ENTER opens merchant. Category `Owned` opens the Owned screen instead of a merchant.
5. **Footer** `y=1440..1536`: left: connection/status or last purchase message; right/bottom micro hint: `UP/DN Move  L/R Tab  ENTER Open  BKSP Back`.

**B. Merchant page**
1. **Header** `y=0..128`: `BACK` pill (hint), monogram tile 64x64, merchant name + sponsored/featured badge, "N items" muted.
2. **Tabs** `y=136..228` (`h=92`): horizontal tabs from merchant `tabs` (All first). Active tab = accent pill; LB/RB also cycle. Keep selected tab visible (scroll offset). If merchant supports search, an extra `Search` chip sits at the end of this row; ENTER on it opens Search overlay. Search query text and "Clear" chip appear in the sub-bar when active.
3. **Sub-bar** `y=236..296` (`h=60`): left "Showing X of N" (or `Search: "k17" — X of N` + Clear); right optional filter hint.
4. **Product list** `y=304..1432` (`h=1128`): **viewport-based list, 5 rows visible** (`row_h=208`, gap 16 => 5×224-16=1104). Row layout:
   - image slot `224 x 156` at left (`x+20`, vertically centred): screenshot for the 18 shot-backed vehicles, procedural category/merchant tile otherwise; 22-round corners.
   - middle text column `x+264..x+650`: name (body/title font, ellipsized), second line muted: brand/type or weapons `category` / property `category`; third line optional status (e.g. `2 longarms limit` warnings only on detail, not list).
   - right block `x+660..x+828`: price right-aligned (`$18,000`), below it state pill: `OWNED` (success), `SOLD OUT` (none currently), or consumable hint (`AMMO`/`ARMOR`).
   - selected row: `panel-2` fill + accent 3-unit outline + 6-unit accent bar on left edge.
   - Rows scroll continuously one row per UP/DOWN; selected row is always kept visible; scrollbar + "x–y of N" in sub-bar.
   - Empty list: "Nothing here yet." / "No matches for \"…\"." with Clear hint.
5. **Footer** `y=1440..1536`: status/result line (color by kind) + hints `UP/DN Move  ENTER Details  L/R Tabs  BKSP Back`.

**C. Product detail**
1. **Hero** `y=0..500`: full-width media area (rounded panel margin 24), `864x500` visual: vehicle screenshot cover-fit or procedural merchant-color/category emblem; top-left overlay `BACK` hint; top-right state pill (`FOR SALE`, `OWNED`).
2. **Title block** `y=516..660`: product name (title font, 2 lines max), brand/merchant/category chips, owned/consumable indicator.
3. **Info panel** `y=672..1180` (scrollable only if overflow; normally fits):
   - vehicles: body class (Car/Bike/Sea/Air/Ground), game category; for aircraft: note "Owned aircraft: airport restricted-area incidents suppressed while inside Vice City International Airport"; for boats/jets: note about spawn location.
   - weapons: category, included ammo `N rounds`, ammo-pack option `+N rounds — $P`; if owned show "OWNED — weapon in inventory".
   - armor: "Refills all 6 body armor zones to max"; rejected when already full.
   - properties: location basis + coordinates (if POI-backed), explicit tag `viBay ledger ownership` and muted disclaimer "In-game property ownership is not simulated; viBay records this purchase in your save." For roadmap entries add `ROADMAP` badge and muted "Planned business — ledger purchase only".
4. **Price/action area** `y=1192..1432`: price large left, wallet line ("Wallet $12,345 -> $… after purchase"), primary action button (height 112):
   - `ENTER Buy — $X` (FOR SALE + enough cash)
   - `INSUFFICIENT CASH (need $D more)` (disabled)
   - `ENTER Buy Ammo — $P` or `ENTER Buy Ammo` for owned weapon / `Buy weapon first` if not owned
   - `ENTER Buy Armor — $1,500` / `Armor already full`
   - `OWNED` (disabled for vehicles/properties)
   - `PROCESSING…` (order pending; ignore repeated ENTER)
5. **Confirm sheet** (modal overlay `y=960..1536`, scrim `#000` 55%): title "Confirm purchase", product name, `Price $X`, `Wallet $Y -> $Z`, warnings (e.g., consumable, property ledger, weapon carry-slot behavior), buttons: `ENTER Confirm` (accent) and `BACKSPACE Cancel` (muted). BACKSPACE/B cancels. For ammo packs under $2,000 confirmation may be skipped after first purchase (optional toggle); vehicles, weapons, properties always confirm.
6. **Result**: footer/status shows `Purchased <name> for $X` (success), or friendly failure (`not enough cash`, `payment not confirmed`, `weapon grant failed — refunded`, `already owned`, `ledger unavailable`), plus a dismissible receipt chip in header for 8 seconds.

**D. Owned screen** (from Home `Owned` category): same list shell as Merchant page, tabs `All / Vehicles / Weapons / Properties`; data from ledger `owned_vehicles`, `owned_properties`, live `HAS_PED_GOT_WEAPON || IS_PED_CARRYING_WEAPON` (cached in tick, not called from render). Selecting an item opens its Product detail (Buy/OWNED state). Weapons show their merchant color; vehicles/properties show merchant color. Empty state: "You don't own anything yet."

**E. Search overlay** (from Merchant Search chip)
- Full-screen within phone: title "Search <Merchant>", query display (caret), on-screen **A-Z + 0-9 + space + dash + dot + GO + DEL** grid (6 columns x rows; cells 120x96; D-pad moves, ENTER appends / activates GO/DEL, BACKSPACE/B deletes last char, and when empty cancels search).
- Live case-insensitive substring filter over `name`, `model`, `id`, `category`, `tab`, `merchant`, `gta_v_analog`; result list uses the same row renderer; GO closes overlay back to Merchant page with query applied. This avoids needing OS/WebView text input and works with gamepad only.

### 3.4 Input mapping

| Screen | UP / DPAD_UP | DOWN / DPAD_DOWN | LEFT / DPAD_LEFT | RIGHT / DPAD_RIGHT | ENTER / A | BACKSPACE / B |
|---|---|---|---|---|---|---|
| Home | previous row; from grid top row -> category chips; in carousel no-op | next row / scroll; from chips -> grid | previous card (carousel) or chip | next card or chip | open card/merchant/chip (Owned opens Owned screen) | close viBay app |
| Merchant | previous row (scroll) | next row (scroll) | previous tab | next tab | open detail; on Search chip open search | back to Home (preserve selection) |
| Detail | (optional next action: Buy / Buy Ammo) | (optional previous action) | no-op | no-op | open Confirm sheet / execute quick ammo buy if owned | back to Merchant |
| Confirm sheet | no-op | no-op | no-op | no-op | confirm purchase | cancel back to Detail |
| Search | previous key row | next key row | previous key | next key | append char / GO / DEL | delete char; cancel when query empty |
| Owned | previous row | next row | previous tab | next tab | open detail | back to Home |

Optional global aliases: `LB`/`RB` = LEFT/RIGHT tabs, `START` closes app only from Home (not required). `F8` debug tile-launch and `F7` focus-log from existing `mf_ui.luau` can stay behind `config.debug`.

### 3.5 Direct-buy vs cart

**Use direct-buy with a confirmation sheet, not a cart, in the MVP.** Reasons:
- Purchases are asynchronous single-flight state machines (vehicle spawn+deduct+verify; weapon give+poll+ammo+verify; ledger write). A cart would need multi-reservation/partial-failure semantics across heterogeneous items (vehicles spawn in world, weapons go to inventory, properties go to a save blob).
- Existing `mf_store` already serializes one pending order; keeping one order avoids duping/race/refund complexity.
- GTA V internet stores are direct-buy per item.
- Roadmap if desired: "wishlist" (local only) rather than cart; or cart limited to one vehicle + one weapon + ammo with a staged queue — not recommended before atomicity tests pass.

### 3.6 Renderer and performance rules

- **No game natives in `vise.ui.on_hud`.** All native calls stay in `vise.on_tick`; UI tick handles input and queues orders; render callback reads a plain snapshot (`MFStore.get_view()`, ledger cache, weapon-owned cache, UI state).
- **Precompute list membership in tick or on state change**, not in draw. With 213 vehicles + 78 weapons + 39 properties, never iterate all products inside `on_hud` (20,000 loop-step budget per callback; `docs/ui/phone.md` L321). Cache the active merchant/tab/search result id array + scroll window; `draw` touches only the 5 visible rows / 3x2 tiles / 1 carousel card + peek.
- **Bounded draw calls**: aim ≤ 120 `draw_rect`/`draw_text`/`draw_image`/`draw_rect_outline` per frame. No per-frame texture load; `vise.ui.draw_image` caches by path; missing shots fall back to rects/text. Reuse procedural tiles instead of loading 195 new PNGs.
- **No canvas pixel loops** for this UI; `draw_rect`/`draw_text` immediate mode is enough. Use `canvas` only if a future hero banner/gradient needs cached pixel art.
- **Clipping**: top-level `push_clip_rect(phone rect)` then nested clip for list viewport and carousel; always `pop_clip_rect` (VISE auto-balances on error but keep explicit).
- **Text**: cache `measure_text` results per visible string/width in a small tick-refreshed table or compute only for visible rows; ellipsize 1–2 lines.
- **State snapshot** from store: `{wallet, busy, pending_kind, pending_id, last_txn, owned_vehicles_bitset, owned_properties_bitset, weapon_owned, ledger_ready, ledger_error}`; update in tick, read in draw (plain tables/numbers).

---

## 4. Vehicle catalog

### 4.1 Method

- Source universe: **329** GTA VI 1.0.2.1 vehicles (`scarlett-1.0.2.1-assets.json`, `vehicle_catalog.hpp`); 5 legacy `.text`-only extras excluded (`comet`, `fbi`, `hydra`, `insurgent`, `insurgent2` — not in the 329; do not use).
- Draft selects **213** vehicles across 9 vehicle-selling merchants (including Warstock's 9 vehicles): `car 129, bike 27, sea 31, air 21, ground 5`.
- Verification of the 213: **18 `in_game_tested`**, **54 `binary_verified`** (46 additional + 8 of the 18), **149 catalog-only (`catalog_mm3_verified`)**. All 213 hashes equal `vehicles.catalog[].mm3_lo64` and `vehicle_catalog.hpp`.
- Not selected: 116 of the 329 catalog vehicles. Of those, 38 are trains (8), trailers (28) and damage variants (2); the rest are unselected emergency, industrial, utility, service, commercial and duplicate-class models (e.g., buses, excavator, garbage trucks, unselected off-road/work rigs). They remain easy to add later via the same generator/pipeline if desired.
- Every vehicle entry carries `body_class` (`car|bike|sea|air|ground`), `is_aircraft`, `airport_access`, `game_category`, `tab`, `merchant`, `price`, `shot`, verification flags and source. **UI/tab filtering uses `merchant` + `tab`, not `game_category`**.

| Merchant | Count | Tabs (count) | Price range | Body classes | Representative models |
|---|---:|---|---|---|---|
| Frank Auto | 31 | compacts (6), sedans (10), suvs (5), muscle (7), sports (3) | $9,000–$65,000 | car | Nagasaki Tao (`tao`, $9,000); Albany Primo (`primo`, $16,500); Vapid Dominator (`dominator`, $34,000); Declasse Akane (`akane`, $65,000) |
| Sunshine Super Autos | 46 | off_road (12), pickups_trucks (9), vans (5), sports_classics (4), sports (4), work (12) | $15,000–$210,000 | car | HVY Airtug (`airtug`, $15,000); '74 Bravado Youga (`youga2`, $38,000); Bravado Swamp Blaster (`swamp`, $70,000); MTL CR5013 (`crane`, $210,000) |
| Premium Deluxe Motorsport | 33 | sports (19), coupes (3), suvs (11) | $65,000–$230,000 | car | Vapid Shifter (`shifter`, $65,000); Benefactor Spritz (`spritz`, $130,000); Benefactor Schafter S (`schafters`, $160,000); Coil Raiden (`raiden`, $230,000) |
| Legendary Motorsport | 13 | super (5), sports (3), sports_classics (5) | $95,000–$2,750,000 | car | '64 Invetero Coquette (`coquette2`, $95,000); Bravado Banshee (`banshee`, $145,000); Pegassi Tempesta (`tempesta`, $1,600,000); Progen Emerus (`emerus`, $2,750,000) |
| Luxury Autos | 6 | super (3), luxury (3) | $240,000–$2,850,000 | car | Ascot Paragon (`paragon`, $240,000); Buckingham Jubilee (`jubilee`, $420,000); Truffade Thrax (`thrax`, $2,600,000); Pegassi Vitello (`vitello`, $2,850,000) |
| Pedal & Metal | 27 | motorcycles (18), bicycles (9) | $900–$62,000 | bike | Boomazoom (`mobilityscooter`, $900); Maibatsu Sanchez (`sanchez`, $7,500); Nagasaki SFB 1000 (`sfb1000`, $30,000); Western Sovereign 107 (`sovereign107`, $62,000) |
| Elitas Travel | 17 | planes (11), helicopters (6) | $260,000–$2,400,000 | air | Bottcher Duster (`duster`, $260,000); Buckingham Maverick (`maverick`, $950,000); Bottcher 015A (`jet2`, $1,500,000); Airmule (`airmule`, $2,400,000) |
| Dock Tease | 31 | boats (24), watercraft (7) | $6,000–$720,000 | sea | Inflatable Towring (`inflatabletowring`, $6,000); Calder Torlan (`torlan`, $60,000); Rugger Fortune (`fortune`, $160,000); Airgator Airboat 09 (`airgator`, $720,000) |
| Warstock Cache & Carry | 9 | vehicles (5), aircraft (4) | $1,650,000–$6,500,000 | air, ground | annihilator (`annihilator`, $1,650,000); Buckingham Valkyrie (`valkyrie`, $2,250,000); Hauners APC (`apc`, $3,750,000); Hauners P-996 LAZER (`lazer`, $6,500,000) |

### 4.2 The 18 existing live-tested vehicles (continuity table)

| Model | Display name | Hash (`mm3_lo64`) | Price | New merchant / tab | Verification |
|---|---|---|---:|---|---|
| `buffalo` | '07 Bravado Buffalo | `0x4A107770FE63D53A` | $42,000 | Frank Auto / `muscle` | `in_game_tested` |
| `futo` | '85 Karin Futo | `0x4C4015FEB328AF2C` | $18,000 | Frank Auto / `sports` | `in_game_tested` |
| `akane` | Declasse Akane | `0x81C17FD1616D25F4` | $65,000 | Frank Auto / `sports` | `in_game_tested` |
| `sultan` | Emperor Sultan | `0x17E47FD641C94862` | $55,000 | Frank Auto / `sports` | `in_game_tested` |
| `sandking_4dr` | Vapid Sandking XL | `0x5414B212485DF7C9` | $135,000 | Sunshine Super Autos / `pickups_trucks` | `in_game_tested` |
| `banshee` | Bravado Banshee | `0x4892BE1F9E76DE37` | $145,000 | Legendary Motorsport / `sports` | `in_game_tested` |
| `comet7` | Pfister Comet S2 | `0xF061C09618DF81F2` | $185,000 | Legendary Motorsport / `sports` | `in_game_tested` |
| `cheetah2` | '95 Grotti Cheetah | `0xA7F6AF9F0637077C` | $295,000 | Legendary Motorsport / `sports_classics` | `in_game_tested` |
| `sanchez` | Maibatsu Sanchez | `0x10D323D555AC74DB` | $7,500 | Pedal & Metal / `motorcycles` | `in_game_tested` |
| `manchez` | Maibatsu Manchez | `0x502184DCCEADEC47` | $9,500 | Pedal & Metal / `motorcycles` | `in_game_tested` |
| `dodo` | Mammoth Dodo | `0xAFBE251620DAF34D` | $480,000 | Elitas Travel / `planes` | `in_game_tested` |
| `maverick` | Buckingham Maverick | `0x7261F9EAA39B720E` | $950,000 | Elitas Travel / `helicopters` | `in_game_tested` |
| `dinghy` | Dingus Como | `0xCA0D7CD291657C2A` | $32,000 | Dock Tease / `boats` | `in_game_tested` |
| `marquis` | Calder Marquis | `0xBACEFD457E065833` | $240,000 | Dock Tease / `boats` | `in_game_tested` |
| `airgator` | Airgator Airboat 09 | `0x10880FEC5B245C35` | $720,000 | Dock Tease / `boats` | `in_game_tested` |
| `rhino` | Hauners Rhino Tank | `0x833F7939ECB6A4E3` | $3,200,000 | Warstock Cache & Carry / `vehicles` | `in_game_tested` |
| `buzzard` | Bottcher Buzzard | `0x964E35F77D2E6F77` | $1,850,000 | Warstock Cache & Carry / `aircraft` | `in_game_tested` |
| `lazer` | Hauners P-996 LAZER | `0x6C0088BE0B1440A1` | $6,500,000 | Warstock Cache & Carry / `aircraft` | `in_game_tested` |

### 4.3 Warstock military vehicles and all aircraft

| Model | Name | Hash (`mm3_lo64`) | Game category | Tab | Price | Verification |
|---|---|---|---|---|---:|---|
| `apc` | Hauners APC | `0x3E44C05A19E2EBBD` | `military` | `vehicles` | $3,750,000 | `catalog_binary_verified` |
| `brigade` | Hauners Brigade | `0x813B4B530E463889` | `military` | `vehicles` | $4,100,000 | `catalog_binary_verified` |
| `rhino` | Hauners Rhino Tank | `0x833F7939ECB6A4E3` | `military` | `vehicles` | $3,200,000 | `in_game_tested` |
| `ridgway` | Hauners Ridgway | `0x4F0A932DE35A0E73` | `military` | `vehicles` | $2,850,000 | `catalog_mm3_verified` |
| `riot` | Brute Police Riot | `0x0BB9FDEFC4BDE3DB` | `emergency` | `vehicles` | $1,950,000 | `catalog_mm3_verified` |
| `annihilator` | annihilator | `0x1D2791CEE56C976B` | `helicopters` | `aircraft` | $1,650,000 | `catalog_binary_verified` |
| `buzzard` | Bottcher Buzzard | `0x964E35F77D2E6F77` | `helicopters` | `aircraft` | $1,850,000 | `in_game_tested` |
| `lazer` | Hauners P-996 LAZER | `0x6C0088BE0B1440A1` | `military` | `aircraft` | $6,500,000 | `in_game_tested` |
| `valkyrie` | Buckingham Valkyrie | `0x8BE72B3190F3264E` | `military` | `aircraft` | $2,250,000 | `catalog_mm3_verified` |

All 21 aircraft (`is_aircraft=true`, `airport_access=true`): `216cstreamer, airmule, dodo, duster, duster2, jet, jet2, mallard, mammatus, nimbus, shamal, cargobob, maverick, seasparrow, supervolito, swift, volatus, annihilator, buzzard, lazer, valkyrie`.

### 4.4 Vehicle risks and findings

1. **`airgator` is a boat, not an aircraft.** Existing `mf_config.luau` / `catalog.json` put it in category `air`, but the 1.0.2.1 asset catalog and VISE catalog classify it as `boats_watercraft` ("Airgator Airboat 09"). New draft puts it under `dock_tease`/`boats`, `body_class: "sea"`, `is_aircraft: false`. **`mf_store.luau` airport logic (`info.category == "air"`) must switch to `is_aircraft`** so `airgator` no longer suppresses airport wanted level, while military aircraft (`lazer`, `buzzard`, `annihilator`, `valkyrie`) now correctly qualify as owned aircraft when claimed/owned.
2. **Military aircraft ownership**: `lazer`, `buzzard` (and new `annihilator`, `valkyrie`) are 20 aircraft entries; claim logic must match model hash + 35m and mark `is_aircraft`; airport suppression then applies only while the player is inside the owned aircraft within bounds.
3. **`riot` (Brute Police Riot)** is an emergency vehicle sold via Warstock; driving a police vehicle may trigger vanilla wanted behavior regardless of ownership flags. Live-test before shipping or drop from sale.
4. **Catalog-only models** (149) are from the 329 asset catalog (`vehicles.tsv`/GXT) but not directly proven in `.exe`. First live purchase of each is the verification; batch-test via spawn matrix if needed. Never add arbitrary GTA V names (e.g., `adder`, `zentorno`, `insurgent`, `hydra`) — they are not in the 329.
5. **Boats/aircraft delivery position**: existing flow spawns 7m in front of player at `z+0.5`. On land this may place boats awkwardly; aircraft at the airport works (Phase 2). Roadmap: per-merchant delivery anchors (marina/airfield) or nearest water node. For MVP keep existing flow; warn/notify in detail UI for boats ("spawns in front of you — best bought near water").
6. **Spawn/fade**: new vehicle screenshots do not exist; only 18 existing shots are packaged. Use monotone merchant-color + monogram tiles for the rest (no new art). If screenshots are later wanted, capture in-game with the Phase 2 scripted camera like the original 18.
7. **Pricing guidance** (mod-side, GTA-scale; `MFEconomy` uses integer dollars): compacts/sedans $9k–$25k; SUVs/pickups $28k–$145k; muscle $34k–$62k; sports $65k–$310k; super $1.6M–$2.85M; luxury $240k–$420k; classic/collector $28k–$295k; motorcycles $7.5k–$62k; bicycles $900–$4.5k; boats/watercraft $6k–$720k; planes $260k–$2.4M; helicopters $950k–$2.15M; military ground $1.95M–$4.1M; military aircraft $1.65M–$6.5M. Prices are chosen by MoreFun; game stock prices are not used/unverified.

---

## 5. Weapons, ammo and armor

### 5.1 Verified identifier basis

- **117-key VISE catalog** (`weapon_catalog.hpp`): keys validated by `IS_WEAPON_VALID`, individually granted via Scarlett's weapon inventory transaction; categories: pistols, revolvers, SMGs, shotguns, rifles, snipers, heavy, explosives, melee, tools/sports.
- **78 selected weapons**: all 51 firearms (9 pistols, 5 revolvers, 8 SMGs, 12 shotguns, 12 rifles, 5 snipers), 9 heavy/launchers of which 7 are Warstock and 2 special are Ammu-Nation (`Coil Shocker`, `Arras Flasher`), 4 explosives (3 Ammu-Nation, `Sticky Bomb` Warstock), 14 melee (Ammu-Nation). Tools/sports and duplicate weapon-variant melee items are excluded (not sold by GTA V internet stores).
- 53 of the 78 also match a binary-verified `weaponspec_*` JOAAT32 identifier from `combat-weapons-law-1.0.2.1.md`; remaining 25 use the key from `weapon_catalog.hpp` and have `weaponspec_joaat32_verified_in_binary: false`. No hash discrepancies were found in the selected set.
- Full per-item table (name, key, tab/category, price, ammo pack, `weaponspec` where verified) is generated below from the JSON draft.

### 5.2 Granting a weapon in GTA VI 1.0.2.1 (verified plan)

1. **Availability check (once at init):** `vise.native.resolve("VISE::_GIVE_ITEM_TO_PED") ~= nil` (offered only on 1.0.2.1 after task-pin helpers are verified). If absent, disable weapons/properties UI gracefully.
2. **Precheck:** `WEAPON::IS_WEAPON_VALID(item_hash)` (`0xA30CCB4C6C838EE9`, `u32->b`); read ownership via `WEAPON::HAS_PED_GOT_WEAPON(ped, key, 0, false)` (`0x770BD74372134FD0`, `h,u32,i32,b->b`) or `WEAPON::IS_PED_CARRYING_WEAPON(ped, key)` (`0x2BD74AAD0D65E791`, `h,u32->b`). If owned, show `OWNED` and only offer ammo pack.
3. **Wallet:** check `MFEconomy.get_balance(...) >= price`; debit via existing `MFEconomy.spend(...)` and verify `wallet == old - price` after `verify_delay_s = 0.25` (same pattern as vehicles). If debit fails, do not grant.
4. **Grant (async):** `vise.native.call("VISE::_GIVE_ITEM_TO_PED", "h,u32,i32,i32->i32", ped, item_hash, 1, 3)`
   - hash `0x5649534547495631` ("VISEGIV1"), implemented in `core/src/item_give.cpp` via 10-cell `WEAPON::_GIVE_WEAPON_TO_PED_WITH_OPTIONS` (`0xF6B90B9A3B4F8493`, handler RVA `0x04A87F20`), pinning the async task.
   - `count = 1` (docs: count 1..65535; for a weapon use 1). `fit = 3` = **store without equipping** (keeps current weapon; avoids swaps/drops); `fit = 2` swaps/removes replaced item; `fit = 0` equips only if space; **avoid `fit = 1`** (drops replaced weapon on ground). Return `1` = game accepted, `0` = refused.
   - One weapon grant per pending order; never bulk-grant. `VISE::_GIVE_ITEM_TO_PED` returns before the item exists; **do not** read ownership in the same tick.
5. **Poll & verify:** each tick for up to ~4 s check `HAS_PED_GOT_WEAPON || IS_PED_CARRYING_WEAPON`. On success grant initial ammo (step 6); on timeout/refusal refund with `VISE::_ADD_CASH(WALLET, price)` (positive delta) and log `[MF][TXN] kind=weapon ... reason=weapon_grant_failed|weapon_verify_timeout`.
6. **Initial ammo / ammo pack:** read `ammoType = WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON(ped, item_hash)` (`0xCD94608B80152C74`, `h,u32->u32`). If `ammoType != 0`, call `WEAPON::SET_PED_AMMO_BY_TYPE(ped, ammoType, qty, 0)` (`0xEE189281A02E1E0F`, `h,u32,i32,u32->`) with the catalog `default_ammo` (initial grant) or `ammo_pack.qty` (refill). Optional helper like VISE trainer: `SET_CURRENT_PED_WEAPON(ped, key, true, 0, false, false, 4)` then `WEAPON::_REFILL_AMMO_IN_CURRENT_PED_WEAPON(ped)` (`0x543FAA0BF5D54848`, `h->b`) — but don't leave the newly bought weapon equipped if you want non-disruptive store behavior. Verify ammo only if a safe read is available; otherwise treat a successful native call as refill done and log.
7. **Atomicity choice:** The draft recommends **debit-first + refund on failure** for weapons/armor/properties because grants can be refused/timeout and refunds are deterministic via `VISE::_ADD_CASH`; existing vehicles keep their proven spawn-then-spend flow (no regression). If debit-first is adopted, make `MFEconomy.spend` + verify a small staged state (`debit_pending -> debit_verify -> grant -> grant_poll -> done/refund`), still single-flight.
8. **Carry limits & safety:** default 2 longarms (class 3), 2 shortarms (class 2), 1 class-1 weapon; `INVENTORY::_SET_LONGARM_CARRY_LIMIT` (`0x8534B36C6846E0EF`) hard-clamps at 50. `fit=3` is safest for a store (no drop/evict storm). Never call `WEAPON::SET_AMMO_IN_CLIP` with a weapon hash — 1.0.2.1 ABI is `(Ped[16B], Guid* weaponGuid[8B], i32 ammo)` and passing a u32 crashes. `WEAPON::GET_MAX_AMMO` takes an out pointer (`h,u64,u32->b`) and is awkward from Luau; use catalog `default_ammo`/`ammo_pack.qty` instead of calling it. `WEAPON::GIVE_WEAPON_TO_PED`, `ADD_AMMO_TO_PED`, `REMOVE_ALL_PED_WEAPONS`, `MONEY::*` do **not** exist on 1.0.2.1.

### 5.3 Armor (Ammu-Nation "Ammo & Armor")

- Product `body_armor_full_refill` — **$1,500** — full 6-zone body armor refill.
- Read current total: `PED::_GET_PED_TOTAL_ARMOUR(ped)` (`0x6FC6758E4241EB7C`, `h->f32`); reject if ≥599.0 (already full).
- Per zone 0..5: `max = PED::_GET_PED_MAX_ARMOUR_ON_BODY_PART(ped, zone)` (profile name **`PED::_GET_PED_MAX_ARMOUR_ON_BODY_PART`**, hash `0x9B2B5774602469A3`, `h,i32->f32`; trainer alias `GET_PED_MAX_ARMOUR_BODY_PART`); fallback `100.0f` if max invalid/≤0 (trainer fallback). Then `PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART(ped, max, zone, false)` (`0xD4074D363491668F`, `h,f32,i32,b->`).
- Verify total increased after setting; log `[MF][TXN] kind=armor ok=true`.
- **Trap:** `PED::SET_PED_ARMOUR` (`0x344739AAF8F29535`) on 1.0.2.1 writes a millisecond expiry timestamp to `CPedECS_C3E+0x10` — it is not armor. `docs/re-deep/law-peds-world-1.0.2.1.md` L23, L217-236.

### 5.4 Weapons tables (from JSON draft)

| Tab | Weapon | Item hash | Price | Ammo pack | `weaponspec` (JOAAT-verified where shown) |
|---|---|---|---:|---|---|
| Ammu-Nation · `pistols` | Duke 1922 | `0x63701876` | $1,800 | 120 / $300 | `weaponspec_pistol_service_default` |
| Ammu-Nation · `pistols` | Fairview Kalinga .50 | `0x29EB8AE0` | $5,500 | 120 / $300 | `weaponspec_pistol_fiftycal_default` |
| Ammu-Nation · `pistols` | Girardi ES18 | `0xB46F4EFE` | $3,200 | 150 / $300 | `weaponspec_pistol_military_burst` |
| Ammu-Nation · `pistols` | Girardi ES9 | `0x362C337E` | $2,200 | 120 / $300 | `weaponspec_pistol_military_default` |
| Ammu-Nation · `pistols` | Klose K17 | `0x5875B5DC` | $2,500 | 120 / $300 | `weaponspec_pistol_polymer_default` |
| Ammu-Nation · `pistols` | Klose K17 MCD | `0x58A6DAA2` | $4,200 | 150 / $300 | `weaponspec_pistol_polymer_auto` |
| Ammu-Nation · `pistols` | Schlamm DRX | `0x9FCAD864` | $2,800 | 120 / $300 | `weaponspec_pistol_tactical_default` |
| Ammu-Nation · `pistols` | Scorpio Nipper .38 | `0xA0F6D6A7` | $1,500 | 120 / $300 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `pistols` | Pistol | `0x7F0243FE` | $2,000 | 120 / $300 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `revolvers` | Duke Mustang .357 | `0x63900E61` | $4,800 | 90 / $300 | `weaponspec_revolver_magnum_default` |
| Ammu-Nation · `revolvers` | Hawk & Little .38 | `0xB0942FB7` | $3,600 | 90 / $300 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `revolvers` | Hawk & Little Morgan | `0x796A1F2A` | $5,200 | 90 / $300 | `weaponspec_revolver_long_default` |
| Ammu-Nation · `revolvers` | Scorpio Akulus | `0xA96D4140` | $6,800 | 90 / $300 | `weaponspec_revolver_heavy_default` |
| Ammu-Nation · `revolvers` | Wortham WCR1 | `0x40C2BFB8` | $4,000 | 90 / $300 | `weaponspec_revolver_compact_default` |
| Ammu-Nation · `smgs` | AdB PD-90 | `0x78F78BAD` | $11,000 | 250 / $900 | `weaponspec_smg_assault_default` |
| Ammu-Nation · `smgs` | BZI Vatra | `0x5EA6E528` | $12,500 | 250 / $900 | `weaponspec_smg_heavy_default` |
| Ammu-Nation · `smgs` | Deever Tech DSG | `0x3B209582` | $13,500 | 250 / $900 | `weaponspec_smg_tactical_default` |
| Ammu-Nation · `smgs` | Schlamm DW-9 | `0x42A2194A` | $12,000 | 250 / $900 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `smgs` | Vom Feuer VF5 | `0x9B877501` | $8,500 | 250 / $900 | `weaponspec_smg_compact_default` |
| Ammu-Nation · `smgs` | Vom Feuer VF5C | `0xEDDA1BF8` | $9,000 | 250 / $900 | `weaponspec_smg_compact_short` |
| Ammu-Nation · `smgs` | Wortham W-10 | `0x241C85A2` | $7,500 | 250 / $900 | `weaponspec_smg_micro_default` |
| Ammu-Nation · `smgs` | Zhang Wu Type 9 | `0x817F229B` | $9,500 | 250 / $900 | `weaponspec_smg_machine_default` |
| Ammu-Nation · `shotguns` | Fortune & Son Gorse 425 | `0x73C0E6BD` | $5,800 | 80 / $700 | `weaponspec_shotgun_pumpaction_short` |
| Ammu-Nation · `shotguns` | Fortune & Son Moreland 850 | `0xF238661C` | $7,200 | 80 / $700 | `weaponspec_shotgun_pumpaction_default` |
| Ammu-Nation · `shotguns` | Girardi AZ1200 | `0x2E40179C` | $12,000 | 80 / $700 | `weaponspec_shotgun_semiauto_default` |
| Ammu-Nation · `shotguns` | Girardi Super400 | `0xA4C51AAE` | $15,000 | 80 / $700 | `weaponspec_shotgun_combat_default` |
| Ammu-Nation · `shotguns` | Girardi Verro | `0x218CBD7D` | $10,500 | 80 / $700 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `shotguns` | Goodwin Comshot 12 | `0x8A47693C` | $16,500 | 80 / $700 | `weaponspec_shotgun_assault_default` |
| Ammu-Nation · `shotguns` | Kozlov KVGA-12 | `0x62315124` | $18,500 | 80 / $700 | `weaponspec_shotgun_auto_default` |
| Ammu-Nation · `shotguns` | Mason & Keen Longshot | `0x6EE185AC` | $9,500 | 80 / $700 | `weaponspec_shotgun_double_default` |
| Ammu-Nation · `shotguns` | Mason & Keen Shortstraw | `0xDD26FA33` | $8,500 | 80 / $700 | `weaponspec_shotgun_double_short` |
| Ammu-Nation · `shotguns` | Shrewsbury Drifter | `0x3A7F4DE1` | $7,800 | 80 / $700 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `shotguns` | Shrewsbury Hobo | `0xF6A49C8C` | $4,200 | 80 / $700 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `shotguns` | Shotgun | `0xE33BF980` | $6,500 | 80 / $700 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `rifles` | AdB FRA | `0xD20C3144` | $24,000 | 240 / $1,200 | `weaponspec_autorifle_battle_default` |
| Ammu-Nation · `rifles` | Duke 556 | `0x298D4E30` | $18,000 | 240 / $1,200 | `weaponspec_autorifle_carbine_default` |
| Ammu-Nation · `rifles` | Hillinger Heathen | `0x1CDD313E` | $19,500 | 240 / $1,200 | `weaponspec_autorifle_bullpup_default` |
| Ammu-Nation · `rifles` | Kozlov Hind | `0x01B42DD9` | $16,500 | 240 / $1,200 | `weaponspec_autorifle_assault_short` |
| Ammu-Nation · `rifles` | Kozlov KZ-59 | `0x5DD5E66D` | $17,000 | 240 / $1,200 | `weaponspec_autorifle_assault_default` |
| Ammu-Nation · `rifles` | Vom Feuer VF-G1 | `0xB371B958` | $21,000 | 240 / $1,200 | `weaponspec_autorifle_special_default` |
| Ammu-Nation · `rifles` | Hawk & Little Mediator | `0xE685E32F` | $26,000 | 180 / $1,200 | `weaponspec_tacrifle_carbine_default` |
| Ammu-Nation · `rifles` | Hillinger M306 | `0xACBF3E81` | $32,000 | 180 / $1,200 | `weaponspec_tacrifle_marksman_default` |
| Ammu-Nation · `rifles` | Hillinger M306 TMR | `0xCF339C0D` | $38,000 | 180 / $1,200 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `rifles` | Wortham W-14 | `0x77080F3E` | $29,000 | 180 / $1,200 | `weaponspec_tacrifle_hunting_default` |
| Ammu-Nation · `rifles` | Wortham W-22 | `0x5694B416` | $27,500 | 180 / $1,200 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `rifles` | Assault Rifle | `0xA13BCF8E` | $14,000 | 240 / $1,200 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `snipers` | Fairview FF-50 | `0xF6F083A9` | $62,000 | 60 / $1,500 | `weaponspec_sniper_heavy_default` |
| Ammu-Nation · `snipers` | Fairview FF-SR | `0x2F824957` | $45,000 | 60 / $1,500 | `weaponspec_sniper_service_default` |
| Ammu-Nation · `snipers` | Fortune & Son Laird 350 | `0x13A8DC79` | $38,000 | 60 / $1,500 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `snipers` | Shrewsbury SM-69 | `0x3DB03763` | $55,000 | 60 / $1,500 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `snipers` | Shrewsbury SMS-01 | `0xC4E9D4ED` | $70,000 | 60 / $1,500 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Warstock · `heavy_weapons` | AdB M350 Combat MG | `0xD1882243` | $28,000 | 300 / $2,000 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Warstock · `heavy_weapons` | Goodwin LMG 6 | `0xF2FB85F4` | $32,000 | 300 / $2,000 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Warstock · `heavy_weapons` | Arras Bullhead | `0x9C7767FE` | $55,000 | 20 / $4,000 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Warstock · `heavy_weapons` | Deever Tech GLR40 | `0x7115D13A` | $38,000 | 20 / $3,500 | `weaponspec_launched_grenade_default` |
| Warstock · `heavy_weapons` | Hauners H-AT RPG | `0x1FEF3CBD` | $45,000 | 20 / $4,500 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Warstock · `heavy_weapons` | Hillinger Boomer | `0x9A605B86` | $34,000 | 20 / $3,500 | `weaponspec_launched_compactgl_default` |
| Ammu-Nation · `special` | Arras Flasher | `0xCECD88AB` | $2,500 | 25 / $400 | `weaponspec_special_flaregun_default` |
| Ammu-Nation · `special` | Coil Shocker | `0xF591E1D5` | $7,500 | 25 / $800 | `weaponspec_special_stungun_default` |
| Warstock · `heavy_weapons` | Hauners H-AT (Homing) | `0x5DDF8E20` | $62,000 | 20 / $6,000 | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `explosives` | Flash Grenade | `0x82ACE2D4` | $600 | 10 / $500 | `weaponspec_thrown_flashbang_default` |
| Ammu-Nation · `explosives` | Frag Grenade | `0xC24E18BF` | $900 | 10 / $500 | `weaponspec_thrown_grenade_default` |
| Ammu-Nation · `explosives` | Molotov | `0x517AB3F0` | $500 | 10 / $500 | `weaponspec_thrown_molotov_default` |
| Warstock · `explosives` | Sticky Bomb | `0x25EAE03C` | $1,500 | 10 / $500 | `weaponspec_thrown_bomb_default` |
| Ammu-Nation · `melee` | Aluminum Bat | `0xA856495A` | $220 | — | `weaponspec_melee_bat_metal` |
| Ammu-Nation · `melee` | Baseball Bat | `0x29E48687` | $150 | — | `weaponspec_melee_bat_default` |
| Ammu-Nation · `melee` | Baton | `0x304358ED` | $280 | — | `weaponspec_melee_baton_default` |
| Ammu-Nation · `melee` | Brass Knuckles | `0xE9578D10` | $180 | — | `weaponspec_melee_knuckle_default` |
| Ammu-Nation · `melee` | Bushcraft Knife | `0x8D6185FC` | $240 | — | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `melee` | Chef's Knife | `0x98E79C22` | $120 | — | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `melee` | Cleaver | `0xD5B28DE0` | $160 | — | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `melee` | Combat Knife | `0x4969611C` | $320 | — | `weaponspec_melee_knife_combat` |
| Ammu-Nation · `melee` | Crowbar | `0xD39BACD9` | $190 | — | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `melee` | Hunting Knife | `0x6B992EEE` | $260 | — | `weaponspec_melee_knife_default` |
| Ammu-Nation · `melee` | Machete | `0xED6E6008` | $300 | — | `weaponspec_melee_machete_default` |
| Ammu-Nation · `melee` | Sledgehammer | `0x027DF103` | $380 | — | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `melee` | Switchblade | `0x3DEF9F33` | $210 | — | `weaponspec_melee_knife_switchblade` |
| Ammu-Nation · `melee` | Wrench | `0x6531E559` | $140 | — | `weaponspec_joaat32_verified_in_binary: false` (key from `weapon_catalog.hpp`) |
| Ammu-Nation · `ammo_armor` | Body Armor - Full 6-Zone Refill | `0xD4074D363491668F` (native) | $1,500 | — | grant: `PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART` (`h,f32,i32,b->`) |

**Unverified / explicitly not included:** GTA V's "Minigun" has no direct key named Minigun in the 117-key `weapon_catalog.hpp`. Closest verified heavy entries are `AdB M350 Combat MG` (`0xD1882243`), `Goodwin LMG 6` (`0xF2FB85F4`), and `Arras Bullhead` (`0x9C7767FE`, role to be confirmed in-game). Do not ship an invented minigun hash. To verify a candidate `weaponspec_*` identifier live: compute `vise.joaat("weaponspec_...")`, check `WEAPON::IS_WEAPON_VALID(key) == true`, then test `VISE::_GIVE_ITEM_TO_PED(ped, key, 1, 3)` on a backed-up test save and poll `HAS_PED_GOT_WEAPON`; only add to the catalog after it appears in hand/inventory and survives save-load. Same recipe for any missing weapon.

### 5.5 Weapon pricing guidance

Pistols $1.5k–$5.5k; revolvers $3.6k–$6.8k; SMGs $7.5k–$13.5k; shotguns $4.2k–$18.5k; rifles $14k–$38k; snipers $38k–$70k; melee $120–$380; throwables $500–$1,500; special (taser/flare) $2.5k–$7.5k; Warstock heavy weapons $28k–$62k. Ammo packs: pistol/revolver $300, SMG $900, shotgun $700, rifle $1,200, sniper $1,500, explosives $500, special $400–$800, heavy LMG $2,000, launchers/heavy $3,500–$6,000. Armor refill $1,500. All mod-side, GTA-scale.

---

## 6. Properties and businesses

### 6.1 GTA V internet property types mapped to viBay

| GTA V internet property type | GTA V source | Draft handling | Verified in 1.0.2.1? |
|---|---|---|---|
| Apartments (low/mid/high-end, beachfront/stilt) | Dynasty 8 | Dynasty 8: 3 POI-backed apartments | Location yes (POI); ownership native no |
| Garages (small/medium/large, owned garages) | Dynasty 8 | Dynasty 8: 14 POI-backed garages | Location yes (POI); ownership native no |
| Small storage / warehouses | Maze Bank Foreclosures | Maze Bank: 2 POI-backed small storage + roadmap medium/large cargo warehouse | Location for storage yes; ownership no |
| Commercial sites (auto shop, dealership, contracting, timber, retail, motel) | Maze Bank Foreclosures | Maze Bank: 6 POI-backed commercial entries | Location yes (POI); ownership no |
| Vehicle warehouse / bunker / hangar | Maze Bank Foreclosures | Roadmap entries (no verified GTA VI POI assigned) | No (roadmap) |
| Businesses: taxi, weed farm, cocaine lockup, meth lab, counterfeit cash, document forgery, nightclub, arcade, salvage yard | Maze Bank Foreclosures / GTA Online businesses | Roadmap entries in draft, ledger-purchasable only | No (roadmap; GTA V archetypes, no GTA VI POI mapping verified) |
| Mansions | Dynasty 8 / Maze Bank | **Excluded (postponed by user)** | — |

### 6.2 What is actually verified for GTA VI 1.0.2.1 real estate

- The game **has** a real-estate/estate subsystem: `MISC::_GET_CURRENT_OWNED_ESTATES` (`0x7D0EAC92549AC8DD`, RVA `0x0445DCA0`, `->u64`), `MISC::_GET_ALL_OWNED_ESTATE_ITEMS` (`0xDD2D3F7F25C4288A`), `MISC::_GET_REAL_ESTATE_HASHES` (`0x0AA0D35B0AD89469`), `MISC::_GET_ALL_ESTATES` (`0xB735284B7A23BA3C`, `i32,b->u64`), `MISC::_GET_CURRENT_OWNED_ESTATES_FOR_CHARACTER` (`0xB444D69D74E254E2`), `MISC::_GET_OWNED_ESTATE_HASHES_FOR_CHARACTER` (`0xAEC2F0891F05374F`), `MISC::_GET_OWNED_ESTATE_LOTS_FOR_CHARACTER` (`0x8CAFBB99DFF17B5F`) exist in the 1.0.2.1 profile with static handler verification (`graphics-script-tasks-1.0.2.1.md` L100-139, L358-412; `mf_native.luau` properties list). There are also `_GET_PROPERTY_INFO`, `_GET_PROPERTY_LABEL_HASH`, `_GET_ALL_LOCATION_ASSETS`, `_TRY_GET_LOCATION_ASSET`, `_SET_CACHED_ESTATE_GUID` (`0x2F4A88ADBC88B9E7`), `_SET_SUPPRESSED_ESTATE_FLAGS` (`0xC5445812B8BAA3E4`) and `PERSCHAR::_TRY_TO_CLAIM_PERSCHAR_OWNERSHIP` (`0x57C323B6CFB9608F`).
- **No verified native to purchase a property, set estate ownership, transfer money into an estate, or open a purchased interior was found.** Estate getters return `u64`/16-byte snapshots (some `CRITICAL`/`HIGH` hazard-flagged, e.g. `_GET_REAL_ESTATE_ENTRIES`/`_LOTS`/`_ACTIVATION_HASHES` are 16-byte returns), and their live semantics are unproven. `_SET_CACHED_ESTATE_GUID` / `_SET_SUPPRESSED_ESTATE_FLAGS` are not documented; do not call them without dedicated RE + live testing. `PERSCHAR` ownership is for persistent characters, not real estate.
- Therefore **properties in this plan are a mod-side ownership ledger**, not real game property ownership. Honest UI copy is required ("viBay ledger ownership").

### 6.3 Property catalog (from JSON draft)

| Merchant | Tab | Property | Category | Price | `verified` / `poi_verified` / `roadmap` | POI / coordinates |
|---|---|---|---|---:|---|---|
| Dynasty 8 | `apartments` | Bayside Apartment | `apartment` | $285,000 | False / True / False | 0x33D5374F @ (-466.6, 1231.9, 3.8) |
| Dynasty 8 | `apartments` | Ivy Apartment Homes | `apartment` | $240,000 | False / True / False | 0xA17D6716 @ (-595.5, 1092.2, 6.2) |
| Dynasty 8 | `apartments` | Pegassi Residences | `apartment` | $650,000 | False / True / False | 0xE8E19F36 @ (-28.6, -939.3, 9.7) |
| Dynasty 8 | `garages` | 7th Avenue Garage | `garage` | $95,000 | False / True / False | 0x1A31C7F5 @ (-1406.9, -698.5, 3.7) |
| Dynasty 8 | `garages` | Atlantic Court Garage | `garage` | $110,000 | False / True / False | 0xB1D2DF11 @ (1825.4, 1020.5, 4.0) |
| Dynasty 8 | `garages` | Bonita Court Garage | `garage` | $120,000 | False / True / False | 0x9EB155FE @ (1510.8, 2053.2, 5.9) |
| Dynasty 8 | `garages` | Caledonia Boulevard Garage | `garage` | $85,000 | False / True / False | 0x5EEBE2FE @ (-670.7, 1385.5, 3.7) |
| Dynasty 8 | `garages` | Del Rio Boulevard Garage | `garage` | $90,000 | False / True / False | 0x6EDEA84D @ (-978.3, 1382.4, 5.0) |
| Dynasty 8 | `garages` | NE 15th Street Garage | `garage` | $88,000 | False / True / False | 0x42185437 @ (-343.4, 1709.1, 3.9) |
| Dynasty 8 | `garages` | Paradise Garage | `garage` | $100,000 | False / True / False | 0xF9A969E8 @ (-3988.6, -3005.9, 5.2) |
| Dynasty 8 | `garages` | Pegassi Residences Garage | `garage` | $180,000 | False / True / False | 0x48312F2F @ (-2.9, -1002.5, 5.3) |
| Dynasty 8 | `garages` | Persistence Road Garage | `garage` | $92,000 | False / True / False | 0x95D1720A @ (-1709.2, 2634.0, 14.0) |
| Dynasty 8 | `garages` | Port Gellhorn Station Garage | `garage` | $78,000 | False / True / False | 0x70DDCD20 @ (-6626.4, 3654.5, 5.4) |
| Dynasty 8 | `garages` | Scuttlebutt Drive Garage | `garage` | $105,000 | False / True / False | 0xF4B14CD5 @ (-2326.7, -5702.2, 4.4) |
| Dynasty 8 | `garages` | Shore Court Garage | `garage` | $108,000 | False / True / False | 0xDB6118B4 @ (1951.1, 862.3, 4.7) |
| Dynasty 8 | `garages` | Thompson Court Garage | `garage` | $125,000 | False / True / False | 0x05ED16A9 @ (1655.1, 443.3, 3.6) |
| Dynasty 8 | `garages` | Vela Rota Drive Garage | `garage` | $76,000 | False / True / False | 0x614FD9E8 @ (-6836.0, 16.8, 9.5) |
| Maze Bank Foreclosures | `warehouses` | Big House Storage Inc (Storage Unit) | `warehouse_small` | $250,000 | False / True / False | 0x667C948F @ (-610.5, 739.5, 3.1) |
| Maze Bank Foreclosures | `warehouses` | Southside Storage (Storage Unit) | `warehouse_small` | $220,000 | False / True / False | 0xD831FCBC @ (-1410.8, -1281.4, 3.4) |
| Maze Bank Foreclosures | `commercial` | Mitchel Auto Center (Auto Shop) | `business_auto_shop` | $1,250,000 | False / True / False | 0x0F5C8469 @ (-5449.5, 3593.8, 68.5) |
| Maze Bank Foreclosures | `commercial` | Wyatt Motors (Auto Dealership & Workshop) | `business_auto_dealership` | $1,650,000 | False / True / False | 0x9BA1AEFE @ (-2681.1, 4032.7, 25.1) |
| Maze Bank Foreclosures | `commercial` | Diablo Roofing (Contracting Business) | `business_contracting` | $950,000 | False / True / False | 0x299521C5 @ (-1365.0, -378.2, 4.2) |
| Maze Bank Foreclosures | `commercial` | Domestic Timbers (Timber Business) | `business_lumber` | $780,000 | False / True / False | 0x85091AD9 @ (-1820.4, 442.5, 3.7) |
| Maze Bank Foreclosures | `commercial` | Store n' Bolt (Retail Business) | `business_retail` | $560,000 | False / True / False | 0xC00677C7 @ (-2919.6, 4216.1, 24.3) |
| Maze Bank Foreclosures | `commercial` | Port Gellhorn Motel (Hospitality Business) | `business_motel` | $1,150,000 | False / True / False | 0x25DAB739 @ (-5362.8, 3483.1, 67.3) |
| Maze Bank Foreclosures | `businesses` | Vice City Cab Co. (Taxi Company) | `business_taxi` | $450,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `businesses` | Palmetto Cannabis Farm (Weed Farm) | `business_weed` | $715,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `businesses` | Vice Coast Cocaine Lockup | `business_cocaine` | $975,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `businesses` | Sunshine Meth Lab | `business_meth` | $910,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `businesses` | Counterfeit Cash Print Shop | `business_counterfeit_cash` | $845,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `businesses` | Document Forgery Office | `business_document_forgery` | $650,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `warehouses` | Cargo Warehouse (Medium) | `warehouse_medium` | $880,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `warehouses` | Cargo Warehouse (Large) | `warehouse_large` | $2,200,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `warehouses` | Vehicle Warehouse | `vehicle_warehouse` | $1,500,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `warehouses` | Bunker | `bunker` | $1,650,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `warehouses` | Hangar | `hangar` | $1,250,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `businesses` | Nightclub | `business_nightclub` | $1,700,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `businesses` | Arcade | `business_arcade` | $1,200,000 | False / False / True | no GTA VI POI assigned (roadmap) |
| Maze Bank Foreclosures | `businesses` | Salvage Yard | `business_salvage_yard` | $1,750,000 | False / False / True | no GTA VI POI assigned (roadmap) |

- 25 POI-backed entries use exact names/hashes/coordinates from `world_poi_catalog.hpp` (`poi_cat_properties` 24 entries + `Ivy Apartment Homes` from `poi_cat_places`). `poi_verified=true`, `verified=false`.
- 14 roadmap entries are GTA V business archetypes with no verified GTA VI POI matched; `poi_verified=false`, `roadmap=true`, `verified=false`. They remain in the draft for UI/data completeness but should be visually marked `ROADMAP` and can be hidden behind a config flag until locations/benefits are decided.
- Excluded: `Jason's Keys House` (story house POI), `Watson Bay Safehouse` (duplicate POIs with conflicting coordinates at `(-4581.0,-2933.0,0.0)` and `(-4582.7,-2945.8,2.4)` in `world_poi_catalog.hpp`), and all mansions (postponed by user). `Port Gellhorn Motel` is in `poi_cat_properties` and is included as a commercial business.

### 6.4 Feasible implementation now vs roadmap

**Feasible now (mod-side only, no game property writes):**
1. Ledger persisted per story save with `vise.gameui.save_get("ViBayLedger")` / `vise.gameui.save_set("ViBayLedger", generation, payload)` (VISE 0.8.0; docs `luau-cookbook.md` L1651-1685): max 16 names, 4096 bytes each; generation increments on story-save load; `save_set` only from `vise.on_tick`; `nil` payload = loaded save has no blob; on read error `save_get` returns third value `"not_read"` -> disable property buying for that generation instead of overwriting; `save_set` returns false `"not_found"` if a load raced.
2. **Compact ledger format** to guarantee fit under 4096 bytes even owning everything: store bitsets, not long ID strings. E.g. `{"v":1,"tv":"<base64 of ceil(213/8)=27 bytes>","tp":"<base64 of ceil(39/8)=5 bytes>","inc":{...},"seq":N}` — catalog arrays define bit index (`vehicles`/`properties` order in generated Luau catalog); ledger survives catalog additions via version/order check or fallback ID list. Budget check: 27 B + 5 B base64 ≈ 36 + 8 chars, leaving room for business collection timers. If IDs are stored instead, 213 vehicle IDs alone are ~2.8–4 KB; use bitsets.
3. Purchase flow (tick): reject if already owned or ledger not ready; check wallet; **debit/verify first** (`MFEconomy.spend` + verify); set owned bit; `save_set`; if `save_set` fails refund with `VISE::_ADD_CASH(WALLET, price)` and revert bit; log `[MF][TXN] kind=property id=... ok=...`.
4. Owned UI state, Owned screen, merchant badge, detail `OWNED` disabled button, receipt.
5. Optional (roadmap/verify live): map blip for owned POI via VISE map API (`vise.gameui.map.style_add` default parent `BLIP_STYLE_SAFEHOUSE 0xFA79D23F`, `blip` at POI coords; docs/ui/map.md). Verified API shapes exist; filter behavior and blip limits should be tested.
6. Optional roadmap benefits: business income/collection timer computed from game time or wall-clock, paid via `VISE::_ADD_CASH(WALLET, amount)` with cooldown/cap; **off by default** and economically conservative; no real property income/safehouse/interior/mission benefits claimed. If implemented, store collection timestamps in the ledger `inc` map.

**Roadmap only (needs dedicated RE/live work):**
- Read live owned estates via `MISC::_GET_CURRENT_OWNED_ESTATES*` safely (a read-only probe under SEH/fault guard; first determine whether returned `u64`s are script arrays/bitfields/pointers and compare to GTA VI save data), and map POIs to estate hashes via `_GET_ALL_ESTATES`/`_GET_REAL_ESTATE_HASHES`.
- Native property purchase/ownership mutation (no candidate identified yet); opening property doors via `OBJECT::_REQUEST_DOOR_FLAGS` (verified in `world-doors-1.0.2.1.md` for door unlock) only if a specific POI door is mapped; interiors require map/portal research (`interiors-props-timecycles-1.0.2.1.md`).
- GTA V-style business mechanics (stock, supplies, sales missions) are out of scope unless reimplemented purely mod-side later.

---

## 7. Purchase, economy, ownership and integration details

### 7.1 Per-type summary

| Kind | Debit strategy (recommended) | Grant / action | Verification | Ownership state |
|---|---|---|---|---|
| Vehicle | spawn accepted -> `MFEconomy.spend` -> verify wallet (existing Phase 2) | `REQUEST_MODEL`/`HAS_MODEL_LOADED` -> `VISE::_CREATE_VEHICLE` -> claim flags | wallet == old - price; `IS_VEHICLE_STOLEN` false; claims log | session `owned_handles`/`claims`; optional ledger `owned_vehicles` bitset for OWNED badge/delivery (roadmap) |
| Weapon | debit + verify first, refund on grant failure via `VISE::_ADD_CASH` | `VISE::_GIVE_ITEM_TO_PED(ped, key, 1, 3)` -> poll -> ammo via `GET_PED_AMMO_TYPE_FROM_WEAPON` + `SET_PED_AMMO_BY_TYPE` | `HAS_PED_GOT_WEAPON || IS_PED_CARRYING_WEAPON` within ~4 s | live native check only; not in ledger |
| Ammo pack | debit + verify first (small, optional refund) | `GET_PED_AMMO_TYPE_FROM_WEAPON` -> `SET_PED_AMMO_BY_TYPE(ped, ammoType, qty, 0)`; fallback equip+refill | re-read if available; log ok | consumable, no ownership |
| Armor | debit + verify (reject if already full first) | 6-zone `_FORCE_SET_PED_ARMOUR_ON_BODY_PART` per zone | `_GET_PED_TOTAL_ARMOUR` increased | consumable |
| Property | debit + verify first; refund if ledger write fails | update ledger bit + `save_set` | save_set ok + generation unchanged | ledger `owned_properties` bitset per story save |

### 7.2 Wallet and refunds

- Keep `MFEconomy.spend` (`scripts/lib/mf_economy.luau` L148-193) and balance read (L85-145) as the live-proven debit path: constants `CURRENCY_CASH = 0x7C407083`, `WALLET = 0x96F2DE61`, `max_balance_entries = 8`, verify `old - price` after `verify_delay_s = 0.25`. Do not trust `_INVENTORY_SPEND_ITEM` return alone.
- `VISE::_ADD_CASH` (`0x5649534543415331`, sig `"u32,i64->i64"`, `vise.native.call`): delta negative debits, positive credits, 0 reads; returns new balance or -1; clamps 0..999,999,999; updates HUD wallet/bank copy when totals still match its pre-booking copy. Use it for refunds and optional credits; if unify later, test on the same save first. `Currency bank/stash`: `0x545AA73A` / `0xA1768710` exist but viBay charges wallet only (show wallet balance; if wallet insufficient maybe roadmap "pay from bank" transfer via `_ADD_CASH` bank→wallet, not MVP).
- **Single-flight:** only one pending order globally; UI disables purchase while `busy`. On failure always clear pending and log friendly reason. Never double-submit same tick. Refund idempotence: record a txn id in memory and only refund once.

### 7.3 Existing code touchpoints (for the main agent; not edited here)

| File | Current behavior (line refs) | Required change |
|---|---|---|
| `scripts/lib/mf_config.luau` | 18 vehicles L59-79; `modules.weapons/properties=false` L27-33; UI `phone_rect` L82-89; store constants L36-54 | Adopt generated multi-merchant catalog (or generated `mf_catalog.luau`); enable weapon/property flags; keep `store` constants; add `ui.adapter` knobs; add `ledger` config (save name, feature flags). |
| `scripts/lib/mf_store.luau` | `find_vehicle` only vehicles L52-67; vehicle-only `start_purchase` L207-262 and `tick_pending` L264-362; airport check category == "air" L457-485 | Generic product lookup `(kind,id)`; per-kind state machines (vehicle existing; weapon/ammo/armor; property); ledger load/save; change airport check to `info.is_aircraft`; log kind/id/ok/reason; refund path; keep vehicle behavior byte-for-byte where possible. |
| `scripts/lib/mf_ui.luau` | 3-row vehicle list, 5 category tabs, home tile/launch, input in tick, draw in on_hud L186-494 | Replace screens with home/merchant/detail/confirm/owned/search state machine; virtualize rows; use `draw_rect_outline` (already used), `measure_text`, `load_font`; keep tile registration, `app_poll`, `phone.screen_rect`, `overlay_set`, `F7/F8` debug; add safe reason strings; never call natives in draw. |
| `scripts/lib/mf_economy.luau` | Live-verified wallet snapshot + spend | Keep as-is; optionally add helper wrapper for refund via `VISE::_ADD_CASH` (or keep in store). |
| `scripts/morefun.luau` | Loads modules, inits store/UI, ticks both | Keep; add config flags and error logging for new modules; ensure ledger load only after tick starts (save_set restriction). |
| `tools/install_morefun.ps1` | Copies scripts + icon + shots | Unchanged for MVP (no new art). If bundling fonts later, copy `viBay/fonts/*.ttf` to `scripts/vibay/fonts/`; if generated catalog is a new file under `scripts/lib/` it already matches `mf_*.luau` copy glob — verify the script's copy filter. |
| `viBay/catalog.json` | Legacy 18 vehicles | Keep as historical or replace with pointer; do not let it drift from generated catalog. |
| `docs/PHASE2_VIBAY.md` | Documents 18-vehicle Phase 2 | Update later to reference this plan/multi-merchant catalog (allowed only by main agent). |

### 7.4 Airport ownership suppression

- Rule unchanged: owned aircraft + inside Vice City International Airport (`x ∈ [-3500,-1600]`, `y ∈ [-2100,-300]` from `mf_config.store.airport`) -> call `LAW::_DISABLE_INCIDENTS_THIS_FRAME()` every tick. Unowned aircraft / on foot / ground vehicles remain vanilla wanted.
- Change predicate from `info.category == "air"` to `info.is_aircraft == true` (from new catalog); `vehicles` entries carry `body_class`, `is_aircraft`, `airport_access`. This includes `lazer`, `buzzard`, `annihilator`, `valkyrie` and excludes `airgator` (sea).
- Claims must store `is_aircraft` (and model hash) so delayed claim works for military aircraft too.

### 7.5 Suggested `[MF][TXN]` log additions

Keep existing vehicle log format for Phase 2 compatibility; add `kind=` and fields:
- `[MF][TXN] seq=N kind=vehicle id=futo ok=true price=18000 reason=ok wallet=...`
- `[MF][TXN] seq=N kind=weapon id=klose_k17 item=0x5875B5DC stage=grant_accepted` / `ok=true ammo=120 wallet=...` / `ok=false reason=weapon_grant_failed refunded=true`
- `[MF][TXN] seq=N kind=ammo item=... qty=120 ok=true wallet=...`
- `[MF][TXN] seq=N kind=armor ok=true total=600 wallet=...`
- `[MF][TXN] seq=N kind=property id=... ledger=ok wallet=...` / `ok=false reason=ledger_unavailable`
Log lines are capped at 240 bytes by `MFNative.log_txn`; keep fields short.

### 7.6 UI/store state boundary (recommended split)

- `MFStore.tick` owns: phone open, single-flight pending FSM, wallet refresh (every 0.5 s), ledger generation check, weapon-owned cache refresh (only when active weapon merchant / Owned screen is open, throttled ~1 s or on demand after purchase, to avoid 70 native reads every tick — ideally query only the selected/visible weapons and after grant; **never query all 78 in one tick**).
- `MFUi.tick` owns: input events, screen stack, selection/scroll, search buffer, queued `MFStore.queue_order(kind, id)` / `queue_purchase`.
- `MFUi.draw` (on_hud): purely state + `MFStore.get_view()`, ledger bitset cache, normalized phone rect adapter, and table lookups. No `vise.native.*`. Avoid building huge strings per frame; precompute row label/price strings in tick or cache per screen/tab.

---

## 8. Live test plan (must run before claiming completion)

Use the clean backup at the clean Phase 2 test-save backup workflow (kept outside the repo); never commit saves/logs/game files; restore only with larp stopped. Current clean test save has $282 — use a temporary boosted test save or temporarily low test prices (not committed) to exercise successful purchases.

1. **Boot:** start runner; `vise.log` has `VISE 0.8.0`, `[MF] MoreFun entry loaded`, store ready; `VISE::_GIVE_ITEM_TO_PED` / `VISE::_ADD_CASH` resolve (log availability); `logs` no script errors.
2. **Phone app:** open phone (Up), select viBay tile, confirm app opens clipped inside phone rect; screenshot `home` layout: featured cards + categories + merchant grid; check sponsored badges and wallet chip.
3. **Navigation:** verify D-pad/keyboard mapping per §3.4 on all screens; search keyboard A-Z; back chain; scroll all 12 merchants and a 46-item merchant list (e.g., Sunshine) without frame drops; check 20k loop budget is not exceeded (logs).
4. **Vehicle purchase regression:** buy existing Futo ($18,000 test flow or boosted wallet); verify wallet deduction/verify, model spawn, owned flags, claim log; buy an aircraft (Dodo/Maverick) with boosted wallet, claim on enter, airport access active/ended; buy/categorize `airgator` (boat) and confirm no airport suppression; buy `lazer` via Warstock and confirm airport suppression works after claim.
5. **Catalog-only vehicle spot check:** spawn/buy at least one `catalog_binary_verified` (e.g., `kamacho`) and one `catalog_mm3_verified` (e.g., `allander`); verify `REQUEST_MODEL` loads, `VISE::_CREATE_VEHICLE` accepts, no crash. If any fails, mark its `verified=false` / remove from catalog.
6. **Weapon purchase:** buy Klose K17 (`0x5875B5DC`, $2,500). Confirm debit/verify, `_GIVE_ITEM_TO_PED` accepted, `HAS_PED_GOT_WEAPON` true within timeout, `GET_PED_AMMO_TYPE_FROM_WEAPON` non-zero, `SET_PED_AMMO_BY_TYPE` sets initial ammo, no crash; repeat purchase blocked as OWNED; buy ammo pack and verify ammo increases; test a longarm rifle with full carry slots to confirm `fit=3` does not drop/crash; test an invalid/unsupported native path refunds via `VISE::_ADD_CASH` and wallet restores.
7. **Armor:** take damage (or set health/armor via a test save), record `_GET_PED_TOTAL_ARMOUR`, buy armor, confirm all 6 zones set and total rises; verify full-armor rejection; confirm `SET_PED_ARMOUR` never called.
8. **Properties ledger:** buy a cheap POI garage (e.g., Vela Rota $76,000 with boosted wallet), verify wallet debit, OWNED badge, ledger `save_set` ok; save game, reload save, verify OWNED persists and `save_get` generation/payload; test ledger read failure/`not_read` path doesn't overwrite; verify roadmap entries marked ROADMAP and no false in-game ownership claims.
9. **Failure paths:** insufficient funds, busy double-press, timeout (simulate/deny), phone closed mid-order, save during pending purchase; all clear pending and show friendly reasons; no negative balances, no double refunds.
10. **Cleanup:** stop larp, restore clean backup using the safe restore procedure, clear `.data`/test artifacts, reinstall scripts only via `tools/install_morefun.ps1`, and report results with logs/screenshots paths. Do not commit game/save/log data to the public repo.

---

## 9. Key risks / open questions

1. **Property native ownership is unverified** — ledger-only is honest and safe; do not market property purchases as in-game real estate, safehouses, or interiors.
2. **149 catalog-only vehicles** — verified in the 329 catalog but not directly in-exe; test at least one per category and expect possible model/streaming oddities on some variants.
3. **`airgator` reclassification** breaks the old `category == "air"` airport predicate; must update `mf_store` ownership info/airport check together with catalog rollout.
4. **Military aircraft** (`lazer`, `buzzard`, `annihilator`, `valkyrie`) must be marked `is_aircraft` for airport suppression; `buzzard`/`lazer` moved from old air list to Warstock merchant.
5. **Weapon grant is async** — do not verify in the same tick; one at a time; respect carry limits and never use `SET_AMMO_IN_CLIP` with a hash; `GET_MAX_AMMO` out-pointer avoided in Luau. `_GIVE_ITEM_TO_PED` available only on 1.0.2.1.
6. **Fonts / text size** — VISE overlay default font is single-size; multi-size hierarchy needs an OFL TTF under `scripts/` (UI-only asset), otherwise design around default font. 336x524 physical overlay is tight; 864x1536 logical scaling keeps future 512x512 RT path easy.
7. **Boats / aircraft spawn positions** — 7m in front of player can be awkward on land/roads; consider delivery anchors/water placement as follow-up.
8. **Ledger size** — use bitsets (27 B vehicles + 5 B properties) to stay far below the 4096-byte `save_set` limit; handle `"not_read"` and generation races; never call `save_set` from render/top-level.
9. **Economy** — keep single-flight and verify balances; debit-first+refund is recommended for new kinds; vehicle flow stays existing spawn-then-spend to avoid regressions. Business passive income is roadmap/off-by-default and needs anti-exploit cooldown/cap.
10. **Saved screenshots** — only 18 shots exist; new products use procedural tiles (no new art assets). If user later wants screenshots for more vehicles/properties/merchants, capture in-game as separate optional work.
