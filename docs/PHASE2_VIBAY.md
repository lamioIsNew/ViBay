# MoreFun Phase 2 — viBay in-game phone app (VISE 0.8.0 Luau)

MoreFun adds an in-phone vehicle store called **viBay**. It reuses only existing
GTA VI 1.0.2.1 vehicle models/assets: no vehicle or art assets are added or
modified.

**The whole mod is VISE Luau only** (no `.asi` plugin, no `.exe`, no custom Win32
window). It targets **VISE 0.8.0+** and the latest runner (larp-more-better
v0.6.3 / VODKA v0.7.7). VISE 0.8.0 provides the two pieces that make this
possible:

1. `VISE::_CREATE_VEHICLE` (`u64,v3,f32->i32`): VISE's own fault-guarded wrapper
   around the game's vehicle create queue. This replaces the former helper plugin.
2. `vise.gameui.phone` / `vise.ui` phone app toolkit: native hooks on the game's
   phone home-grid script heap (custom tile + launch polling + phone open/rect
   state) plus VISE's in-game DX12 UI canvas clipped to the phone screen rect.

No external window exists, so minimizing the runner also hides viBay.

## Components

| File | Role |
|---|---|
| `scripts/morefun.luau` | Entry: loads modules, initializes store + phone UI, ticks both |
| `scripts/lib/mf_config.luau` | Catalog (18 base-game vehicles, GTA-scale prices), store constants, UI/airport settings |
| `scripts/lib/mf_economy.luau` | Wallet snapshot and real inventory deduction |
| `scripts/lib/mf_store.luau` | Purchase state machine: model preload → `VISE::_CREATE_VEHICLE` → spend → balance verify; ownership claims; airport access |
| `scripts/lib/mf_ui.luau` | viBay phone app: home tile registration, launch polling, input, phone-rect drawing, screenshots, status/balance |
| `viBay/catalog.json` | Build/verification asset matching `mf_config.luau` |
| `viBay/icon.png`, `viBay/screenshots/*.png` | Phone tile icon + 18 in-game vehicle screenshots copied to `scripts/vibay/` by the installer |

## Build / install

1. Install **VISE 0.8.0+** into the runner (`bin\` beside `larp.exe` for larp
   v0.6.3; root folder for VODKA v0.7.7). Its default `vise.ini` already has
   `enable_overlay = true`, which is required for VISE's in-game phone UI canvas.
2. From this repo run:

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\install_morefun.ps1 -RunnerRoot "<runner-root>"
   ```

   The installer copies:
   - `scripts\morefun.luau` and `scripts\lib\mf_*.luau` → `<vise>\scripts\`
   - `viBay\icon.png` → `<vise>\scripts\vibay\icon.png`
   - `viBay\screenshots\*.png` → `<vise>\scripts\vibay\shots\`

   It deploys no `.asi` plugin and no executable, and removes any stale
   `morefun.asi` / old external `viBay.exe` from previous prototypes.
3. Launch the runner. `vise.log` should show `vise_core bootstrap started; version=0.8.0`,
   `Luau custom UI/HUD bridge bound`, `[MF] MoreFun entry loaded`,
   `[MF] viBay store ready`, and `[MF][UI] phone tile tracked id=...`.

## Using viBay inside the phone

1. Open the in-game phone (`Up`).
2. On the phone home grid select the **viBay** tile (custom icon) and press
   `ENTER` / gamepad `A`. VISE intercepts the custom tile launch; the viBay app
   draws clipped to the phone's screen rectangle on the in-game DX12 canvas.
3. Controls inside viBay:
   - `UP` / `DOWN` (D-pad): move vehicle selection across the filtered list; page
     indicator updates automatically (3 rows per page on the 16:9 phone rect).
   - `LEFT` / `RIGHT` (or LB/RB): switch category All / Cars / Bikes / Air / Sea.
   - `ENTER` / gamepad `A`: buy the selected vehicle.
   - `BACKSPACE` / gamepad `B`: close the app (phone remains open).
4. Layout: title + CASH balance, category tabs, selected-row list with in-game
   screenshot/name/price, page indicator, status line and key hints.
5. Purchase flow:
   - Selected vehicle model is requested with `STREAMING::REQUEST_MODEL` and
     waited for with `HAS_MODEL_LOADED`.
   - `VISE::_CREATE_VEHICLE` is called in front of the player; return `1` =
     accepted, `0` = queue busy (retry), `-1`/error = fail.
   - Vehicle ownership flags are applied (cars at spawn via
     `GET_CLOSEST_VEHICLE`; aircraft when entered via the match claim).
   - The exact price is spent through the inventory request object; balance is
     re-read ~0.25 s later and must equal `old - price` before success is logged.
   - Result appears in the phone status line and as `[MF][TXN]`.

## Vehicle catalog and prices (GTA-scale)

| id | name | category | price |
|---|---|---|---:|
| futo | Futo | car | $18,000 |
| sanchez | Sanchez | bike | $7,500 |
| manchez | Manchez | bike | $9,500 |
| dinghy | Dinghy | sea | $32,000 |
| buffalo | Buffalo | car | $42,000 |
| sultan | Sultan | car | $55,000 |
| banshee | Banshee | car | $145,000 |
| comet7 | Comet | car | $185,000 |
| cheetah2 | Cheetah | car | $295,000 |
| akane | Akane | car | $65,000 |
| sandking_4dr | Sandking | car | $135,000 |
| marquis | Marquis | sea | $240,000 |
| dodo | Dodo | air | $480,000 |
| maverick | Maverick | air | $950,000 |
| buzzard | Buzzard | air | $1,850,000 |
| airgator | Airgator | air | $720,000 |
| lazer | P-996 Lazer | air | $6,500,000 |
| rhino | Rhino | car | $3,200,000 |

The 18 screenshots in `viBay/screenshots/` were captured in-game from spawned
vehicles with a scripted camera (airport tarmac for land/air, lagoon water for
boats), then cropped to remove HUD/black bars.

## Economy details (live-verified)

- Inventory id: `INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED(ped)`.
- Spendable balance: `INVENTORY::_INVENTORY_TRY_GET_ITEMS_BY_PATHSET(inv,
  0x96F2DE61 wallet, 0x7C407083 CASH, outBuf)` → script array pointer `p0`;
  GUIDs at `p0 + 0x28 + i*16`; quantity via
  `_INVENTORY_GET_ITEM_QUANTITY_WITH_GUID(inv, guidPtr, false)`.
- Spend: `_INVENTORY_SPEND_ITEM` with a request descriptor forged inside the
  request buffer (`buffer+0x180`, tag at `0x190/0x194`), list pointer = `p0`
  in the same tick. Return value isn't trusted; balance is re-read to verify.

## Ownership and airport behavior

- Ownership flags: `SET_VEHICLE_IS_STOLEN(false)`,
  `SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER(true)`, `SET_VEHICLE_IS_WANTED(false)`,
  `SET_VEHICLE_INFLUENCES_WANTED_LEVEL(false)`,
  `SET_VEHICLE_NOT_STEALABLE_AMBIENTLY(true)`.
- Aircraft claims resolve when the player enters the matching aircraft near its
  delivery point (GET_CLOSEST_VEHICLE does not return aircraft here).
- Vice City International Airport (approx x -3500..-1600, y -2100..-300) is a
  restricted area in vanilla. While inside a viBay-owned aircraft inside those
  bounds, MFStore calls `LAW::_DISABLE_INCIDENTS_THIS_FRAME` each tick; unowned
  aircraft / on foot / cars keep vanilla wanted behavior. Logs
  `[AIRPORT] owned aircraft access active/ended`.

## Notes

- VISE's official phone app toolkit draws the custom app inside the calibrated
  phone screen rectangle on VISE's DX12 in-game canvas; VISE core performs the
  native phone script-object hooks (home tile launch, open state, rect). It is
  not a separate window and disappears with the game frame when minimized.
- The clean test save has $282; with realistic prices it shows the
  insufficient-funds flow. A save with enough cash is needed for purchase
  acceptance tests.
- Ownership registry is per session; no save-game structures are edited.
