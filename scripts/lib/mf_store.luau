-- MoreFun (MF) store transaction state machine (viBay internet catalog)
-- Pure VISE Luau: uses VISE 0.8.0 built-ins (VISE::_CREATE_VEHICLE,
-- VISE::_GIVE_ITEM_TO_PED), MFEconomy for wallet reads/spends, and
-- vise.gameui.save_get/save_set for the mod-side ownership ledger.
-- Exposes a read-only view for UI plus vibay:* events for the native UI.

local MFStore = {}

local LEDGER_NAME = "ViBayLedger"
local LEDGER_MAX_BYTES = 4096
local WEAPON_POLL_TIMEOUT_S = 2.5
local WEAPON_SCAN_INTERVAL_S = 5.0

local deps = {
    config = nil,
    native = nil,
    economy = nil,
    catalog = nil,
}

local S = {
    inited = false,
    products = {},
    weapon_list = {},
    product_count = 0,
    merchant_count = 0,
    next_cmd_seq = 0,
    next_req_id = 0,
    last_txn = nil,
    wallet = -1,
    last_emitted_wallet = nil,
    wallet_timer = 0.0,
    pending = nil,
    request = nil,
    event_reject = nil,
    want_state = false,
    want_scan = false,
    scan_timer = 0.0,
    claims = {},
    owned_handles = {},
    release_models = {},
    phone_open = false,
    ui_phone_open = false,
    airport_active = false,
    owned_vehicles = {},
    owned_vehicle_list = {},
    owned_weapons = {},
    owned_weapon_list = {},
    live_weapons = {},
    live_weapon_list = {},
    owned_properties = {},
    owned_property_list = {},
    view_lists = {
        vehicles = {},
        weapons = {},
        properties = {},
    },
    ledger_gen = nil,
    ledger_read_error = false,
    ledger_warned_get = false,
    ledger_warned_unavailable = false,
    view = {
        wallet = -1,
        busy = false,
        phone_open = false,
        last_txn = nil,
        owned_vehicles = {},
        owned_weapons = {},
        owned_properties = {},
    },
}

-- ---------------------------------------------------------------------------
-- Logging (uses MFNative prefix/truncation when available)
-- ---------------------------------------------------------------------------

local function log(msg: any): ()
    if deps.native ~= nil and type(deps.native.log) == "function" then
        deps.native.log(msg)
    else
        vise.log("[MF] " .. tostring(msg))
    end
end

local function log_txn(msg: any): ()
    if deps.native ~= nil and type(deps.native.log_txn) == "function" then
        deps.native.log_txn(msg)
    else
        vise.log("[MF][TXN] " .. tostring(msg))
    end
end

local function log_ledger(msg: any): ()
    log("[LEDGER] " .. tostring(msg))
end

-- ---------------------------------------------------------------------------
-- Event bus helpers (never throw if vise.events is unavailable)
-- ---------------------------------------------------------------------------

local function emit_event(name: string, payload: any): ()
    if type(vise) ~= "table" or type(vise.events) ~= "table" or type(vise.events.emit) ~= "function" then
        return
    end
    pcall(vise.events.emit, name, payload)
end

local function subscribe_event(name: string, fn: any): ()
    if type(vise) ~= "table" or type(vise.events) ~= "table" or type(vise.events.on) ~= "function" then
        return
    end
    pcall(vise.events.on, name, fn)
end

-- ---------------------------------------------------------------------------
-- Numeric / catalog helpers
-- ---------------------------------------------------------------------------

local function to_num(v: any): number?
    if type(v) == "number" then
        return v
    end
    local eco = deps.economy
    if type(eco) == "table" and type(eco.to_number) == "function" then
        local n = eco.to_number(v)
        if type(n) == "number" then
            return n
        end
    end
    if type(v) ~= "string" then
        return nil
    end
    local s = v
    if string.sub(s, 1, 2) == "0x" or string.sub(s, 1, 2) == "0X" then
        local n = 0
        for i = 3, #s do
            local c = string.sub(s, i, i)
            local d = tonumber(c, 16)
            if d == nil then
                return nil
            end
            n = n * 16 + d
        end
        return n
    end
    return tonumber(s)
end

local function find_product(vid: string): any?
    if type(vid) ~= "string" then
        return nil
    end
    local p = S.products[vid]
    if type(p) == "table" then
        return p
    end
    return nil
end

local function normalize_legacy_products(config: any): { [string]: any }
    local out: { [string]: any } = {}
    if type(config) ~= "table" or type(config.catalog) ~= "table" then
        return out
    end
    local list = config.catalog.vehicles
    if type(list) ~= "table" then
        return out
    end
    for i = 1, #list do
        local v = list[i]
        if type(v) == "table" and type(v.id) == "string" then
            local is_air = (v.category == "air" or v.category == "aircraft") and v.model ~= "airgator"
            local body_class = if is_air then "air" else (if v.model == "airgator" then "sea" else tostring(v.category))
            out[v.id] = {
                kind = "vehicle",
                id = v.id,
                name = if type(v.name) == "string" then v.name else v.id,
                merchant = "frank_auto",
                category = if type(v.category) == "string" then v.category else body_class,
                price = tonumber(v.price) or 0,
                model = v.model,
                hash = v.hash,
                body_class = body_class,
                is_aircraft = is_air,
                airport_access = is_air,
            }
        end
    end
    return out
end

local function load_products(catalog: any, config: any): { [string]: any }
    if type(catalog) == "table" and type(catalog.products) == "table" then
        return catalog.products
    end
    if type(config) == "table" and type(config.catalog) == "table" and type(config.catalog.products) == "table" then
        return config.catalog.products
    end
    return normalize_legacy_products(config)
end

local function count_merchants(catalog: any, products: { [string]: any }): number
    local seen: { [string]: boolean } = {}
    local n = 0
    if type(catalog) == "table" and type(catalog.merchants) == "table" then
        for k, _ in pairs(catalog.merchants) do
            if type(k) == "string" and not seen[k] then
                seen[k] = true
                n += 1
            end
        end
    end
    for _, p in pairs(products) do
        if type(p) == "table" and type(p.merchant) == "string" and p.merchant ~= "" and not seen[p.merchant] then
            seen[p.merchant] = true
            n += 1
        end
    end
    return n
end

-- ---------------------------------------------------------------------------
-- Owned-state bookkeeping + view snapshots
-- ---------------------------------------------------------------------------

local function add_to_owned(map: { [string]: boolean }, list: { string }, id: any): boolean
    if type(id) ~= "string" or id == "" then
        return false
    end
    if map[id] == true then
        return false
    end
    map[id] = true
    list[#list + 1] = id
    return true
end

local function add_owned_vehicle(id: any): boolean
    return add_to_owned(S.owned_vehicles, S.owned_vehicle_list, id)
end

local function add_owned_weapon(id: any): boolean
    return add_to_owned(S.owned_weapons, S.owned_weapon_list, id)
end

local function add_owned_property(id: any): boolean
    return add_to_owned(S.owned_properties, S.owned_property_list, id)
end

local function build_unique_list(primary: { string }, secondary: { string }?): { string }
    local seen: { [string]: boolean } = {}
    local out: { string } = {}
    if type(primary) == "table" then
        for i = 1, #primary do
            local id = primary[i]
            if type(id) == "string" and id ~= "" and not seen[id] then
                seen[id] = true
                out[#out + 1] = id
            end
        end
    end
    if type(secondary) == "table" then
        for i = 1, #secondary do
            local id = secondary[i]
            if type(id) == "string" and id ~= "" and not seen[id] then
                seen[id] = true
                out[#out + 1] = id
            end
        end
    end
    return out
end

-- Hybrid table: array part for ipairs/#, plus string keys (id -> true)
-- for O(1) ownership checks in the render thread.
local function to_hybrid(ids: { string }): any
    local t: any = {}
    for i = 1, #ids do
        local id = ids[i]
        t[i] = id
        t[id] = true
    end
    return t
end

local function copy_list(src: { string }): { string }
    local out: { string } = {}
    if type(src) == "table" then
        for i = 1, #src do
            out[i] = src[i]
        end
    end
    return out
end

local function rebuild_view_owned(): ()
    local vids = build_unique_list(S.owned_vehicle_list, nil)
    local wids = build_unique_list(S.owned_weapon_list, S.live_weapon_list)
    local pids = build_unique_list(S.owned_property_list, nil)
    S.view.owned_vehicles = to_hybrid(vids)
    S.view.owned_weapons = to_hybrid(wids)
    S.view.owned_properties = to_hybrid(pids)
    S.view_lists.vehicles = vids
    S.view_lists.weapons = wids
    S.view_lists.properties = pids
end

local function emit_owned_item(kind: string, id: string): ()
    if type(id) ~= "string" or id == "" then
        return
    end
    emit_event("vibay:owned", { kind = kind, id = id, owned = true })
end

local function emit_full_state(): ()
    if S.inited ~= true then
        return
    end
    rebuild_view_owned()
    local vl = copy_list(S.view_lists.vehicles)
    local wl = copy_list(S.view_lists.weapons)
    local pl = copy_list(S.view_lists.properties)
    local active = S.phone_open == true or S.ui_phone_open == true
    local wallet = S.wallet
    emit_event("vibay:state", {
        wallet = wallet,
        active = active,
        vehicles = vl,
        weapons = wl,
        properties = pl,
    })
    emit_event("vibay:owned", {
        kind = "all",
        id = "",
        owned = true,
        vehicles = copy_list(vl),
        weapons = copy_list(wl),
        properties = copy_list(pl),
    })
    emit_event("vibay:wallet", { wallet = wallet })
    S.last_emitted_wallet = wallet
end

local function update_wallet(value: number, force_emit: boolean): ()
    if type(value) ~= "number" then
        return
    end
    S.wallet = value
    S.view.wallet = value
    if force_emit or S.last_emitted_wallet ~= value then
        S.last_emitted_wallet = value
        emit_event("vibay:wallet", { wallet = value })
    end
end

local function refresh_wallet(): ()
    local cfg = deps.config
    local eco = deps.economy
    if cfg == nil or eco == nil or type(eco.get_balance) ~= "function" then
        return
    end
    local wallet = eco.get_balance(cfg.store.currency_item, cfg.store.pathset_wallet, cfg.store.max_balance_entries)
    if wallet ~= nil then
        update_wallet(wallet, false)
    end
end

-- ---------------------------------------------------------------------------
-- Transaction result
-- ---------------------------------------------------------------------------

local function write_txn(
    seq: number,
    vid: string,
    ok: boolean,
    reason: string,
    price: number,
    wallet: number?,
    kind: string?,
    mode: string?,
    name: string?
): ()
    local product = find_product(vid)
    local k = kind
    if type(k) ~= "string" then
        k = if type(product) == "table" and type(product.kind) == "string" then product.kind else "unknown"
    end
    local m = if type(mode) == "string" then mode else "buy"
    local nm = name
    if type(nm) ~= "string" then
        nm = if type(product) == "table" and type(product.name) == "string" then product.name else tostring(vid)
    end
    local pr = if type(price) == "number" then math.floor(price) else 0
    if type(wallet) == "number" then
        S.wallet = wallet
        S.view.wallet = wallet
    end
    refresh_wallet()
    local w = S.wallet
    S.last_txn = {
        seq = seq,
        id = vid,
        name = nm,
        kind = k,
        ok = ok,
        reason = reason,
        price = pr,
        wallet = w,
        mode = m,
    }
    S.view.last_txn = S.last_txn
    S.view.busy = S.pending ~= nil or S.request ~= nil
    log_txn(string.format(
        "seq=%d id=%s ok=%s price=%d reason=%s wallet=%s kind=%s mode=%s",
        seq, tostring(vid), tostring(ok), pr, tostring(reason), tostring(w), k, m
    ))
    S.last_emitted_wallet = w
    emit_event("vibay:wallet", { wallet = w })
    emit_event("vibay:txn", {
        seq = seq,
        id = vid,
        name = nm,
        kind = k,
        ok = ok,
        reason = reason,
        price = pr,
        wallet = w,
        mode = m,
    })
end

-- ---------------------------------------------------------------------------
-- Player / vehicle helpers
-- ---------------------------------------------------------------------------

local function player_pose(): (boolean, number, number, number, number)
    local okp, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if not okp or type(ped) ~= "string" then
        return false, 0, 0, 0, 0
    end
    local okc, px, py, pz = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
    local okh, hd = pcall(vise.native.call, "ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
    if not okc or not okh then
        return false, 0, 0, 0, 0
    end
    return true, px, py, pz, hd
end

local function apply_owned_flags(handle: string, veh: any, seq: number, req_id: number, source: string): ()
    S.owned_handles[handle] = {
        id = veh.id,
        name = veh.name,
        category = veh.category,
        model = veh.model,
        hash = veh.hash,
        is_aircraft = (veh.is_aircraft == true) or (veh.body_class == "air"),
        body_class = veh.body_class,
    }
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_IS_STOLEN", "h,b->", handle, false)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER", "h,b->", handle, true)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_IS_WANTED", "h,b->", handle, false)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_INFLUENCES_WANTED_LEVEL", "h,b->", handle, false)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_NOT_STEALABLE_AMBIENTLY", "h,b->", handle, true)
    -- Delivery condition: normal cars 90-100% health (no cosmetic damage); 1% bait car appears good on viBay
    -- but is delivered at 20% health / 80% damage.
    local bait = math.random(1, 100) == 1
    local health_pct = if bait then 0.20 else (0.90 + math.random(0, 10) / 100.0)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_BODY_HEALTH", "h,f32->", handle, 1000.0 * health_pct)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_ENGINE_HEALTH", "h,f32->", handle, 1000.0 * health_pct)
    -- Automatic keys: unlock doors for the new owner (no break-in needed).
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_DOORS_LOCKED", "h,i32->", handle, 1)
    local okS, stolen = pcall(vise.native.call, "VEHICLE::IS_VEHICLE_STOLEN", "h->b", handle)
    log_txn(string.format("seq=%d delivery_condition bait=%s health_pct=%.0f keys=auto doors=unlocked", seq, tostring(bait), health_pct * 100.0))
    log_txn(string.format(
        "seq=%d req=%d owned_vehicle=%s stolen=%s via=%s",
        seq, req_id, tostring(veh.id), tostring(if okS then stolen else "read_failed"), source
    ))
end

local function add_claim(p: any): ()
    local veh = p.product
    local sp = p.spawn
    local hash_num = to_num(veh.hash)
    S.claims[#S.claims + 1] = {
        id = veh.id,
        name = veh.name,
        category = veh.category,
        model = veh.model,
        hash = veh.hash,
        is_aircraft = (veh.is_aircraft == true) or (veh.body_class == "air"),
        body_class = veh.body_class,
        hash_num = hash_num,
        x = sp.x,
        y = sp.y,
        z = sp.z,
        seq = p.seq,
        req_id = p.req_id,
        elapsed = 0.0,
    }
end

local function resolve_claims(ped: string, step: number): ()
    if #S.claims == 0 then
        return
    end
    local cur = nil
    local okV, h = pcall(vise.native.call, "PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
    if okV and type(h) == "string" then
        local okEx, ex = pcall(vise.native.call, "ENTITY::DOES_ENTITY_EXIST", "h->b", h)
        if okEx and ex == true then
            cur = h
        end
    end
    -- Try to bind the fresh vehicle at its spawn point (works for cars; aircraft
    -- usually require the player to enter first).
    for i = #S.claims, 1, -1 do
        local cl = S.claims[i]
        cl.elapsed += step
        local done = false
        if cur ~= nil and cl.hash_num ~= nil then
            local okM, mh = pcall(vise.native.call, "ENTITY::GET_ENTITY_MODEL", "h->u64", cur)
            local okC, cx, cy = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", cur, true)
            local mnum = if okM then to_num(mh) else nil
            if okC and mnum ~= nil and mnum == cl.hash_num then
                local dx, dy = cx - cl.x, cy - cl.y
                if dx * dx + dy * dy <= 1225.0 then
                    apply_owned_flags(cur, cl, cl.seq, cl.req_id, "claim")
                    done = true
                end
            end
        end
        if not done and cl.elapsed <= 2.5 then
            local okC, vec = pcall(
                vise.native.call,
                "VEHICLE::GET_CLOSEST_VEHICLE",
                "v3,f32,u64,i32->h",
                cl.x, cl.y, cl.z, 10.0, cl.hash, 70
            )
            if okC and type(vec) == "string" then
                local okEx, ex = pcall(vise.native.call, "ENTITY::DOES_ENTITY_EXIST", "h->b", vec)
                if okEx and ex == true then
                    apply_owned_flags(vec, cl, cl.seq, cl.req_id, "spawn")
                    done = true
                end
            end
        end
        if done then
            table.remove(S.claims, i)
        end
    end
end

-- ---------------------------------------------------------------------------
-- Weapon / armor helpers
-- ---------------------------------------------------------------------------

local function owns_weapon(ped: string, hash_num: number): boolean
    local okH, got = pcall(vise.native.call, "WEAPON::HAS_PED_GOT_WEAPON", "h,u32,i32,b->b", ped, hash_num, 0, false)
    if okH and got == true then
        return true
    end
    local okC, carrying = pcall(vise.native.call, "WEAPON::IS_PED_CARRYING_WEAPON", "h,u32->b", ped, hash_num)
    return okC and carrying == true
end

local function get_ammo_type(ped: string, hash_num: number): number?
    local ok, v = pcall(vise.native.call, "WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON", "h,u32->u32", ped, hash_num)
    if not ok then
        return nil
    end
    return to_num(v)
end

local function get_ammo(ped: string, ammo_type: number): number?
    local ok, v = pcall(vise.native.call, "WEAPON::GET_PED_AMMO_BY_TYPE", "h,u32->i32", ped, ammo_type)
    if not ok then
        return nil
    end
    return to_num(v)
end

local function get_total_armour(ped: string): number?
    local ok, v = pcall(vise.native.call, "PED::_GET_PED_TOTAL_ARMOUR", "h->f32", ped)
    if not ok then
        return nil
    end
    return to_num(v)
end

local function apply_default_ammo(ped: string, product: any): ()
    if type(ped) ~= "string" or type(product) ~= "table" then
        return
    end
    local def = tonumber(product.default_ammo)
    if def == nil or def <= 0 then
        return
    end
    local hash_num = to_num(product.item_hash)
    if hash_num == nil then
        return
    end
    local ammo_type = get_ammo_type(ped, hash_num)
    if ammo_type == nil or ammo_type == 0 then
        return
    end
    local cur = get_ammo(ped, ammo_type)
    if cur == nil then
        cur = 0
    end
    if cur < def then
        pcall(
            vise.native.call,
            "WEAPON::SET_PED_AMMO_BY_TYPE",
            "h,u32,i32,u32->",
            ped,
            ammo_type,
            math.floor(def),
            0
        )
    end
end

-- ---------------------------------------------------------------------------
-- Ledger (vise.gameui.save_get / save_set, tick only, one load per generation)
-- ---------------------------------------------------------------------------

local function parse_ledger(payload: string): ()
    S.owned_vehicles = {}
    S.owned_vehicle_list = {}
    S.owned_properties = {}
    S.owned_property_list = {}
    S.owned_weapons = {}
    S.owned_weapon_list = {}
    S.live_weapons = {}
    S.live_weapon_list = {}

    local body = payload
    if string.sub(body, 1, 3) == "V1|" then
        body = string.sub(body, 4)
    end
    local pos = 1
    local n = #body
    while pos <= n do
        local sep = string.find(body, "|", pos, true)
        local part = if sep ~= nil then string.sub(body, pos, sep - 1) else string.sub(body, pos)
        if sep ~= nil then
            pos = sep + 1
        else
            pos = n + 1
        end
        local eq = string.find(part, "=", 1, true)
        if eq ~= nil then
            local key = string.sub(part, 1, eq - 1)
            local val = string.sub(part, eq + 1)
            if key == "v" or key == "p" then
                local vpos = 1
                local vn = #val
                while vpos <= vn do
                    local csep = string.find(val, ",", vpos, true)
                    local item = if csep ~= nil then string.sub(val, vpos, csep - 1) else string.sub(val, vpos)
                    if csep ~= nil then
                        vpos = csep + 1
                    else
                        vpos = vn + 1
                    end
                    if item ~= "" then
                        if key == "v" then
                            add_owned_vehicle(item)
                        else
                            add_owned_property(item)
                        end
                    end
                end
            end
        end
    end
    rebuild_view_owned()
end

local function encode_ledger(): string
    local v = table.concat(S.owned_vehicle_list, ",")
    local p = table.concat(S.owned_property_list, ",")
    return "V1|v=" .. v .. "|p=" .. p
end

local function save_ledger(): boolean
    if type(vise) ~= "table" or type(vise.gameui) ~= "table" or type(vise.gameui.save_set) ~= "function" then
        if not S.ledger_warned_unavailable then
            S.ledger_warned_unavailable = true
            log_ledger("save_set unavailable; session ownership kept")
        end
        return false
    end
    if type(S.ledger_gen) ~= "number" then
        log_ledger("not ready (no generation); session ownership kept")
        return false
    end
    if S.ledger_read_error then
        log_ledger("skipped save (ledger not_read for this generation)")
        return false
    end
    local payload = encode_ledger()
    if #payload > LEDGER_MAX_BYTES then
        log_ledger("payload too large (" .. tostring(#payload) .. " bytes); skipped")
        return false
    end
    local ok, res, reason = pcall(vise.gameui.save_set, LEDGER_NAME, S.ledger_gen, payload)
    if ok and res == true then
        log_ledger(string.format(
            "saved gen=%d bytes=%d vehicles=%d properties=%d",
            math.floor(S.ledger_gen), #payload, #S.owned_vehicle_list, #S.owned_property_list
        ))
        return true
    end
    local detail = if ok then (tostring(res) .. " " .. tostring(reason)) else tostring(res)
    log_ledger("save failed: " .. detail .. "; session ownership kept")
    return false
end

local function check_ledger(): ()
    if type(vise) ~= "table" or type(vise.gameui) ~= "table" or type(vise.gameui.save_get) ~= "function" then
        if not S.ledger_warned_get then
            S.ledger_warned_get = true
            log_ledger("save_get unavailable; session ownership only")
        end
        return
    end
    local ok, gen, payload, err = pcall(vise.gameui.save_get, LEDGER_NAME)
    if not ok then
        if not S.ledger_warned_get then
            S.ledger_warned_get = true
            log_ledger("save_get error: " .. tostring(gen))
        end
        return
    end
    if type(gen) ~= "number" then
        if not S.ledger_warned_get then
            S.ledger_warned_get = true
            log_ledger("save_get refused: " .. tostring(gen) .. " " .. tostring(payload))
        end
        return
    end
    if S.ledger_gen == gen then
        return
    end
    S.ledger_gen = gen
    S.ledger_read_error = false
    if err == "not_read" then
        S.ledger_read_error = true
        log_ledger(string.format("gen=%d not_read; session ownership only, saves skipped", math.floor(gen)))
        S.want_scan = true
        S.want_state = true
        return
    end
    if type(payload) == "string" and payload ~= "" then
        if #payload > LEDGER_MAX_BYTES then
            payload = string.sub(payload, 1, LEDGER_MAX_BYTES)
        end
        parse_ledger(payload)
        log_ledger(string.format(
            "loaded gen=%d bytes=%d vehicles=%d properties=%d",
            math.floor(gen), #payload, #S.owned_vehicle_list, #S.owned_property_list
        ))
    else
        parse_ledger("")
        log_ledger(string.format("loaded gen=%d (empty)", math.floor(gen)))
    end
    S.want_scan = true
    S.want_state = true
end

-- ---------------------------------------------------------------------------
-- Live weapon ownership scan (throttled / on demand)
-- ---------------------------------------------------------------------------

local function scan_live_weapons(ped: string): ()
    local new_map: { [string]: boolean } = {}
    local new_list: { string } = {}
    if type(ped) == "string" then
        for i = 1, #S.weapon_list do
            local w = S.weapon_list[i]
            local hash_num = w.hash_num
            local wid = w.id
            if type(wid) == "string" and type(hash_num) == "number" then
                local ok, got = pcall(
                    vise.native.call,
                    "WEAPON::HAS_PED_GOT_WEAPON",
                    "h,u32,i32,b->b",
                    ped,
                    hash_num,
                    0,
                    false
                )
                if ok and got == true then
                    if not new_map[wid] then
                        new_map[wid] = true
                        new_list[#new_list + 1] = wid
                    end
                end
            end
        end
    end
    local changed = #new_list ~= #S.live_weapon_list
    if not changed then
        for i = 1, #new_list do
            if new_list[i] ~= S.live_weapon_list[i] then
                changed = true
                break
            end
        end
    end
    S.live_weapons = new_map
    S.live_weapon_list = new_list
    if changed then
        rebuild_view_owned()
        S.want_state = true
    end
end

-- ---------------------------------------------------------------------------
-- Purchase start / pending state machine
-- ---------------------------------------------------------------------------

local function start_purchase(vid: string, mode: string, cmd_seq: number, ped: any): boolean
    local cfg = deps.config
    local eco = deps.economy
    local norm_mode = if mode == "ammo" then "ammo" else "buy"
    if S.pending ~= nil then
        write_txn(cmd_seq, vid, false, "busy", 0, S.wallet, nil, norm_mode, nil)
        return false
    end
    local product = find_product(vid)
    if product == nil or type(product.kind) ~= "string" then
        write_txn(cmd_seq, tostring(vid), false, "unknown_product", 0, S.wallet, "unknown", norm_mode, tostring(vid))
        return false
    end
    local kind = product.kind
    local pname = if type(product.name) == "string" then product.name else vid
    if kind ~= "weapon" then
        norm_mode = "buy"
    end
    local display_name = pname

    local price = tonumber(product.price) or 0
    if kind == "weapon" and norm_mode == "ammo" then
        local ap = product.ammo_pack
        if type(ap) ~= "table" then
            write_txn(cmd_seq, vid, false, "ammo_unavailable", 0, S.wallet, kind, norm_mode, display_name)
            return false
        end
        local ap_price = tonumber(ap.price)
        local ap_qty = tonumber(ap.qty)
        if ap_price == nil or ap_qty == nil or ap_qty <= 0 then
            write_txn(cmd_seq, vid, false, "ammo_unavailable", 0, S.wallet, kind, norm_mode, display_name)
            return false
        end
        price = ap_price
    end

    if not S.phone_open and not S.ui_phone_open then
        write_txn(cmd_seq, vid, false, "phone_closed", price, S.wallet, kind, norm_mode, display_name)
        return false
    end

    local wallet = eco.get_balance(cfg.store.currency_item, cfg.store.pathset_wallet, cfg.store.max_balance_entries)
    if wallet == nil then
        write_txn(cmd_seq, vid, false, "balance_unavailable", price, S.wallet, kind, norm_mode, display_name)
        return false
    end
    update_wallet(wallet, false)
    if wallet < price then
        write_txn(cmd_seq, vid, false, "insufficient_funds", price, wallet, kind, norm_mode, display_name)
        return false
    end

    if kind == "vehicle" then
        local okp, px, py, pz, hd = player_pose()
        if not okp then
            write_txn(cmd_seq, vid, false, "player_unavailable", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local off = cfg.store.spawn_offset_m
        local sx = px - math.sin(hd) * off
        local sy = py + math.cos(hd) * off
        local sz = pz + 0.5
        S.next_req_id += 1
        S.pending = {
            stage = "load_model",
            kind = "vehicle",
            mode = "buy",
            seq = cmd_seq,
            req_id = S.next_req_id,
            product = product,
            product_id = product.id,
            name = display_name,
            price = price,
            old_balance = wallet,
            spawn = { x = sx, y = sy, z = sz, heading = hd },
            model_requested = false,
            elapsed = 0.0,
            verify_elapsed = 0.0,
        }
        S.view.busy = true
        log_txn(string.format(
            "seq=%d req=%d buy=%s price=%d wallet=%d stage=load_model",
            cmd_seq, S.next_req_id, tostring(product.id), math.floor(price), math.floor(wallet)
        ))
        return true
    end

    if kind == "weapon" and norm_mode == "buy" then
        if type(ped) ~= "string" then
            write_txn(cmd_seq, vid, false, "player_unavailable", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local hash_num = to_num(product.item_hash)
        if hash_num == nil then
            write_txn(cmd_seq, vid, false, "weapon_refused", price, wallet, kind, norm_mode, display_name)
            return false
        end
        if owns_weapon(ped, hash_num) then
            write_txn(cmd_seq, vid, false, "already_owned", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local grant_count = 1
        if type(product.grant_count) == "number" and product.grant_count > 0 then
            grant_count = math.floor(product.grant_count)
        end
        local grant_fit = 3
        if type(product.grant_fit) == "number" then
            grant_fit = math.floor(product.grant_fit)
        end
        S.pending = {
            stage = "weapon_grant",
            kind = "weapon",
            mode = "buy",
            seq = cmd_seq,
            req_id = 0,
            product = product,
            product_id = product.id,
            name = display_name,
            price = price,
            old_balance = wallet,
            item_hash_num = hash_num,
            grant_count = grant_count,
            grant_fit = grant_fit,
            grant_issued = false,
            poll_elapsed = 0.0,
            elapsed = 0.0,
            verify_elapsed = 0.0,
        }
        S.view.busy = true
        log_txn(string.format(
            "seq=%d kind=weapon id=%s item=%s price=%d wallet=%d stage=grant",
            cmd_seq, tostring(product.id), tostring(product.item_hash), math.floor(price), math.floor(wallet)
        ))
        return true
    end

    if kind == "weapon" and norm_mode == "ammo" then
        if type(ped) ~= "string" then
            write_txn(cmd_seq, vid, false, "player_unavailable", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local hash_num = to_num(product.item_hash)
        if hash_num == nil then
            write_txn(cmd_seq, vid, false, "ammo_unavailable", price, wallet, kind, norm_mode, display_name)
            return false
        end
        if not owns_weapon(ped, hash_num) then
            write_txn(cmd_seq, vid, false, "not_owned", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local ammo_type = get_ammo_type(ped, hash_num)
        if ammo_type == nil or ammo_type == 0 then
            write_txn(cmd_seq, vid, false, "ammo_unavailable", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local current = get_ammo(ped, ammo_type)
        if current == nil then
            write_txn(cmd_seq, vid, false, "ammo_unavailable", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local qty = math.floor(tonumber(product.ammo_pack.qty))
        local okSet = pcall(
            vise.native.call,
            "WEAPON::SET_PED_AMMO_BY_TYPE",
            "h,u32,i32,u32->",
            ped,
            ammo_type,
            current + qty,
            0
        )
        local new_ammo = get_ammo(ped, ammo_type)
        if not okSet or new_ammo == nil or new_ammo <= current then
            -- SET_PED_AMMO_BY_TYPE caps the reserve at the weapon's max ammo;
            -- when the reserve is already full the count does not change and
            -- nothing is charged.
            local full = new_ammo ~= nil and math.floor(new_ammo) >= math.floor(current) and current > 0
            local why = if full then "ammo_full" else "ammo_unavailable"
            write_txn(cmd_seq, vid, false, why, price, wallet, kind, norm_mode, display_name)
            return false
        end
        local okS, res, old_balance = eco.spend(
            price,
            cfg.store.currency_item,
            cfg.store.pathset_wallet,
            cfg.store.max_balance_entries
        )
        if not okS then
            write_txn(cmd_seq, vid, false, "spend_failed_" .. tostring(res), price, wallet, kind, norm_mode, display_name)
            return false
        end
        if old_balance ~= nil then
            wallet = old_balance
        end
        S.pending = {
            stage = "verify",
            kind = "weapon",
            mode = "ammo",
            seq = cmd_seq,
            req_id = 0,
            product = product,
            product_id = product.id,
            name = display_name,
            price = price,
            old_balance = wallet,
            elapsed = 0.0,
            verify_elapsed = 0.0,
        }
        S.view.busy = true
        log_txn(string.format(
            "seq=%d kind=weapon id=%s ammo=%s qty=%d old=%d new=%d",
            cmd_seq, tostring(product.id), tostring(product.item_hash), qty, math.floor(current), math.floor(new_ammo)
        ))
        log_txn(string.format(
            "seq=%d req=%d spend_issued res=%s expect=%d->%d",
            cmd_seq, 0, tostring(res), math.floor(wallet), math.floor(wallet - price)
        ))
        return true
    end

    if kind == "armor" then
        if type(ped) ~= "string" then
            write_txn(cmd_seq, vid, false, "player_unavailable", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local total0 = get_total_armour(ped)
        if total0 == nil then
            write_txn(cmd_seq, vid, false, "player_unavailable", price, wallet, kind, norm_mode, display_name)
            return false
        end
        if total0 >= 599.0 then
            write_txn(cmd_seq, vid, false, "armor_full", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local zones = product.zones
        if type(zones) ~= "table" or #zones == 0 then
            zones = { 0, 1, 2, 3, 4, 5 }
        end
        -- First pass: read the per-zone max values. On 1.0.2.1 the six
        -- body-armor zone slots only hold live zone data when the ped wears a
        -- body-armor garment (the zone object pointers are null otherwise, and
        -- _FORCE_SET_PED_ARMOUR_ON_BODY_PART is a silent no-op). Detect that
        -- before touching anything so we never charge for a no-op refill.
        local zone_values = {}
        local has_armor_zones = false
        for i = 1, #zones do
            local zone = to_num(zones[i])
            if zone ~= nil then
                zone = math.floor(zone)
                local value = 100.0
                local okm, mx = pcall(
                    vise.native.call,
                    "PED::_GET_PED_MAX_ARMOUR_ON_BODY_PART",
                    "h,i32->f32",
                    ped,
                    zone
                )
                if okm and type(mx) == "number" and mx > 0.0 then
                    value = mx
                    has_armor_zones = true
                end
                zone_values[#zone_values + 1] = { zone = zone, value = value }
            end
        end
        if not has_armor_zones then
            write_txn(cmd_seq, vid, false, "no_body_armor", price, wallet, kind, norm_mode, display_name)
            return false
        end
        for i = 1, #zone_values do
            local z = zone_values[i]
            pcall(
                vise.native.call,
                "PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART",
                "h,f32,i32,b->",
                ped,
                z.value,
                z.zone,
                false
            )
        end
        local total1 = get_total_armour(ped)
        if total1 == nil or total1 <= total0 + 0.001 then
            write_txn(cmd_seq, vid, false, "already_full", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local okS, res, old_balance = eco.spend(
            price,
            cfg.store.currency_item,
            cfg.store.pathset_wallet,
            cfg.store.max_balance_entries
        )
        if not okS then
            write_txn(cmd_seq, vid, false, "spend_failed_" .. tostring(res), price, wallet, kind, norm_mode, display_name)
            return false
        end
        if old_balance ~= nil then
            wallet = old_balance
        end
        S.pending = {
            stage = "verify",
            kind = "armor",
            mode = "buy",
            seq = cmd_seq,
            req_id = 0,
            product = product,
            product_id = product.id,
            name = display_name,
            price = price,
            old_balance = wallet,
            elapsed = 0.0,
            verify_elapsed = 0.0,
        }
        S.view.busy = true
        log_txn(string.format(
            "seq=%d kind=armor id=%s total=%d->%d",
            cmd_seq, tostring(product.id), math.floor(total0), math.floor(total1)
        ))
        log_txn(string.format(
            "seq=%d req=%d spend_issued res=%s expect=%d->%d",
            cmd_seq, 0, tostring(res), math.floor(wallet), math.floor(wallet - price)
        ))
        return true
    end

    if kind == "property" then
        if S.owned_properties[vid] == true then
            write_txn(cmd_seq, vid, false, "already_owned", price, wallet, kind, norm_mode, display_name)
            return false
        end
        local okS, res, old_balance = eco.spend(
            price,
            cfg.store.currency_item,
            cfg.store.pathset_wallet,
            cfg.store.max_balance_entries
        )
        if not okS then
            write_txn(cmd_seq, vid, false, "spend_failed_" .. tostring(res), price, wallet, kind, norm_mode, display_name)
            return false
        end
        if old_balance ~= nil then
            wallet = old_balance
        end
        S.pending = {
            stage = "verify",
            kind = "property",
            mode = "buy",
            seq = cmd_seq,
            req_id = 0,
            product = product,
            product_id = product.id,
            name = display_name,
            price = price,
            old_balance = wallet,
            elapsed = 0.0,
            verify_elapsed = 0.0,
        }
        S.view.busy = true
        log_txn(string.format(
            "seq=%d kind=property id=%s spend_issued res=%s expect=%d->%d",
            cmd_seq, tostring(product.id), tostring(res), math.floor(wallet), math.floor(wallet - price)
        ))
        return true
    end

    write_txn(cmd_seq, vid, false, "unknown_product", price, wallet, kind, norm_mode, display_name)
    return false
end

local function finish_verify_success(p: any, ped: any): ()
    local pid = tostring(p.product_id or p.product.id)
    local kind = p.kind
    if kind == "vehicle" then
        if add_owned_vehicle(pid) then
            rebuild_view_owned()
        end
        save_ledger()
        emit_owned_item("vehicle", pid)
        -- MapKit-style destination: point the GPS route at the pickup point (within 1 mile).
        if type(p.spawn) == "table" and type(p.spawn.x) == "number" and type(p.spawn.y) == "number" and type(p.spawn.z) == "number" then
            pcall(vise.native.call, "HUD::_SET_NEW_WAYPOINT_AT_COORD", "f32,f32,f32,i32->", p.spawn.x, p.spawn.y, p.spawn.z, 0)
            log_txn(string.format("seq=%d pickup_point=%.1f,%.1f,%.1f gps_destination=set", p.seq, p.spawn.x, p.spawn.y, p.spawn.z))
        end
    elseif kind == "weapon" then
        if p.mode == "buy" then
            add_owned_weapon(pid)
            if type(p.item_hash_num) == "number" then
                S.live_weapons[pid] = true
                local found = false
                for i = 1, #S.live_weapon_list do
                    if S.live_weapon_list[i] == pid then
                        found = true
                        break
                    end
                end
                if not found then
                    S.live_weapon_list[#S.live_weapon_list + 1] = pid
                end
            end
            rebuild_view_owned()
            emit_owned_item("weapon", pid)
            if type(ped) == "string" then
                apply_default_ammo(ped, p.product)
            end
            S.want_scan = true
        end
    elseif kind == "property" then
        add_owned_property(pid)
        rebuild_view_owned()
        save_ledger()
        emit_owned_item("property", pid)
    end
end

local function tick_pending(ped: any, step: number): ()
    local p = S.pending
    if p == nil then
        return
    end
    local cfg = deps.config
    local eco = deps.economy
    p.elapsed += step
    local timeout = if type(cfg.store.pending_timeout_s) == "number" then cfg.store.pending_timeout_s else 12.0

    if p.stage == "load_model" then
        if not p.model_requested then
            p.model_requested = true
            pcall(vise.native.call, "STREAMING::REQUEST_MODEL", "u64->", p.product.hash)
        end
        local okL, loaded = pcall(vise.native.call, "STREAMING::HAS_MODEL_LOADED", "u64->b", p.product.hash)
        if okL and loaded == true then
            p.stage = "create"
        elseif p.elapsed >= 6.0 then
            pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", p.product.hash)
            S.pending = nil
            write_txn(p.seq, p.product.id, false, "model_timeout", p.price, S.wallet, "vehicle", "buy", p.name)
        end
        return
    end

    if p.stage == "create" then
        local sp = p.spawn
        local okC, taken = pcall(
            vise.native.call,
            "VISE::_CREATE_VEHICLE",
            "u64,v3,f32->i32",
            p.product.hash,
            sp.x, sp.y, sp.z,
            sp.heading
        )
        if not okC then
            log_txn("seq=" .. tostring(p.seq) .. " create_error=" .. tostring(taken))
            pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", p.product.hash)
            S.pending = nil
            write_txn(p.seq, p.product.id, false, "spawn_unavailable", p.price, S.wallet, "vehicle", "buy", p.name)
            return
        end
        if taken == 0 then
            if p.elapsed >= timeout then
                pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", p.product.hash)
                S.pending = nil
                write_txn(p.seq, p.product.id, false, "spawn_timeout", p.price, S.wallet, "vehicle", "buy", p.name)
            end
            return
        end
        if taken ~= 1 then
            pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", p.product.hash)
            S.pending = nil
            write_txn(p.seq, p.product.id, false, "spawn_refused", p.price, S.wallet, "vehicle", "buy", p.name)
            return
        end
        log_txn(string.format("seq=%d req=%d spawn_ok status=VISE", p.seq, p.req_id))
        S.release_models[#S.release_models + 1] = { hash = p.product.hash, timer = 3.0 }
        add_claim(p)
        local ok, res, old_balance = eco.spend(
            p.price,
            cfg.store.currency_item,
            cfg.store.pathset_wallet,
            cfg.store.max_balance_entries
        )
        if not ok then
            S.pending = nil
            write_txn(p.seq, p.product.id, false, "spend_failed_" .. tostring(res), p.price, S.wallet, "vehicle", "buy", p.name)
            return
        end
        p.stage = "verify"
        p.verify_elapsed = 0.0
        if old_balance ~= nil then
            p.old_balance = old_balance
        end
        log_txn(string.format(
            "seq=%d req=%d spend_issued res=%s expect=%d->%d",
            p.seq, p.req_id, tostring(res), math.floor(p.old_balance), math.floor(p.old_balance - p.price)
        ))
        return
    end

    if p.stage == "weapon_grant" then
        if not p.grant_issued then
            if type(ped) ~= "string" then
                S.pending = nil
                write_txn(p.seq, p.product.id, false, "player_unavailable", p.price, S.wallet, "weapon", "buy", p.name)
                return
            end
            -- GiveItemFit 2 (swap and remove the replaced item) is the path
            -- VISE 0.8.0's own trainer uses and the one verified live on
            -- 1.0.2.1 (fit 3 "store without equipping" accepted but never
            -- delivered melee/weapon items in the live grant test).
            local okG, res = pcall(
                vise.native.call,
                "VISE::_GIVE_ITEM_TO_PED",
                "h,u32,i32,i32->i32",
                ped,
                p.item_hash_num,
                p.grant_count,
                2
            )
            if not okG then
                log_txn("seq=" .. tostring(p.seq) .. " weapon_give_error=" .. tostring(res))
                S.pending = nil
                write_txn(p.seq, p.product.id, false, "weapon_refused", p.price, S.wallet, "weapon", "buy", p.name)
                return
            end
            if res ~= 1 then
                S.pending = nil
                write_txn(p.seq, p.product.id, false, "weapon_refused", p.price, S.wallet, "weapon", "buy", p.name)
                return
            end
            p.grant_issued = true
            p.poll_elapsed = 0.0
            log_txn(string.format(
                "seq=%d kind=weapon id=%s item=%s stage=grant_accepted",
                p.seq, tostring(p.product.id), tostring(p.product.item_hash)
            ))
            return
        end
        p.poll_elapsed += step
        local owned = false
        if type(ped) == "string" then
            local okH, got = pcall(
                vise.native.call,
                "WEAPON::HAS_PED_GOT_WEAPON",
                "h,u32,i32,b->b",
                ped,
                p.item_hash_num,
                0,
                false
            )
            if okH and got == true then
                owned = true
            end
        end
        if owned then
            local ok, res, old_balance = eco.spend(
                p.price,
                cfg.store.currency_item,
                cfg.store.pathset_wallet,
                cfg.store.max_balance_entries
            )
            if not ok then
                S.pending = nil
                S.want_scan = true
                write_txn(p.seq, p.product.id, false, "spend_failed_" .. tostring(res), p.price, S.wallet, "weapon", "buy", p.name)
                return
            end
            if old_balance ~= nil then
                p.old_balance = old_balance
            end
            p.stage = "verify"
            p.verify_elapsed = 0.0
            log_txn(string.format(
                "seq=%d kind=weapon id=%s stage=owned",
                p.seq, tostring(p.product.id)
            ))
            log_txn(string.format(
                "seq=%d req=%d spend_issued res=%s expect=%d->%d",
                p.seq, p.req_id, tostring(res), math.floor(p.old_balance), math.floor(p.old_balance - p.price)
            ))
            return
        end
        if p.poll_elapsed >= WEAPON_POLL_TIMEOUT_S or p.elapsed >= timeout then
            S.pending = nil
            write_txn(p.seq, p.product.id, false, "weapon_timeout", p.price, S.wallet, "weapon", "buy", p.name)
        end
        return
    end

    if p.stage == "verify" then
        p.verify_elapsed += step
        local delay = if type(cfg.store.verify_delay_s) == "number" then cfg.store.verify_delay_s else 0.25
        if p.verify_elapsed >= delay then
            local now_balance = eco.get_balance(
                cfg.store.currency_item,
                cfg.store.pathset_wallet,
                cfg.store.max_balance_entries
            )
            if now_balance ~= nil then
                update_wallet(now_balance, false)
                local expected = p.old_balance - p.price
                if now_balance == expected then
                    S.pending = nil
                    finish_verify_success(p, ped)
                    write_txn(p.seq, p.product_id, true, "ok", p.price, now_balance, p.kind, p.mode, p.name)
                elseif p.elapsed >= timeout then
                    S.pending = nil
                    local reason = if now_balance < p.old_balance then "deduct_mismatch" else "deduct_unverified"
                    write_txn(p.seq, p.product_id, false, reason, p.price, now_balance, p.kind, p.mode, p.name)
                end
            elseif p.elapsed >= timeout then
                S.pending = nil
                write_txn(p.seq, p.product_id, false, "deduct_unverified", p.price, S.wallet, p.kind, p.mode, p.name)
            end
        end
        return
    end
end

-- ---------------------------------------------------------------------------
-- Request queue + event handlers
-- ---------------------------------------------------------------------------

local function queue_request(vid: any, mode: any): boolean
    if type(vid) ~= "string" or vid == "" then
        return false
    end
    if S.request ~= nil or S.pending ~= nil then
        return false
    end
    local m = "buy"
    if type(mode) == "string" and mode == "ammo" then
        m = "ammo"
    end
    S.request = { id = vid, mode = m }
    S.view.busy = true
    return true
end

local function on_buy_event(payload: any): ()
    local id = nil
    local mode = "buy"
    if type(payload) == "string" then
        id = payload
    elseif type(payload) == "table" then
        if type(payload.id) == "string" then
            id = payload.id
        elseif type(payload.product_id) == "string" then
            id = payload.product_id
        end
        if type(payload.mode) == "string" and payload.mode == "ammo" then
            mode = "ammo"
        end
    end
    if type(id) ~= "string" or id == "" then
        return
    end
    if not queue_request(id, mode) then
        if S.event_reject == nil then
            S.event_reject = { id = id, mode = mode }
        end
    end
end

local function on_state_request(_payload: any): ()
    S.want_state = true
    S.want_scan = true
    emit_full_state()
end

-- ---------------------------------------------------------------------------
-- Public API
-- ---------------------------------------------------------------------------

function MFStore.init(config: any, native: any, economy: any, catalog: any): ()
    deps.config = config
    deps.native = native
    deps.economy = economy
    deps.catalog = catalog

    S.products = load_products(catalog, config)
    S.product_count = 0
    for _, p in pairs(S.products) do
        if type(p) == "table" and type(p.kind) == "string" then
            S.product_count += 1
        end
    end
    S.weapon_list = {}
    for _, p in pairs(S.products) do
        if type(p) == "table" and p.kind == "weapon" and type(p.id) == "string" then
            S.weapon_list[#S.weapon_list + 1] = {
                id = p.id,
                hash_num = to_num(p.item_hash),
            }
        end
    end
    S.merchant_count = count_merchants(catalog, S.products)
    S.inited = true
    S.view.wallet = -1
    S.view.last_txn = nil
    rebuild_view_owned()
    log(string.format(
        "viBay store ready (internet catalog; merchants=%d, products=%d)",
        S.merchant_count, S.product_count
    ))
    subscribe_event("vibay:buy", on_buy_event)
    subscribe_event("vibay:hello", on_state_request)
    subscribe_event("vibay:open", on_state_request)
    subscribe_event("vibay:request_state", on_state_request)
    -- Initial cached snapshot (no native calls during module/init load).
    emit_full_state()
end

-- Phone app open signal from the UI tick (pure state write, no native calls).
function MFStore.set_ui_phone_open(open: boolean): ()
    local was = S.ui_phone_open
    S.ui_phone_open = open == true
    if S.ui_phone_open and not was then
        S.want_scan = true
        S.want_state = true
    end
end

-- Safe to call from the render thread (no native calls, just queues a request).
function MFStore.queue_purchase(vid: string, mode: string?): boolean
    return queue_request(vid, mode)
end

-- Read-only snapshot for the phone UI / native renderer (render thread).
function MFStore.get_view(): any
    return S.view
end

function MFStore.is_busy(): boolean
    return S.pending ~= nil or S.request ~= nil
end

function MFStore.get_last_txn(): any
    return S.last_txn
end

function MFStore.emit_full_state(): ()
    emit_full_state()
end

function MFStore.tick(dt: number): ()
    if not S.inited then
        return
    end
    local step = if type(dt) == "number" and dt > 0.0 then dt else (1.0 / 60.0)
    if step < 0.001 then
        step = 0.001
    elseif step > 0.25 then
        step = 0.25
    end
    local cfg = deps.config

    -- Ledger load / generation check must run inside the tick (save_set raises at load).
    check_ledger()

    local ped = nil
    local okp, pedv = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if okp and type(pedv) == "string" then
        ped = pedv
    end

    if ped ~= nil then
        local open = false
        local okT, task = pcall(vise.native.call, "PED::IS_PED_RUNNING_MOBILE_PHONE_TASK", "h,b->b", ped, false)
        if okT and task == true then
            open = true
        else
            local okS, state = pcall(vise.native.call, "MOBILE::_GET_MOBILE_PHONE_STATE_FOR_PED", "h->i32", ped)
            if okS and state == 9 then
                open = true
            end
        end
        S.phone_open = open
        S.view.phone_open = open

        -- Event-queued request that arrived while an order was already pending.
        if S.event_reject ~= nil then
            local rej = S.event_reject
            S.event_reject = nil
            S.next_cmd_seq += 1
            write_txn(S.next_cmd_seq, rej.id, false, "busy", 0, S.wallet, nil, rej.mode, nil)
        end

        -- In-tick purchase request from the phone UI / native UI event.
        if S.request ~= nil and S.pending == nil then
            local req = S.request
            S.request = nil
            S.next_cmd_seq += 1
            local okq = start_purchase(req.id, req.mode, S.next_cmd_seq, ped)
            if not okq then
                S.view.busy = false
            end
        end

        tick_pending(ped, step)

        -- Mark freshly spawned vehicles owned (cars immediately; aircraft claims on enter).
        resolve_claims(ped, step)

        -- Release models after the spawner has taken the request and the vehicle had time to appear.
        if #S.release_models > 0 then
            for i = #S.release_models, 1, -1 do
                local rm = S.release_models[i]
                rm.timer -= step
                if rm.timer <= 0.0 then
                    pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", rm.hash)
                    table.remove(S.release_models, i)
                end
            end
        end

        -- Airport access: a viBay-owned aircraft inside Vice City International
        -- Airport suppresses restricted-area law incidents for that frame.
        -- Uses catalog is_aircraft/body_class (airgator is a boat, not aircraft).
        local access = false
        local access_id = nil
        local air = cfg.store.airport
        if type(air) == "table" then
            local okV, cur = pcall(vise.native.call, "PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
            if okV and type(cur) == "string" then
                local info = S.owned_handles[cur]
                if info ~= nil and (info.is_aircraft == true or info.body_class == "air") then
                    local okC, x, y = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
                    if okC and x >= air.min_x and x <= air.max_x and y >= air.min_y and y <= air.max_y then
                        access = true
                        access_id = info.id
                    end
                end
            end
        end
        if access then
            pcall(vise.native.call, "LAW::_DISABLE_INCIDENTS_THIS_FRAME", "->")
        end
        if access ~= S.airport_active then
            S.airport_active = access
            if access then
                log("[AIRPORT] owned aircraft access active: " .. tostring(access_id))
            else
                log("[AIRPORT] owned aircraft access ended")
            end
        end
    else
        S.phone_open = false
        S.view.phone_open = false
    end

    -- Live weapon ownership scan: only on demand (hello/open/request/after purchase)
    -- or throttled while the phone/store is open; never every tick.
    S.scan_timer -= step
    if ped ~= nil and (S.want_scan or ((S.phone_open or S.ui_phone_open) and S.scan_timer <= 0.0)) then
        S.want_scan = false
        S.scan_timer = WEAPON_SCAN_INTERVAL_S
        scan_live_weapons(ped)
    end

    -- Keep wallet balance reasonably fresh for the phone UI.
    S.wallet_timer += step
    if S.wallet_timer >= 0.5 then
        S.wallet_timer = 0.0
        refresh_wallet()
    end

    if S.want_state then
        S.want_state = false
        refresh_wallet()
        emit_full_state()
    end
    S.view.busy = S.pending ~= nil or S.request ~= nil
end

function MFStore.state()
    return S
end

return MFStore
