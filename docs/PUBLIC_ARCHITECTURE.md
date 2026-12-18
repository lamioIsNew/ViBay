# viBay Public Architecture

This document describes the public architecture of viBay (internal working name: MoreFun / `[MF]`) without machine-specific paths, save data, or private tooling. It covers the current prototype implementation, the target in-phone rendering direction, data flow, and known limitations.

## 1. Runtime and goals

- **Game**: GTA VI, Xbox GDK build 1.0.2.1. The repository contains no game files and does not modify game assets.
- **Runner**: larp-more-better v0.6.3 or VODKA v0.7.7 on Windows.
- **Mod framework**: VISE 0.8.0+. The installed mod is pure VISE Luau; the installer does not deploy any `.asi` plugin or executable.
- **Product goal**: an in-game phone shopping platform ("viBay") with a GTA V Internet-style multi-merchant directory covering vehicles, weapons (including military), and properties/businesses (mansions excluded for now).
- **Rendering goal**: the viBay UI must render inside the game's own phone rendering path (or an equivalent native in-game UI object), with no external window, no standalone overlay, and no WebView. The current calibrated phone-rectangle canvas is a prototype in transition; true in-phone native rendering is under investigation.

## 2. Current prototype vs. target

### Implemented prototype (vehicles only)

- In-game phone home tile registration, launch polling, and phone open-state tracking through VISE 0.8.0 `vise.gameui.phone`.
- An in-game `vise.ui` canvas clipped to the phone screen rectangle, showing balance, category tabs, 3 vehicle rows per page with in-game screenshots, pager, status line, and controls.
- 18 base-game vehicles across car / bike / sea / air categories, with GTA-scale prices.
- Inventory-based wallet reading and spending, with post-spend balance verification.
- Vehicle ownership flags, deferred aircraft claims, and an airport restricted-area exception for owned aircraft.
- Read-only Phase 1 native probe/registry retained for diagnostics.

### In development / rejected

- **External window overlay** (standalone executable) and **in-process layered-window plugin overlay**: rejected and removed from the repository.
- **Calibrated phone-rectangle VISE UI canvas**: accepted only as a transitional prototype. The target is rendering through the game's phone render target (for example the 512x512 RGBA8 script render target sampled by the phone 3D model) or an equivalent native game UI object. `native/morefun_plugin/probe.cpp` is an experimental VISE C++ plugin that hooks DX12 device/command-list vtables to enumerate candidate render targets and draw calls. It is diagnostic only and is not deployed by the installer.

### Not implemented yet

- Multi-merchant directory and merchant-specific storefronts.
- Weapons and ammunition, including military items.
- Properties and businesses (mansions deferred).
- Persistent ownership/save ledger. The current ownership registry is process-session only; no save structures are edited.
- Phone-rectangle calibration automation for different aspect ratios/resolutions.

## 3. Repository components

| Path | Role |
|---|---|
| `scripts/morefun.luau` | Top-level VISE entry. Loads `mf_*` modules via `require`, initializes store and UI, ticks both, and arms the one-shot read-only probe. |
| `scripts/lib/mf_config.luau` | Pure data/configuration: module flags, store constants, airport bounds, log limits, vehicle catalog, phone rect defaults. |
| `scripts/lib/mf_native.luau` | Logging helpers and native registry/safe-call wrappers used by the read-only probe. |
| `scripts/lib/mf_probe.luau` | Read-only Phase 1 diagnostics (tick-only, guarded, yields for log batching). |
| `scripts/lib/mf_economy.luau` | Wallet snapshot through inventory pathsets, GUID quantity reads, and inventory spend request. |
| `scripts/lib/mf_store.luau` | Transaction state machine, model preload, `VISE::_CREATE_VEHICLE` delivery, ownership flags/claims, airport incident suppression. |
| `scripts/lib/mf_ui.luau` | Phone tile registration, phone app state/input, and clipped in-game canvas drawing. |
| `viBay/catalog.json` | Vehicle catalog mirror used by static verification. |
| `viBay/icon.png`, `viBay/screenshots/*.png` | Phone tile icon and 18 in-game vehicle screenshots. |
| `tools/install_morefun.ps1` | Copies Luau scripts and phone assets into a VISE-equipped runner; deploys no binaries. |
| `tools/verify_phase2.py` | Offline static verifier for scripts, catalog, assets, installer, and repo hygiene; optional live log checks. |
| `native/morefun_plugin/probe.cpp` | Experimental VISE C++ DX12 phone-render probe (source only; build locally, never commit binaries). |
| `.github/workflows/ci.yml` | Runs Python syntax check and offline static verifier on push/PR. |
| `.github/workflows/release.yml` | On `v*` tags, creates/updates a GitHub Release with auto-generated notes and a zip archive of repository files. |

## 4. Phone UI flow (current prototype)

1. `MFUi.init` registers a HUD draw callback with `vise.ui.on_hud(MFUi.draw)`.
2. On each store/UI tick:
   - Requires `vise.ui.available()` (`enable_overlay = true` in `vise.ini`) and `vise.gameui.available()`.
   - On first tick, calibrates the phone screen because the config uses normalized `ui.phone_rect` defaults for 16:9 and calls `vise.gameui.phone.set_screen_rect`.
   - Loads `vibay/icon.png` through `vise.gameui.picture_load` and registers the tile with `vise.gameui.phone.app_add("vibay", "viBay", icon)`. Registration retries if the phone home grid is not ready.
   - Polls launches with `phone.app_poll(app_id)`; opens/closes app state and calls `phone.overlay_set(TOKEN, state, "viBay")`.
   - Tracks `phone.is_open()` and closes the app when the phone closes.
   - Reads keyboard/gamepad input while open:
     - `UP`/`DOWN` (D-pad up/down): move selection (wraps).
     - `LEFT`/`RIGHT` (D-pad left/right, LB/RB): cycle category All / Cars / Bikes / Air / Sea.
     - `ENTER`/`A`: queue purchase of selected vehicle.
     - `BACKSPACE`/`B`: close the app (phone remains open).
   - Reflects the store's last transaction result in the status line.
   - Debug hotkeys: `F8` queues the viBay tile launch through VISE; `F7` logs the focused phone app.
3. `MFUi.draw` clips to the phone screen rect from `vise.gameui.phone.screen_rect()` (falling back to config defaults), draws background/header/balance/tabs/rows/pager/footer, and draws vehicle screenshots via `vise.ui.draw_image("vibay/shots/<shot>")` with a rectangle fallback.

`MFStore.queue_purchase` is a pure state write intended to be safe from the UI/render thread; native calls happen in `MFStore.tick` on the script tick thread.

## 5. Store transaction state machine

`mf_store.luau` keeps all transaction state in memory (no plugin IPC files, no external process):

1. **Validation** (`start_purchase`):
   - Rejects if another order is pending (`busy`), vehicle id unknown, or phone app/store gate is closed (`phone_closed`).
   - Reads wallet balance; rejects below price (`insufficient_funds`) or if balance is unavailable.
   - Requires player ped coordinates/heading (`player_unavailable`).
   - Computes spawn point about 7 m behind the player facing direction.
2. **`load_model`**:
   - Calls `STREAMING::REQUEST_MODEL` then waits for `STREAMING::HAS_MODEL_LOADED`.
   - 6 s timeout → releases model and reports `model_timeout`.
3. **`create`**:
   - Calls `VISE::_CREATE_VEHICLE(hash, x, y, z, heading)`.
   - `0` = queue busy (retry until `pending_timeout_s`, default 12 s → `spawn_timeout`).
   - `1` = accepted → logs `spawn_ok`, schedules model release after 3 s, registers an ownership claim, then issues the spend.
   - Any other value/error → `spawn_refused` / `spawn_unavailable`.
4. **Spend + `verify`**:
   - `MFEconomy.spend` issues the inventory spend request for the exact catalog price.
   - After `verify_delay_s` (~0.25 s), balance is re-read; success requires `new_balance == old_balance - price`.
   - Success → `ok`; failure → `deduct_unverified` or `deduct_mismatch` (or `spend_failed_<result>`).

**Known limitation**: if the spend issuance fails or balance verification fails after the vehicle was spawned, the code reports failure but does not implement a refund/rollback path yet. Atomic payment/rollback is roadmap work.

Logs use `[MF][TXN]` with sequence, request id, vehicle id, price, reason, wallet, and ownership lines such as `owned_vehicle=<id> stolen=false via=spawn|claim`.

## 6. Economy internals

- Inventory id comes from `INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED(ped)`.
- Balance:
  - `INVENTORY::_INVENTORY_TRY_GET_ITEMS_BY_PATHSET(inv, 0x96F2DE61 wallet, 0x7C407083 CASH, outBuf)` returns a script array pointer `p0` valid for the current tick.
  - Entries use GUIDs at `p0 + 0x28 + i*16`; quantities are read with `INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_WITH_GUID(inv, ptr, false)` and summed (up to `max_balance_entries`).
- Spend:
  - `_INVENTORY_SPEND_ITEM` is called in the same tick as the snapshot, with a request descriptor forged inside the request buffer (`buffer + 0x180`, tag fields at `0x190` and `0x194`) and the list pointer set to `p0`. No hardcoded heap address is used.
  - The native return value is not trusted; the balance is re-read and compared.
- Script-array and buffer pointers are tick-scoped; cross-tick reuse is avoided.

## 7. Ownership and airport behavior

- On successful ownership binding, `mf_store.luau` stores the handle in an in-memory `owned_handles` table and applies:
  - `SET_VEHICLE_IS_STOLEN(false)`
  - `SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER(true)`
  - `SET_VEHICLE_IS_WANTED(false)`
  - `SET_VEHICLE_INFLUENCES_WANTED_LEVEL(false)`
  - `SET_VEHICLE_NOT_STEALABLE_AMBIENTLY(true)`
- **Cars**: `GET_CLOSEST_VEHICLE` at the delivery point (radius 10 m, model hash match) binds ownership immediately (`via=spawn`).
- **Aircraft**: `GET_CLOSEST_VEHICLE` does not reliably return aircraft; a claim stays pending and resolves when the player enters a matching model within 35 m of the delivery point (`via=claim`).
- **Airport**: Vice City International Airport is restricted in vanilla. While the player is in a viBay-owned aircraft (category `air`) inside the configured rectangular bounds (x −3500..−1600, y −2100..−300), the store calls `LAW::_DISABLE_INCIDENTS_THIS_FRAME` every tick and logs `[AIRPORT] owned aircraft access active/ended`.
  - On foot, in cars, or in unowned aircraft, vanilla restricted-area behavior remains.
  - **Known limitation**: while the owned-aircraft condition is active, incident generation is suppressed for that frame, including unrelated incidents inside the airport bounds.
- Ownership is **session-only**. Restarting the game loses the registry; no save-game data is read or written for ownership.

## 8. Phone-tile/native rendering investigation

`native/morefun_plugin/probe.cpp` is an experimental VISE plugin built as a DLL named `morefun.asi`:

- Creates a temporary D3D12 device/command list to obtain vtables, then patches `ID3D12Device` slots (`CreateCommandList` = 12, `CreateShaderResourceView` = 18, `CreateRenderTargetView` = 20, `CreateCommittedResource` = 27) and `ID3D12GraphicsCommandList` slots (`Close` = 9, `DrawInstanced` = 12, `DrawIndexedInstanced` = 13, `OMSetRenderTargets` = 46, `ClearRenderTargetView` = 48).
- Logs candidate resource creation (render-target flags, 512x512 RGBA8 candidates), RTV bindings, clears, and draw calls to `<runner>\bin\mf_phone.log`.
- Creates no windows and is not loaded by the installer. Any true in-phone renderer must be integrated cleanly and validated before replacing the current canvas prototype.

## 9. Verification and CI

`tools/verify_phase2.py` runs offline with the Python standard library and validates:

- Required Luau script files exist and are non-empty.
- `viBay/catalog.json` matches the catalog parsed from `mf_config.luau` (18 vehicles, unique ids, 64-bit hex hashes, positive GTA-scale prices, four categories).
- `viBay/icon.png` and all 18 screenshots exist and are valid PNGs; catalog ids match screenshot names.
- No external `viBay.exe`/`viBay.cs` and no built `native/morefun_plugin/morefun.asi` exist in the checkout.
- Economy/store/UI/entry tokens and invariants are present (inventory spend, `VISE::_CREATE_VEHICLE`, model preload, phone hooks, ownership flags, airport override, clip rect, no Win32 window creation, installer copies assets and no plugin).
- `.gitignore` excludes game files and saves.

Optional `--runner <path>` live checks read `bin/vise.log` (or legacy `bin/vise/vise.log`) and legacy `.data/morefun.json` storage; these checks may lag the current in-memory store and are not used by CI.

CI (`.github/workflows/ci.yml`) runs a Python syntax check and the offline verifier on pushes and pull requests. Release workflow (`.github/workflows/release.yml`) runs on `v*` tag pushes, packages tracked repository files into a zip, and creates/updates a GitHub Release with auto-generated notes using `GITHUB_TOKEN` with `contents: write`.

## 10. Public repository hygiene

- Never commit: game files, save data/profiles, built binaries (`.asi`, `.exe`, `.dll`, `.obj`, `.exp`, `.lib`, `.map`, `.pdb`), logs, local machine paths, private agent notes, or internal MCP tooling/configs.
- `.gitignore` blocks private notes/tooling, machine-specific build scripts, native build artifacts, and save/data directories. `viBay/icon.png`, `viBay/screenshots/*.png`, and `viBay/catalog.json` are intentionally tracked.
- The native probe is published as source (`probe.cpp`); build locally with Visual Studio Build Tools and VISE SDK headers. Do not commit the resulting `morefun.asi`.
- Release artifacts are generated from repository files only; the native probe is not built in CI and no game assets are packaged.

## 11. Roadmap

1. Replace the calibrated phone-rect canvas prototype with true native in-phone rendering (phone render target or equivalent native UI object).
2. Build the multi-merchant directory UI and merchant metadata (Frank Auto, luxury, aircraft, boats, motorcycles, Warstock, Ammu-Nation, etc.).
3. Add weapons/ammunition purchasing via verified game inventory paths, with atomic payment and ownership/illegal-item validation.
4. Add properties/businesses listings, payment, and an ownership ledger (mansions deferred).
5. Add persistent ownership storage without corrupting saves, plus refund/reconciliation on payment failures.
6. Expand automated tests and validate end-to-end on a funded save across supported resolutions.
