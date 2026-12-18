-- MoreFun (MF) store transaction state machine (viBay)
-- Pure VISE Luau: uses VISE 0.8.0 built-in VISE::_CREATE_VEHICLE (no plugin needed)
-- and exposes a small pure-Lua view for the in-phone viBay app (mf_ui.luau).

local MFStore = {}

local deps = {
    config = nil,
    native = nil,
    economy = nil,
}

local S = {
    inited = false,
    next_cmd_seq = 0,
    next_req_id = 0,
    last_txn = nil,
    wallet = -1,
    wallet_timer = 0.0,
    pending = nil,
    request = nil,
    claims = {},
    owned_handles = {},
    release_models = {},
    phone_open = false,
    ui_phone_open = false,
    airport_active = false,
    view = {
        wallet = -1,
        busy = false,
        phone_open = false,
        last_txn = nil,
    },
}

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

local function find_vehicle(vid: string): any?
    local cfg = deps.config
    if cfg == nil or type(cfg.catalog) ~= "table" then
        return nil
    end
    local list = cfg.catalog.vehicles
    if type(list) ~= "table" then
        return nil
    end
    for i = 1, #list do
        if list[i].id == vid then
            return list[i]
        end
    end
    return nil
end

local function refresh_wallet(): ()
    local cfg = deps.config
    local eco = deps.economy
    if cfg == nil or eco == nil or type(eco.get_balance) ~= "function" then
        return
    end
    local wallet = eco.get_balance(cfg.store.currency_item, cfg.store.pathset_wallet, cfg.store.max_balance_entries)
    if wallet ~= nil then
        S.wallet = wallet
        S.view.wallet = wallet
    end
end

local function write_txn(seq: number, vid: string, ok: boolean, reason: string, price: number, wallet: number?): ()
    local veh = find_vehicle(vid)
    local name = if veh ~= nil then veh.name else vid
    local w = if wallet ~= nil then wallet else S.wallet
    S.last_txn = {
        seq = seq,
        id = vid,
        name = name,
        ok = ok,
        reason = reason,
        price = price,
        wallet = w,
    }
    S.view.last_txn = S.last_txn
    S.view.busy = false
    log_txn(string.format(
        "seq=%d id=%s ok=%s price=%d reason=%s wallet=%s",
        seq, tostring(vid), tostring(ok), math.floor(price), tostring(reason), tostring(w)
    ))
    refresh_wallet()
end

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
    }
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_IS_STOLEN", "h,b->", handle, false)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER", "h,b->", handle, true)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_IS_WANTED", "h,b->", handle, false)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_INFLUENCES_WANTED_LEVEL", "h,b->", handle, false)
    pcall(vise.native.call, "VEHICLE::SET_VEHICLE_NOT_STEALABLE_AMBIENTLY", "h,b->", handle, true)
    local okS, stolen = pcall(vise.native.call, "VEHICLE::IS_VEHICLE_STOLEN", "h->b", handle)
    log_txn(string.format(
        "seq=%d req=%d owned_vehicle=%s stolen=%s via=%s",
        seq, req_id, tostring(veh.id), tostring(if okS then stolen else "read_failed"), source
    ))
end

local function add_claim(p: any): ()
    local veh = p.vehicle
    local sp = p.spawn
    S.claims[#S.claims + 1] = {
        id = veh.id,
        name = veh.name,
        category = veh.category,
        model = veh.model,
        hash = veh.hash,
        hash_num = deps.economy.to_number(veh.hash),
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
            local mnum = if okM then deps.economy.to_number(mh) else nil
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

local function start_purchase(vid: string, cmd_seq: number): (boolean, string?)
    local cfg = deps.config
    local eco = deps.economy
    if S.pending ~= nil then
        write_txn(cmd_seq, vid, false, "busy", 0, S.wallet)
        return false, "busy"
    end
    local veh = find_vehicle(vid)
    if veh == nil then
        write_txn(cmd_seq, vid, false, "unknown_vehicle", 0, S.wallet)
        return false, "unknown_vehicle"
    end
    if not S.phone_open and not S.ui_phone_open then
        write_txn(cmd_seq, veh.id, false, "phone_closed", veh.price, S.wallet)
        return false, "phone_closed"
    end
    local wallet = eco.get_balance(cfg.store.currency_item, cfg.store.pathset_wallet, cfg.store.max_balance_entries)
    if wallet == nil then
        write_txn(cmd_seq, veh.id, false, "balance_unavailable", veh.price, nil)
        return false, "balance_unavailable"
    end
    S.wallet = wallet
    S.view.wallet = wallet
    if wallet < veh.price then
        write_txn(cmd_seq, veh.id, false, "insufficient_funds", veh.price, wallet)
        return false, "insufficient_funds"
    end
    local okp, px, py, pz, hd = player_pose()
    if not okp then
        write_txn(cmd_seq, veh.id, false, "player_unavailable", veh.price, wallet)
        return false, "player_unavailable"
    end
    local off = cfg.store.spawn_offset_m
    local sx = px - math.sin(hd) * off
    local sy = py + math.cos(hd) * off
    local sz = pz + 0.5
    S.next_req_id += 1
    S.pending = {
        stage = "load_model",
        seq = cmd_seq,
        req_id = S.next_req_id,
        vehicle = veh,
        price = veh.price,
        old_balance = wallet,
        spawn = { x = sx, y = sy, z = sz, heading = hd },
        model_requested = false,
        elapsed = 0.0,
        verify_elapsed = 0.0,
    }
    S.view.busy = true
    log_txn(string.format(
        "seq=%d req=%d buy=%s price=%d wallet=%d stage=load_model",
        cmd_seq, S.next_req_id, veh.id, veh.price, wallet
    ))
    return true, nil
end

local function tick_pending(ped: string, step: number): ()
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
            pcall(vise.native.call, "STREAMING::REQUEST_MODEL", "u64->", p.vehicle.hash)
        end
        local okL, loaded = pcall(vise.native.call, "STREAMING::HAS_MODEL_LOADED", "u64->b", p.vehicle.hash)
        if okL and loaded == true then
            p.stage = "create"
        elseif p.elapsed >= 6.0 then
            pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", p.vehicle.hash)
            S.pending = nil
            write_txn(p.seq, p.vehicle.id, false, "model_timeout", p.price, S.wallet)
        end
        return
    end
    if p.stage == "create" then
        local sp = p.spawn
        local okC, taken = pcall(
            vise.native.call,
            "VISE::_CREATE_VEHICLE",
            "u64,v3,f32->i32",
            p.vehicle.hash,
            sp.x, sp.y, sp.z,
            sp.heading
        )
        if not okC then
            log_txn("seq=" .. tostring(p.seq) .. " create_error=" .. tostring(taken))
            pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", p.vehicle.hash)
            S.pending = nil
            write_txn(p.seq, p.vehicle.id, false, "spawn_unavailable", p.price, S.wallet)
            return
        end
        if taken == 0 then
            if p.elapsed >= timeout then
                pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", p.vehicle.hash)
                S.pending = nil
                write_txn(p.seq, p.vehicle.id, false, "spawn_timeout", p.price, S.wallet)
            end
            return
        end
        if taken ~= 1 then
            pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", p.vehicle.hash)
            S.pending = nil
            write_txn(p.seq, p.vehicle.id, false, "spawn_refused", p.price, S.wallet)
            return
        end
        log_txn(string.format("seq=%d req=%d spawn_ok status=VISE", p.seq, p.req_id))
        S.release_models[#S.release_models + 1] = { hash = p.vehicle.hash, timer = 3.0 }
        add_claim(p)
        local ok, res, old_balance = eco.spend(p.price, cfg.store.currency_item, cfg.store.pathset_wallet, cfg.store.max_balance_entries)
        if not ok then
            S.pending = nil
            write_txn(p.seq, p.vehicle.id, false, "spend_failed_" .. tostring(res), p.price, S.wallet)
            return
        end
        p.stage = "verify"
        p.verify_elapsed = 0.0
        if old_balance ~= nil then
            p.old_balance = old_balance
        end
        log_txn(string.format(
            "seq=%d req=%d spend_issued res=%s expect=%d->%d",
            p.seq, p.req_id, tostring(res), p.old_balance, p.old_balance - p.price
        ))
        return
    end
    if p.stage == "verify" then
        p.verify_elapsed += step
        local delay = if type(cfg.store.verify_delay_s) == "number" then cfg.store.verify_delay_s else 0.25
        if p.verify_elapsed >= delay then
            local now_balance = eco.get_balance(cfg.store.currency_item, cfg.store.pathset_wallet, cfg.store.max_balance_entries)
            if now_balance ~= nil then
                S.wallet = now_balance
                S.view.wallet = now_balance
                local expected = p.old_balance - p.price
                if now_balance == expected then
                    S.pending = nil
                    write_txn(p.seq, p.vehicle.id, true, "ok", p.price, now_balance)
                elseif p.elapsed >= timeout then
                    S.pending = nil
                    local reason = if now_balance < p.old_balance then "deduct_mismatch" else "deduct_unverified"
                    write_txn(p.seq, p.vehicle.id, false, reason, p.price, now_balance)
                end
            elseif p.elapsed >= timeout then
                S.pending = nil
                write_txn(p.seq, p.vehicle.id, false, "deduct_unverified", p.price, S.wallet)
            end
        end
    end
end

function MFStore.init(config: any, native: any, economy: any): ()
    deps.config = config
    deps.native = native
    deps.economy = economy
    S.inited = true
    S.view.wallet = -1
    S.view.last_txn = nil
    log("viBay store ready (VISE Luau phone app; catalog vehicles=" .. tostring(#config.catalog.vehicles) .. ")")
end

-- Phone app open signal from the UI tick (pure state write, no native calls).
function MFStore.set_ui_phone_open(open: boolean): ()
    S.ui_phone_open = open == true
end

-- Safe to call from the render thread (no native calls, just queues a request).
function MFStore.queue_purchase(vid: string): boolean
    if S.request ~= nil or S.pending ~= nil then
        return false
    end
    S.request = vid
    return true
end

-- Read-only snapshot for the phone UI (render thread).
function MFStore.get_view(): any
    return S.view
end

function MFStore.is_busy(): boolean
    return S.pending ~= nil or S.request ~= nil
end

function MFStore.get_last_txn(): any
    return S.last_txn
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
    local okp, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if okp and type(ped) == "string" then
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

        -- In-tick purchase request from the phone UI.
        if S.request ~= nil then
            local vid = S.request
            S.request = nil
            S.next_cmd_seq += 1
            local okq, reason = start_purchase(vid, S.next_cmd_seq)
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

        S.view.busy = S.pending ~= nil or S.request ~= nil

        -- Airport access: a viBay-owned aircraft inside Vice City International
        -- Airport suppresses the restricted-area law incidents for that frame.
        local access = false
        local access_id = nil
        local air = cfg.store.airport
        if type(air) == "table" then
            local okV, cur = pcall(vise.native.call, "PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
            if okV and type(cur) == "string" then
                local info = S.owned_handles[cur]
                if info ~= nil and info.category == "air" then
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
    end

    -- Keep wallet balance reasonably fresh for the phone UI.
    S.wallet_timer += step
    if S.wallet_timer >= 0.5 then
        S.wallet_timer = 0.0
        refresh_wallet()
    end
    S.view.busy = S.pending ~= nil or S.request ~= nil
end

function MFStore.state()
    return S
end

return MFStore
