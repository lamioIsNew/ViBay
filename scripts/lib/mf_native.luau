-- MoreFun (MF) native registry & safe-call wrapper (scripts/lib/mf_native.luau)
--
-- Purpose:
--   * Declarative catalog of native candidates grouped by capability category (8 categories).
--   * Safe wrappers: resolve(name), is_present(name), handle_valid(h), call(name, sig, ...),
--     find(name), call_readonly(name, sig, ...) (registry-first read-only guard).
--   * Every live call is pcall-wrapped and must run INSIDE vise.on_tick.
--
-- Signature policy (Phase 1, GTA VI 1.0.2.1 / VISE 0.3.1):
--   entry.sig      = call-ready signature. Only set when the exact name+sig pair is:
--                    (a) used in VISE examples/ or lib/ (source line recorded in `src`), or
--                    (b) a clean [ABI] annotation in sdk/luau/vise.d.luau.
--                    NEVER guessed.
--   entry.sdk_sig  = SDK ABI signature that is hazard-flagged ([HIGH]/[MEDIUM]/[CRITICAL]).
--                    Recorded for later review only; entry.sig stays nil (presence-only).
--   entry.sig=nil  = presence-only candidate (resolved via vise.native.resolve, never called).
--   entry.mutates  = true if the native changes game state. Phase 1 probe NEVER calls these.
--
-- Registry-first contract: the probe calls ONLY MFNative.call_readonly(name, sig, ...), which
-- refuses any native that is not a registry entry, is flagged mutates == true, or whose call
-- site signature differs from the registry entry's verified sig.
--
-- Lua/Luau note: VISE Luau has NO default parameter values; do not use `param: T = value`
-- in function signatures. All constructors below take explicit args (or nil) and normalize.
--
-- `INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET` note: lib/vise_helpers.luau:1158 uses
-- "i32,u32,u32->i64" (returns a Lua number) while sdk L1707 flags "i32,u32,u32->u64" [HIGH].
-- Registry records the lib-proven numeric variant; probe treats the result defensively.
-- `ENTITY::GET_ENTITY_MAX_HEALTH`: example uses "h->i32" while SDK L757 flags "h,b->i32"
-- [MEDIUM] (unused_trailing_params); example-proven form is used.

local Config = require("mf_config")

export type NativeEntry = {
    name: string,
    sig: string?,
    src: string?,
    sdk_sig: string?,
    hazard: string?,
    mutates: boolean,
    note: string?,
}

local MFNative = {}

-- ---------------------------------------------------------------------------
-- 1. Logging (256-byte vise.log cap; prefix + message capped at <= 240 bytes)
--    Config.log.max_bytes is clamped to [16, 240]; truncation never splits a UTF-8 code point.
-- ---------------------------------------------------------------------------

local LOG_LIMIT_CEILING = 240
local LOG_LIMIT_FLOOR = 16

local function clamp_log_limit(value: any): number
    if type(value) ~= "number" then
        return LOG_LIMIT_CEILING
    end
    local limit = math.floor(value)
    if limit > LOG_LIMIT_CEILING then
        return LOG_LIMIT_CEILING
    end
    if limit < LOG_LIMIT_FLOOR then
        return LOG_LIMIT_FLOOR
    end
    return limit
end

-- Returns the longest prefix of `text` of at most `max_bytes` bytes that does not end
-- in the middle of a UTF-8 sequence (backs off over continuation bytes 0x80-0xBF).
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

local function fit_log_line(prefix: string, msg: any): string
    -- Hard ceiling 240 B (VISE cap is 256 B); see also the matching clamp in morefun.luau.
    local limit = math.min(clamp_log_limit(Config.log.max_bytes), LOG_LIMIT_CEILING)
    local line = prefix .. " " .. tostring(msg)
    if #line <= limit then
        return line
    end
    if limit <= 3 then
        return utf8_safe_prefix(line, limit)
    end
    return utf8_safe_prefix(line, limit - 3) .. "..."
end

function MFNative.log(msg: any): ()
    vise.log(fit_log_line(Config.log.prefix, msg))
end

function MFNative.log_probe(msg: any): ()
    vise.log(fit_log_line(Config.log.probe_prefix, msg))
end

function MFNative.log_txn(msg: any): ()
    local prefix = (type(Config.log) == "table" and Config.log.txn_prefix) or "[MF][TXN]"
    vise.log(fit_log_line(prefix, msg))
end

-- ---------------------------------------------------------------------------
-- 2. Safe native wrappers
-- ---------------------------------------------------------------------------

function MFNative.available(): boolean
    if type(vise) ~= "table" or type(vise.native) ~= "table" or type(vise.native.available) ~= "function" then
        return false
    end
    local ok, res = pcall(vise.native.available)
    return ok and res == true
end

function MFNative.handle_valid(handle: any): boolean
    if type(vise) ~= "table" or type(vise.native) ~= "table" or type(vise.native.handle_valid) ~= "function" then
        return false
    end
    local ok, res = pcall(vise.native.handle_valid, handle)
    return ok and res == true
end

-- Resolves a canonical native name to its uppercase hex hash, or nil.
-- Uses pcall so a bad name / offline host never raises.
function MFNative.resolve(name: string): string?
    if type(name) ~= "string" or name == "" then
        return nil
    end
    if type(vise) ~= "table" or type(vise.native) ~= "table" or type(vise.native.resolve) ~= "function" then
        return nil
    end
    local ok, hash = pcall(vise.native.resolve, name)
    if ok and type(hash) == "string" and hash ~= "" then
        return hash
    end
    return nil
end

-- Convenience alias: true when `name` resolves on the active profile.
function MFNative.is_present(name: string): boolean
    return MFNative.resolve(name) ~= nil
end

-- Calls a native with an explicitly verified signature.
-- MUST only be invoked from vise.on_tick callbacks.
-- Returns (ok, a, b, c) - up to 3 return values (enough for all Phase 1 reads).
function MFNative.call(name: string, sig: string?, ...): (boolean, any, any, any)
    if type(sig) ~= "string" or sig == "" then
        MFNative.log("[WARN] call refused (no verified sig): " .. tostring(name))
        return false, "unverified signature"
    end
    if not MFNative.available() then
        return false, "natives unavailable"
    end
    if MFNative.resolve(name) == nil then
        if Config.debug then
            MFNative.log("[WARN] unresolved native: " .. tostring(name))
        end
        return false, "unresolved"
    end
    local ok, a, b, c = pcall(vise.native.call, name, sig, ...)
    if not ok then
        local err = tostring(a)
        if #err > 120 then
            err = string.sub(err, 1, 117) .. "..."
        end
        MFNative.log("[WARN] " .. tostring(name) .. " err: " .. err)
        return false, a
    end
    return true, a, b, c
end

-- ---------------------------------------------------------------------------
-- 3. Registry constructors
-- ---------------------------------------------------------------------------

-- Read-only candidate with optional verified signature (no default params in Luau!).
local function ro(name: string, sig: string?, src: string?, note: string?): NativeEntry
    return { name = name, sig = sig, src = src, mutates = false, note = note }
end

-- Mutating candidate (registry/documentation only; NEVER called by the Phase 1 probe).
local function mut(name: string, sig: string?, src: string?, note: string?): NativeEntry
    return { name = name, sig = sig, src = src, mutates = true, note = note }
end

-- Presence-only candidate whose SDK ABI signature is hazard-flagged.
local function haz(name: string, sdk_sig: string, hazard: string, mutates: boolean?, note: string?): NativeEntry
    return {
        name = name,
        sig = nil,
        sdk_sig = sdk_sig,
        hazard = hazard,
        mutates = mutates == true,
        note = note or "presence-only: SDK ABI sig hazard-flagged",
    }
end

-- ---------------------------------------------------------------------------
-- 4. Native candidate registry (verified against profiles/natives.1.0.2.1.json)
--    8 categories, 255 candidates: 75 call-ready sig, 32 SDK-hazard, 148 presence-only.
-- ---------------------------------------------------------------------------

MFNative.CATEGORY_ORDER = {
    "core",
    "player",
    "money",
    "phone",
    "weapons",
    "vehicles",
    "properties",
    "notifications",
}

MFNative.REGISTRY = {
    -- ======================= CORE (world / entity / clock reads) =======================
    -- Shared read primitives the probe calls directly (registry-first: every probe call
    -- must be a non-mutating registry entry with a matching verified sig).
    core = {
        ro("ENTITY::DOES_ENTITY_EXIST", "h->b", "examples/gravity_sandbox.luau:176"),
        ro("ENTITY::GET_ENTITY_COORDS", "h,b->v3", "examples/chaos_guns.luau:89"),
        ro("ENTITY::GET_ENTITY_HEADING", "h->f32", "examples/native_inspector.luau:271"),
        ro("ENTITY::GET_ENTITY_HEALTH", "h->i32", "examples/ped_companions.luau:450"),
        ro(
            "ENTITY::GET_ENTITY_MAX_HEALTH",
            "h->i32",
            "examples/ped_companions.luau:456",
            "example-proven h->i32; SDK L757 flags h,b->i32 [MEDIUM]"
        ),
        ro("ENTITY::GET_ENTITY_MODEL", "h->u64", "examples/native_inspector.luau:277"),
        ro("ENTITY::GET_ENTITY_SPEED", "h->f32", "examples/native_inspector.luau:288"),
        ro("ENTITY::IS_ENTITY_A_VEHICLE", "h->b", "lib/vehicle_helpers.luau:130"),
        ro("PED::_GET_PED_TOTAL_ARMOUR", "h->f32", "lib/vise_helpers.luau:525"),
        ro("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", "examples/chaos_guns.luau:104"),
        ro("CLOCK::GET_CLOCK_HOURS", "->i32", "examples/custom_hud_example.luau:65"),
        ro("CLOCK::GET_CLOCK_MINUTES", "->i32", "examples/custom_hud_example.luau:66"),
    },

    -- ======================= PLAYER =======================
    player = {
        ro("PLAYER::PLAYER_PED_ID", "->h", "examples/chaos_guns.luau:67"),
        ro("PLAYER::PLAYER_ID", "->u64", "sdk ABI L4487"),
        ro("PLAYER::GET_PLAYER_PED", "i32->h", "examples/gravity_sandbox.luau:164"),
        ro("PLAYER::GET_PLAYER_INDEX", "->i32", "examples/ped_companions.luau:163"),
        ro("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", "examples/native_inspector.luau:255"),
        ro("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", "lib/vise_helpers.luau:463"),
        mut("PLAYER::SET_PLAYER_WANTED_LEVEL", "h,i32->", "lib/vise_helpers.luau:454"),
        ro("PLAYER::IS_PLAYER_CONTROL_ON", "i32->b", "lib/prompt_helpers.luau:140"),
        ro("PLAYER::IS_PLAYER_PLAYING"),
        ro("PLAYER::_GET_CURRENT_PLAYER_ID"),
        ro("PLAYER::_GET_PARTNER_PED", "->h", "examples/protagonist_switcher.luau:118"),
        ro("PLAYER::_GET_PARTNER_PLAYER_CHARACTER_HASH", "->u32", "examples/protagonist_switcher.luau:166"),
        ro("PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE", "->b", "examples/protagonist_switcher.luau:197"),
        ro("PLAYER::_IS_PROTAGONIST_PED_READY_FOR_SWITCH", "h->b", "examples/protagonist_switcher.luau:178"),
        ro("PLAYER::_GET_PLAYER_ID_FROM_PED"),
        ro("PLAYER::GET_MAX_WANTED_LEVEL"),
        ro("PLAYER::_IS_WANTED_LEVEL_DISABLED"),
        ro("PLAYER::_GET_PLAYER_IDEAL_AIM_TARGET"),
        ro("PLAYER::_HAS_PLAYER_STORED_CURRENT_VEHICLE"),
        ro("PLAYER::_GET_STORED_INTERACTION_ENTITY"),
        mut("PLAYER::SET_POLICE_IGNORE_PLAYER", "h,b->", "examples/ped_companions.luau:188"),
        mut("PLAYER::CLEAR_PLAYER_WANTED_LEVEL", "h->", "lib/vise_helpers.luau:475"),
        mut("PLAYER::SET_MAX_WANTED_LEVEL", "i32->", "examples/vise_trainer.luau:99"),
        mut("PLAYER::_SET_EXPLOSIVE_AMMO_CHEAT", "u32,b->", "lib/vise_helpers.luau:1133"),
        mut("PLAYER::_SET_FORCE_PLAYER_CHEAT_FLAG", "u32,b->", "lib/vise_helpers.luau:1144"),
        ro("PLAYER::IS_PLAYER_WANTED_LEVEL_GREATER"),
        ro("PLAYER::GET_TIME_SINCE_PLAYER_HIT_PED"),
    },

    -- ======================= MONEY =======================
    -- GTA V's MONEY:: namespace is gone in 1.0.2.1; currency lives in the
    -- INVENTORY PATHSET buckets (lib/vise_helpers.luau:1031-1036, 1171-1175).
    money = {
        ro("INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED", "h->i32", "lib/vise_helpers.luau:1070"),
        ro(
            "INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET",
            "i32,u32,u32->i64",
            "lib/vise_helpers.luau:1158",
            "cash PATHGET; SDK L1707 flags u64 return [HIGH]"
        ),
        haz("INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_WITH_ITEMID", "i32,u32,b->u64", "HIGH"),
        haz("INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_WITH_GUID", "i32,u64,b->u64", "HIGH"),
        haz("INVENTORY::_INVENTORY_GET_ITEM_DATA_WITH_GUID", "i32,u64->u64", "HIGH"),
        mut("INVENTORY::_INVENTORY_SPEND_ITEM"),
        mut("INVENTORY::_INVENTORY_SELL_ITEM"),
        mut("INVENTORY::_INVENTORY_COMMIT_BUY_AWARD"),
        mut("INVENTORY::_INVENTORY_COMMIT_ITEMS"),
        mut("INVENTORY::_INVENTORY_COMMIT_ITEM_CHANGE"),
        mut("INVENTORY::_INVENTORY_COMMIT_ITEM_REQUEST"),
        mut("INVENTORY::_INVENTORY_SET_TRANSACTION_INFO"),
        mut("INVENTORY::_INVENTORY_SET_TRANSACTION_ITEM_COLLECTION_INFO"),
        mut("INVENTORY::_INVENTORY_TRANSFER_ITEM", "i32,i32,u64,u64,u64,i32,u64->b", "sdk ABI L1736"),
        ro("INVENTORY::INVENTORY_IS_PLAYER_INVENTORY_MIRRORING_TRANSACTIONS"),
        ro("INVENTORY::_MIRRORED_INVENTORY_HAS_PENDING_TRANSACTION"),
        ro("INVENTORY::_INVENTORY_GET_ALL_ITEM_DATA_WITH_ITEMID", "i32,i32->u64", "sdk ABI L1689"),
        ro("INVENTORY::_INVENTORY_GET_INVENTORY_IS_VALID"),
        ro("INVENTORY::_INVENTORY_GET_CHARACTER_INVENTORY_ID"),
        ro("INVENTORY::_INVENTORY_LOOKUP_ITEMS_ASYNC", "i32,u64,b,b,u64,i32->u64", "sdk ABI L1725"),
        mut("INVENTORY::_ADD_INVENTORY_ITEM_TO_PED", "h,i32,u64,i32->u64", "sdk ABI L1662"),
        ro("PED::GET_PED_MONEY", nil, nil, "legacy; likely unused in 1.0.2.1"),
        mut("PED::SET_PED_MONEY"),
        haz("STATS::_STAT_LOG_MONEY_EARNED", "u32,u64->", "HIGH", true),
        mut("STATS::_STAT_LOG_MONEY_FROM_SALE"),
        haz("STATS::_STAT_PAID_IN_CASH", "u32,u64->", "HIGH", true),
        haz("STATS::_STAT_PAID_VALUE", "u32,u64->", "HIGH", true),
        haz("STATS::_STAT_PAID_FOR_ITEM", "u32,u64,i32->", "HIGH", true),
        ro("STATS::STAT_ID_GET_INT"),
        ro("STATS::STAT_ID_GET_FLOAT"),
        ro("STATS::STAT_ID_IS_VALID"),
        ro("ITEMDATABASE::_ITEMDATABASE_GET_ITEM_SHOP_COST"),
        ro("ITEMDATABASE::_ITEMDATABASE_FILLOUT_BUY_AWARD_ACQUIRE_COSTS"),
        ro("ITEMDATABASE::ITEMDATABASE_IS_BUYABLE_AWARD_VALID"),
        ro("ITEMDATABASE::_ITEMDATABASE_GET_ITEM_PRICE_MODIFIERS"),
        ro("ITEMDATABASE::_ITEMDATABASE_GET_AWARD_PRICE_MODIFIERS"),
        ro("ITEMDATABASE::_ITEMDATABASE_GET_ITEM_SHOP_MODIFIER_INFO"),
        ro("ITEMDATABASE::_ITEMDATABASE_FILLOUT_BUY_AWARD_UI_DATA"),
        ro("ITEMDATABASE::_ITEMDATABASE_GET_ITEM_SHOP_OVERRIDES_COUNT"),
        ro("MISC::_ON_SHOP_MENU_TOGGLED"),
    },

    -- ======================= PHONE =======================
    -- VISE 0.3.1 SDK has NO verified callable signatures for phone-state reads
    -- (only hazard-flagged SDK annotations). Presence-only in Phase 1.
    phone = {
        ro("MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE"),
        ro("MOBILE::_GET_MOBILE_PHONE_STATE_FOR_PED"),
        ro("MOBILE::_GET_PLAYER_MOBILE_PHONE_MODE"),
        ro("MOBILE::_CAN_PED_USE_MOBILE_PHONE"),
        ro("MOBILE::_CAN_PED_ENTER_MOBILE_PHONE_STATE"),
        ro("MOBILE::_CAN_PED_USE_PHONE_WHILE_HOLDING_ITEM"),
        ro("MOBILE::_CAN_PED_USE_PHONE_CAMERA"),
        ro("MOBILE::_CAN_PED_START_CELL_CAM"),
        haz("MOBILE::_GET_MOBILE_PHONE_MODEL_FOR_PED", "h->u64", "HIGH", false),
        haz("MOBILE::_CREATE_MOBILE_PHONE_FOR_PED", "h,_,i32,f32,b,u64,b->", "MEDIUM", true),
        mut("MOBILE::_CREATE_MOBILE_PHONE_FOR_PED_WITH_PARAMS"),
        mut("MOBILE::_DESTROY_MOBILE_PHONE_FOR_PED"),
        mut("MOBILE::_SET_MOBILE_PHONE_STATE_FOR_PED"),
        mut("MOBILE::_SET_MOBILE_PHONE_TASK_STATE_FOR_PED"),
        mut("MOBILE::_SET_PLAYER_MOBILE_PHONE_MODE"),
        ro("MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED"),
        ro("MOBILE::_GET_MOBILE_PHONE_ITEM_INTERACTION_FOR_STATE"),
        ro("MOBILE::_GET_MOBILE_PHONE_FILTER_COUNT"),
        mut("MOBILE::_START_CELL_CAM_FOR_PED"),
        mut("MOBILE::_EXIT_CELL_CAM_FOR_PED"),
        mut("MOBILE::_SET_ITEM_INTERACTION_MOBILE_PHONE_FLAG"),
        ro("MOBILE::_GET_CELL_CAM_FILTER_INDEX"),
        ro("MOBILE::_GET_CELL_CAM_LENS_INDEX"),
        ro("MOBILE::_GET_CELL_CAM_NUM_FILTERS"),
        ro("MOBILE::_GET_CELL_CAM_NUM_LENSES"),
        mut("MOBILE::_CYCLE_CELL_CAM_FILTER_FOR_PED"),
        mut("MOBILE::_SELECT_NEXT_CELL_CAM_LENS_FOR_PED"),
        mut("MOBILE::_SELECT_PREVIOUS_CELL_CAM_LENS_FOR_PED"),
        mut("MOBILE::_CLEAR_MOBILE_PHONE_FILTER_FOR_PED"),
        mut("MOBILE::_SET_MOBILE_PHONE_FILTER_FOR_PED"),
        ro("PED::IS_PED_RUNNING_MOBILE_PHONE_TASK"),
    },

    -- ======================= WEAPONS =======================
    -- NOTE: GTA V's WEAPON::GIVE_WEAPON_TO_PED is absent from the 1.0.2.1 catalog.
    -- Closest 1.0.2.1 candidates are listed first (all presence-only until verified).
    weapons = {
        mut("WEAPON::GIVE_LOADOUT_TO_PED"),
        mut("WEAPON::_GIVE_WEAPON_COLLECTION_TO_PED"),
        mut("WEAPON::_GIVE_WEAPON_TO_PED_WITH_OPTIONS"),
        mut("WEAPON::_CREATE_WEAPON_OBJECT_ASYNC"),
        ro("WEAPON::GET_CURRENT_PED_WEAPON"),
        ro("WEAPON::GET_SELECTED_PED_WEAPON"),
        ro("WEAPON::HAS_PED_GOT_WEAPON"),
        mut("WEAPON::SET_CURRENT_PED_WEAPON"),
        mut("WEAPON::SET_CURRENT_PED_WEAPON_BY_GUID"),
        mut("WEAPON::SET_PED_AMMO_BY_TYPE"),
        mut("WEAPON::SET_PED_INFINITE_AMMO"),
        mut("WEAPON::_SET_PED_INFINITE_AMMO_ALL", "h,b->", "lib/vise_helpers.luau:1052"),
        mut("WEAPON::_SET_PED_INFINITE_AMMO_CLIP", "h,b->", "lib/vise_helpers.luau:1061"),
        ro("WEAPON::_GET_CARRIED_WEAPONS", "h->u64", "sdk ABI L6947"),
        ro("WEAPON::_GET_CURRENT_PED_WEAPON_GUID", "h,u64->b", "sdk ABI L6952"),
        ro("WEAPON::_GET_WIELDED_PED_WEAPON"),
        ro("WEAPON::_GET_PED_EQUIPPED_WEAPON_GUID"),
        ro("WEAPON::_GET_PED_HAS_SPACE_FOR_WEAPON_GUID"),
        ro("WEAPON::_GET_DEFAULT_AMMO_TYPE_FOR_WEAPON"),
        ro("WEAPON::_GET_DEFAULT_AMMO_ITEM_FOR_WEAPON"),
        ro("WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON"),
        ro("WEAPON::GET_PED_WEAPONTYPE_IN_SLOT"),
        ro("WEAPON::GET_WEAPONTYPE_GROUP"),
        ro("WEAPON::GET_WEAPON_OBJECT_FROM_PED"),
        ro("WEAPON::_GET_WEAPONTYPE_OF_PED_WEAPON_GUID"),
        ro("WEAPON::_GET_WEAPON_CATEGORY_FROM_GUID"),
        ro("WEAPON::_GET_BEST_PED_WEAPON_IN_INVENTORY"),
        ro("WEAPON::_GET_HAS_PED_GOT_WEAPON"),
        ro("WEAPON::_HAS_WEAPON_ASSETS_LOADED_FOR_PED"),
        mut("WEAPON::_REMOVE_ALL_PED_WEAPONS_OF_CATEGORY"),
        mut("WEAPON::_REMOVE_PED_WEAPONS_OF_TYPE"),
        mut("WEAPON::_REMOVE_ALL_PED_AMMO"),
        mut("WEAPON::REMOVE_ALL_PROJECTILES_OF_TYPE"),
        mut("WEAPON::SET_PED_DROPS_WEAPONS_WHEN_DEAD"),
    },

    -- ======================= VEHICLES =======================
    -- NOTE: GTA V's VEHICLE::CREATE_VEHICLE is absent from the 1.0.2.1 catalog.
    -- 1.0.2.1 replacement path (_CREATE_VEHICLE_FROM_SETUP_ASYNC etc.) is Phase 2 work.
    vehicles = {
        mut("VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC", nil, nil, "Phase 2 spawn candidate; sig unverified"),
        mut("VEHICLE::_CREATE_TRAIN_ASYNC"),
        mut("VEHICLE::DELETE_VEHICLE"),
        ro("VEHICLE::GET_VEHICLE_MODEL_VALUE"),
        ro("VEHICLE::GET_VEHICLE_CLASS"),
        ro("VEHICLE::GET_VEHICLE_CLASS_FROM_NAME", "u64->u32", "sdk ABI L6171"),
        ro("VEHICLE::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL", "u64->u32", "sdk ABI L6147"),
        ro("VEHICLE::GET_MAKE_NAME_FROM_VEHICLE_MODEL", "u64->u64", "sdk ABI L6159"),
        haz("VEHICLE::GET_VEHICLE_MODEL_NUMBER_OF_SEATS", "u64->i32", "HIGH"),
        ro("VEHICLE::IS_THIS_MODEL_A_CAR", "u64->b", "sdk ABI L6202"),
        ro("VEHICLE::IS_THIS_MODEL_A_BIKE"),
        ro("VEHICLE::IS_THIS_MODEL_A_BOAT"),
        ro("VEHICLE::IS_THIS_MODEL_A_HELI"),
        ro("VEHICLE::IS_THIS_MODEL_A_PLANE"),
        ro("VEHICLE::IS_THIS_MODEL_A_BICYCLE"),
        ro("VEHICLE::IS_THIS_MODEL_A_QUADBIKE"),
        ro("VEHICLE::IS_THIS_MODEL_A_TRAIN"),
        haz("VEHICLE::IS_VEHICLE_MODEL", "h,u64->b", "HIGH"),
        mut("VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY", "h,b,i32,b->b", "examples/leonida_tour.luau:386"),
        mut("VEHICLE::SET_VEHICLE_ENGINE_ON", "h,b,b,b->", "examples/stunt_vehicle_plus.luau:216"),
        mut("VEHICLE::SET_VEHICLE_DOORS_LOCKED", "h,i32->", "lib/vise_helpers.luau:1006"),
        mut("VEHICLE::_SET_VEHICLE_DOORS_LOCKED_FOR_PED", "h,h,b->", "lib/vise_helpers.luau:1016"),
        mut("VEHICLE::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER"),
        mut("VEHICLE::SET_VEHICLE_IS_STOLEN"),
        ro("VEHICLE::GET_IS_VEHICLE_ENGINE_RUNNING", "h->b", "lib/vehicle_helpers.luau:217"),
        ro("VEHICLE::GET_VEHICLE_ENGINE_HEALTH", "h->f32", "examples/vehicle_sandbox.luau:201"),
        ro("VEHICLE::GET_VEHICLE_BODY_HEALTH", "h->f32", "examples/vehicle_telemetry.luau:300"),
        ro("VEHICLE::GET_VEHICLE_PETROL_TANK_HEALTH", "h->f32", "examples/vehicle_telemetry.luau:305"),
        ro("VEHICLE::GET_VEHICLE_DIRT_LEVEL", "h->f32", "examples/vehicle_telemetry.luau:310"),
        ro("VEHICLE::IS_VEHICLE_ON_ALL_WHEELS", "h->b", "examples/stunt_vehicle_plus.luau:174"),
        mut("VEHICLE::SET_VEHICLE_FIXED", "h->", "lib/vehicle_helpers.luau:318"),
        ro("VEHICLE::_GET_ALL_STORED_VEHICLE_STATES"),
        mut("VEHICLE::_ADD_VEHICLE_TO_STORED_VEHICLES"),
        mut("VEHICLE::_ADD_VEHICLE_TO_STORED_STATES"),
        mut("VEHICLE::_STORE_VEHICLE_STATE"),
        ro("VEHICLE::_GET_STORED_VEHICLE_STATE_DETAILED"),
        mut("VEHICLE::_SET_DETAILED_STORED_VEHICLE_STATE"),
        ro("VEHICLE::_GET_SHOP_VEHICLE_PRESETS"),
        ro("VEHICLE::_GET_PURCHASABLE_PAINT_RGB"),
        ro("VEHICLE::GET_VEHICLE_ESTIMATED_MAX_SPEED", "h->f32", "examples/vehicle_sandbox.luau:196"),
        ro("VEHICLE::GET_VEHICLE_PLATE_TYPE", "h->i32", "examples/vehicle_telemetry.luau:325"),
        mut("VEHICLE::SET_VEHICLE_MODEL_IS_SUPPRESSED"),
    },

    -- ======================= PROPERTIES / ASSETS =======================
    -- 1.0.2.1 exposes real-estate/estate data under MISC::_*ESTATE* (incomplete SDK names).
    properties = {
        ro("MISC::_GET_ALL_ESTATES", "i32,b->u64", "sdk ABI L2300"),
        ro("MISC::_GET_REAL_ESTATE_HASHES", "->u64", "sdk ABI L2482"),
        haz("MISC::_GET_REAL_ESTATE_ENTRIES", "u32->h", "CRITICAL"),
        haz("MISC::_GET_REAL_ESTATE_LOTS", "u32->h", "CRITICAL"),
        haz("MISC::_GET_REAL_ESTATE_ACTIVATION_HASHES", "u32->xmm16", "CRITICAL"),
        ro("MISC::_GET_CURRENT_OWNED_ESTATES", "->u64", "sdk ABI L2343"),
        ro("MISC::_GET_CURRENT_OWNED_ESTATES_FOR_CHARACTER", "u32->u64", "sdk ABI L2344"),
        ro("MISC::_GET_ALL_OWNED_ESTATE_ITEMS", "->u64", "sdk ABI L2303"),
        ro("MISC::_GET_OWNED_ESTATE_HASHES_FOR_CHARACTER", "i32,u32,b->u64", "sdk ABI L2461"),
        ro("MISC::_GET_OWNED_ESTATE_LOTS_FOR_CHARACTER", "i32,u32,b->u64", "sdk ABI L2462"),
        ro("MISC::_GET_ESTATE_OWNER_CHARACTERS", "u32->u64", "sdk ABI L2382"),
        ro("MISC::_GET_ESTATE_ENTITY_DATA", "u32->u64", "sdk ABI L2378"),
        haz("MISC::_GET_ESTATE_GUID", "u32->h", "CRITICAL"),
        haz("MISC::_GET_ESTATE_ENTRY_ENTITIES", "u32->h", "CRITICAL"),
        ro("MISC::_GET_ESTATE_OF_GROUP"),
        haz("MISC::_GET_LOT_INDEX_OF_ESTATE", "u32,b->u16", "HIGH"),
        haz("MISC::_IS_ESTATE_ENTRY_ENTITY_MODEL", "u32,u64->b", "HIGH"),
        ro("MISC::_GET_PLAYER_OWNED_ITEMS", "->u64", "sdk ABI L2470"),
        ro("MISC::_GET_PERSCHAR_OWNED_ITEMS", "u32->u64", "sdk ABI L2468"),
        ro("MISC::_GET_ALL_LOCATION_ASSETS"),
        ro("MISC::_GET_PROPERTY_INFO"),
        ro("MISC::_GET_PROPERTY_LABEL_HASH"),
        mut("MISC::_SET_CACHED_ESTATE_GUID"),
        mut("MISC::_SET_SUPPRESSED_ESTATE_FLAGS"),
        haz("MISC::_TRY_GET_LOCATION_ASSET", "u64,u64->b", "HIGH"),
        mut("MISC::_CLEAR_TERRITORY_PROPERTY_FLAGS"),
        ro("SCRIPT::_SYNC_GET_PROPERTY_COORDS"),
        ro("PERSCHAR::_CAN_PERSCHAR_OWNERSHIP_BE_CLAIMED"),
        mut("PERSCHAR::_TRY_TO_CLAIM_PERSCHAR_OWNERSHIP"),
        mut("PERSCHAR::_RELEASE_PERSCHAR_OWNERSHIP"),
        ro("MISC::_GET_KIT_PROPERTY_VALUES"),
    },

    -- ======================= NOTIFICATIONS / HUD =======================
    -- All write-side notification helpers are Phase 2+ and are never called in Phase 1.
    notifications = {
        haz("HUD::_PLAY_HUD_MESSAGE_00", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_01", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_02", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_03", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_04", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_06", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_07", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_08", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_11", "u64->u32", "MEDIUM", true),
        haz("HUD::_PLAY_HUD_MESSAGE_12", "u64->u32", "MEDIUM", true),
        mut("HUD::_SET_CUSTOM_MESSAGE_LABEL"),
        mut("HUD::_SET_CUSTOM_UI_MESSAGE_HASH"),
        haz("HUD::_GET_MESSAGE_REQUEST_STATUS", "i32,i32->u32", "MEDIUM"),
        mut("HUD::_CLEAR_MESSAGE_REQUEST"),
        ro("HUD::_IS_UI_MESSAGE_QUEUE_EMPTY"),
        ro("HUD::_GET_IS_UI_FEED_SETTING_ENABLED"),
        ro("HUD::_GET_IS_PROGRESS_NOTIFICATIONS_ENABLED"),
        ro("HUD::_GET_IS_PROGRESS_FEED_SKILLS_ENABLED"),
        mut("HUD::_RECORD_MESSAGE_HISTORY_ENTRY"),
        ro("HUD::_GET_STORED_MESSAGES", "i32,i32,i32->u64", "sdk ABI L1474"),
        haz("HUD::_GET_STORED_MESSAGE_COUNT", "i32->u32", "MEDIUM"),
        mut("HUD::_SET_MISSION_HUD_NOTIFICATION_VISIBLE"),
        mut("HUD::_SET_MISSION_HUD_MESSAGE_TITLE"),
        mut("HUD::_SET_MISSION_HUD_ITEM_TEXT_STRING", "u64->", "sdk ABI L1519"),
        mut("HUD::_SET_MISSION_HUD_ITEM_SUBTITLE_STRING", "u64->", "sdk ABI L1517"),
        mut("HUD::_SET_PAUSEMAP_MESSAGE", "u64->", "sdk ABI L1548"),
        ro("HUD::_CREATE_LOCALIZED_TEXT", nil, nil, "lib uses i32,u32,u64->u64 vs SDK [ABI] i32,i32,u64->u64"),
        ro("HUD::_CREATE_LOCALIZED_TEXT_WITH_ARGS", "i32,i32,u64,u64->u64", "sdk ABI L1459"),
        ro("HUD::_CREATE_LOCALIZED_TEXT_FROM_INT", "i32->u64", "sdk ABI L1457"),
        ro("HUD::_CREATE_LOCALIZED_TEXT_FROM_LABEL_WITH_ARG", "i32,i32,u64->u64", "sdk ABI L1458"),
        mut("HUD::_SHOW_DIALOG_WITH_OPTIONS", "u32,u32,u64,u32->u64", "sdk ABI L1553"),
        mut("HUD::_SHOW_DIRECTIONAL_INDICATOR"),
        ro("HUD::_UI_PROMPT_GET_ACTIVE_PROMPT_TEXT"),
        mut("HUD::_NOTIFY_HUD_METER_CHANGED"),
        mut("HUD::_DUPLICATE_MESSAGES_TO_HISTORY"),
        mut("HUD::_STOP_ALL_HUD_MESSAGES_OF_TYPE"),
        haz("HUD::TEXT_BLOCK_REQUEST", "i32->b", "MEDIUM", true),
        mut("HUD::UI_PROMPT_SET_TEXT"),
    },
}

-- ---------------------------------------------------------------------------
-- 4b. Registry index + registry-first read-only call guard
-- ---------------------------------------------------------------------------

local REGISTRY_INDEX: { [string]: NativeEntry } = {}
for _, category in ipairs(MFNative.CATEGORY_ORDER) do
    local entries = MFNative.REGISTRY[category] or {}
    for i = 1, #entries do
        REGISTRY_INDEX[entries[i].name] = entries[i]
    end
end

-- Returns the registry entry for a canonical native name, or nil.
function MFNative.find(name: string): NativeEntry?
    if type(name) ~= "string" then
        return nil
    end
    return REGISTRY_INDEX[name]
end

-- Phase 1 READ-ONLY call: refuses any native that is not in the registry, is flagged
-- mutates == true, or whose call-site signature differs from the registry's verified sig.
-- MUST only be invoked from vise.on_tick callbacks.
function MFNative.call_readonly(name: string, sig: string, ...): (boolean, any, any, any)
    local entry = REGISTRY_INDEX[name]
    if entry == nil then
        MFNative.log("[WARN] readonly call refused (not in registry): " .. tostring(name))
        return false, "not in registry"
    end
    if entry.mutates == true then
        MFNative.log("[WARN] readonly call refused (mutating): " .. tostring(name))
        return false, "mutating native"
    end
    if entry.sig == nil or entry.sig ~= sig then
        MFNative.log("[WARN] readonly call refused (sig mismatch): " .. tostring(name))
        return false, "unverified signature"
    end
    return MFNative.call(name, sig, ...)
end

-- Binary-verified 1.0.2.1 currency item & pathset bucket hashes (lib/vise_helpers.luau:1031-1036).
MFNative.CURRENCY_HASHES = {
    CURRENCY_CASH = 0x7C407083,
    PATHSET_WALLET = 0x96F2DE61,
    PATHSET_BANK = 0x545AA73A,
    PATHSET_STASH = 0xA1768710,
}

-- ---------------------------------------------------------------------------
-- 5. Registry availability scan (vise.native.resolve; safe outside/inside tick)
-- ---------------------------------------------------------------------------

export type CategorySummary = {
    total: number,
    resolved: number,
    missing: { string },
}

-- Returns (total_candidates, { [category] = CategorySummary }).
function MFNative.scan_registry(): (number, { [string]: CategorySummary })
    local total = 0
    local summary: { [string]: CategorySummary } = {}
    for _, category in ipairs(MFNative.CATEGORY_ORDER) do
        local entries = MFNative.REGISTRY[category] or {}
        local resolved = 0
        local missing: { string } = {}
        for i = 1, #entries do
            local entry = entries[i]
            if MFNative.is_present(entry.name) then
                resolved += 1
            else
                table.insert(missing, entry.name)
            end
        end
        summary[category] = { total = #entries, resolved = resolved, missing = missing }
        total += #entries
    end
    return total, summary
end

return MFNative
