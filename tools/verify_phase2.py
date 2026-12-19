#!/usr/bin/env python3
"""viBay (MoreFun Phase 2) verifier.

Runs entirely offline with the Python standard library. Validates:
  * Luau scripts (entry, catalog, store, economy, UI, config/native/probe)
  * viBay internet catalog counts (12 merchants / 331 products) in draft JSON,
    generated Luau catalog and native UI TSV
  * generated previews, vehicle screenshots, phone icon
  * store invariants (vehicles, weapons/ammo, armor, properties ledger, airport)
  * PhoneKit native plugin sources (DX12 phone render target, D2D/DWrite UI,
    headless/no Win32 window/no WebView) and vendored VISE MIT header
  * event names shared between Luau and PhoneKit
  * installer behavior, .gitignore hygiene, public docs/license, CI/release
  * no local machine paths or private save ids in public text files
  * optional live runner log checks via --runner <path>

Usage:
  python tools/verify_phase2.py
  python tools/verify_phase2.py --runner "<runner-root>"
"""

from __future__ import annotations

import argparse
import collections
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


def png_info(path: Path) -> tuple[bool, int, int]:
    try:
        data = path.read_bytes()
    except OSError:
        return False, 0, 0
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return False, 0, 0
    w = int.from_bytes(data[16:20], "big")
    h = int.from_bytes(data[20:24], "big")
    return True, w, h


def parse_tsv(path: Path) -> collections.Counter[str]:
    counts: collections.Counter[str] = collections.Counter()
    for line in read_text(path).splitlines():
        if not line or line.startswith("#"):
            continue
        counts[line.split("\t", 1)[0]] += 1
    return counts


def walk_public_text_files() -> list[Path]:
    """Non-binary, non-ignored files that are part of the public repo surface."""
    skip_dirs = {
        ".git",
        "__pycache__",
        ".venv",
        "saves",
        "data",
        "data-mf-postgame",
        "mcp",
        "tmp",
        "temp",
    }
    skip_exact = {
        "AGENTS.md",
        "AGENT.md",
        "TODO.md",
        "rev_report.md",
        "opencode.json",
        "docs/SAVE_PROFILE.md",
        "tools/verify_phase1.py",
    }
    skip_prefixes = (
        "mcp/",
        "native/phonekit/build/",
        "native/phonekit/target/",
        "native/phonekit/slotcheck",
        "native/phonekit/morefun_test.",
    )
    binary_exts = {
        ".png", ".jpg", ".jpeg", ".gif", ".ico", ".asi", ".exe", ".dll",
        ".pdb", ".obj", ".lib", ".exp", ".ilk", ".zip", ".7z", ".pak",
        ".rpf", ".ttpf", ".dds", ".log", ".tmp", ".dmp", ".pyc", ".pyo",
    }
    out: list[Path] = []
    for p in ROOT.rglob("*"):
        if not p.is_file():
            continue
        rel = p.relative_to(ROOT).as_posix()
        parts = rel.split("/")
        if any(part in skip_dirs or part.startswith("cache") for part in parts[:-1]):
            continue
        if parts[-1] in skip_dirs:
            continue
        if rel in skip_exact or rel.startswith(skip_prefixes):
            continue
        if p.suffix.lower() in binary_exts:
            continue
        out.append(p)
    return sorted(out)


def check_local_paths(c: Checker) -> None:
    # Build the patterns from pieces so this file does not contain the raw paths.
    bs = chr(92)
    forbidden = [
        ("local dev path", re.compile(re.escape("C:" + bs + "MF-Dev"), re.IGNORECASE)),
        ("local torrent path", re.compile(re.escape("D:" + bs + "BitTorrent"), re.IGNORECASE)),
        ("local user profile path", re.compile(re.escape("C:" + bs + "Users" + bs + "Lamio"), re.IGNORECASE)),
        ("private save id", re.compile(re.escape("795298" + "7A"), re.IGNORECASE)),
    ]
    files = walk_public_text_files()
    for label, pat in forbidden:
        hits: list[str] = []
        for p in files:
            try:
                txt = read_text(p)
            except OSError:
                continue
            for lineno, line in enumerate(txt.splitlines(), 1):
                if pat.search(line):
                    hits.append(f"{p.relative_to(ROOT).as_posix()}:{lineno}")
                    if len(hits) >= 5:
                        break
            if len(hits) >= 5:
                break
        c.check(not hits, f"public files contain no {label}", ", ".join(hits))


def verify_static(c: Checker) -> None:
    # --- Scripts / docs / assets exist -------------------------------------
    script_files = [
        "scripts/morefun.luau",
        "scripts/lib/mf_config.luau",
        "scripts/lib/mf_native.luau",
        "scripts/lib/mf_probe.luau",
        "scripts/lib/mf_economy.luau",
        "scripts/lib/mf_catalog.luau",
        "scripts/lib/mf_store.luau",
        "scripts/lib/phonekit.luau",
        "scripts/lib/vibay.luau",
    ]
    for rel in script_files:
        p = ROOT / rel
        c.check(p.is_file() and p.stat().st_size > 0, f"file exists: {rel}")

    for rel in [
        "viBay/internet_catalog_draft.json",
        "viBay/catalog.json",
        "viBay/ui_catalog.tsv",
        "scripts/vibay/ui_catalog.tsv",
        "viBay/icon.png",
        "tools/install_morefun.ps1",
        "tools/build_catalog_luau.py",
        "docs/CATALOG_PLAN.md",
        "docs/PHONE_NATIVE_RENDER_NOTES.md",
        "docs/PHASE2_VIBAY.md",
        "docs/PUBLIC_ARCHITECTURE.md",
        "LICENSE",
        "README.md",
    ]:
        p = ROOT / rel
        c.check(p.is_file() and p.stat().st_size > 0, f"file exists: {rel}")

    c.check(not (ROOT / "viBay/viBay.exe").exists(), "no external viBay.exe in repo")
    c.check(not (ROOT / "viBay/viBay.cs").exists(), "no external C# overlay in repo")
    c.check(not (ROOT / "native/morefun_plugin").exists(), "rejected morefun_plugin overlay removed")

    # --- Catalog counts / invariants ---------------------------------------
    catalog_path = ROOT / "viBay/internet_catalog_draft.json"
    catalog: dict | None = None
    try:
        catalog = json.loads(read_text(catalog_path))
        c.check(isinstance(catalog, dict), "internet_catalog_draft.json is a JSON object")
    except Exception as e:  # noqa: BLE001
        c.check(False, "internet_catalog_draft.json is valid JSON", str(e))

    product_lists: dict[str, list] = {}
    merchant_ids: list[str] = []
    if isinstance(catalog, dict):
        merchants = catalog.get("merchants", [])
        products = catalog.get("products", {})
        c.check(isinstance(merchants, list), "catalog merchants is a list")
        c.check(isinstance(products, dict), "catalog products is a mapping")
        if isinstance(merchants, list):
            merchant_ids = [m.get("id", "") for m in merchants if isinstance(m, dict)]
            c.check(len(merchants) == 12, "catalog has 12 merchants", f"got {len(merchants)}")
            c.check(len(set(merchant_ids)) == len(merchant_ids), "merchant ids are unique")
            c.check(sum(m.get("product_count", 0) for m in merchants if isinstance(m, dict)) == 331,
                    "merchant product_count totals 331")
        if isinstance(products, dict):
            for kind in ("vehicles", "weapons", "armor", "properties"):
                lst = products.get(kind, [])
                c.check(isinstance(lst, list), f"catalog products.{kind} is a list")
                product_lists[kind] = lst if isinstance(lst, list) else []
            veh = product_lists["vehicles"]
            wpn = product_lists["weapons"]
            arm = product_lists["armor"]
            prop = product_lists["properties"]
            c.check(len(veh) == 213, "catalog has 213 vehicles", f"got {len(veh)}")
            c.check(len(wpn) == 78, "catalog has 78 weapons", f"got {len(wpn)}")
            c.check(len(arm) == 1, "catalog has 1 armor service", f"got {len(arm)}")
            c.check(len(prop) == 39, "catalog has 39 properties", f"got {len(prop)}")
            c.check(len(veh) + len(wpn) + len(arm) + len(prop) == 331,
                    "catalog totals 331 products")
            all_products = [p for lst in product_lists.values() for p in lst if isinstance(p, dict)]
            pids = [p.get("id", "") for p in all_products]
            c.check(len(set(pids)) == len(pids), "product ids are unique across catalog")
            c.check(all(p.get("merchant") in set(merchant_ids) for p in all_products),
                    "all products reference a known merchant")
            c.check(all(isinstance(p.get("price"), (int, float)) and p["price"] > 0 for p in all_products),
                    "all product prices are positive")
            mansion_terms = ("mansion",)
            c.check(not any(
                any(term in str(p.get("name", "")).lower() or term in str(p.get("category", "")).lower()
                    for term in mansion_terms)
                for p in all_products
            ), "mansions are excluded from products")
            c.check(not any("mansion" in str(m.get("name", "")).lower() for m in merchants if isinstance(m, dict)),
                    "mansions are excluded from merchants")
            c.check(arm and arm[0].get("consumable") is True, "armor entry is a consumable refill")
            c.check(all(re.fullmatch(r"0x[0-9A-Fa-f]{16}", str(p.get("hash", ""))) for p in veh),
                    "vehicle catalog hashes are 64-bit hex")
            airgator = next((p for p in veh if p.get("id") == "airgator"), None)
            c.check(airgator is not None and airgator.get("is_aircraft") is False
                    and airgator.get("body_class") != "air",
                    "airgator is classified as watercraft, not aircraft")
            c.check(any(p.get("is_aircraft") is True for p in veh),
                    "catalog marks real aircraft with is_aircraft")
            c.check(any(p.get("ammo_pack") for p in wpn), "weapon catalog includes ammo packs")
            c.check(all(p.get("implementation") == "mod_ledger" for p in prop),
                    "properties use the mod-side ownership ledger")

    # --- Generated Luau catalog / TSV --------------------------------------
    luau_catalog = read_text(ROOT / "scripts/lib/mf_catalog.luau")
    for kind, expected in [("vehicle", 213), ("weapon", 78), ("armor", 1), ("property", 39)]:
        n = luau_catalog.count(f'kind = "{kind}"')
        c.check(n == expected, f"mf_catalog.luau has {expected} {kind} entries", f"got {n}")
    c.check("merchant_order" in luau_catalog and "products_by_merchant" in luau_catalog,
            "mf_catalog.luau exposes merchant_order and products_by_merchant")
    if merchant_ids:
        missing = [mid for mid in merchant_ids if f'"{mid}"' not in luau_catalog]
        c.check(not missing, "mf_catalog.luau contains every merchant id", ", ".join(missing[:5]))

    tsv_path = ROOT / "viBay/ui_catalog.tsv"
    tsv_counts = parse_tsv(tsv_path)
    expected_tsv = {"M": 12, "V": 213, "W": 78, "A": 1, "P": 39}
    for rec, expected in expected_tsv.items():
        c.check(tsv_counts.get(rec, 0) == expected,
                f"ui_catalog.tsv has {expected} {rec} records", f"got {tsv_counts.get(rec, 0)}")
    c.check("AUTO-GENERATED by tools/build_catalog_luau.py" in read_text(tsv_path),
            "ui_catalog.tsv carries generated banner")
    copy_path = ROOT / "scripts/vibay/ui_catalog.tsv"
    c.check(copy_path.is_file() and read_text(copy_path) == read_text(tsv_path),
            "scripts/vibay/ui_catalog.tsv mirrors viBay/ui_catalog.tsv")

    # --- Screenshots / icon / previews -------------------------------------
    shot_dir = ROOT / "viBay/screenshots"
    shot_products = [p for p in product_lists.get("vehicles", [])
                     if isinstance(p, dict) and p.get("shot")]
    c.check(len(shot_products) == 18, "18 live-tested vehicle screenshots are referenced",
            f"got {len(shot_products)}")
    shots_ok = len(shot_products) == 18
    for p in shot_products:
        name = Path(str(p.get("shot", ""))).name
        sp = shot_dir / name
        ok, w, h = png_info(sp)
        if not (ok and w >= 600 and h >= 400):
            shots_ok = False
            c.check(False, f"valid in-game screenshot: {name}", f"png={ok} {w}x{h}")
    if shots_ok:
        c.check(True, "all 18 in-game vehicle screenshots exist and are valid PNGs")

    ok_icon, iw, ih = png_info(ROOT / "viBay/icon.png")
    c.check(ok_icon and iw >= 64 and ih >= 64, "viBay/icon.png is a valid PNG")

    expected_previews = [
        "01_home_512x512.png",
        "01_home_576x1024.png",
        "02_merchant_frank_auto_512x512.png",
        "02_merchant_frank_auto_576x1024.png",
        "03_detail_futo_512x512.png",
        "03_detail_futo_576x1024.png",
        "04_confirm_futo_512x512.png",
        "04_confirm_futo_576x1024.png",
        "05_ammu_nation_512x512.png",
        "05_ammu_nation_576x1024.png",
        "06_owned_576x1024.png",
        "07_search_ammu_576x1024.png",
        "08_detail_weapon_ammo_576x1024.png",
        "09_detail_property_576x1024.png",
        "10_detail_futo_owned_576x1024.png",
    ]
    preview_dir = ROOT / "docs/previews"
    preview_ok = True
    counts_by_size: collections.Counter[str] = collections.Counter()
    for name in expected_previews:
        p = preview_dir / name
        ok, w, h = png_info(p)
        m = re.search(r"_(\d+)x(\d+)\.png$", name)
        exp_w, exp_h = (int(m.group(1)), int(m.group(2))) if m else (0, 0)
        if not ok or w != exp_w or h != exp_h:
            preview_ok = False
            c.check(False, f"valid UI preview: docs/previews/{name}", f"png={ok} {w}x{h}")
        else:
            counts_by_size[f"{w}x{h}"] += 1
    if preview_ok:
        c.check(True, f"all {len(expected_previews)} UI preview PNGs exist with expected dimensions")
    c.check(counts_by_size.get("512x512", 0) >= 5 and counts_by_size.get("576x1024", 0) >= 10,
            "UI previews cover 512x512 phone RT and 576x1024 portrait",
            f"got {dict(counts_by_size)}")

    # --- Economy / store invariants ----------------------------------------
    econ = read_text(ROOT / "scripts/lib/mf_economy.luau")
    for token, label in [
        ("_INVENTORY_TRY_GET_ITEMS_BY_PATHSET", "wallet pathset query"),
        ("_INVENTORY_GET_ITEM_QUANTITY_WITH_GUID", "GUID quantity read"),
        ("_INVENTORY_SPEND_ITEM", "real inventory spend"),
        ("P + 0x180", "in-buffer fake descriptor (no hardcoded heap address)"),
    ]:
        c.check(token in econ, f"mf_economy: {label}")
    c.check("0x13129AD530" not in econ and "0x130FDAD530" not in econ,
            "mf_economy has no hardcoded descriptor heap address")

    store = read_text(ROOT / "scripts/lib/mf_store.luau")
    for token, label in [
        ("VISE::_CREATE_VEHICLE", "VISE 0.8.0 built-in vehicle spawner"),
        ("STREAMING::REQUEST_MODEL", "model preload before spawn"),
        ("STREAMING::HAS_MODEL_LOADED", "model load wait"),
        ("IS_PED_RUNNING_MOBILE_PHONE_TASK", "phone-open detection"),
        ("VISE::_GIVE_ITEM_TO_PED", "VISE weapon grant"),
        ("WEAPON::HAS_PED_GOT_WEAPON", "weapon ownership check"),
        ("WEAPON::SET_PED_AMMO_BY_TYPE", "ammo refill/grant"),
        ("PED::_GET_PED_TOTAL_ARMOUR", "armor total check"),
        ("PED::_GET_PED_MAX_ARMOUR_ON_BODY_PART", "per-zone armor max"),
        ("PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART", "6-zone armor refill"),
        ("vise.gameui.save_get", "ledger load"),
        ("vise.gameui.save_set", "ledger save"),
        ('kind == "vehicle"', "vehicle purchases"),
        ('kind == "weapon"', "weapon/ammo purchases"),
        ('kind == "armor"', "armor purchases"),
        ('kind == "property"', "property purchases"),
        ("SET_VEHICLE_IS_STOLEN", "stolen flag clear"),
        ("SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER", "owned-by-player flag"),
        ("SET_VEHICLE_INFLUENCES_WANTED_LEVEL", "wanted influence suppress"),
        ("SET_VEHICLE_NOT_STEALABLE_AMBIENTLY", "not stealable ambiently"),
        ("owned_handles", "owned vehicle registry"),
        ("claims", "deferred aircraft ownership claim"),
        ("LAW::_DISABLE_INCIDENTS_THIS_FRAME", "airport restricted-area incident suppression"),
        ('body_class == "air"', "airport override uses body_class (airgator is watercraft)"),
        ("is_aircraft == true", "airport override uses is_aircraft flag"),
        ("[AIRPORT] owned aircraft access active", "airport access logging"),
        ("verify_delay_s", "post-spend balance verification"),
        ('emit_event("vibay:state"', "emits vibay:state"),
        ('emit_event("vibay:wallet"', "emits vibay:wallet"),
        ('emit_event("vibay:owned"', "emits vibay:owned"),
        ('emit_event("vibay:txn"', "emits vibay:txn"),
        ('subscribe_event("vibay:buy"', "handles vibay:buy"),
        ("MFStore.queue_purchase", "purchase request queue API"),
        ("MFStore.get_view", "read-only view API"),
    ]:
        c.check(token in store, f"mf_store: {label}")
    c.check("spawn_req" not in store and "custom_menu_cmd" not in store,
            "mf_store uses in-memory state, no plugin IPC files")

    phonekit = read_text(ROOT / "scripts/lib/phonekit.luau")
    for token, label in [
        ("PhoneKit.register_app", "generic app registration API"),
        ("PhoneKit.open_app", "generic app open API"),
        ("PhoneKit.close_app", "generic app close API"),
        ("PhoneKit.active_app", "generic active-app query"),
        ("PhoneKit.tick", "generic tick"),
        ("phone.app_add", "native phone home tile registration"),
        ("phone.app_poll", "native phone launch polling"),
        ("phone.is_open", "phone open state hook"),
        ("phone.overlay_set", "phone overlay occupancy"),
        ('safe_emit("phonekit:open"', "emits generic phonekit:open"),
        ('safe_emit("phonekit:close"', "emits generic phonekit:close"),
        ('safe_emit("phonekit:key"', "emits generic phonekit:key"),
        ('"phonekit:closed"', "listens for generic phonekit:closed"),
        ("vise.input.pad_just_pressed", "gamepad input polling"),
        ('p("DPAD_UP")', "gamepad up"),
        ('p("DPAD_DOWN")', "gamepad down"),
        ('p("DPAD_LEFT")', "gamepad left"),
        ('p("DPAD_RIGHT")', "gamepad right"),
        ('p("A")', "gamepad A/enter"),
        ('p("B")', "gamepad B/back"),
        ('p("LB")', "left bumper"),
        ('p("RB")', "right bumper"),
    ]:
        c.check(token in phonekit, f"phonekit.luau: {label}")
    c.check("vibay" not in phonekit.lower(), "phonekit.luau has no viBay-specific logic")
    c.check("vise.ui." not in phonekit and "on_hud" not in phonekit and "draw_image" not in phonekit,
            "phonekit.luau draws no VISE UI overlay canvas")

    vibay_mod = read_text(ROOT / "scripts/lib/vibay.luau")
    for token, label in [
        ("ViBay.init", "unified viBay init"),
        ("ViBay.tick", "unified viBay tick"),
        ("ViBay.purchase", "unified purchase API"),
        ("ViBay.get_state", "unified state query"),
        ("ViBay.is_owned", "unified ownership query"),
        ("ViBay.emit", "unified event emit"),
        ("ViBay.on", "unified event subscribe"),
        ("phonekit.register_app", "registers viBay through PhoneKit API"),
        ("phonekit.init", "initializes PhoneKit module"),
        ("vibay:open", "emits vibay:open"),
        ("vibay:close", "emits vibay:close"),
        ("vibay:closed", "emits vibay:closed"),
        ("vibay:buy", "store buy event bridge"),
    ]:
        c.check(token in vibay_mod, f"vibay.luau: {label}")
    c.check("vise.gameui.phone" not in vibay_mod, "vibay.luau uses PhoneKit instead of raw phone hooks")
    c.check("UpdateLayeredWindow" not in vibay_mod and "CreateWindowEx" not in vibay_mod,
            "vibay.luau creates no Win32 window")

    entry = read_text(ROOT / "scripts/morefun.luau")
    for token, label in [
        ("MFConfig", "config module"),
        ("MFNative", "native module"),
        ("MFProbe", "probe module"),
        ("MFEconomy", "economy module"),
        ("MFInternet", "catalog module"),
        ("MFStore", "store module"),
        ('require("phonekit")', "PhoneKit module"),
        ('require("vibay")', "viBay module"),
        ("pcall(PhoneKit.init", "PhoneKit init"),
        ("pcall(ViBay.init", "viBay init"),
        ("PhoneKit.tick", "PhoneKit tick"),
        ("ViBay.tick", "viBay tick"),
    ]:
        c.check(token in entry, f"morefun.luau wires {label}")

    # --- Native modules: PhoneKit (generic) + viBay (app module) ----------
    pk_files = [
        "native/phonekit/phonekit.cpp",
        "native/phonekit/phonekit_api.h",
        "native/phonekit/build.cmd",
        "native/vibay/vibay_plugin.cpp",
        "native/vibay/ui_render.cpp",
        "native/vibay/ui_render.hpp",
        "native/vibay/ui_preview.cpp",
        "native/vibay/build.cmd",
        "native/vibay/build_ui_preview.cmd",
    ]
    for rel in pk_files:
        p = ROOT / rel
        c.check(p.is_file() and p.stat().st_size > 0, f"native module source exists: {rel}")

    probe = read_text(ROOT / "native/phonekit/phonekit.cpp")
    for token, label in [
        ("VISE_PLUGIN_ENTRY", "VISE plugin entry point"),
        ("PhoneKit", "plugin name PhoneKit"),
        ("phonekit_api.h", "public PhoneKit C ABI"),
        ("phonekit_get_api", "exported API getter"),
        ("present_surface", "generic app surface presentation"),
        ("clear_surface", "generic surface clear"),
        ("is_active", "generic active-app query"),
        ("request_close", "generic close request"),
        ("subscribe_event", "VISE host event subscription"),
        ("phonekit:open", "generic open event"),
        ("phonekit:close", "generic close event"),
        ("phonekit:closed", "generic closed event"),
        ("phonekit:key", "generic key event"),
        ("0x02615F50", "GRAPHICS::_ALLOCATE_RENDER_TARGET implementation hook"),
        ("0x026175A0", "entity render-target update hook"),
        ("0x7661210", "T1 render-target descriptor table lookup"),
        ("t1_find_desc", "T1 descriptor resolver"),
        ("det_alloc_rt", "render-target allocation detour"),
        ("det_update_rt", "entity render-target binding detour"),
        ("g_phone_rt_id", "phone render-target id tracking"),
        ("overriding phone RT", "phone render-target texture override"),
        ("0x34BEB0", "game texture creation primitive"),
        ("0x4FB0380", "game texture release primitive"),
        ("create_pk_texture_rgba", "RGBA8 surface texture creation"),
        ("release_pk_texture", "deferred surface texture release"),
        ("WH_KEYBOARD_LL", "low-level keyboard hook"),
        ("kb_proc", "keyboard input detour"),
        ("restored stock phone RT", "stock phone texture restore"),
    ]:
        c.check(token in probe, f"PhoneKit phonekit.cpp: {label}")
    c.check("vibay:" not in probe.lower(), "PhoneKit module has no viBay-specific events/logic")
    c.check("ui_render.hpp" not in probe, "PhoneKit module does not embed the viBay UI renderer")

    vibay_native = read_text(ROOT / "native/vibay/vibay_plugin.cpp")
    for token, label in [
        ("VISE_PLUGIN_ENTRY", "VISE plugin entry point"),
        ("phonekit_api.h", "uses public PhoneKit ABI"),
        ("phonekit_get_api", "resolves PhoneKit API"),
        ("present_surface", "presents viBay surface to PhoneKit"),
        ("request_close", "requests PhoneKit close"),
        ("phonekit:open", "consumes generic open"),
        ("phonekit:close", "consumes generic close"),
        ("phonekit:closed", "consumes generic closed"),
        ("phonekit:key", "consumes generic key"),
        ("vibay:buy", "emits vibay:buy to store"),
        ("vibay:state", "consumes vibay:state"),
        ("vibay:wallet", "consumes vibay:wallet"),
        ("vibay:owned", "consumes vibay:owned"),
        ("vibay:txn", "consumes vibay:txn"),
        ("ui_catalog.tsv", "loads viBay catalog asset"),
        ("ui_render.hpp", "uses viBay UI renderer"),
        ("VibayRenderer", "viBay headless UI renderer"),
    ]:
        c.check(token in vibay_native, f"viBay vibay_plugin.cpp: {label}")

    ui_render = read_text(ROOT / "native/vibay/ui_render.cpp")
    for token, label in [
        ("D2D1CreateFactory", "Direct2D factory"),
        ("DWriteCreateFactory", "DirectWrite factory"),
        ("CLSID_WICImagingFactory", "WIC image loading"),
        ("load_catalog_tsv", "TSV catalog loader"),
        ("load_catalog_json", "JSON catalog fallback loader"),
        ("draw_home", "home directory screen"),
        ("draw_confirm_sheet", "purchase confirm sheet"),
        ("draw_owned", "owned screen"),
        ("VibayActionType::Buy", "buy action emission"),
        ("VibayActionType::CloseApp", "close app action emission"),
    ]:
        c.check(token in ui_render, f"viBay ui_render.cpp: {label}")

    native_sources = "\n".join(
        read_text(ROOT / rel)
        for rel in [
            "native/phonekit/phonekit.cpp",
            "native/phonekit/phonekit_api.h",
            "native/vibay/vibay_plugin.cpp",
            "native/vibay/ui_render.cpp",
            "native/vibay/ui_render.hpp",
            "native/vibay/ui_preview.cpp",
        ]
    )
    for bad, label in [
        ("CreateWindowEx", "no Win32 window creation"),
        ("CreateWindowW", "no Win32 window creation (W)"),
        ("CreateWindowA", "no Win32 window creation (A)"),
        ("UpdateLayeredWindow", "no layered overlay window"),
        ("WS_EX_LAYERED", "no layered window style"),
        ("ShowWindow", "no window showing"),
        ("WebView2", "no WebView2"),
        ("ICoreWebView2", "no WebView2 COM"),
        ("CreateCoreWebView2", "no WebView2 loader"),
    ]:
        c.check(bad not in native_sources, f"native modules: {label}")

    build_cmd = read_text(ROOT / "native/phonekit/build.cmd")
    c.check("phonekit.cpp" in build_cmd, "PhoneKit build.cmd compiles phonekit.cpp")
    c.check("ui_render.cpp" not in build_cmd, "PhoneKit build.cmd excludes viBay UI renderer")
    c.check("phonekit.asi" in build_cmd, "PhoneKit build.cmd outputs phonekit.asi")
    c.check("d3dcompiler.lib" not in build_cmd,
            "PhoneKit build.cmd uses the game texture override path (no shader compiler)")
    c.check("..\\third_party\\vise\\include" in build_cmd,
            "PhoneKit build.cmd defaults to vendored VISE include path")
    c.check("VISE-src" not in build_cmd, "PhoneKit build.cmd has no local VISE-src path")

    vibay_build = read_text(ROOT / "native/vibay/build.cmd")
    c.check("vibay_plugin.cpp" in vibay_build and "ui_render.cpp" in vibay_build,
            "viBay build.cmd compiles vibay_plugin.cpp + ui_render.cpp")
    c.check("phonekit_api.h" in vibay_build or "..\\phonekit" in vibay_build,
            "viBay build.cmd uses the PhoneKit public ABI include")
    c.check("vibay.asi" in vibay_build, "viBay build.cmd outputs vibay.asi")
    c.check("d2d1.lib" in vibay_build and "dwrite.lib" in vibay_build,
            "viBay build.cmd links Direct2D/DirectWrite")
    c.check("..\\third_party\\vise\\include" in vibay_build,
            "viBay build.cmd defaults to vendored VISE include path")

    # --- Vendored VISE MIT header ------------------------------------------
    vise_h = ROOT / "native/third_party/vise/include/vise.h"
    vise_license = ROOT / "native/third_party/vise/LICENSE"
    vise_readme = ROOT / "native/third_party/vise/README.md"
    c.check(vise_h.is_file() and vise_h.stat().st_size > 10000,
            "vendored VISE header exists: native/third_party/vise/include/vise.h")
    if vise_h.is_file():
        vh = read_text(vise_h)
        for token, label in [
            ("VISE_PLUGIN_ENTRY", "VISE plugin entry macro"),
            ("register_hook", "VISE hook API"),
            ("subscribe_event", "VISE event API"),
            ("VISE_ABI_MAJOR", "VISE ABI version"),
        ]:
            c.check(token in vh, f"vendored vise.h exposes {label}")
    try:
        lic = read_text(vise_license)
    except OSError:
        lic = ""
    c.check("MIT License" in lic and "letilav0" in lic, "vendored VISE LICENSE is MIT (letilav0)")
    try:
        vr = read_text(vise_readme)
    except OSError:
        vr = ""
    c.check("VISE" in vr and "MIT" in vr and "github.com/letilav0/VISE" in vr,
            "vendored VISE README explains MIT provenance")

    # --- Event pairing between Luau modules and native modules -------------
    for ev in ("phonekit:open", "phonekit:close", "phonekit:closed", "phonekit:key"):
        c.check(f'"{ev}"' in phonekit, f"phonekit.luau handles {ev}")
        c.check(f'"{ev}"' in probe, f"PhoneKit native handles {ev}")
        c.check(f'"{ev}"' in vibay_native, f"viBay native handles {ev}")
    for ev in ("vibay:state", "vibay:wallet", "vibay:owned", "vibay:txn"):
        c.check(f'"{ev}"' in store, f"event {ev} emitted by store")
        c.check(f'"{ev}"' in vibay_native, f"event {ev} consumed by viBay native")
    c.check('"vibay:buy"' in store and '"vibay:buy"' in vibay_native,
            "vibay:buy shared between viBay native and store")

    # --- Installer / repo hygiene ------------------------------------------
    inst = read_text(ROOT / "tools/install_morefun.ps1")
    for token, label in [
        ("*.luau", "copies Luau library modules"),
        ("phonekit.luau", "mentions PhoneKit Luau module"),
        ("vibay.luau", "mentions viBay Luau module"),
        ("icon.png", "copies phone tile icon"),
        ("vibay\\shots", "copies in-game screenshots"),
        ("ui_catalog.tsv", "copies native UI catalog TSV"),
        ("phonekit.asi", "copies PhoneKit module"),
        ("vibay.asi", "copies viBay native module"),
        ("plugins", "deploys into VISE plugins directory"),
        ("morefun.asi", "removes stale morefun.asi"),
    ]:
        c.check(token in inst, f"installer: {label}")
    c.check("native\\morefun_plugin" not in inst, "installer does not reference rejected morefun_plugin")

    gi = read_text(ROOT / ".gitignore")
    for token, label in [
        ("AGENTS.md", "ignores AGENTS.md"),
        ("AGENT.md", "ignores AGENT.md"),
        ("TODO.md", "ignores TODO.md"),
        ("rev_report.md", "ignores rev_report.md"),
        ("opencode.json", "ignores opencode.json"),
        ("mcp/", "ignores mcp/"),
        ("docs/SAVE_PROFILE.md", "ignores SAVE_PROFILE.md"),
        ("tools/verify_phase1.py", "ignores private verify_phase1.py"),
        ("*.asi", "ignores built .asi binaries"),
        ("*.obj", "ignores object files"),
        ("*.exe", "ignores executables"),
        ("*.dll", "ignores dlls"),
        ("*.rpf", "ignores game rpf archives"),
        ("*.ttpf", "ignores game archives"),
        ("saves/", "ignores saves/"),
        ("data/", "ignores data/"),
        ("native/vibay/build/", "ignores viBay UI preview build dir"),
    ]:
        c.check(token in gi, f".gitignore: {label}")

    # --- Public docs / license / workflows ---------------------------------
    readme = read_text(ROOT / "README.md")
    c.check("portwatch-verify-6uffyokswxms" in readme.splitlines(),
            "README keeps exact portwatch verification line")
    c.check("Apache License" in readme and "2.0" in readme,
            "README has Apache-2.0 license section")
    c.check("PhoneKit" in readme and "viBay" in readme and "phonekit.asi" in readme,
            "README documents viBay + PhoneKit")
    c.check("12 merchants" in readme or "12 merchants" in read_text(ROOT / "docs/PUBLIC_ARCHITECTURE.md"),
            "docs mention 12 merchants")
    lic = read_text(ROOT / "LICENSE")
    c.check("Apache License" in lic and "Version 2.0" in lic and "http://www.apache.org/licenses/" in lic,
            "LICENSE is Apache License 2.0")
    arch = read_text(ROOT / "docs/PUBLIC_ARCHITECTURE.md")
    for token in ("PhoneKit", "vibay:buy", "vibay:state", "phonekit:key", "12 merchants", "Mansion"):
        c.check(token.lower() in arch.lower(), f"PUBLIC_ARCHITECTURE documents {token}")

    ci = read_text(ROOT / ".github/workflows/ci.yml")
    for token, label in [
        ("ubuntu-latest", "Linux static job"),
        ("py_compile", "Python syntax check"),
        ("python tools/verify_phase2.py", "offline static verifier"),
        ("windows-latest", "Windows PhoneKit build job"),
        ("ilammy/msvc-dev-cmd", "MSVC toolchain setup"),
        ("native\\phonekit\\build.cmd", "PhoneKit build step"),
        ("native\\vibay\\build.cmd", "viBay native module build step"),
        ("upload-artifact", "native module artifact upload"),
    ]:
        c.check(token in ci, f"CI workflow: {label}")

    rel = read_text(ROOT / ".github/workflows/release.yml")
    for token, label in [
        ("\"v*\"", "v* tag trigger"),
        ("windows-latest", "Windows PhoneKit build job"),
        ("native\\phonekit\\build.cmd", "PhoneKit build step"),
        ("native\\vibay\\build.cmd", "viBay native module build step"),
        ("phonekit.asi", "packages phonekit.asi into zip"),
        ("vibay.asi", "packages vibay.asi into zip"),
        ("softprops/action-gh-release", "GitHub Release creation"),
        ("contents: write", "release write permission"),
    ]:
        c.check(token in rel, f"Release workflow: {label}")

    check_local_paths(c)


def verify_live(c: Checker, runner: Path) -> None:
    # VISE 0.8.0+ installs beside the runner exe in bin/; older layouts used bin/vise.
    log = runner / "bin/vise.log"
    if not log.is_file():
        log = runner / "bin/vise/vise.log"
    c.check(log.is_file(), "live: VISE log exists")
    if log.is_file():
        txt = read_text(log)
        c.check("vise_core bootstrap started" in txt or "version=0.8.0" in txt,
                "live: VISE bootstrap log present (0.8.0+ expected)")
        c.check("MoreFun entry loaded" in txt or "[MF]" in txt,
                "live: MoreFun script loaded")
        c.check("viBay store ready" in txt, "live: viBay store ready")
        c.check("phonekit.asi" in txt or "PhoneKit" in txt,
                "live: PhoneKit module loaded")
        c.check("vibay.asi" in txt or "viBay" in txt,
                "live: viBay native module loaded")
        c.check("[MF][TXN]" in txt, "live: transaction log present")
        c.check("[viBay]" in txt or "[PhoneKit]" in txt, "live: module logs present")
    phone_log = runner / "bin/mf_phonekit.log"
    if not phone_log.is_file():
        phone_log = runner / "bin/mf_phone.log"
    c.check(phone_log.is_file(), "live: PhoneKit diagnostic log exists (bin/mf_phonekit.log)")
    if phone_log.is_file():
        ptxt = read_text(phone_log)
        c.check("PhoneKit" in ptxt, "live: PhoneKit render-target log present")
    vibay_log = runner / "bin/mf_vibay.log"
    if not vibay_log.is_file():
        vibay_log = runner / "bin/mf_phone.log"
    c.check(vibay_log.is_file(), "live: viBay module diagnostic log exists (bin/mf_vibay.log)")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--runner", type=Path, default=None,
                    help="optional runner root for live log checks")
    args = ap.parse_args()
    c = Checker()
    print(f"viBay verifier - repo: {ROOT.name}")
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
