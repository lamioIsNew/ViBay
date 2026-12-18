# viBay Public Architecture

This document describes the public architecture of viBay (internal working name: MoreFun / `[MF]`) without machine-specific paths, save data, or private tooling. It covers the Luau mod, the PhoneKit native plugin, the catalog and transaction flows, shared events, build/CI, and known limitations.

## 1. Runtime and goals

- **Game**: GTA VI, Xbox GDK build 1.0.2.1. The repository contains no game files and does not modify game assets.
- **Runner**: larp-more-better v0.6.3 or VODKA v0.7.7 on Windows.
- **Mod framework**: VISE 0.8.0+.
- **Product goal**: an in-game phone shopping platform ("viBay") with a GTA V Internet-style multi-merchant directory covering vehicles, weapons (including military), armor, and properties/businesses (mansions excluded for now).
- **Rendering goal**: the viBay UI renders inside the game's own phone rendering path through the PhoneKit native plugin, with no external window, no standalone overlay, and no WebView.

## 2. High-level architecture

viBay has two cooperating parts installed into the runner's VISE directories:

1. **Luau mod** (`scripts/`, installed to `<vise>/scripts/`):
   - `mf_catalog.luau` is the generated runtime catalog (12 merchants, 331 products).
   - `mf_store.luau` owns all game state changes: model loading and `VISE::_CREATE_VEHICLE`, weapon/ammo/armor actions, inventory spending with balance verification, vehicle ownership/airport access, and the save-blob ledger.
   - `mf_ui.luau` registers the viBay tile on the phone home screen through VISE's phone hooks, polls launch events, tracks phone open/closed state, forwards gamepad input, and emits/handles `vibay:*` events. It does **not** draw a VISE UI overlay/canvas.
   - `morefun.luau` is the entry script that loads modules, initializes the store and UI, ticks both, and keeps the one-shot read-only Phase 1 probe.

2. **PhoneKit native plugin** (`native/phonekit/`, built as `phonekit.asi`, installed to `<vise>/plugins/`):
   - A headless VISE native plugin (`phonekit.cpp` + `ui_render.cpp/.hpp`) with no Win32 window and no WebView.
   - It tracks the game's 512x512 RGBA8 phone render target, renders the viBay marketplace UI with Direct2D/DirectWrite/WIC, and overrides the phone render-target descriptor's texture/view with a freshly created game RGBA8 texture holding the rendered UI. The game's own phone render path samples that texture on the 3D phone, and the stock texture/view is restored when the app closes.
   - It captures keyboard input while viBay is open, accepts gamepad keys forwarded by Luau, and exchanges `vibay:*` events with the scripts through VISE's event bus.

This phone-render-target texture override path is live-tested in the game; diagnostics are written to `mf_phone.log`.

## 3. Repository components

| Path | Role |
|---|---|
| `scripts/morefun.luau` | Top-level VISE entry. Loads `mf_*` modules with `require`, initializes store and UI, ticks both, and arms the one-shot read-only probe. |
| `scripts/lib/mf_config.luau` | Legacy/module flags, store constants (wallet item/pathset, timeouts, airport bounds), legacy vehicle list, and UI settings. |
| `scripts/lib/mf_catalog.luau` | Auto-generated pure-data catalog: `home` layout, 12 merchants, 331 products (213 vehicles, 78 weapons, 1 armor, 39 properties) keyed by id plus per-merchant order. |
| `scripts/lib/mf_native.luau` | Logging helpers and native registry/safe-call wrappers used by the probe. |
| `scripts/lib/mf_probe.luau` | Read-only Phase 1 diagnostics (tick-only, guarded, yields for log batching). |
| `scripts/lib/mf_economy.luau` | Wallet snapshot through inventory pathsets, GUID quantity reads, and inventory spend request. |
| `scripts/lib/mf_store.luau` | Transaction state machines for vehicles, weapons/ammo, armor and properties; ownership/claims; airport incident suppression; ledger load/save; event bridge; live weapon scan. |
| `scripts/lib/mf_ui.luau` | Phone home tile registration/launch polling via `vise.gameui.phone`, phone state tracking, gamepad key forwarding, `vibay:open/close/closed/key` events. |
| `viBay/internet_catalog_draft.json` | Authoritative catalog (schema `vibay.internet_catalog.draft.v1`): 12 merchants, 331 products, verification flags and source notes. |
| `viBay/ui_catalog.tsv`, `scripts/vibay/ui_catalog.tsv` | Generated TSV consumed by the PhoneKit native renderer (record types M/V/W/A/P). |
| `viBay/icon.png`, `viBay/screenshots/*.png`, `viBay/catalog.json` | Phone tile icon, 18 in-game vehicle screenshots, legacy 18-vehicle catalog mirror. |
| `native/phonekit/phonekit.cpp` | PhoneKit VISE plugin: game render-target hooks, T1 descriptor lookup, phone texture override, event bridge, keyboard input, glass/screen restore and diagnostics. |
| `native/phonekit/ui_render.cpp/.hpp` | Headless Direct2D 1.0 + DirectWrite + WIC renderer and navigation state machine for the viBay UI. |
| `native/phonekit/ui_preview.cpp`, `build_ui_preview.cmd` | Offline preview PNG generator and self-tests for the native UI renderer. |
| `native/phonekit/build.cmd` | MSVC x64 build script producing `phonekit.asi` (uses the vendored VISE header, links `d2d1`, `dwrite`, `windowscodecs` and Windows system libraries). |
| `native/third_party/vise/` | Vendored VISE public C ABI header (`include/vise.h`) with MIT `LICENSE` and provenance `README.md`. |
| `tools/build_catalog_luau.py` | Generates `scripts/lib/mf_catalog.luau` and `ui_catalog.tsv` from the draft catalog. |
| `tools/install_morefun.ps1` | Installs scripts, assets and `phonekit.asi` into a VISE runner; removes stale `morefun.asi`. |
| `tools/verify_phase2.py` | Offline static verifier; optional `--runner` live log checks. |
| `docs/previews/*.png` | Native UI preview renders (576x1024 portrait and 512x512 phone RT variants). |
| `.github/workflows/ci.yml` | Linux static checks + Windows PhoneKit build and UI preview self-tests. |
| `.github/workflows/release.yml` | On `v*` tags, builds `phonekit.asi`, packages tracked files + plugin into a zip, creates/updates the GitHub Release. |

## 4. Catalog and merchants

`viBay/internet_catalog_draft.json` defines 12 merchants and 331 products:

| Merchant | Kind | Products |
|---|---|---:|
| Frank Auto | vehicles (land) | 31 |
| Sunshine Super Autos | vehicles (land) | 46 |
| Premium Deluxe Motorsport | vehicles (land) | 33 |
| Legendary Motorsport | vehicles (land) | 13 |
| Luxury Autos | vehicles (land) | 6 |
| Pedal & Metal | vehicles (bikes/bicycles) | 27 |
| Elitas Travel | vehicles (air) | 17 |
| Dock Tease | vehicles (sea) | 31 |
| Warstock Cache & Carry | military vehicles + heavy weapons | 9 + 8 |
| Ammu-Nation | firearms + armor refill | 70 + 1 |
| Dynasty 8 | properties (apartments/garages) | 17 |
| Maze Bank Foreclosures | properties (businesses/warehouses) | 22 |

Category counts: **213 vehicles, 78 weapons, 1 armor refill, 39 properties**. Mansions are intentionally excluded, and there are no person-to-person listings. All product identifiers use existing base-game assets/natives; `verified`/`in_game_tested` flags in the draft record evidence level rather than a promise that every entry has been live-tested.

`tools/build_catalog_luau.py` transforms the draft into the runtime Luau module and the fixed-column TSV (`M`, `V`, `W`, `A`, `P` records). `airgator` is classified as a sea/watercraft (`body_class = "sea"`, `is_aircraft = false`) even though legacy config grouped it with air; airport logic uses `is_aircraft`/`body_class == "air"`.

## 5. Phone UI flow and event bridge

`mf_ui.luau` uses VISE 0.8.0 `vise.gameui.phone` hooks only:

1. `MFUi.init` subscribes to `vibay:closed` so PhoneKit's Back-key app close updates local state and releases the phone overlay token.
2. `MFUi.tick`:
   - Requires `vise.gameui.available()`.
   - Loads `vibay/icon.png` via `vise.gameui.picture_load` and registers the tile with `vise.gameui.phone.app_add("vibay", "viBay", icon)` (retrying until the home grid is ready).
   - Polls launches with `phone.app_poll(app_id)`; opening emits `vibay:open` and calls `phone.overlay_set(TOKEN, true, "viBay")`; phone close emits `vibay:close` and releases the overlay token.
   - Polls gamepad buttons via `vise.input.pad_just_pressed` (D-pad, A, B, LB, RB) while the app is open and emits `vibay:key` with `{ key = "up|down|left|right|enter|back" }`.
   - Keeps the `F8` diagnostic tile-launch hotkey.
3. No `vise.ui` draw callback, clip rectangle, or overlay canvas is used.

PhoneKit renders the app screens (home directory with featured/sponsored cards, categories and merchant grid; merchant tabs and on-screen-keyboard search; product detail; confirm sheet; owned screen) and sends actions back to the scripts as events.

### Shared event names

| Event | Emitted by | Consumed by | Payload / purpose |
|---|---|---|---|
| `vibay:open` | `mf_ui` | PhoneKit, `mf_store` | App launched from phone tile; PhoneKit opens UI and requests state. |
| `vibay:close` | `mf_ui` | PhoneKit | Phone/app closed from Luau side; PhoneKit hides app UI. |
| `vibay:closed` | PhoneKit | `mf_ui` | PhoneKit handled Back/close; Luau clears app-open state. `mf_ui` emits `vibay:close` only for its own close path. |
| `vibay:key` | `mf_ui` | PhoneKit | Gamepad navigation key `{ key = "up/down/left/right/enter/back" }`. |
| `vibay:state` | `mf_store` | PhoneKit | Full snapshot: wallet, active, owned vehicles/weapons/properties. |
| `vibay:wallet` | `mf_store` | PhoneKit | Cash balance `{ wallet }`. |
| `vibay:owned` | `mf_store` | PhoneKit | Owned item update; `kind="all"` carries full lists, otherwise `{ kind, id, owned=true }`. |
| `vibay:txn` | `mf_store` | PhoneKit | Transaction result incl. id, name, kind, mode, ok, reason, price, wallet; drives status line and owned set. |
| `vibay:buy` | PhoneKit | `mf_store` | Purchase request `{ id, mode: "buy"|"ammo" }` from the UI. |
| `vibay:hello`, `vibay:request_state` | (optional external/UI) | `mf_store` | Request a fresh state snapshot. |

## 6. Store transaction state machines

`mf_store.luau` keeps transaction state in memory (no plugin IPC files, no external process). Requests are single-flight; a request that arrives while an order is pending is rejected with `busy`.

### Common validation

- Reject unknown product id, pending order, closed phone/app (`phone_closed`), unavailable balance, or insufficient funds.
- Prices come from the catalog; each flow re-reads the wallet and requires the post-spend balance to equal `old_balance - price` after `verify_delay_s` (~0.25 s) before reporting success.

### Vehicles

1. Request/await model (`STREAMING::REQUEST_MODEL`, `HAS_MODEL_LOADED`, 6 s timeout).
2. Call `VISE::_CREATE_VEHICLE(hash, x, y, z, heading)` behind the player; `0` busy is retried until timeout, `1` accepted, anything else refused.
3. Register a deferred ownership claim, spend, and verify balance.
4. On success record the vehicle in the ledger and emit `vibay:owned`.

### Weapons, ammo and armor

- **Weapon buy**: reject if `HAS_PED_GOT_WEAPON`/`IS_PED_CARRYING_WEAPON` is already true; call `VISE::_GIVE_ITEM_TO_PED(ped, hash, count, 2)` (fit 2 = swap/remove, live-verified; fit 3 accepted but did not deliver the item in live tests); wait for the weapon to register; spend; verify; grant default ammo with `WEAPON::SET_PED_AMMO_BY_TYPE`.
- **Ammo pack**: require weapon ownership; resolve ammo type via `GET_PED_AMMO_TYPE_FROM_WEAPON`; set the reserve to `min(current + qty, max)` via `SET_PED_AMMO_BY_TYPE` (the game caps at the reserve maximum); require ammo to increase (otherwise reject as `ammo_full` with no charge); spend; verify.
- **Armor refill**: read `PED::_GET_PED_TOTAL_ARMOUR`; reject if already full (`>= 599`). Read `PED::_GET_PED_MAX_ARMOUR_ON_BODY_PART` for zones 0..5 first: on 1.0.2.1 these zone slots only exist while a body armor garment is equipped, so reject as `no_body_armor` with no charge when none reports a positive maximum. Otherwise refill each zone with `PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART`, require armor total to increase, then spend and verify. `PED::SET_PED_ARMOUR` is intentionally not used (it is an expiry-timer trap on this build).
- Weapon ownership in the UI combines the session list with a throttled live `HAS_PED_GOT_WEAPON` scan; weapons are not persisted in the ledger.

### Properties and ledger

- Property purchase requires not already owned, spends, verifies, then records the id in the mod-side ledger.
- Ledger storage uses `vise.gameui.save_get("ViBayLedger")` / `save_set("ViBayLedger", generation, payload)` with a compact `V1|v=...|p=...` payload capped at 4096 bytes. Load/save runs only on the tick thread, checks the save generation, and keeps session state if unavailable or `not_read`.
- Property ownership is a mod-side ledger flag only; no game-native property ownership or passive income is claimed.

**Known limitation**: if a spend or balance verification fails after a vehicle/weapon/armor/property effect has already been applied, there is no automatic refund/rollback path yet.

Logs use `[MF][TXN]`, `[MF][LEDGER]`, `[MF][AIRPORT]` prefixes.

## 7. Economy internals

- Inventory id: `INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED(ped)`.
- Balance: `INVENTORY::_INVENTORY_TRY_GET_ITEMS_BY_PATHSET(inv, 0x96F2DE61, 0x7C407083, outBuf)` returns a tick-scoped script array pointer `p0`; quantities are read from GUIDs at `p0 + 0x28 + i*16` with `_INVENTORY_GET_ITEM_QUANTITY_WITH_GUID` and summed.
- Spend: `_INVENTORY_SPEND_ITEM` is called in the same tick with the request buffer containing a forged descriptor at `buffer + 0x180` (tags at `0x190`/`0x194`) and the list pointer set to `p0`; no hardcoded heap address is used. The native return value is not trusted; the balance is re-read and compared.

## 8. Ownership and airport behavior

- On ownership binding, the vehicle handle is stored in `owned_handles` and flags are applied: `SET_VEHICLE_IS_STOLEN(false)`, `SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER(true)`, `SET_VEHICLE_IS_WANTED(false)`, `SET_VEHICLE_INFLUENCES_WANTED_LEVEL(false)`, `SET_VEHICLE_NOT_STEALABLE_AMBIENTLY(true)`.
- Claims bind nearby matching cars via `GET_CLOSEST_VEHICLE` (`via=spawn`) and resolve aircraft when the player enters a matching model within 35 m of the delivery point (`via=claim`).
- Vice City International Airport is a restricted area in vanilla (configured XY bounds x -3500..-1600, y -2100..-300). While the player is in a viBay-owned **aircraft** (`is_aircraft == true` or `body_class == "air"` — `airgator` is watercraft and does not qualify) inside the bounds, the store calls `LAW::_DISABLE_INCIDENTS_THIS_FRAME` every tick and logs `[AIRPORT] owned aircraft access active/ended`. On foot, in cars, or in unowned aircraft, vanilla restricted-area behavior remains.
- Known limitation: while the owned-aircraft condition is active, incident generation is suppressed for that frame, including unrelated incidents inside the airport bounds.
- Vehicle ownership handles are session state; the persistent mod ledger records purchased vehicle/property ids for the Owned screen and restore-on-load display.

## 9. PhoneKit native rendering architecture

`native/phonekit/phonekit.cpp` is the VISE plugin entry (`VISE_PLUGIN_ENTRY`, name `PhoneKit`, version `0.3.0`) and `ui_render.cpp/.hpp` is the renderer:

- **Phone render-target discovery**: resolves the game image base through VISE's host `target_image` and registers hooks through the VISE host `register_hook` for the game's `GRAPHICS::_ALLOCATE_RENDER_TARGET` implementation (`0x02615F50`) and `_UPDATE_RENDER_TARGET_ON_ENTITY` (`0x026175A0`). A 512x512 format `0x1c` allocation selects the tracked phone render-target id; its descriptor is resolved through the T1 render-target table (`t1_find_desc`, bucket table pointer at image offset `0x7661210`, 0x890-byte buckets, 16 entries of 0x88 bytes: key at +0x00, descriptor at +0x08).
- **Texture override**: while the viBay app is open, PhoneKit reads the descriptor's texture/view pointers (+0x40/+0x50) and swaps them for a game RGBA8 texture created with the same primitives VISE uses for pictures (`create_texture` RVA `0x34BEB0`, `make_view` RVA `0xCC2840`, `release_texture` RVA `0x4FB0380`, under the game UI lock). The texture is recreated only when the headless UI renders a new frame. When the app closes, the original texture/view is restored and temporary textures are released after a 1-second delay so the render queue never samples a freed texture. No DX12 command-list hooks, shader compilation, or draw injection are used.
- **UI renderer**: headless Direct2D 1.0 + DirectWrite + WIC renderer with an 864x1536 logical portrait canvas rendered into the game phone texture (512x512). It loads `scripts/vibay/ui_catalog.tsv` (with JSON fallback) and icon/screenshot assets, caches images/bitmaps, and redraws only when the UI state changes.
- **Input**: a low-level keyboard hook (active only while the app is open) maps arrows/`ENTER`/`BACKSPACE` to UI keys and swallows them from the game; gamepad keys arrive via `vibay:key`. UI actions emit `vibay:buy` or `vibay:closed`. State updates arrive via `vibay:open/close/closed/state/wallet/owned/txn`. Events carry `state.armor_full` updates: armor success/full failure sets it, reopening the app clears it so the store re-validates.
- **Diagnostics**: writes to `<runner>\bin\mf_phone.log` (phone RT allocation/binding, texture override serials, stock restore). Preview images in `docs/previews/` are generated by `ui_preview.exe` using the same renderer.

## 10. Build, install, verification and release

- **Build PhoneKit**: run `native/phonekit/build.cmd` from an x64 MSVC environment. It compiles `phonekit.cpp` and `ui_render.cpp` against the vendored `native/third_party/vise/include/vise.h` and links `user32.lib kernel32.lib d2d1.lib dwrite.lib windowscodecs.lib ole32.lib gdi32.lib`, producing `native/phonekit/phonekit.asi`.
- **Install**: `tools/install_morefun.ps1 -RunnerRoot <runner>` copies Luau scripts, icon, 18 screenshots, `ui_catalog.tsv`, and `phonekit.asi` to `<vise>/plugins`, removing stale `morefun.asi`.
- **Offline verifier**: `python tools/verify_phase2.py` validates scripts, catalog counts (12 merchants / 331 products), generated Luau/TSV consistency, previews/screenshots, store invariants, PhoneKit source properties (no Win32 window/WebView APIs), shared event names, vendored VISE MIT header, installer, `.gitignore`, docs/license, workflows, and no local machine paths/private save ids in public text files.
- **Live checks**: `--runner <path>` optionally reads `bin/vise.log` and `bin/mf_phone.log`; not used by CI and contains no hardcoded local paths.
- **CI**: `ci.yml` runs on Ubuntu (Python syntax + offline verifier) and on Windows (MSVC `ilammy/msvc-dev-cmd`, builds `phonekit.asi`, builds/runs `ui_preview --selftest-only`, uploads plugin artifact). `release.yml` triggers on `v*` tags, builds `phonekit.asi` on Windows, packages tracked repository files plus the plugin into `ViBay-<tag>.zip`, and creates/updates the GitHub Release with auto-generated notes using `contents: write`.

## 11. Public repository hygiene

- Never commit: game files, save data/profiles, built binaries (`.asi`, `.exe`, `.dll`, `.obj`, `.exp`, `.lib`, `.map`, `.pdb`), logs, private agent notes, or internal tooling/configs.
- `.gitignore` blocks private notes/tooling, native build artifacts and build directories, and save/data directories. Tracked public assets include `viBay/icon.png`, `viBay/screenshots/*.png`, `viBay/internet_catalog_draft.json`, `viBay/ui_catalog.tsv`, `scripts/vibay/ui_catalog.tsv`, `docs/previews/*.png`, and `native/third_party/vise/` (MIT header + license + provenance).
- Release zips are generated from tracked repository files plus the CI-built `phonekit.asi`; no game assets are packaged.

## 12. Roadmap

1. Add an optional body-armor garment equipping path so armor refills work without pre-equipped body armor.
2. Validate remaining catalog entries and additional resolutions/UI screens.
3. Add refund/reconciliation on failed post-action payment verification.
4. Optional property benefits (map blips / passive income, off by default) and expanded live tests for all catalog entries.
