-- MoreFun (MF) - entry script
-- Phase 1: module bootstrap + one-shot READ-ONLY native probe.
-- See docs/PHASE1_PROBE.md and docs/MF_STRUCTURE.md.
--
-- Layout note: VISE 0.3.1 `require("name")` resolves strictly inside
-- `scripts/lib/<name>.luau` (SDK: "Sandboxed module loader resolving strictly inside
-- scripts/lib/<module_name>.luau"; path traversal is rejected), so MF modules live in
-- `scripts/lib/mf_*.luau` instead of the vision's `scripts/MoreFun/` folder.
-- This file stays at the scripts/ top level because only top-level *.luau auto-load.
--
-- Logging note: VISE's vise.log caps each call at 256 bytes. Before mf_config is loaded
-- the entry uses EARLY_LOG_LIMIT (220, <= hard ceiling 240); once mf_config is loaded it
-- adopts the clamped Config.log.max_bytes (<= 240, same clamp as MFNative) so the entry
-- and library log caps stay in sync. All truncation is UTF-8-code-point safe.

local LOG_LIMIT_CEILING = 240
local EARLY_LOG_LIMIT = 220 -- conservative fallback used only before mf_config is available

local log_limit = EARLY_LOG_LIMIT

local function clamp_log_limit(value: any): number
    if type(value) ~= "number" then
        return LOG_LIMIT_CEILING
    end
    local limit = math.floor(value)
    if limit > LOG_LIMIT_CEILING then
        return LOG_LIMIT_CEILING
    end
    if limit < 16 then
        return 16
    end
    return limit
end

-- Returns the longest prefix of `text` of at most `max_bytes` bytes that does not split
-- a UTF-8 code point (backs off over continuation bytes 0x80-0xBF).
local function utf8_safe_prefix(text: string, max_bytes: number): string
    if max_bytes <= 0 then
        return ""
    end
    if #text <= max_bytes then
        return text
    end
    local cut = max_bytes
    while cut > 0 do
        local next_byte = string.byte(text, cut + 1)
        if next_byte == nil or next_byte < 0x80 or next_byte > 0xBF then
            break
        end
        cut -= 1
    end
    if cut <= 0 then
        return ""
    end
    return string.sub(text, 1, cut)
end

local function raw_log(msg: any): ()
    local line = "[MF] " .. tostring(msg)
    local limit = math.min(log_limit, LOG_LIMIT_CEILING)
    if #line > limit then
        if limit <= 3 then
            line = utf8_safe_prefix(line, limit)
        else
            line = utf8_safe_prefix(line, limit - 3) .. "..."
        end
    end
    vise.log(line)
end

local function safe_require(thunk: () -> any, name: string): any?
    local ok, mod = pcall(thunk)
    if not ok then
        raw_log("[ERR] require('" .. name .. "') failed: " .. tostring(mod))
        return nil
    end
    return mod
end

raw_log("MoreFun entry loaded")
raw_log("MoreFun script loaded successfully")

local MFConfig = safe_require(function() return require("mf_config") end, "mf_config")
if type(MFConfig) == "table" and type(MFConfig.log) == "table" then
    log_limit = clamp_log_limit(MFConfig.log.max_bytes)
end

local MFNative = safe_require(function() return require("mf_native") end, "mf_native")
local MFProbe = safe_require(function() return require("mf_probe") end, "mf_probe")
local MFEconomy = safe_require(function() return require("mf_economy") end, "mf_economy")
local MFInternet = safe_require(function() return require("mf_catalog") end, "mf_catalog")
local MFStore = safe_require(function() return require("mf_store") end, "mf_store")
local MFUi = safe_require(function() return require("mf_ui") end, "mf_ui")

local function mf_log(msg: any): ()
    if type(MFNative) == "table" and type(MFNative.log) == "function" then
        MFNative.log(msg)
    else
        raw_log(msg)
    end
end

local function module_state(mod: any): string
    return if mod ~= nil then "ok" else "FAIL"
end

mf_log(
    "modules: config=" .. module_state(MFConfig)
    .. " native=" .. module_state(MFNative)
    .. " probe=" .. module_state(MFProbe)
    .. " economy=" .. module_state(MFEconomy)
    .. " catalog=" .. module_state(MFInternet)
    .. " store=" .. module_state(MFStore)
    .. " ui=" .. module_state(MFUi)
)

local store_ok = false
if type(MFStore) == "table" and type(MFStore.init) == "function"
    and type(MFConfig) == "table" and type(MFConfig.store) == "table"
    and type(MFConfig.catalog) == "table" and type(MFConfig.modules) == "table"
    and type(MFConfig.modules.vehicles) == "table" and MFConfig.modules.vehicles.enabled == true
    and type(MFConfig.modules.economy) == "table" and MFConfig.modules.economy.enabled == true
    and type(MFEconomy) == "table" and type(MFEconomy.get_balance) == "function" then
    local ok_init, err_init = pcall(MFStore.init, MFConfig, MFNative, MFEconomy, MFInternet)
    if ok_init then
        store_ok = true
    else
        mf_log("[ERR] viBay store init failed: " .. tostring(err_init))
    end
else
    mf_log("viBay store disabled (missing modules or flags off)")
end

local ui_ok = false
if store_ok and type(MFUi) == "table" and type(MFUi.init) == "function" then
    local ok_init, err_init = pcall(MFUi.init, MFConfig, MFStore, MFNative)
    if ok_init then
        ui_ok = true
    else
        mf_log("[ERR] viBay UI init failed: " .. tostring(err_init))
    end
else
    mf_log("viBay UI disabled (store not ready or module missing)")
end

-- Classify probe readiness without indexing nil / non-table modules.
local probe_state_label = "ready"
local probe_reason = ""

if type(MFConfig) ~= "table" then
    probe_state_label = "invalid"
    probe_reason = "mf_config missing or not a table"
elseif type(MFConfig.probe) ~= "table" then
    probe_state_label = "invalid"
    probe_reason = "mf_config.probe missing or not a table"
elseif MFConfig.probe.enabled ~= true then
    probe_state_label = "disabled"
    probe_reason = "probe.enabled is not true"
elseif type(MFProbe) ~= "table" or type(MFProbe.run) ~= "function" then
    probe_state_label = "invalid"
    probe_reason = "mf_probe missing or MFProbe.run unavailable"
end

if probe_state_label ~= "ready" then
    if probe_state_label == "disabled" then
        mf_log("probe disabled by config (" .. probe_reason .. ")")
    else
        mf_log("probe not armed: invalid module (" .. probe_reason .. ")")
    end
    return
end

local delay_ms = MFConfig.probe.delay_ms
if type(delay_ms) ~= "number" then
    delay_ms = 1000
end
if delay_ms < 0 then
    delay_ms = 0
end
local delay_s = delay_ms / 1000.0

-- One-shot probe state: "waiting" -> "done". The tick handler stays registered
-- (VISE has no unregister API) and returns immediately once the probe has run.
local armed = true
local elapsed_s = 0.0

vise.on_tick(function(dt: number)
    if store_ok then
        local ok_tick, err_tick = pcall(MFStore.tick, dt)
        if not ok_tick then
            store_ok = false
            mf_log("[ERR] store tick failed: " .. tostring(err_tick))
        end
    end
    if ui_ok then
        local ok_ui, err_ui = pcall(MFUi.tick, dt)
        if not ok_ui then
            ui_ok = false
            mf_log("[ERR] UI tick failed: " .. tostring(err_ui))
        end
    end
    if not armed then
        return
    end

    -- Clamp dt like examples/chaos_guns.luau; fall back to 60 Hz when dt is 0.
    local step = if type(dt) == "number" and dt > 0.0 then dt else (1.0 / 60.0)
    if step < 0.001 then
        step = 0.001
    elseif step > 0.25 then
        step = 0.25
    end
    elapsed_s += step
    if elapsed_s < delay_s then
        return
    end

    -- Mark done BEFORE running so a repeated tick can never re-run the probe.
    armed = false
    local ok, err = pcall(MFProbe.run)
    if not ok then
        mf_log("[PROBE] fatal: " .. tostring(err))
        mf_log("[PROBE] completed (fatal)")
    end
end)

mf_log(string.format("probe armed (delay=%dms, read_only=true)", math.floor(delay_ms)))
