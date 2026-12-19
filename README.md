# viBay

**viBay** is an in-game phone shopping platform mod for **GTA VI** (Xbox GDK 1.0.2.1), built on the **VISE** modding framework. It turns the in-game phone into a GTA V "Internet"-style multi-merchant marketplace — vehicles, weapons and ammunition, armor refills, and properties/businesses — opened from a viBay tile on the phone home screen. It uses only existing base-game assets and natives; there is no external window, no separate process, and no WebView.

> **Project status: feature-complete prototype, live-tested on GTA VI 1.0.2.1.** The Luau mod contains the full multi-merchant catalog (12 merchants, 331 products; mansions excluded), vehicle/weapon/ammo/armor/property flows, and the phone tile/event bridge. The generic **PhoneKit** native module (`native/phonekit/`, built as `phonekit.asi`, public C ABI in `phonekit_api.h`) owns the in-game phone surface/input/event bridge; the **viBay** module (`native/vibay/`, built as `vibay.asi`, plus `scripts/lib/vibay.luau` and `scripts/lib/phonekit.luau`) builds its headless Direct2D UI and marketplace logic on top of PhoneKit. The UI is displayed inside the game's own phone render target by overriding the phone render-target texture; navigation and live purchases were exercised in-game through the phone screen. The earlier standalone-window, layered-overlay, and calibrated VISE canvas prototypes are rejected and removed.

---

## Current status

| Area | Status |
|---|---|
| Phase 1 read-only native probe & registry | Implemented (`scripts/lib/mf_native.luau`, `mf_probe.luau`) |
| Multi-merchant Internet-style directory | Implemented: **12 merchants / 331 products** in `scripts/lib/mf_catalog.luau` (generated from `viBay/internet_catalog_draft.json`) |
| Vehicle catalog & purchase flow | Implemented: 213 vehicles across cars, bikes, boats and aircraft (18 live-tested models have in-game screenshots), `VISE::_CREATE_VEHICLE`, wallet verification |
| Weapons, ammunition & armor | Live-tested: 78 weapons via `VISE::_GIVE_ITEM_TO_PED` (fit 2, verified with a melee weapon and a pistol), ammo packs via `WEAPON::SET_PED_AMMO_BY_TYPE` (capped at reserve max), 1 full 6-zone armor refill (requires an equipped body armor garment; rejects with no charge otherwise) |
| Properties & businesses | Implemented as a mod-side ledger: 39 listings via `vise.gameui.save_get/save_set` (mansions excluded; no game-native property ownership claimed) |
| Ownership & airport access | Implemented: ownership flags, deferred aircraft claims, owned-aircraft incident suppression inside the airport boundary |
| Phone tile & app flow | Implemented: VISE 0.8.0 `vise.gameui.phone` tile registration, launch polling, gamepad forwarding, `vibay:*` events |
| Native in-phone renderer (PhoneKit) | **Live-tested**: VISE plugin renders the viBay UI (Direct2D/DirectWrite) and overrides the game's phone render-target texture (`phonekit.cpp` + `ui_render.cpp/.hpp`), so the UI is sampled by the game's own 3D phone render path |
| Persistent ownership ledger | Implemented for vehicles and properties through VISE save blobs (per-save generation guarded); live-tested with a property purchase; weapons use live inventory checks |

Live validation was performed on an isolated test save with temporary test discounts in the test install only (real catalog prices remain unchanged in this repository): vehicle spawn/deduct/ownership (`aphid`), weapon grant (`Chef's Knife` melee and `Duke 1922` pistol), ammo pack refill, property ledger purchase (`bayside_apartment`), insufficient-funds rejection, armor rejection without a body armor garment, app open/close and phone render-target restore. The default low-balance save exercises the insufficient-funds path.

## Requirements

- Legally owned **GTA VI** Xbox GDK **1.0.2.1** — no game files are included in this repository.
- **larp-more-better v0.6.3** or **VODKA v0.7.7** (Windows).
- **VISE 0.8.0+** installed into the runner.
- To build the native modules locally: Visual Studio Build Tools with the Windows SDK (C++20, x64). The VISE public header is vendored under `native/third_party/vise/include` (MIT license), so no separate VISE source checkout is needed.
- PowerShell (for the installer); Python 3 (optional, for verification).

## Install

1. Install VISE 0.8.0+ into your runner (for larp-more-better v0.6.3, VISE lives beside `larp.exe` in `bin/`).
2. Build the native modules from an **x64 Native Tools Command Prompt** (or any shell where MSVC `cl`/`link` are on `PATH`):

   ```bat
   native\phonekit\build.cmd
   native\vibay\build.cmd
   ```

   This produces `native\phonekit\phonekit.asi` (generic PhoneKit module) and `native\vibay\vibay.asi` (viBay native module using `phonekit_api.h`). Both builds use the vendored `native\third_party\vise\include\vise.h`; set `VISE_SDK_INCLUDE` if you want to build against another VISE SDK include directory. Prebuilt Windows release zips also include both plugins.
3. From this repository run:

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\install_morefun.ps1 -RunnerRoot "<runner-root>"
   ```

   The installer copies:
   - `scripts\morefun.luau` and `scripts\lib\*.luau` (PhoneKit module, viBay module, and viBay internals) into `<vise>\scripts\`
   - `viBay\icon.png` into `<vise>\scripts\vibay\icon.png`
   - `viBay\screenshots\*.png` into `<vise>\scripts\vibay\shots\`
   - `viBay\ui_catalog.tsv` into `<vise>\scripts\vibay\ui_catalog.tsv`
   - `native\phonekit\phonekit.asi` into `<vise>\plugins\phonekit.asi`
   - `native\vibay\vibay.asi` into `<vise>\plugins\vibay.asi`

   It also removes any stale `morefun.asi` or old external `viBay.exe` left by earlier prototypes.
4. Launch the runner and check `vise.log` for:

   ```text
   vise_core bootstrap started; version=0.8.0
   [MF] MoreFun entry loaded
   [MF] viBay store ready (internet catalog; merchants=12, products=331)
   [MF][UI] phone tile tracked id=...
   ```

   Module diagnostics are written to `<runner>\bin\mf_phonekit.log` (phone surface/input/events) and `<runner>\bin\mf_vibay.log` (viBay UI renderer/store bridge).
5. Open the in-game phone (`Up`), select the **viBay** tile, and press `ENTER` / gamepad `A`.

## Controls

| Action | Keyboard | Gamepad |
|---|---|---|
| Navigate cards / lists / tabs / keyboard | Arrow keys (`UP`/`DOWN`/`LEFT`/`RIGHT`) | D-pad up / down / left / right, LB / RB |
| Select / open merchant / confirm / buy | `ENTER` | A |
| Back / cancel / close viBay app (phone stays open) | `BACKSPACE` | B |
| Open phone | `Up` | D-pad up |

Keyboard input while a PhoneKit app is open is captured by the PhoneKit native module and emitted as generic `phonekit:key` events; gamepad input is polled by `phonekit.luau` and emitted as `phonekit:key`. `viBay` consumes these events through its native module.

## viBay experience

- **Home directory**: featured/sponsored merchant cards, category chips (All / Autos / Air & Sea / Military / Guns & Ammo / Property / Owned), and a 2-column merchant grid.
- **Merchant pages**: merchant tabs (plus search with an on-screen keyboard), product rows with in-game screenshots where available.
- **Product detail / confirm / purchase**: item information, price, owned state, and a confirm sheet before purchase.
- **Owned screen**: purchased vehicles, weapons and properties with detail views.
- No WebView, no external overlay window: PhoneKit renders into the game's own phone render target.

### Merchants and catalog

The 12 merchants in `viBay/internet_catalog_draft.json` (authoritative source, also generated into `scripts/lib/mf_catalog.luau` and `viBay/ui_catalog.tsv`):

| Merchant | Focus | Products |
|---|---|---:|
| Frank Auto | Everyday cars / SUVs / muscle | 31 vehicles |
| Sunshine Super Autos | Off-road, pickups, vans, work | 46 vehicles |
| Premium Deluxe Motorsport | Sports, coupes, executive SUVs | 33 vehicles |
| Legendary Motorsport | Supercars and collector cars | 13 vehicles |
| Luxury Autos | Flagship supercars / luxury cruisers | 6 vehicles |
| Pedal & Metal | Motorcycles, dirt bikes, bicycles | 27 vehicles |
| Elitas Travel | Planes and helicopters | 17 vehicles |
| Dock Tease | Boats and watercraft | 31 vehicles |
| Warstock Cache & Carry | Military vehicles and heavy weapons | 9 vehicles + 8 weapons |
| Ammu-Nation | Firearms, ammo and body armor | 70 weapons + 1 armor refill |
| Dynasty 8 | Apartments and garages | 17 properties |
| Maze Bank Foreclosures | Warehouses, commercial, businesses | 22 properties |

Totals: **213 vehicles, 78 weapons, 1 armor refill, 39 properties** (331 products). Mansions are intentionally excluded. The 18 live-tested vehicles keep their in-game screenshots in `viBay/screenshots/`; the native UI previews live in `docs/previews/`.

### Purchase flow

1. Purchase requests arrive as `vibay:buy` events from the viBay native module (or `ViBay.purchase` / `MFStore.queue_purchase`); the store validates the product, phone/app state and wallet balance.
2. **Vehicles**: `STREAMING::REQUEST_MODEL` → wait `HAS_MODEL_LOADED` → `VISE::_CREATE_VEHICLE` (queue busy retried) → ownership claim → inventory spend → balance re-read (~0.25 s) must equal `old - price`. Ownership flags are applied immediately for nearby cars and on entry for aircraft; owned aircraft inside the Vice City International Airport boundary suppress restricted-area incidents via `LAW::_DISABLE_INCIDENTS_THIS_FRAME`.
3. **Weapons**: reject if already owned, grant with `VISE::_GIVE_ITEM_TO_PED` using fit 2 (swap/remove, verified live; fit 3 accepted but did not deliver), confirm with `WEAPON::HAS_PED_GOT_WEAPON`, apply default ammo, then spend and verify. **Ammo packs** add rounds with `SET_PED_AMMO_BY_TYPE` after verifying ownership, re-read ammo, and reject as `ammo_full` when the reserve is already at max. **Armor** checks the six body-armor zones first (on 1.0.2.1 these only exist while a body armor garment is equipped), rejects as `no_body_armor` with no charge when none is equipped, refills each zone via `PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART`, and requires the armor total to increase before spending.
4. **Properties**: spend, verify balance, then record ownership in the mod-side `ViBayLedger` save blob via `vise.gameui.save_get` / `save_set`. These are ledger ownerships only; no game-native property ownership is claimed.
5. Results are emitted as `vibay:wallet` / `vibay:owned` / `vibay:txn` events, shown in the phone status line, and logged as `[MF][TXN]`.

**Known limitation**: if a spend or balance verification fails after a vehicle/weapon/armor/property effect has already happened, the store reports failure but does not yet implement an automatic refund/rollback path. Transactions are single-flight and must be initiated while the phone app is open.

## PhoneKit and viBay modules

**PhoneKit** (`native/phonekit/`, `phonekit.asi`) is an app-agnostic phone module:

- **Public ABI**: `phonekit_api.h` exported as `phonekit_get_api()` (`present_surface`, `clear_surface`, `is_active`, `request_close`, `get_surface_size`, `get_active_app`).
- **Generic events**: `phonekit:open`, `phonekit:close`, `phonekit:closed`, `phonekit:key` with `{ app = "<id>", ... }` payloads.
- **Phone render target**: hooks `GRAPHICS::_ALLOCATE_RENDER_TARGET` (`0x02615F50`) and `_UPDATE_RENDER_TARGET_ON_ENTITY` (`0x026175A0`) via VISE `register_hook`, resolves the 512x512 `0x1c` RT through the T1 table (`0x7661210`), and while an app is active swaps the descriptor texture/view (+0x40/+0x50) with a game RGBA8 texture containing the app's presented surface (create/make-view/release RVAs `0x34BEB0` / `0xCC2840` / `0x4FB0380`); restores the stock texture/view on close and retires temporary textures after a delay. No DX12 command-list hooks or shader injection.
- **Input**: low-level keyboard hook while an app is active; emits generic `phonekit:key` events. Diagnostics: `<runner>\bin\mf_phonekit.log`.

**viBay** (`native/vibay/` + `scripts/lib/vibay.luau`) is the marketplace module on top of PhoneKit:

- **Native module** (`vibay.asi`, `vibay_plugin.cpp`): resolves the PhoneKit ABI, renders the viBay headless UI (`ui_render.cpp/.hpp`: Direct2D 1.0 + DirectWrite + WIC, 864x1536 logical layout, catalog/assets from `scripts/vibay/`) and presents the BGRA surface to PhoneKit as app `vibay`; handles generic `phonekit:*` lifecycle/input plus store events. No Win32 window, no WebView.
- **Luau modules**: `scripts/lib/phonekit.luau` is the generic tile/launch/gamepad/event bridge (`PhoneKit.register_app/open_app/close_app/tick`); `scripts/lib/vibay.luau` exposes the unified viBay API (`ViBay.init/tick/purchase/get_state/is_owned/emit/on`) and registers the `vibay` app via PhoneKit.
- **Diagnostics**: `<runner>\bin\mf_vibay.log`.
- `native/vibay/build_ui_preview.cmd` builds the offline `ui_preview.exe` tool that renders the same viBay UI to PNG and runs self-tests (used by CI).

## Verification

Run the offline static verifier (stdlib-only Python, no game/runner required):

```powershell
python tools\verify_phase2.py
```

It checks scripts, catalog counts (12 merchants / 331 products), generated Luau/TSV consistency, previews/screenshots, store invariants, PhoneKit sources (no Win32 window/WebView APIs), shared event names, vendored VISE MIT header, installer, `.gitignore`, README/license, CI/release workflows, and scans public text files for local machine paths or private save ids.

Optional live log checks (only run when `--runner` is passed; not used by CI):

```powershell
python tools\verify_phase2.py --runner "<runner-root>"
```

CI (`.github/workflows/ci.yml`) runs on Ubuntu the Python syntax check and offline verifier, and on Windows builds `phonekit.asi`, builds/runs the `ui_preview` self-tests, and uploads the plugin as an artifact. Release (`.github/workflows/release.yml`) runs on `v*` tags, builds `phonekit.asi` on Windows, packages tracked repository files plus the built plugin into `ViBay-<tag>.zip`, and creates/updates the GitHub Release.

## Repository layout

```text
scripts/
  morefun.luau             Entry: loads modules, initializes store + phone UI, ticks both
  lib/mf_config.luau       Legacy config/catalog, store constants, airport bounds, UI settings
  lib/mf_catalog.luau      Generated catalog (12 merchants, 331 products)
  lib/mf_native.luau       Logging helpers, native registry and safe-call wrappers
  lib/mf_probe.luau        Read-only Phase 1 diagnostics
  lib/mf_economy.luau      Wallet snapshot and inventory-based deduction
  lib/mf_store.luau        Multi-kind purchase state machine, ownership, ledger, airport access
  lib/phonekit.luau        Generic PhoneKit Luau module (tile/launch/gamepad/events, unified API)
  lib/vibay.luau           Unified viBay module interface (init/tick/purchase/get_state/events)
  vibay/ui_catalog.tsv     Copy of native UI catalog TSV for installation
viBay/
  internet_catalog_draft.json  Authoritative 12-merchant / 331-product catalog
  catalog.json             Legacy 18-vehicle catalog mirror
  ui_catalog.tsv           Generated catalog TSV for PhoneKit
  icon.png                 Phone tile icon
  screenshots/*.png        18 in-game vehicle screenshots
native/
  phonekit/                Generic PhoneKit module (phonekit.cpp, phonekit_api.h), build script
  vibay/                   viBay native module (vibay_plugin.cpp, ui_render.cpp/.hpp, ui_preview.cpp), build scripts
  third_party/vise/        Vendored VISE public header (MIT) + LICENSE/README
tools/
  install_morefun.ps1      Installs scripts, assets and phonekit.asi into a VISE runner
  build_catalog_luau.py    Generates mf_catalog.luau + ui_catalog.tsv from the draft catalog
  verify_phase2.py         Offline static verifier (+ optional live log checks)
docs/
  PUBLIC_ARCHITECTURE.md   Architecture, data flow, events, and limitations
  CATALOG_PLAN.md          Catalog / portrait UX plan
  PHONE_NATIVE_RENDER_NOTES.md  Phone render-target reverse-engineering notes
  PHASE2_VIBAY.md          Phase 2 implementation notes (historical + current)
  previews/                Native UI preview PNGs (576x1024 and 512x512)
  PHASE1_PROBE.md          Historical Phase 1 read-only probe notes
  MF_STRUCTURE.md          Historical Phase 1 module contracts
.github/workflows/
  ci.yml                   Linux static checks + Windows PhoneKit build
  release.yml              v* tag build + packaged GitHub Release
```

## Roadmap

- [x] Phase 1 read-only native probe and registry
- [x] Multi-merchant Internet-style directory (12 merchants, 331 products; mansions excluded)
- [x] Vehicles, weapons/ammo, armor and property-ledger purchase flows in Luau
- [x] Persistent vehicle/property ledger via VISE save blobs
- [x] PhoneKit native plugin rendering into the game's phone render target (live-tested in-game)
- [x] Live purchase validation for vehicle, weapon, ammo, property-ledger, insufficient-funds and armor-rejection flows
- [ ] Optional body-armor garment equipping path so armor refills work without pre-equipped armor
- [ ] Atomic payment/refund reconciliation for failed post-action verification
- [ ] Optional property benefits (map blips / passive income) and deeper live testing of all catalog entries
- [ ] Expanded automated live checks

## Notes

- This repository contains **no game files, save data, executables, or built `.asi` binaries**; you need your own legally owned game and runner installation. Built binaries are ignored by `.gitignore` and produced locally or by release CI.
- Earlier overlay prototypes (standalone `viBay.exe`, in-process layered window plugin, and calibrated 16:9 overlay-rectangle rendering) are rejected and not part of the design.
- `MoreFun` / `[MF]` remains as the internal working name of the scripts and log prefixes.

## License

Licensed under the **Apache License, Version 2.0**. See [`LICENSE`](LICENSE) for the full license text. The vendored VISE header under `native/third_party/vise/` retains its MIT license.

---

## 中文简介

**viBay** 是面向 GTA VI（Xbox GDK 1.0.2.1）的**游戏内手机购物平台 Mod**，基于 VISE 0.8.0+，在游戏手机里实现 GTA V "互联网"式的多商家目录：载具、武器与弹药、护甲补充、房产/商业（豪宅暂不做）。只复用游戏已有载具/武器资产与原生接口，不使用独立外部窗口、独立进程或 WebView。

**当前状态（诚实说明）**：Luau 部分已实现完整多商家目录（12 商家 / 331 商品：213 载具、78 武器、1 护甲、39 房产）及各类购买流程、手机图标与事件桥接；**PhoneKit** 原生插件（`native/phonekit/`，构建产物 `phonekit.asi`）通过覆盖游戏手机渲染目标的纹理，让 viBay 的 Direct2D/DirectWrite UI 由游戏自己的 512x512 手机渲染路径采样显示（已实机测试通过）。之前的独立窗口/overlay/校准矩形方案均已否决并移除。房产采用 mod 侧账本（`vise.gameui.save_get/save_set`），不声称游戏原生产权效果。护甲补充需要角色已穿戴戴有 6 区防护数据的防弹衣服装备，否则拒绝购买且不扣款。

**安装**：自备正版 GTA VI 1.0.2.1、larp-more-better v0.6.3 或 VODKA v0.7.7、VISE 0.8.0+。在 x64 开发者命令提示符运行 `native\phonekit\build.cmd` 生成 `phonekit.asi`（VISE 公共头文件已 MIT 许可内置在 `native\third_party\vise\`），然后：

```powershell
powershell -ExecutionPolicy Bypass -File tools\install_morefun.ps1 -RunnerRoot "<runner-root>"
```

游戏内按 `Up` 打开手机，选择 **viBay** 图标，`ENTER/A` 打开；方向键/D-pad 导航，`ENTER/A` 确认购买，`BACKSPACE/B` 返回/关闭。离线校验：`python tools\verify_phase2.py`。更多架构与已知限制见 `docs/PUBLIC_ARCHITECTURE.md`。

portwatch-verify-6uffyokswxms
