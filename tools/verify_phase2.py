#!/usr/bin/env python3
"""MoreFun Phase 2 (viBay, VISE 0.8.0 Luau phone app) verifier.

Runs entirely offline. Validates:
  * Luau scripts (entry, store, economy, UI, config)
  * viBay catalog and in-game screenshots / icon build assets
  * pure VISE Luau architecture: VISE::_CREATE_VEHICLE + phone app hooks + in-game UI canvas
  * optional live verification via --runner <path> (reads bin/vise.log + storage)

Usage:
  python tools/verify_phase2.py
  python tools/verify_phase2.py --runner "<runner-root>"
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


class Checker:
    def __init__(self) -> None:
        self.passed = 0
        self.failed = 0
        self.errors: list[str] = []

    def check(self, cond: bool, name: str, detail: str = "") -> bool:
        if cond:
            self.passed += 1
            print(f"[PASS] {name}")
        else:
            self.failed += 1
            msg = f"{name}: {detail}" if detail else name
            self.errors.append(msg)
            print(f"[FAIL] {msg}")
        return cond


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def parse_config_catalog(text: str) -> list[dict]:
    pat = re.compile(
        r'\{\s*id\s*=\s*"([^"]+)",\s*name\s*=\s*"([^"]+)",\s*brand\s*=\s*"([^"]+)",'
        r'\s*category\s*=\s*"([^"]+)",\s*model\s*=\s*"([^"]+)",\s*hash\s*=\s*"([^"]+)",'
        r'\s*price\s*=\s*(\d+),\s*shot\s*=\s*"([^"]+)"\s*\}'
    )
    out = []
    for m in pat.finditer(text):
        out.append(
            {
                "id": m.group(1),
                "name": m.group(2),
                "brand": m.group(3),
                "category": m.group(4),
                "model": m.group(5),
                "hash": m.group(6),
                "price": int(m.group(7)),
                "shot": m.group(8),
            }
        )
    return out


def png_info(path: Path) -> tuple[bool, int, int]:
    data = path.read_bytes()
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return False, 0, 0
    w = int.from_bytes(data[16:20], "big")
    h = int.from_bytes(data[20:24], "big")
    return True, w, h


def verify_static(c: Checker) -> None:
    script_files = [
        ROOT / "scripts/morefun.luau",
        ROOT / "scripts/lib/mf_config.luau",
        ROOT / "scripts/lib/mf_native.luau",
        ROOT / "scripts/lib/mf_probe.luau",
        ROOT / "scripts/lib/mf_economy.luau",
        ROOT / "scripts/lib/mf_store.luau",
        ROOT / "scripts/lib/mf_ui.luau",
    ]
    for p in script_files:
        c.check(p.is_file() and p.stat().st_size > 0, f"file exists: {p.relative_to(ROOT)}")

    overlay_catalog = ROOT / "viBay/catalog.json"
    c.check(overlay_catalog.is_file(), "catalog build asset exists: viBay/catalog.json")
    c.check((ROOT / "viBay/icon.png").is_file(), "phone app icon exists: viBay/icon.png")
    c.check(not (ROOT / "viBay/viBay.exe").exists(), "no external viBay.exe in repo")
    c.check(not (ROOT / "viBay/viBay.cs").exists(), "no external C# overlay in repo")
    c.check(not (ROOT / "native/morefun_plugin/morefun.asi").exists(), "no custom .asi plugin needed")
    c.check((ROOT / "tools/install_morefun.ps1").is_file(), "installer exists: tools/install_morefun.ps1")

    # --- Config / catalog ---------------------------------------------------
    cfg_text = read_text(ROOT / "scripts/lib/mf_config.luau")
    cfg_vehicles = parse_config_catalog(cfg_text)
    c.check(len(cfg_vehicles) == 18, "mf_config.luau defines 18 catalog vehicles", f"got {len(cfg_vehicles)}")

    try:
        catalog = json.loads(read_text(overlay_catalog))
        cat_vehicles = catalog.get("vehicles", [])
    except Exception as e:  # noqa: BLE001
        cat_vehicles = []
        c.check(False, "viBay/catalog.json is valid JSON", str(e))
    c.check(cfg_vehicles == cat_vehicles, "catalog.json matches mf_config.luau catalog")

    ids = [v["id"] for v in cfg_vehicles]
    c.check(len(set(ids)) == len(ids), "catalog vehicle ids are unique")
    c.check(all(re.fullmatch(r"0x[0-9A-Fa-f]{16}", v["hash"]) for v in cfg_vehicles), "catalog hashes are 64-bit hex")
    c.check(all(v["price"] > 0 for v in cfg_vehicles), "catalog prices are positive")
    c.check(all(v["category"] in ("car", "bike", "sea", "air") for v in cfg_vehicles), "catalog categories valid")
    c.check(sorted({v["category"] for v in cfg_vehicles}) == ["air", "bike", "car", "sea"], "catalog covers car/bike/sea/air")
    c.check(all(v["price"] >= 5000 for v in cfg_vehicles), "catalog prices start at GTA-scale ($5,000+)")
    c.check(any(v["price"] >= 1_000_000 for v in cfg_vehicles), "catalog includes seven-figure high-end vehicles")

    # --- Screenshots --------------------------------------------------------
    shot_dir = ROOT / "viBay/screenshots"
    shots_ok = True
    for v in cfg_vehicles:
        p = shot_dir / v["shot"]
        ok = p.is_file()
        if ok:
            valid, w, h = png_info(p)
            ok = valid and w >= 600 and h >= 400
            if not ok:
                shots_ok = False
                c.check(False, f"valid in-game screenshot: {v['shot']}", f"png={valid} {w}x{h}")
        else:
            shots_ok = False
            c.check(False, f"in-game screenshot exists: {v['shot']}")
    if shots_ok:
        c.check(True, f"all {len(cfg_vehicles)} in-game vehicle screenshots exist and are valid PNGs")
    ok_icon, iw, ih = png_info(ROOT / "viBay/icon.png")
    c.check(ok_icon and iw >= 64 and ih >= 64, "viBay/icon.png is a valid PNG")

    # --- Economy / store invariants ----------------------------------------
    econ = read_text(ROOT / "scripts/lib/mf_economy.luau")
    for token, label in [
        ("_INVENTORY_TRY_GET_ITEMS_BY_PATHSET", "wallet pathset query"),
        ("_INVENTORY_GET_ITEM_QUANTITY_WITH_GUID", "GUID quantity read"),
        ("_INVENTORY_SPEND_ITEM", "real inventory spend"),
        ("P + 0x180", "in-buffer fake descriptor (no hardcoded heap address)"),
    ]:
        c.check(token in econ, f"mf_economy: {label}")
    c.check("0x13129AD530" not in econ and "0x130FDAD530" not in econ, "mf_economy has no hardcoded descriptor heap address")

    store = read_text(ROOT / "scripts/lib/mf_store.luau")
    for token, label in [
        ("VISE::_CREATE_VEHICLE", "VISE 0.8.0 built-in vehicle spawner"),
        ("STREAMING::REQUEST_MODEL", "model preload before spawn"),
        ("STREAMING::HAS_MODEL_LOADED", "model load wait"),
        ("VISE::_CREATE_VEHICLE", "VISE vehicle create queue call"),
        ("IS_PED_RUNNING_MOBILE_PHONE_TASK", "phone-open detection"),
        ("SET_VEHICLE_IS_STOLEN", "stolen flag clear"),
        ("SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER", "owned-by-player flag"),
        ("SET_VEHICLE_INFLUENCES_WANTED_LEVEL", "wanted influence suppress"),
        ("SET_VEHICLE_NOT_STEALABLE_AMBIENTLY", "not stealable ambiently"),
        ("owned_handles", "owned vehicle registry"),
        ("claims", "deferred aircraft ownership claim"),
        ("LAW::_DISABLE_INCIDENTS_THIS_FRAME", "airport restricted-area incident suppression"),
        ("[AIRPORT] owned aircraft access active", "airport access logging"),
        ('info.category == "air"', "airport override only for aircraft"),
        ("verify_delay_s", "post-spend balance verification"),
    ]:
        c.check(token in store, f"mf_store: {label}")
    c.check("spawn_req" not in store and "custom_menu_cmd" not in store, "mf_store uses in-memory store, no plugin IPC files")

    ui = read_text(ROOT / "scripts/lib/mf_ui.luau")
    for token, label in [
        ("vise.gameui.phone.app_add", "native phone home tile registration"),
        ("phone.app_poll", "native phone launch polling"),
        ("phone.is_open", "phone open state hook"),
        ("phone.overlay_set", "phone overlay occupancy"),
        ("vise.ui.on_hud", "in-game UI draw callback"),
        ("push_clip_rect", "clip to phone screen rect"),
        ("vise.ui.draw_image", "in-game vehicle screenshot drawing"),
        ("phone.screen_rect", "calibrated phone screen rect"),
        ("set_screen_rect", "phone rect calibration hook"),
    ]:
        c.check(token in ui, f"mf_ui: {label}")
    c.check("UpdateLayeredWindow" not in ui and "CreateWindowEx" not in ui, "mf_ui creates no Win32 window")

    entry = read_text(ROOT / "scripts/morefun.luau")
    for token, label in [
        ("MFEconomy", "economy module"),
        ("MFStore", "store module"),
        ("MFUi", "phone UI module"),
        ("MFStore.tick", "store tick"),
        ("MFUi.tick", "UI tick"),
    ]:
        c.check(token in entry, f"morefun.luau wires {label}")

    # --- Installer / repo hygiene ------------------------------------------
    inst = read_text(ROOT / "tools/install_morefun.ps1")
    c.check("vibay\\shots" in inst and "icon.png" in inst, "installer copies icon + screenshots to scripts/vibay")
    c.check("native\\morefun_plugin" not in inst, "installer deploys no custom .asi plugin")
    gi = read_text(ROOT / ".gitignore")
    c.check("*.rpf" in gi and "*.ttpf" in gi and "saves/" in gi, ".gitignore excludes game files/saves")


def verify_live(c: Checker, runner: Path) -> None:
    # VISE 0.8.0+ installs alongside runner exe in bin/, older layouts used bin/vise.
    log = runner / "bin/vise.log"
    scripts_dir = runner / "bin/scripts"
    if not log.is_file():
        log = runner / "bin/vise/vise.log"
        scripts_dir = runner / "bin/vise/scripts"
    c.check(log.is_file(), f"live runner log exists: {log}")
    if log.is_file():
        txt = read_text(log)
        c.check("version=0.8.0" in txt or "vise_core bootstrap started" in txt, "live: VISE bootstrap log present (>= 0.8.0 expected)")
        c.check("morefun.luau" in txt or "[MF]" in txt, "live: MoreFun script loaded")
        c.check("viBay store ready" in txt, "live: viBay store ready")
        c.check("DX12 ImGui overlay installed" in txt or "Luau custom UI/HUD bridge bound" in txt, "live: VISE in-game UI overlay bound")
        c.check("[MF][TXN]" in txt, "live: transaction log present")
        c.check("[MF][UI]" in txt, "live: viBay phone UI log present")
    storage = scripts_dir / ".data/morefun.json"
    c.check(storage.is_file(), f"live storage exists: {storage}")
    if storage.is_file():
        try:
            st = json.loads(read_text(storage))
            c.check("ready" in st, "live: storage state ready")
        except Exception as e:  # noqa: BLE001
            c.check(False, "live: storage JSON valid", str(e))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--runner", type=Path, default=None, help="optional runner root for live log checks")
    args = ap.parse_args()
    c = Checker()
    print(f"MoreFun Phase 2 verifier - repo: {ROOT}")
    verify_static(c)
    if args.runner:
        verify_live(c, args.runner)
    print(f"\nResult: {c.passed} passed, {c.failed} failed")
    if c.errors:
        print("Errors:")
        for e in c.errors:
            print("  -", e)
    return 1 if c.failed else 0


if __name__ == "__main__":
    sys.exit(main())
