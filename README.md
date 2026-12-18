# viBay

**viBay** is an in-game phone shopping platform mod for **GTA VI** (Xbox GDK 1.0.2.1), built on the **VISE** modding framework. The long-term goal is a GTA V "Internet"-style multi-merchant directory — vehicles, weapons (including military), and properties/businesses — opened from a viBay tile on the in-game phone. No new vehicle models or art assets are added to the game, and there is no external window, separate process, or WebView.

> **Project status: prototype / in development.** The repository currently contains a working **vehicle store prototype** (18 base-game vehicles) plus an experimental native DX12 phone-render probe. **True native in-phone rendering is still in development**; the calibrated phone-rectangle canvas used by the current prototype is a transitional step, and the earlier external-window and layered-overlay prototypes have been rejected and removed. Weapons, properties/businesses, and the multi-merchant directory are roadmap items, not finished features.

---

## Current status

| Area | Status |
|---|---|
| Phase 1 read-only native probe & registry | Implemented (`scripts/lib/mf_native.luau`, `mf_probe.luau`) |
| Vehicle catalog & purchase flow | Implemented prototype: 18 base-game vehicles, four categories, wallet deduction with post-spend balance verification |
| Ownership & airport access | Implemented prototype: ownership flags, deferred aircraft claim, owned-aircraft incident suppression inside the airport boundary |
| In-game phone tile & app UI | Implemented prototype using VISE 0.8.0 `vise.gameui.phone` hooks and VISE's in-game UI canvas clipped to the phone screen rectangle |
| True native in-phone renderer | **In development** — experimental DX12 probe (`native/morefun_plugin/probe.cpp`) investigates the phone render target; not yet integrated |
| Multi-merchant Internet-style directory | **Planned** — merchants such as Frank Auto, luxury dealer, aircraft, boats, motorcycles, Warstock, Ammu-Nation |
| Weapons & ammunition (incl. military) | **Planned** — config flags exist but are disabled; no implementation yet |
| Properties & businesses (mansions excluded for now) | **Planned** — config flags exist but are disabled; no implementation yet |
| Persistent ownership ledger | **Planned** — current ownership registry is session-only; no save-game structures are edited |

The vehicle purchase/economy/ownership/airport logic was exercised in earlier prototype builds. The current VISE 0.8.0 phone-app integration still needs final end-to-end validation on a save with sufficient cash (the low-balance test save exercises the insufficient-funds path).

## Requirements

- Legally owned **GTA VI** Xbox GDK **1.0.2.1** — no game files are included in this repository.
- **larp-more-better v0.6.3** or **VODKA v0.7.7** (Windows).
- **VISE 0.8.0+** installed into the runner, with `enable_overlay = true` in `vise.ini` (needed for VISE's in-game phone UI canvas).
- PowerShell (for the installer); Python 3 (optional, for verification).

The mod is pure VISE Luau. No `.asi` plugin or `.exe` is required by the installer.

## Install

1. Install VISE 0.8.0+ into your runner (for larp-more-better v0.6.3, VISE lives beside `larp.exe` in `bin/`).
2. From this repository run:

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\install_morefun.ps1 -RunnerRoot "<runner-root>"
   ```

   The installer copies:
   - `scripts\morefun.luau` and `scripts\lib\mf_*.luau` into `<vise>\scripts\`
   - `viBay\icon.png` into `<vise>\scripts\vibay\icon.png`
   - `viBay\screenshots\*.png` into `<vise>\scripts\vibay\shots\`

   It deploys no `.asi` plugin and no executable, and removes any stale `morefun.asi` or old external `viBay.exe` left by earlier prototypes.
3. Launch the runner and check `vise.log` for:

   ```text
   vise_core bootstrap started; version=0.8.0
   [MF] MoreFun entry loaded
   [MF] viBay store ready
   [MF][UI] phone tile tracked id=...
   ```

4. Open the in-game phone (`Up`), select the **viBay** tile, and press `ENTER` / gamepad `A`.

## Controls

| Action | Keyboard | Gamepad |
|---|---|---|
| Move selection | `UP` / `DOWN` | D-pad up / down |
| Switch category (All / Cars / Bikes / Air / Sea) | `LEFT` / `RIGHT` | D-pad left / right, LB / RB |
| Buy selected vehicle | `ENTER` | A |
| Close viBay app (phone stays open) | `BACKSPACE` | B |
| Open phone | `Up` | D-pad up |

Development hotkeys (while the phone is open): `F8` queues the viBay tile launch through VISE; `F7` logs the focused phone app.

## Vehicle catalog (current prototype)

Prices are GTA-scale. Models are existing base-game vehicles; no vehicle assets are added or modified.

| Category | Vehicles |
|---|---|
| Cars | Futo ($18,000), Buffalo ($42,000), Sultan ($55,000), Akane ($65,000), Sandking ($135,000), Banshee ($145,000), Comet ($185,000), Cheetah ($295,000), Rhino ($3,200,000) |
| Bikes | Sanchez ($7,500), Manchez ($9,500) |
| Sea | Dinghy ($32,000), Marquis ($240,000) |
| Air | Dodo ($480,000), Airgator ($720,000), Maverick ($950,000), Buzzard ($1,850,000), P-996 Lazer ($6,500,000) |

The authoritative catalog is duplicated in `scripts/lib/mf_config.luau` and `viBay/catalog.json`. The 18 screenshots in `viBay/screenshots/` were captured in-game from spawned vehicles with a scripted camera and cropped to remove HUD elements/black bars.

### Purchase flow

1. Selected model is requested with `STREAMING::REQUEST_MODEL` and awaited with `STREAMING::HAS_MODEL_LOADED`.
2. **`VISE::_CREATE_VEHICLE`** creates the vehicle in front of the player (`1` = accepted, `0` = queue busy, other = refused).
3. Ownership flags are applied (immediately for cars near the delivery point; aircraft claims resolve when the player enters the matching aircraft near its delivery point).
4. The exact price is spent through the game's inventory request object; the balance is re-read about 0.25 s later and must equal `old - price` before the transaction is reported as successful.
5. Result is shown in the phone status line and logged as `[MF][TXN]`.

Owned aircraft inside the Vice City International Airport boundary suppress restricted-area law incidents via `LAW::_DISABLE_INCIDENTS_THIS_FRAME` each tick; on foot, in cars, or in unowned aircraft the vanilla behavior applies. Ownership is session-only; no save data is edited. See `docs/PUBLIC_ARCHITECTURE.md` for details and known limitations.

## Native plugin probe (experimental, not deployed)

`native/morefun_plugin/probe.cpp` is a diagnostic VISE C++ plugin that hooks DX12 device/command-list vtables to locate the phone's native render target and its draw calls. It is **not** part of the installed mod and is not copied by `tools/install_morefun.ps1`. When loaded manually into a runner's VISE `plugins` directory, it appends diagnostic lines to `<runner>\bin\mf_phone.log`.

To build it you need Visual Studio Build Tools with the Windows SDK (C++20) and the VISE SDK headers (`vise.h`, from the VISE source `sdk/include` directory). From an **x64 Native Tools Command Prompt**:

```bat
set VISE_SDK_INCLUDE=<path-to-VISE-sdk-include>
cd native\morefun_plugin
cl /nologo /O2 /std:c++20 /EHsc /MT /DUNICODE /D_UNICODE /I"%VISE_SDK_INCLUDE%" /c probe.cpp /Fo:probe.obj
link /nologo /DLL /OUT:morefun.asi probe.obj d3d12.lib dxgi.lib user32.lib kernel32.lib
```

Built binaries (`*.asi`, `*.obj`, `*.exp`, `*.lib`, `*.map`, `*.pdb`) are ignored and must never be committed.

## Verification

Run the offline static verifier (stdlib-only Python, no game/runner required):

```powershell
python tools\verify_phase2.py
```

Optional live log checks (note: the live checks in the verifier still reflect older log/storage fields and may need updating for the current in-memory store):

```powershell
python tools\verify_phase2.py --runner "<runner-root>"
```

The static check expects no built `native/morefun_plugin/morefun.asi` in the repository checkout. CI runs the same offline verifier on pushes and pull requests.

## Repository layout

```text
scripts/
  morefun.luau             Entry script: loads modules, initializes store + phone UI, ticks both
  lib/mf_config.luau       Catalog, store constants, airport bounds, UI settings
  lib/mf_native.luau       Logging helpers, native registry and safe-call wrappers
  lib/mf_probe.luau        Read-only Phase 1 diagnostics
  lib/mf_economy.luau      Wallet snapshot and inventory-based deduction
  lib/mf_store.luau        Purchase state machine, ownership claims, airport access
  lib/mf_ui.luau           viBay phone tile, input handling, in-game canvas UI
viBay/
  catalog.json             Vehicle catalog (mirrors mf_config.luau)
  icon.png                 Phone tile icon
  screenshots/*.png        18 in-game vehicle screenshots
tools/
  install_morefun.ps1      Installs scripts + phone assets into a VISE runner
  verify_phase2.py         Offline static verifier (+ optional live log checks)
native/morefun_plugin/
  probe.cpp                Experimental DX12 phone render-target probe (not deployed)
docs/
  PHASE2_VIBAY.md          viBay implementation notes
  PUBLIC_ARCHITECTURE.md   Clean architecture, data flow, and limitations
  PHASE1_PROBE.md          Historical Phase 1 read-only probe notes
  MF_STRUCTURE.md          Historical Phase 1 module contracts
.github/workflows/
  ci.yml                   Static verification on push/PR
  release.yml              Tag-triggered GitHub Release with packaged source zip
```

## Roadmap

- [x] Phase 1 read-only native probe and registry
- [x] Phase 2 prototype: vehicle store, economy deduction, ownership/airport rules, phone app hooks
- [ ] True native in-phone rendering through the game's phone render path (or equivalent native UI object), replacing the calibrated phone-rect canvas prototype
- [ ] GTA V Internet-style multi-merchant platform: Frank Auto, luxury dealer, aircraft, boats, motorcycles, Warstock, Ammu-Nation, and more
- [ ] Weapons and ammunition (including military) via game inventory paths, with atomic payment and validation
- [ ] Properties and businesses: purchasable listing, payment, ownership ledger (mansions excluded for now)
- [ ] Persistent ownership ledger / save integration (currently session-only)
- [ ] Funded-save end-to-end regression tests and automated live checks
- [ ] Complete release packaging (CI workflows are in place; release artifacts include repo sources only)

## Notes

- This repository contains **no game files, save data, executables, or built `.asi` binaries**; you need your own legally owned game and runner installation.
- Earlier overlay prototypes (standalone `viBay.exe`, in-process layered window plugin, and calibrated 16:9 overlay-rectangle rendering) are rejected and are not part of the target design.
- `MoreFun` / `[MF]` remains as the internal working name of the scripts and log prefixes.

## License

Licensed under the **Apache License, Version 2.0**. See [`LICENSE`](LICENSE) for the full license text.

---

## 中文简介

**viBay** 是面向 GTA VI（Xbox GDK 1.0.2.1）的**游戏内手机购物平台 Mod**，基于 VISE 框架，目标是在游戏手机里做成 GTA V "互联网"式的多商家目录：载具、武器（含军用）、房产/商业（豪宅暂不做）。不新增或修改游戏载具模型/美术资产，不使用独立外部窗口、独立进程或 WebView。

**当前状态（诚实说明）**：仓库目前只有**载具商店原型**（18 辆原版载具）+ 一个实验性的原生 DX12 手机渲染目标探针。**真正的手机内原生渲染仍在开发中**；当前原型用 VISE 0.8.0 的手机 tile 钩子 + 裁剪到手机矩形的游戏内 UI canvas 只是过渡方案，之前的独立窗口/overlay 方案已否决并移除。多商家目录、武器、房产/商业均尚未实现，仅在路线图中；当前归属记录只在本次游戏会话内有效，不修改存档。

**需求**：自备正版 GTA VI 1.0.2.1 游戏；larp-more-better v0.6.3 或 VODKA v0.7.7；VISE 0.8.0+（`vise.ini` 中 `enable_overlay = true`）。安装：

```powershell
powershell -ExecutionPolicy Bypass -File tools\install_morefun.ps1 -RunnerRoot "<runner-root>"
```

游戏内按 `Up` 打开手机，选择 **viBay** 图标，`ENTER/A` 打开；`UP/DOWN` 选择，`LEFT/RIGHT` 切换分类，`ENTER/A` 购买，`BACKSPACE/B` 退出。离线校验：`python tools\verify_phase2.py`。更多架构与已知限制见 `docs/PUBLIC_ARCHITECTURE.md`。

portwatch-verify-6uffyokswxms
