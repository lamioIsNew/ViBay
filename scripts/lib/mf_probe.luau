-- MoreFun (MF) Phase 1 read-only native probe (scripts/lib/mf_probe.luau)
--
-- SAFETY INVARIANT (Phase 1):
--   * READ-ONLY: never calls a mutating native (no give/spawn/set/deduct/notify).
--   * Every call goes through mf_native.call_readonly, which enforces the registry-first
--     contract: the name must be a registry entry with mutates == false and the call-site
--     signature must equal the entry's proven sig (examples/, lib/, or clean [ABI] SDK
--     annotation); each native invocation is pcall-wrapped.
--   * Presence-only categories (phone, weapons, properties, notifications) are
--     resolved via vise.native.resolve and NOT invoked.
--   * Logging yields across ticks so every line is emitted (see PROBE_LOG_BATCH_LIMIT).
--
-- Entry point: MFProbe.run() - MUST be called from inside vise.on_tick (the entry
-- script's one-shot tick handler calls it after probe.delay_ms).

local Config = require("mf_config")
local Native = require("mf_native")

local MFProbe = {}

-- VISE 0.3.1 `vise.log` cap: at most 16 log lines per tick per script; further calls in
-- the same tick are silently dropped (live-verified: 16 lines emitted, lines 17+ lost).
-- Keep a margin below 16 (other scripts may log in the same tick): after every 8 probe
-- log lines, yield to the next tick with vise.wait(0). Yielding inside the entry tick
-- handler coroutine - including across pcall - is live-verified to work.
local PROBE_LOG_BATCH_LIMIT = 8
local probe_log_batch_used = 0

local function yield_to_next_tick(): ()
    if type(vise) == "table" and type(vise.wait) == "function" then
        -- pcall: if yielding is unavailable/fails, keep logging instead of aborting.
        pcall(vise.wait, 0)
    end
end

local function log(msg: string): ()
    if probe_log_batch_used >= PROBE_LOG_BATCH_LIMIT then
        yield_to_next_tick()
        probe_log_batch_used = 0
    end
    Native.log_probe(msg)
    probe_log_batch_used += 1
end

-- PLAYER::_GET_PLAYER_CHARACTER_HASH (0x6BB683FC651CCE47) joaat32 persCharHash values
-- (examples/native_inspector.luau:7-9).
local PERSCHAR_JASON = 0x072B3FF4
local PERSCHAR_LUCIA = 0xD058819F

-- Formats a 16-byte ViseHandle as little-endian lo:hi hex (same style as native_inspector).
local function fmt_handle(h: any): string
    if type(h) ~= "string" or #h ~= 16 then
        return "none"
    end
    local b1, b2, b3, b4, b5, b6, b7, b8, b9, b10, b11, b12, b13, b14, b15, b16 = string.byte(h, 1, 16)
    return string.format(
        "%02X%02X%02X%02X%02X%02X%02X%02X:%02X%02X%02X%02X%02X%02X%02X%02X",
        b8, b7, b6, b5, b4, b3, b2, b1,
        b16, b15, b14, b13, b12, b11, b10, b9
    )
end

local function fmt_character(hash: any): string
    if type(hash) ~= "number" then
        return "?"
    end
    if hash == PERSCHAR_JASON then
        return "Jason"
    elseif hash == PERSCHAR_LUCIA then
        return "Lucia"
    elseif hash == 0 then
        return "None"
    end
    return string.format("Other(0x%08X)", hash)
end

-- Accepts number (i64/i32/f32 returns) or hex string (u64 returns) without erroring.
local function fmt_amount(value: any): string
    if type(value) == "number" then
        if value == math.floor(value) and math.abs(value) < 1e15 then
            return string.format("%.0f", value)
        end
        return string.format("%.2f", value)
    end
    if type(value) == "string" then
        return value
    end
    return "nil"
end

-- ---------------------------------------------------------------------------
-- Presence scan: resolve every registry candidate (no native invocation)
-- ---------------------------------------------------------------------------

local function probe_registry(state: { errors: number }): ()
    local total, summary = Native.scan_registry()
    log("registry: categories=" .. tostring(#Native.CATEGORY_ORDER) .. " candidates=" .. tostring(total))
    for _, category in ipairs(Native.CATEGORY_ORDER) do
        local s = summary[category]
        if s == nil then
            log("cat " .. tostring(category) .. ": missing")
            state.errors += 1
        else
            local line = string.format("cat %s: %d/%d resolved", category, s.resolved, s.total)
            if #s.missing > 0 then
                local parts: { string } = {}
                local shown = math.min(#s.missing, 2)
                for i = 1, shown do
                    parts[#parts + 1] = s.missing[i]
                end
                line = line .. " missing=" .. table.concat(parts, ",")
            end
            log(line)
        end
    end
end

-- ---------------------------------------------------------------------------
-- Read-only runtime probes (verified names + signatures only)
-- ---------------------------------------------------------------------------

local function probe_player(state: { errors: number }): string?
    local ok_ped, ped = Native.call_readonly("PLAYER::PLAYER_PED_ID", "->h")
    if not ok_ped or not Native.handle_valid(ped) then
        log("player: ped=invalid (" .. (if ok_ped then "bad handle" else tostring(ped)) .. ")")
        state.errors += 1
        return nil
    end

    local ok_ex, exists = Native.call_readonly("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
    local ok_idx, pidx = Native.call_readonly("PLAYER::GET_PLAYER_INDEX", "->i32")
    local ok_id, pid = Native.call_readonly("PLAYER::PLAYER_ID", "->u64")
    local ok_ped2, ped2 = Native.call_readonly("PLAYER::GET_PLAYER_PED", "i32->h", 0)
    local ok_ctrl, ctrl = Native.call_readonly("PLAYER::IS_PLAYER_CONTROL_ON", "i32->b", 0)
    local same_ped = ok_ped2 and type(ped2) == "string" and ped2 == ped

    log(
        string.format(
            "player: ped=%s exists=%s index=%s id=%s ped_match=%s control=%s",
            fmt_handle(ped),
            tostring(ok_ex and exists == true),
            if ok_idx then tostring(pidx) else "err",
            if ok_id then tostring(pid) else "err",
            tostring(same_ped == true),
            if ok_ctrl then tostring(ctrl == true) else "err"
        )
    )

    if not (ok_ex and exists == true) then
        log("ped: entity does not exist yet; reads skipped")
        state.errors += 1
        return nil
    end

    local ok_pos, x, y, z = Native.call_readonly("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
    local ok_hdg, hdg = Native.call_readonly("ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
    local ok_hp, hp = Native.call_readonly("ENTITY::GET_ENTITY_HEALTH", "h->i32", ped)
    local ok_mhp, mhp = Native.call_readonly("ENTITY::GET_ENTITY_MAX_HEALTH", "h->i32", ped)
    local ok_arm, armour = Native.call_readonly("PED::_GET_PED_TOTAL_ARMOUR", "h->f32", ped)
    local ok_wl, wanted = Native.call_readonly("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", ped)

    local pos_text = "err"
    if ok_pos and type(x) == "number" and type(y) == "number" and type(z) == "number" then
        pos_text = string.format("(%.1f,%.1f,%.1f)", x, y, z)
    end
    local hdg_text = if ok_hdg and type(hdg) == "number" then string.format("%.3f", hdg) else "err"
    local arm_text = if ok_arm and type(armour) == "number" then string.format("%.2f", armour) else "err"

    log(
        "ped: pos=" .. pos_text
        .. " hdg=" .. hdg_text
        .. " hp=" .. (if ok_hp then tostring(hp) else "err") .. "/" .. (if ok_mhp then tostring(mhp) else "err")
        .. " armour=" .. arm_text
        .. " wanted=" .. (if ok_wl then tostring(wanted) else "err")
    )

    local ok_ch, ch = Native.call_readonly("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", 0)
    local ok_sw, swap = Native.call_readonly("PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE", "->b")
    local ok_pp, partner = Native.call_readonly("PLAYER::_GET_PARTNER_PED", "->h")
    local partner_text = if ok_pp and Native.handle_valid(partner) then "present" else "none"

    log(
        "character: hash=" .. (if ok_ch and type(ch) == "number" then string.format("0x%08X", ch) else "err")
        .. "(" .. fmt_character(ch) .. ")"
        .. " swap=" .. (if ok_sw then tostring(swap == true) else "err")
        .. " partner_ped=" .. partner_text
    )

    local ok_pm, pmodel = Native.call_readonly("ENTITY::GET_ENTITY_MODEL", "h->u64", ped)
    local ok_h, hours = Native.call_readonly("CLOCK::GET_CLOCK_HOURS", "->i32")
    local ok_m, minutes = Native.call_readonly("CLOCK::GET_CLOCK_MINUTES", "->i32")
    local clock_text = "err"
    if ok_h and ok_m and type(hours) == "number" and type(minutes) == "number" then
        clock_text = string.format("%02d:%02d", hours, minutes)
    end
    log("world: clock=" .. clock_text .. " ped_model=" .. (if ok_pm then tostring(pmodel) else "err"))

    return ped
end

local function probe_vehicle(ped: string): ()
    local ok_v, veh = Native.call_readonly("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
    if not ok_v or not Native.handle_valid(veh) then
        log("vehicle: none (ped not in a vehicle)")
        return
    end

    local ok_ex, exists = Native.call_readonly("ENTITY::DOES_ENTITY_EXIST", "h->b", veh)
    if not (ok_ex and exists == true) then
        log("vehicle: handle=" .. fmt_handle(veh) .. " exists=false")
        return
    end

    local ok_type, is_veh = Native.call_readonly("ENTITY::IS_ENTITY_A_VEHICLE", "h->b", veh)
    local ok_vm, vmodel = Native.call_readonly("ENTITY::GET_ENTITY_MODEL", "h->u64", veh)
    local ok_sp, spd = Native.call_readonly("ENTITY::GET_ENTITY_SPEED", "h->f32", veh)
    local spd_text = if ok_sp and type(spd) == "number" then string.format("%.2f", spd) else "err"

    log(
        "vehicle: exists=true is_vehicle=" .. tostring(ok_type and is_veh == true)
        .. " model=" .. (if ok_vm then tostring(vmodel) else "err")
        .. " speed=" .. spd_text .. "mps"
    )

    local ok_run, running = Native.call_readonly("VEHICLE::GET_IS_VEHICLE_ENGINE_RUNNING", "h->b", veh)
    local ok_eh, eng_hp = Native.call_readonly("VEHICLE::GET_VEHICLE_ENGINE_HEALTH", "h->f32", veh)
    local ok_bh, body_hp = Native.call_readonly("VEHICLE::GET_VEHICLE_BODY_HEALTH", "h->f32", veh)
    local eh_text = if ok_eh and type(eng_hp) == "number" then string.format("%.2f", eng_hp) else "err"
    local bh_text = if ok_bh and type(body_hp) == "number" then string.format("%.2f", body_hp) else "err"

    log(
        "vehicle2: engine_running=" .. (if ok_run then tostring(running == true) else "err")
        .. " engine_hp=" .. eh_text
        .. " body_hp=" .. bh_text
    )
end

-- Read-only currency balance via INVENTORY PATHSET bucket (CURRENCY_CASH item).
local function read_balance(inv_id: number, pathset_hash: number): string
    local ok, qty = Native.call_readonly(
        "INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET",
        "i32,u32,u32->i64",
        inv_id,
        Native.CURRENCY_HASHES.CURRENCY_CASH,
        pathset_hash
    )
    if not ok then
        return "err"
    end
    return fmt_amount(qty)
end

local function probe_money(ped: string, state: { errors: number }): ()
    local ok_inv, inv_id = Native.call_readonly("INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED", "h->i32", ped)
    if not ok_inv or type(inv_id) ~= "number" or inv_id == 0 or inv_id == -1 then
        log("money: inventory_id=invalid (" .. (if ok_inv then tostring(inv_id) else "call failed") .. ")")
        state.errors += 1
        return
    end
    if not Config.probe.include_currency_reads then
        log("money: inv_id=" .. tostring(inv_id) .. " (currency reads disabled)")
        return
    end

    local wallet = read_balance(inv_id, Native.CURRENCY_HASHES.PATHSET_WALLET)
    local bank = read_balance(inv_id, Native.CURRENCY_HASHES.PATHSET_BANK)
    local stash = read_balance(inv_id, Native.CURRENCY_HASHES.PATHSET_STASH)
    log("money: inv_id=" .. tostring(inv_id) .. " wallet=" .. wallet .. " bank=" .. bank .. " stash=" .. stash)
end

-- ---------------------------------------------------------------------------
-- Public run entry (call inside vise.on_tick)
-- ---------------------------------------------------------------------------

function MFProbe.run(): boolean
    local state = { errors = 0 }
    probe_log_batch_used = 0

    local avail = Native.available()
    local ver_text = "unknown"
    local ok_v, vinfo = pcall(vise.version)
    if ok_v and type(vinfo) == "table" then
        ver_text = tostring(vinfo.version) .. " abi=" .. tostring(vinfo.abi_major) .. "." .. tostring(vinfo.abi_minor)
    end
    log("start native.available=" .. tostring(avail) .. " vise=" .. ver_text .. " read_only=true")

    if not avail then
        log("completed (skipped: natives unavailable)")
        return false
    end

    if Config.probe.include_presence_scan then
        probe_registry(state)
    end

    local ped = probe_player(state)
    if ped ~= nil then
        probe_vehicle(ped)
        probe_money(ped, state)
    else
        log("vehicle/money: skipped (no valid player ped)")
    end

    -- Presence-only categories: resolved by probe_registry, never invoked in Phase 1.
    log("phone: skipped (MOBILE::* reads unverified in VISE 0.3.1 SDK; presence only)")
    log("weapons: skipped (reads not wired/validated in Phase 1; presence only)")
    log("properties: skipped (estate getters unverified/hazard-flagged)")
    log("notifications: skipped (write-side helpers; Phase 2+ only)")

    log("completed errors=" .. tostring(state.errors))
    return state.errors == 0
end

return MFProbe
