# MoreFun Phase 1 — Read-Only Native Probe

Status: **source complete; offline static checks pass; live Luau parsing/loading and live
probe run still pending** (coordinator deploys/tests).
Target: GTA VI Xbox GDK 1.0.2.1, larp-more-better v0.4.1, VISE 0.3.1 (Luau scripts only).

## 1. Goal and safety invariant

Phase 1 proves the MF → VISE → `vise.native` read path **without changing game state**.

- **READ-ONLY**: no give/spawn/set/deduct/notify calls. No native flagged `mutates` is invoked.
- Money, weapons, vehicles, properties are only inspected: read-only status reads or
  presence (`vise.native.resolve`) counts.
- Every live call uses a signature proven by VISE `examples/`, `lib/` usage or a clean
  `[ABI]` annotation in `sdk/luau/vise.d.luau`. **Hazard-flagged signatures are not called
  as-annotated**; two lib/example-proven read-only variants are used instead and documented
  in §4.1: `INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET` (lib `->i64`; SDK flags
  `->u64 [HIGH]`) and `ENTITY::GET_ENTITY_MAX_HEALTH` (example `h->i32`; SDK flags
  `h,b->i32 [MEDIUM]`). All other hazard-flagged SDK signatures (`[HIGH]`/`[MEDIUM]`/
  `[CRITICAL]`) are recorded as presence-only and never called.
- **Registry-first**: the probe calls only `MFNative.call_readonly(name, sig, ...)`, which
  refuses any native that is not a registry entry, is flagged `mutates == true`, or whose
  call-site signature differs from the registry entry's verified `sig`.
- Every call is `pcall`-wrapped (`MFNative.call`); one failed probe never aborts the rest.
- VISE Luau has **no default parameter values**; constructors and functions use explicit
  parameters only (`tools/verify_phase1.py` fails on `param: type = value` patterns).

## 2. File layout and the `scripts/lib` deviation

```
scripts/
  morefun.luau            -- top-level entry (auto-loaded, baseline logs + one-shot tick -> MFProbe.run)
  lib/
    mf_config.luau        -- config: debug, probe delay/flags, disabled module/store placeholders, log limits
    mf_native.luau        -- logging, safe native wrappers, 8-category registry (255 candidates),
                          --   call_readonly registry-first guard, resolve scan
    mf_probe.luau         -- read-only probe implementation (MFProbe.run, tick-only)
tools/
  verify_phase1.py        -- reproducible offline static verification (stdlib Python, read-only)
```

**Deviation from the vision's `scripts/MoreFun/` folder.** VISE 0.3.1 auto-loads only
top-level `scripts/*.luau`, and its sandboxed loader (`sdk/luau/vise.d.luau`:
`declare function require(module_name: string)` — *"Sandboxed module loader resolving
strictly inside scripts/lib/<module_name>.luau"*, path traversal rejected) cannot require
from `scripts/MoreFun/`. Therefore all MF modules live in `scripts/lib/mf_*.luau` and are
loaded with `require("mf_config")`, `require("mf_native")`, `require("mf_probe")`.
`scripts/morefun.luau` stays at top level. `scripts/lib` must be a real directory (not a
symlink), and each file must stay under the default 64 KiB source cap
(`vise-manage.py` constants; `mf_native.luau` is ~25 KB).

Dependency direction: `mf_config` ← `mf_native` ← `mf_probe` ← `morefun.luau` (no cycles).
Module loading is wrapped in `pcall(require, ...)` in the entry; a failed module logs
`[MF][ERR] require('name') failed: ...` and the script still loads cleanly.

## 3. Runtime flow

1. `morefun.luau` init logs `[MF] MoreFun entry loaded`, the preserved baseline
   `[MF] MoreFun script loaded successfully`, and `[MF] modules: config=ok native=ok probe=ok`.
2. Registers ONE `vise.on_tick` handler and logs
   `[MF] probe armed (delay=1000ms, read_only=true)`.
3. The handler accumulates clamped `dt` (same fallback as `chaos_guns.luau`) until
   `probe.delay_ms` (default 1000 ms), marks itself done (never re-runs), then calls
   `pcall(MFProbe.run)`. `MFProbe.run()` yields across ticks as needed for logging (below).
4. `MFProbe.run()` (inside the tick):
   - logs `[MF][PROBE] start native.available=... vise=<ver> abi=<a.b> read_only=true`
     (`vise.version()` is optional and pcall-guarded);
   - scans the registry with `vise.native.resolve` per category and logs
     `cat <name>: <resolved>/<total> resolved` (+ up to 2 missing names);
   - player/ped reads (via `MFNative.call_readonly`, so every name is a `mutates == false`
     registry entry with a matching verified sig): ped handle, entity exists, player index
     (i32), player id (u64), `GET_PLAYER_PED(0)` comparison, control on, coords, heading,
     health/max health, total armour, wanted level, character hash (Jason/Lucia mapping),
     swap active, partner ped, ped model, game clock;
   - vehicle reads (only if `PED::GET_VEHICLE_PED_IS_USING` returns a valid handle):
     exists, is-vehicle, model, speed, engine running, engine/body health;
   - money reads: inventory id from ped, then read-only `CURRENCY_CASH` quantity in
     wallet/bank/stash PATHSET buckets (hashes from `lib/vise_helpers.luau:1031-1036`);
   - phone / weapons / properties / notifications: explicit "skipped" lines (resolved
     count already logged by the registry scan; no native of these categories is invoked);
   - logs `[MF][PROBE] completed errors=<n>`, or the alternate terminal line
     `[MF][PROBE] completed (skipped: natives unavailable)` when `vise.native.available()`
     is false (offline host; registry scan and runtime reads are then skipped).
5. Every MF log line is prefixed `[MF]` or `[MF][PROBE]` and capped at
   `min(Config.log.max_bytes, 240)` = 220 bytes by `mf_native.fit_log_line` (VISE hard
   limit is 256 bytes per `vise.log` call; VISE adds `[INFO] ` itself). Truncation backs
   off to a UTF-8 code-point boundary and appends `...`. The entry script uses the same
   config value after `mf_config` loads (with a conservative 220-byte fallback
   `EARLY_LOG_LIMIT` for its first two lines before config is available).
6. **VISE 0.3.1 log cap: at most 16 log lines per tick per script (`vise.log`).** Extra calls in
   the same tick are silently discarded (live-verified: the first live probe emitted 16
   lines — `start`, `registry`, 8 category lines, `player`, `ped`, `character`, `world`,
   `vehicle`, `money` — and lines 17+ `phone`/`weapons`/`properties`/`notifications`/
   `completed` never reached `vise.log`). The probe's local `log()` therefore counts
   lines per batch and, after every `PROBE_LOG_BATCH_LIMIT = 8` lines (margin below 16 in
   case other scripts log in the same tick), calls `vise.wait(0)` (pcall-guarded, only if
   `type(vise.wait) == "function"`) before logging the next line; the counter resets after
   the yield. Yielding inside the entry tick handler coroutine (including across `pcall`)
   is live-verified to work. The ~21 probe lines are thus emitted over 3 ticks (~8 + 8 + 5).
   If `vise.wait` is unavailable/fails, logging continues without yielding (and the 16/tick
   cap may truncate later lines, as before).

`vise.version()` note: the live run logged `vise=0.2.0 abi=1.1` while the VISE bundle
manifest reports 0.3.1. The script logs whatever `vise.version()` returns dynamically
(it is not hardcoded); the observed value is recorded in the sample below.

Observed successful live run (sample values from the deployment; actual values depend on
game state). The 21-line sequence below is the complete output expected with the batching
fix across ~3 ticks — the pre-fix live run emitted lines 1-16 and silently dropped lines
17-21; `<>` marks fields not recorded in the live sample:

```
[INFO] [MF] MoreFun entry loaded
[INFO] [MF] MoreFun script loaded successfully
[INFO] [MF] modules: config=ok native=ok probe=ok
[INFO] [MF] probe armed (delay=1000ms, read_only=true)
[INFO] [MF][PROBE] start native.available=true vise=0.2.0 abi=1.1 read_only=true
[INFO] [MF][PROBE] registry: categories=8 candidates=255
[INFO] [MF][PROBE] cat core: 12/12 resolved
[INFO] [MF][PROBE] cat player: 27/27 resolved
[INFO] [MF][PROBE] cat money: 40/40 resolved
[INFO] [MF][PROBE] cat phone: 31/31 resolved
[INFO] [MF][PROBE] cat weapons: 34/34 resolved
[INFO] [MF][PROBE] cat vehicles: 42/42 resolved
[INFO] [MF][PROBE] cat properties: 31/31 resolved
[INFO] [MF][PROBE] cat notifications: 38/38 resolved
[INFO] [MF][PROBE] player: ped=<16-byte handle hex> exists=true index=0 id=<u64> ped_match=true control=false
[INFO] [MF][PROBE] ped: pos=(-3336.6,-6766.2,2.8) hdg=<rad> hp=170/170 armour=0.00 wanted=0
[INFO] [MF][PROBE] character: hash=0x072B3FF4(Jason) swap=<bool> partner_ped=<present|none>
[INFO] [MF][PROBE] world: clock=10:35 ped_model=<0x...>
[INFO] [MF][PROBE] vehicle: none (ped not in a vehicle)
[INFO] [MF][PROBE] money: inv_id=-1073741821 wallet=20000 bank=15000 stash=100000
[INFO] [MF][PROBE] phone: skipped (MOBILE::* reads unverified in VISE 0.3.1 SDK; presence only)
[INFO] [MF][PROBE] weapons: skipped (reads not wired/validated in Phase 1; presence only)
[INFO] [MF][PROBE] properties: skipped (estate getters unverified/hazard-flagged)
[INFO] [MF][PROBE] notifications: skipped (write-side helpers; Phase 2+ only)
[INFO] [MF][PROBE] completed errors=0
```

Key live values: `native.available=true`; 8 categories resolved 255/255; player ped
exists, index=0, ped_match=true, control=false; position (-3336.6, -6766.2, 2.8);
hp 170/170, armour 0.00, wanted 0; character hash 0x072B3FF4 (Jason); clock 10:35;
vehicle none; inventory id -1073741821 (0xC0000003 as signed i32), wallet 20000,
bank 15000, stash 100000.

Alternate terminal line when natives are unavailable (offline host):

```
[INFO] [MF][PROBE] start native.available=false vise=... read_only=true
[INFO] [MF][PROBE] completed (skipped: natives unavailable)
```

If the entry aborts because a module is missing/invalid, the last entry lines are
`[MF] probe disabled by config (...)` or `[MF] probe not armed: invalid module (...)`
and no `[MF][PROBE]` lines appear.

## 4. Native registry and signature policy

Registry: `MFNative.REGISTRY` in `scripts/lib/mf_native.luau`
(8 categories, **255 candidates**, all names verified against
`bin/vise/profiles/natives.1.0.2.1.json`, 6829 natives). 75 call-ready `sig`,
32 SDK-hazard (presence-only), 148 plain presence-only.

| Category | Total | Call-ready `sig` | SDK hazard `sdk_sig` (presence-only) | Plain presence-only |
|---|---:|---:|---:|---:|
| core | 12 | 12 | 0 | 0 |
| player | 27 | 17 | 0 | 10 |
| money | 40 | 6 | 7 | 27 |
| phone | 31 | 0 | 2 | 29 |
| weapons | 34 | 4 | 0 | 30 |
| vehicles | 42 | 17 | 2 | 23 |
| properties | 31 | 11 | 8 | 12 |
| notifications | 38 | 8 | 13 | 17 |
| **Total** | **255** | **75** | **32** | **148** |

Rules encoded in the registry constructors (no default parameters — Luau forbids them):

- `ro(name, sig, src, note)` / `mut(name, sig, src, note)`: `sig` is set only when the
  exact name+signature pair is used in VISE `examples/`/`lib/` (line in `src`) or has a
  clean `[ABI]` annotation in `sdk/luau/vise.d.luau` (line in `src`). Callers pass explicit
  args or `nil`. `mut` entries are never called by the Phase 1 probe.
- `haz(name, sdk_sig, hazard, mutates, note)`: SDK ABI signature is hazard-flagged
  (`[HIGH]`/`[MEDIUM]`/`[CRITICAL]`); `sig` stays `nil` (presence-only); `mutates`
  normalizes to `mutates == true`.
- `ro(name)` / `mut(name)` without `sig`: presence-only (no verified signature).
- `MFNative.call_readonly(name, sig, ...)` is the only call path used by the probe; it
  rejects non-registry names, `mutates == true` entries, and `sig` mismatches at runtime.
  `tools/verify_phase1.py` enforces the same rule statically.

### 4.1 Signatures actually called by the probe (26 unique pairs, 28 call sites)

All are read-only registry entries (`core` + `player` + `vehicles` + `money` categories).
Source = VISE `examples/` or `lib/` line unless marked `sdk ABI`. The 12 `core` entries
(`ENTITY::*` reads, `PED::GET_VEHICLE_PED_IS_USING`, `PED::_GET_PED_TOTAL_ARMOUR`,
`CLOCK::GET_CLOCK_HOURS/MINUTES`) are the shared read primitives listed in the table below.

| Native | Signature | Source (runner `bin/vise/scripts/...` or `sdk/luau/vise.d.luau`) |
|---|---|---|
| `PLAYER::PLAYER_PED_ID` | `->h` | `examples/chaos_guns.luau:67` (+15 more) |
| `PLAYER::PLAYER_ID` | `->u64` | `sdk ABI L4487` |
| `PLAYER::GET_PLAYER_PED` | `i32->h` | `examples/gravity_sandbox.luau:164` |
| `PLAYER::GET_PLAYER_INDEX` | `->i32` | `examples/ped_companions.luau:163` |
| `PLAYER::_GET_PLAYER_CHARACTER_HASH` | `i32->u32` | `examples/native_inspector.luau:255` |
| `PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE` | `->b` | `examples/protagonist_switcher.luau:197` |
| `PLAYER::_GET_PARTNER_PED` | `->h` | `examples/protagonist_switcher.luau:118` |
| `PLAYER::GET_PLAYER_WANTED_LEVEL` | `h->i32` | `lib/vise_helpers.luau:463`, `examples/ped_companions.luau:461` |
| `PLAYER::IS_PLAYER_CONTROL_ON` | `i32->b` | `lib/prompt_helpers.luau:140` |
| `ENTITY::DOES_ENTITY_EXIST` | `h->b` | `examples/gravity_sandbox.luau:176` (+25 more) |
| `ENTITY::GET_ENTITY_COORDS` | `h,b->v3` | `examples/chaos_guns.luau:89` (+16 more) |
| `ENTITY::GET_ENTITY_HEADING` | `h->f32` | `examples/native_inspector.luau:271` |
| `ENTITY::GET_ENTITY_HEALTH` | `h->i32` | `examples/ped_companions.luau:450` |
| `ENTITY::GET_ENTITY_MAX_HEALTH` | `h->i32` | `examples/ped_companions.luau:456` |
| `ENTITY::GET_ENTITY_MODEL` | `h->u64` | `examples/native_inspector.luau:277` |
| `ENTITY::GET_ENTITY_SPEED` | `h->f32` | `examples/native_inspector.luau:288` (+8 more) |
| `ENTITY::IS_ENTITY_A_VEHICLE` | `h->b` | `lib/vehicle_helpers.luau:130` |
| `PED::GET_VEHICLE_PED_IS_USING` | `h,b->h` | `examples/chaos_guns.luau:104` (+18 more) |
| `PED::_GET_PED_TOTAL_ARMOUR` | `h->f32` | `lib/vise_helpers.luau:525` |
| `VEHICLE::GET_IS_VEHICLE_ENGINE_RUNNING` | `h->b` | `lib/vehicle_helpers.luau:217` |
| `VEHICLE::GET_VEHICLE_ENGINE_HEALTH` | `h->f32` | `examples/vehicle_sandbox.luau:201` |
| `VEHICLE::GET_VEHICLE_BODY_HEALTH` | `h->f32` | `examples/vehicle_telemetry.luau:300` |
| `INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED` | `h->i32` | `lib/vise_helpers.luau:1070` |
| `INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET` | `i32,u32,u32->i64` | `lib/vise_helpers.luau:1158` (see caveat below) |
| `CLOCK::GET_CLOCK_HOURS` | `->i32` | `examples/custom_hud_example.luau:65` |
| `CLOCK::GET_CLOCK_MINUTES` | `->i32` | `examples/custom_hud_example.luau:66` |

Caveat: `INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET` — the helper lib calls it
with `->i64` (returns a Lua number), while SDK L1707 flags `i32,u32,u32->u64` `[HIGH]`
(`u64_width_mismatch`). The argument cells and 64-bit return register are identical; the
probe uses the lib-proven `i64` form and formats the result defensively (number or string).
If the live log shows `... err` for money lines, this is the first item to re-check.

Also note `ENTITY::GET_ENTITY_MAX_HEALTH`: example uses `h->i32`; SDK L757 marks
`h,b->i32` `[MEDIUM]` (`unused_trailing_params`) — the example form is used.

### 4.2 Verified call-ready signatures NOT called in Phase 1 (registry only)

- **player**: `SET_PLAYER_WANTED_LEVEL` (`h,i32->`), `SET_POLICE_IGNORE_PLAYER` (`h,b->`),
  `CLEAR_PLAYER_WANTED_LEVEL` (`h->`), `SET_MAX_WANTED_LEVEL` (`i32->`),
  `_SET_EXPLOSIVE_AMMO_CHEAT` (`u32,b->`), `_SET_FORCE_PLAYER_CHEAT_FLAG` (`u32,b->`),
  `_GET_PARTNER_PLAYER_CHARACTER_HASH` (`->u32`),
  `_IS_PROTAGONIST_PED_READY_FOR_SWITCH` (`h->b`).
- **money**: `_INVENTORY_TRANSFER_ITEM` (`i32,i32,u64,u64,u64,i32,u64->b`, SDK L1736),
  `_ADD_INVENTORY_ITEM_TO_PED` (`h,i32,u64,i32->u64`, SDK L1662),
  `_INVENTORY_GET_ALL_ITEM_DATA_WITH_ITEMID` (`i32,i32->u64`, SDK L1689),
  `_INVENTORY_LOOKUP_ITEMS_ASYNC` (`i32,u64,b,b,u64,i32->u64`, SDK L1725).
- **weapons**: `_SET_PED_INFINITE_AMMO_ALL` / `_SET_PED_INFINITE_AMMO_CLIP` (`h,b->`),
  `_GET_CARRIED_WEAPONS` (`h->u64`, SDK L6947),
  `_GET_CURRENT_PED_WEAPON_GUID` (`h,u64->b`, SDK L6952).
- **vehicles**: `SET_VEHICLE_ON_GROUND_PROPERLY` (`h,b,i32,b->b`), `SET_VEHICLE_ENGINE_ON`
  (`h,b,b,b->`), `SET_VEHICLE_DOORS_LOCKED` (`h,i32->`), `_SET_VEHICLE_DOORS_LOCKED_FOR_PED`
  (`h,h,b->`), `SET_VEHICLE_FIXED` (`h->`), `GET_VEHICLE_PETROL_TANK_HEALTH` (`h->f32`),
  `GET_VEHICLE_DIRT_LEVEL`, `IS_VEHICLE_ON_ALL_WHEELS` (`h->b`),
  `GET_VEHICLE_ESTIMATED_MAX_SPEED` (`h->f32`), `GET_VEHICLE_PLATE_TYPE` (`h->i32`),
  `GET_VEHICLE_CLASS_FROM_NAME` (`u64->u32`, SDK L6171),
  `GET_DISPLAY_NAME_FROM_VEHICLE_MODEL` (`u64->u32`, SDK L6147),
  `GET_MAKE_NAME_FROM_VEHICLE_MODEL` (`u64->u64`, SDK L6159),
  `IS_THIS_MODEL_A_CAR` (`u64->b`, SDK L6202).
- **properties**: `_GET_ALL_ESTATES` (`i32,b->u64`, SDK L2300),
  `_GET_REAL_ESTATE_HASHES` (`->u64`, SDK L2482),
  `_GET_CURRENT_OWNED_ESTATES` (`->u64`, SDK L2343),
  `_GET_CURRENT_OWNED_ESTATES_FOR_CHARACTER` (`u32->u64`, SDK L2344),
  `_GET_ALL_OWNED_ESTATE_ITEMS` (`->u64`, SDK L2303),
  `_GET_OWNED_ESTATE_HASHES_FOR_CHARACTER` / `_GET_OWNED_ESTATE_LOTS_FOR_CHARACTER`
  (`i32,u32,b->u64`, SDK L2461/L2462), `_GET_ESTATE_OWNER_CHARACTERS` (`u32->u64`, SDK L2382),
  `_GET_ESTATE_ENTITY_DATA` (`u32->u64`, SDK L2378), `_GET_PLAYER_OWNED_ITEMS` (`->u64`,
  SDK L2470), `_GET_PERSCHAR_OWNED_ITEMS` (`u32->u64`, SDK L2468).
- **notifications**: `_GET_STORED_MESSAGES` (`i32,i32,i32->u64`, SDK L1474),
  `_SET_MISSION_HUD_ITEM_TEXT_STRING` / `_SUBTITLE_STRING` (`u64->`, SDK L1519/L1517),
  `_SET_PAUSEMAP_MESSAGE` (`u64->`, SDK L1548),
  `_CREATE_LOCALIZED_TEXT_WITH_ARGS` (`i32,i32,u64,u64->u64`, SDK L1459),
  `_CREATE_LOCALIZED_TEXT_FROM_INT` (`i32->u64`, SDK L1457),
  `_CREATE_LOCALIZED_TEXT_FROM_LABEL_WITH_ARG` (`i32,i32,u64->u64`, SDK L1458),
  `_SHOW_DIALOG_WITH_OPTIONS` (`u32,u32,u64,u32->u64`, SDK L1553).

### 4.3 Hazard-flagged SDK signatures (presence-only, never called)

- **money**: `_INVENTORY_GET_ITEM_QUANTITY_WITH_ITEMID` (`i32,u32,b->u64` HIGH),
  `_INVENTORY_GET_ITEM_QUANTITY_WITH_GUID` (`i32,u64,b->u64` HIGH),
  `_INVENTORY_GET_ITEM_DATA_WITH_GUID` (`i32,u64->u64` HIGH),
  `STATS::_STAT_LOG_MONEY_EARNED` (`u32,u64->` HIGH),
  `STATS::_STAT_PAID_IN_CASH` / `_STAT_PAID_VALUE` (`u32,u64->` HIGH),
  `STATS::_STAT_PAID_FOR_ITEM` (`u32,u64,i32->` HIGH).
- **phone**: `_GET_MOBILE_PHONE_MODEL_FOR_PED` (`h->u64` HIGH),
  `_CREATE_MOBILE_PHONE_FOR_PED` (`h,_,i32,f32,b,u64,b->` MEDIUM).
- **vehicles**: `GET_VEHICLE_MODEL_NUMBER_OF_SEATS` (`u64->i32` HIGH),
  `IS_VEHICLE_MODEL` (`h,u64->b` HIGH).
- **properties**: `_GET_REAL_ESTATE_ENTRIES` / `_GET_REAL_ESTATE_LOTS` (`u32->h` CRITICAL),
  `_GET_REAL_ESTATE_ACTIVATION_HASHES` (`u32->xmm16` CRITICAL),
  `_GET_ESTATE_GUID` / `_GET_ESTATE_ENTRY_ENTITIES` (`u32->h` CRITICAL),
  `_GET_LOT_INDEX_OF_ESTATE` (`u32,b->u16` HIGH),
  `_IS_ESTATE_ENTRY_ENTITY_MODEL` (`u32,u64->b` HIGH),
  `_TRY_GET_LOCATION_ASSET` (`u64,u64->b` HIGH).
- **notifications**: `_PLAY_HUD_MESSAGE_00..04,06,07,08,11,12` (`u64->u32` MEDIUM),
  `_GET_MESSAGE_REQUEST_STATUS` (`i32,i32->u32` MEDIUM),
  `_GET_STORED_MESSAGE_COUNT` (`i32->u32` MEDIUM), `TEXT_BLOCK_REQUEST` (`i32->b` MEDIUM).

### 4.4 Category notes

- **core** (12): shared read primitives (`ENTITY::DOES_ENTITY_EXIST`, `GET_ENTITY_COORDS`,
  `GET_ENTITY_HEADING`, `GET_ENTITY_HEALTH`, `GET_ENTITY_MAX_HEALTH`, `GET_ENTITY_MODEL`,
  `GET_ENTITY_SPEED`, `IS_ENTITY_A_VEHICLE`, `PED::_GET_PED_TOTAL_ARMOUR`,
  `PED::GET_VEHICLE_PED_IS_USING`, `CLOCK::GET_CLOCK_HOURS`, `CLOCK::GET_CLOCK_MINUTES`),
  all `ro` with call-ready verified sigs and all invoked read-only by the probe via
  `MFNative.call_readonly`.
- **player** (27): 17 with verified sig (11 read-only incl. SDK `PLAYER_ID`; 6 mutating),
  10 presence-only (`IS_PLAYER_PLAYING`, `_GET_CURRENT_PLAYER_ID`, `_GET_PLAYER_ID_FROM_PED`,
  `GET_MAX_WANTED_LEVEL`, `_IS_WANTED_LEVEL_DISABLED`, `_GET_PLAYER_IDEAL_AIM_TARGET`,
  `_HAS_PLAYER_STORED_CURRENT_VEHICLE`, `_GET_STORED_INTERACTION_ENTITY`,
  `IS_PLAYER_WANTED_LEVEL_GREATER`, `GET_TIME_SINCE_PLAYER_HIT_PED`).
- **money** (40): GTA V `MONEY::` namespace does not exist in 1.0.2.1 (only `PED::GET/SET_PED_MONEY`
  legacy and `STATS::_STAT_*` logs). Real balances live in the `INVENTORY::` PATHSET buckets:
  `CURRENCY_CASH=0x7C407083`, wallet `0x96F2DE61`, bank `0x545AA73A`, stash `0xA1768710`.
  Transaction/spend/commit/transfer candidates (`_INVENTORY_SPEND_ITEM`, `_INVENTORY_SELL_ITEM`,
  `_INVENTORY_COMMIT_BUY_AWARD`, `_INVENTORY_COMMIT_ITEMS`, `_INVENTORY_SET_TRANSACTION_INFO`,
  `_INVENTORY_TRANSFER_ITEM`, …) plus `ITEMDATABASE::` price/shop lookups are registered as
  Phase 2/3 candidates only. `ITEMDATABASE::` price/shop lookups exist in the catalog and SDK
  type list but have no signature annotations yet; they are presence-only and resolved via
  `vise.native.resolve` at runtime. The same applies to unannotated inventory commit/transaction
  names (`_INVENTORY_COMMIT_ITEMS`, `_INVENTORY_COMMIT_ITEM_CHANGE`,
  `_INVENTORY_COMMIT_ITEM_REQUEST`, `_INVENTORY_SET_TRANSACTION_INFO`, …).
- **phone** (31): all 30 `MOBILE::*` natives + `PED::IS_PED_RUNNING_MOBILE_PHONE_TASK`.
  No callable signature is verified in VISE 0.3.1 (`_IS_PED_MOBILE_PHONE_ACTIVE`,
  `_GET_MOBILE_PHONE_STATE_FOR_PED`, `_GET_PLAYER_MOBILE_PHONE_MODE`,
  `_CAN_PED_USE_MOBILE_PHONE` are presence-only). Phone detection must wait for ABI verification.
- **weapons** (34): GTA V `WEAPON::GIVE_WEAPON_TO_PED` is **absent** from the 1.0.2.1 catalog;
  closest candidates are `GIVE_LOADOUT_TO_PED`, `_GIVE_WEAPON_COLLECTION_TO_PED`,
  `_GIVE_WEAPON_TO_PED_WITH_OPTIONS`, `_CREATE_WEAPON_OBJECT_ASYNC` (all presence-only).
  Two read-only getters DO have SDK `[ABI]`-verified sigs in the registry —
  `WEAPON::_GET_CARRIED_WEAPONS` (`h->u64`, SDK L6947) and
  `WEAPON::_GET_CURRENT_PED_WEAPON_GUID` (`h,u64->b`, SDK L6952) — but **weapon reads are
  not wired/validated in the Phase 1 probe** (presence-only in the probe log). Only the
  infinite-ammo helpers have example/lib-verified mutating sigs; other mutating weapon
  natives are presence-only.
- **vehicles** (42): GTA V `VEHICLE::CREATE_VEHICLE` is **absent** from the 1.0.2.1 catalog;
  spawn path candidates are `_CREATE_VEHICLE_FROM_SETUP_ASYNC` / `_CREATE_TRAIN_ASYNC`
  (presence-only). Model/class/value getters, stored-vehicle states and shop presets are registered.
- **properties** (31): 1.0.2.1 exposes estate/real-estate data under `MISC::_*ESTATE*` (names
  incomplete in SDK), plus `PERSCHAR::` ownership helpers and `SCRIPT::_SYNC_GET_PROPERTY_COORDS`.
  Many getters return struct pointers / 64-bit handles and are hazard-flagged; no `PROPERTY::`
  or `REAL_ESTATE::` namespace exists in this catalog.
- **notifications** (38): `HUD::` only; GTA V `HUD::BEGIN_TEXT_COMMAND_*` /
  `THEFEED_NOTIFICATION` style names are absent. 1.0.2.1 uses localized-text handles
  (`HUD::_CREATE_LOCALIZED_TEXT*` returning `u64`) and `HUD::_PLAY_HUD_MESSAGE_*` /
  `HUD::_SET_CUSTOM_MESSAGE_LABEL` / mission-HUD helpers. All write-side; not called in Phase 1.

## 5. Deployment (coordinator does this after the save subagent releases the game)

Runner root: `<runner-root>`
VISE stage: `<root>\bin\vise\`, scripts dir: `<root>\bin\vise\scripts\`.

1. Copy the project scripts (do **not** delete existing `examples/` or stock `lib/` helpers):
   - `scripts\morefun.luau` → `<root>\bin\vise\scripts\morefun.luau` (replaces the 2-line stub)
   - `scripts\lib\mf_config.luau`, `mf_native.luau`, `mf_probe.luau` → `<root>\bin\vise\scripts\lib\`
2. Reload: `enable_luau_watch = true` hot-reloads top-level `*.luau` when `morefun.luau`
   changes; after editing `lib/` modules, re-save/touch `morefun.luau` (or restart the game)
   so the entry re-requires the updated modules.
3. Launch via MCP `vise_launch` (uses `-DataRoot <root>` to avoid the UAC shader-heap check;
   use an isolated test profile data root when appropriate).
4. Wait for `vise.log` to show `script-thread bridge locked onto rich scrProgram=...` — script
   ticks only run once the game reaches a script context with a resource container (past
   first-time setup / intro).
5. Inspect `<root>\bin\vise\vise.log` (or MCP `vise_log_tail` / `game_logs`) for lines
   matching `\[MF\]` and `\[MF\]\[PROBE\]`; expect the sequence in §3.
6. Optional: `vise_menu` F4/Insert overlay check (independent of the probe).
7. `vise_stop` when done.

## 6. Offline verification performed (no live game touched)

Reproducible script: `tools/verify_phase1.py` (stdlib Python, read-only; run
`python tools\verify_phase1.py`; optional `--vise-dir <bin\vise>`). It prints PASS/FAIL per
check and exits non-zero on failure. It checks:

- Every native name string referenced in project scripts exists in
  `profiles/natives.1.0.2.1.json` (**255 unique names, 0 missing**).
- Registry entries (255 across 8 categories) are all in the catalog, unique across
  categories, and match the category counts documented in §4 (255 total / 75 call-ready /
  32 SDK-hazard / 148 presence-only; `categories=8`, `candidates=255` in §3).
- Every call-ready registry `sig` with `src`: cited `examples/`/`lib/` file:line actually
  contains the name and signature (within a ±3-line window), or the cited SDK line has the
  matching clean `[ABI]` annotation; every `haz` entry matches a hazard-flagged SDK
  annotation (32/32).
- Every probe invocation (`Native.call_readonly("NAME", "SIG", ...)` in `mf_probe.luau`):
  **28 call sites / 26 unique pairs**; each is a registry entry with `mutates == false`,
  call-site `sig` equals the registry `sig`, and provenance matches (`examples`/`lib` or
  clean SDK `[ABI]`).
- **No default-parameter syntax** in any function signature in the 4 scripts (scans
  `function ...(...)` parameter lists at top nesting level for `=`; also rejects typed
  varargs `...: T`). Constructors `ro`/`mut`/`haz` normalize inside the body.
- Log-literal sanity: static log literals plus the 12-byte `[MF][PROBE] ` prefix stay
  under the cap; `mf_config.log.max_bytes` and the entry's `EARLY_LOG_LIMIT` are `<= 240`
  and consistent (both 220); `fit_log_line` clamps to 240 and truncates on a UTF-8 boundary.
- Probe log batching/yield guard: `mf_probe.luau` defines `PROBE_LOG_BATCH_LIMIT` in
  1..12 (currently 8), `log()` checks the batch counter against it, yields via
  `pcall(vise.wait, 0)`, resets the counter, and `docs/PHASE1_PROBE.md` documents the
  16-lines-per-tick cap, `vise.wait(0)` and the observed `vise=0.2.0 abi=1.1` value.
- VISE's own Luau source checker (`bin/vise/tools/vise-manage.py`
  `_check_luau_module_syntax_and_safety`, the heuristic check `vise-manage.py doctor` runs)
  is imported and run on all four files (delimiters, strings/comments, UTF-8, forbidden
  APIs, `return` present in every lib module), and file sizes are under the 64 KiB cap.
  **This is a heuristic checker, not a Luau parser**; live Luau parsing/loading remains
  unverified until the coordinator deploys to the runner.
- **Live status**: an earlier deployment (before the log-batching fix) loaded all modules
  and ran the probe successfully (see §3 sample): Luau accepted the scripts, reads worked,
  `vise.version()` returned `vise=0.2.0 abi=1.1`, and 255/255 candidates resolved.
  The only observed defect was the 16-lines-per-tick `vise.log` cap silently dropping the
  last 5 lines; the yield batching in §3 item 6 fixes this and still needs a redeploy +
  live re-run by the coordinator to confirm all 21 lines arrive.
- **Not verified offline** (live-only): Luau VM parsing/acceptance of the latest edits
  (the yield batching in `mf_probe.luau`), all 21 log lines arriving after redeploy,
  `vise.native.resolve` coverage for catalog names that lack verified signature
  annotations, and the actual values returned by the reads on other game states. No real
  Luau compiler/linter (`luau`, `luau-analyze`, `lune`, `luau-lsp`, Python Luau bindings)
  is installed in this environment.

## 7. What remains for Phase 2/3/4 (not implemented)

Planned order: **vehicles → weapons → properties**, all gated on user sign-off and a valid
post-game/test profile.

- **Phase 2 — vehicle purchase**
  - Resolve the 1.0.2.1 spawn path (`VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC` /
    stored-vehicle pipeline / alternative via `_ADD_VEHICLE_TO_STORED_VEHICLES`), verify its
    ABI signature live with a harmless experiment before use.
  - Model hashing: 64-bit MurmurHash3 (`ViseHelpers.model_hash64` / `vise.mm3_64`) +
    `STREAMING::REQUEST_MODEL` / `HAS_MODEL_LOADED` (proven in `lib/vise_helpers.luau:33-35`).
  - Delivery: spawn/place on ground (`SET_VEHICLE_ON_GROUND_PROPERLY` `h,b,i32,b->b` is
    verified), unlock doors, notify, log; deduct cash only after delivery is confirmed.
  - Prices/catalog: `VEHICLE::GET_VEHICLE_MODEL_VALUE` / `_GET_SHOP_VEHICLE_PRESETS` need
    signature verification first.
- **Phase 3 — weapon purchase**
  - Verify `_GIVE_WEAPON_TO_PED_WITH_OPTIONS` / `GIVE_LOADOUT_TO_PED` / inventory-item
    paths (`INVENTORY::_ADD_INVENTORY_ITEM_TO_PED` has a clean SDK `[ABI]` sig) and ammo
    (`WEAPON::SET_PED_AMMO_BY_TYPE`, `SET_CURRENT_PED_WEAPON`).
  - Price lookup via `ITEMDATABASE::_ITEMDATABASE_GET_ITEM_SHOP_COST` exists (presence-only);
    verify signature and item hashes.
- **Phase 4 — property / asset purchase**
  - Verify estate getters/ownership flows (`MISC::_*ESTATE*`, `_GET_ALL_ESTATES`,
    `_GET_OWNED_ESTATE_*`) — many are struct-return [CRITICAL] or need out-pointers, which
    the Luau sandbox may not support; likely needs alternate natives or read-only estate
    catalog + inventory/award purchase (`INVENTORY::_INVENTORY_COMMIT_BUY_AWARD`).
- **UI entry / phone detection (cross-phase)**
  - VISE 0.3.1 has **no phone or pause-menu hooks** (the vision's v0.5.0 hooks are not
    present). `vise.ini` currently has `enable_overlay = false` (vise.log: "DX12 ImGui overlay
    disabled by config"), so `vise.ui.window` is not the primary route.
  - Planned entry: `vise-menu` Extensions bridge (`vise.menu.sync` / `vise.menu.poll_cmd`,
    pattern from `lib/menu_bridge.luau`), with menu pages for Vehicles/Weapons/Properties.
  - Phone-state gating: `MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE` /
    `_GET_MOBILE_PHONE_STATE_FOR_PED` / `_GET_PLAYER_MOBILE_PHONE_MODE` are registered
    presence-only; their ABI signatures must be verified before live calls.
- **Economy contract**: `mf_economy` will implement check funds → deduct → deliver → notify →
  log under a fail-closed contract (no net settlement without confirmed delivery; refund
  paths are unverified Phase 3+ work; async native candidates need a multi-tick state
  machine — see `docs/MF_STRUCTURE.md` §4); the read primitives it needs (`inventory_id`,
  cash wallet/bank/stash read) are already exercised read-only by the probe.
