# MoreFun (MF) — Target Structure and Contracts

Status: Phase 1 skeleton only (offline static checks pass; live Luau parsing/loading and
live probe run still pending coordinator testing). Only the files in §1 marked existing
exist today; everything marked *(future)* is a boundary definition, **not** implemented
and **not** enabled.

## 1. Layout

```
repo-root\
  scripts\
    morefun.luau              # top-level entry (auto-loaded): baseline logs, require lib, arm one-shot probe
    lib\                      # VISE sandbox module root: require("name") -> scripts/lib/name.luau
      mf_config.luau          # config + placeholders (probe flags, disabled modules, empty catalogs, log limits)
      mf_native.luau          # logging, safe callable wrappers, 8-category registry (255 candidates),
                              #   call_readonly registry-first guard, resolve scan
      mf_probe.luau           # Phase 1 read-only probe: MFProbe.run() (tick-only)
      mf_economy.luau         # (future) funds check, deduct, currency constants, transaction state machine
      mf_vehicles.luau        # (future) vehicle store catalog + delivery
      mf_weapons.luau         # (future) weapon store catalog + delivery
      mf_properties.luau      # (future) property/asset catalog + ownership flow
      mf_notify.luau          # (future) in-game notification wrapper (HUD:: verified helpers only)
      mf_ui.luau              # (future) vise-menu Extensions bridge (vise.menu.sync / poll_cmd) + phone-state gate
  tools\
    verify_phase1.py          # reproducible offline static verification (stdlib Python, read-only)
  docs\
    PHASE1_PROBE.md           # Phase 1 design, registry/signature tables, deploy + live test steps, roadmap
    MF_STRUCTURE.md           # this file
    SAVE_PROFILE.md           # (existing, owned by save work) profile/save notes
```

Why `scripts/lib/mf_*.luau` instead of the vision's `scripts/MoreFun/`: VISE 0.3.1
`require(name)` resolves strictly inside `scripts/lib/<name>.luau` (path traversal and
symlinked lib directories are rejected; default source cap 64 KiB), and only top-level
`scripts/*.luau` are auto-loaded. The entry stays at `scripts/morefun.luau` for that reason.

## 2. Dependency rule

```
mf_config  <-  mf_native  <-  mf_probe  <-  morefun.luau
                  ^
                  |  (future modules only call natives through mf_native)
mf_economy <- mf_vehicles / mf_weapons / mf_properties <- mf_ui
mf_notify  <- mf_economy / mf_vehicles / mf_weapons / mf_properties
```

- `mf_config`: data only, zero native calls. `debug`, `probe.*`, `modules.*.enabled = false`,
  empty `catalog.*` tables. Future catalogs (vehicle/weapon/property entries with price,
  model/item hash, label) go here or in the owning store module, never hard-coded in UI.
- `mf_native`: the ONLY module allowed to touch `vise.native.*` for calls. Registry entries
  carry `sig` (verified call-ready), `sdk_sig`/`hazard` (flagged, presence-only),
  `mutates` flag, and `src` provenance. New natives must be added to the registry first,
  with provenance, before any module calls them. Phase 1 read-only code uses
  `MFNative.call_readonly(name, sig, ...)`, which refuses non-registry, `mutates == true`,
  and signature-mismatched calls.
- `mf_probe`: read-only diagnostics; tick-only.
- `mf_*` business modules: pure decision logic + verified native calls; no UI code.
- `mf_ui`: rendering / menu bridge / input only; dispatches commands to business modules.
- No cycles; require only module base names (no paths, no extensions).
- VISE Luau has **no default parameter values**: never write `param: T = value` in a
  function signature; pass explicit args/`nil` and normalize inside the body.

## 3. Threading contract (VISE 0.3.1)

- **Init (top level)**: logging, config reads, `require`, `vise.on_tick` / `vise.timer`
  registration, `vise.menu.sync` JSON definition. No `vise.native.call`.
- **Tick (`vise.on_tick` / `vise.timer` callbacks)**: all native calls, transactions,
  phone-state polling (`vise.menu.poll_cmd`), delayed work. Every native call is
  `pcall`-wrapped via `MFNative.call` / `call_readonly`. Native calls that may complete
  asynchronously must be polled from the tick, never blocked on.
- **UI callbacks (`vise.ui.on_menu` / `on_hud` / `window`)**: render thread, no native
  calls; only read Lua state. Note: the runner's `vise.ini` currently sets
  `enable_overlay = false`, so the `vise-menu` Extensions bridge (`vise.menu.sync` /
  `poll_cmd`) is the primary planned UI entry; there are no phone/pause hooks in 0.3.1.
- **Logging**: `[MF]` / `[MF][PROBE]` prefix for every line; each line is capped at
  `min(Config.log.max_bytes, 240)` (currently 220 bytes, under VISE's 256-byte hard cap),
  with UTF-8-boundary-safe truncation. Transaction events use `[MF][TXN] ...`.

## 4. Transaction flow contract (future phases — NOT implemented yet)

Every purchase/delivery (vehicle, weapon, property) follows the same ordered pipeline,
implemented in `mf_economy` and driven from the owning store module inside ticks:

1. **Pre-flight / check funds**: reject if module disabled, no valid player ped/inventory
   id, catalog item missing/invalid, already owned (for one-off properties), or
   `balance < price`. Log the rejection reason; do not touch state.
2. **Deduct**: subtract exactly `price` from the chosen bucket (wallet, fallback bank if
   specified) using the verified spend path. Record `balance_before`; re-read balance and
   require `balance_after == balance_before - price` (or the native's explicit success
   return).
3. **Deliver**: perform the delivery action (spawn vehicle / add weapon + ammo / claim
   property) and confirm the outcome from game state (entity handle exists, weapon owned,
   ownership state changed).
4. **Notify**: show the in-game confirmation through `mf_notify` (verified HUD helpers only;
   failure to notify never fails the transaction).
5. **Log**: emit one compact `[MF][TXN]` line: outcome, item id, price, bucket,
   balance before → after, delivery handle/result, rollback/fail-closed flag. Truncate safely.

### 4.1 Fail-closed contract (important caveats)

- **No net settlement without confirmed delivery.** A failed delivery after a deduction
  must be rolled back via a **verified** refund/credit path, or the transaction must
  **fail closed**: stop, log a `[MF][TXN]` error with before/after balances and delivery
  result, and disable further transactions until restart/reload. Never leave a partial
  state silently.
- **Rollback/refund is unverified Phase 3+ work.** No credit/refund native has been
  verified yet. Until a refund path is proven live, code must not assume rollback works:
  prefer "confirm delivery can succeed before charging" (e.g., pre-validate model loaded,
  inventory capacity/space, ownership eligibility) and if delivery still fails after a
  deduction, fail closed as above. Do not implement speculative refund calls.
- **Async native candidates need a multi-tick state machine.** Several candidate natives
  are asynchronous (`VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC`, inventory item
  collections/lookups such as `INVENTORY::_INVENTORY_LOOKUP_ITEMS_ASYNC`,
  `INVENTORY::_INVENTORY_SET_TRANSACTION_*`, `_INVENTORY_COMMIT_*`, estate flows), and
  model loading (`STREAMING::REQUEST_MODEL` → `HAS_MODEL_LOADED`) also spans ticks.
  Transactions must therefore be explicit state machines (e.g. `preflight → pending →
  delivered → settle` or `→ failed/rolled_back/fail_closed`) advanced once per tick with
  timeouts, never a single synchronous tick that blocks or busy-waits.
- **Idempotence / one-in-flight**: a transaction mutex (busy flag) prevents re-entrant
  purchases from repeated UI commands. **Caveat:** a plain Lua busy flag lives in the
  script VM and resets on hot reload (VISE re-creates the Lua state), so it does not
  protect a transaction that is in flight while the script is reloaded. If persistence
  across reloads is needed, persist the pending transaction record with `vise.storage`
  (JSON KV at `<scripts_dir>/.data/<script_stem>.json`, 64 KiB cap) and reconcile it
  against live state on load; otherwise document that reloads abort pending transactions
  (and re-verify balances/ownership before any new charge).
- **Dry-run mode** first: business modules must support `dry_run = true` (compute price,
  run all eligibility checks and read-only validations, log the plan, change nothing) and
  stay in dry-run until live verification of every native signature involved is complete.
- **No new native calls without provenance**: add to `MFNative.REGISTRY` with `src`, keep
  hazard-flagged ones presence-only until verified live; read-only paths use
  `call_readonly`, mutating paths must be explicitly reviewed and never routed through
  `call_readonly`.
- **No game files/assets**: catalogs use model/item hashes and labels only; nothing is
  extracted from the game build or packaged from it.
