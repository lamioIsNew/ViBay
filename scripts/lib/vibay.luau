-- viBay module: marketplace logic + app registration on top of PhoneKit.
--
-- Unified interface:
--   ViBay.init({ config, native, economy, catalog, store?, phonekit? })
--   ViBay.tick(dt)
--   ViBay.purchase(product_id, mode?)      -- "buy" (default) or "ammo"
--   ViBay.get_state() / ViBay.get_view()
--   ViBay.is_owned(product_id)
--   ViBay.request_state()
--   ViBay.emit(event, payload) / ViBay.on(event, handler)
--   ViBay.info()
--
-- App events (consumed by the native viBay module and external callers):
--   vibay:state, vibay:wallet, vibay:owned, vibay:txn
--   vibay:buy   { id, mode }                (native viBay UI -> this module)
--   vibay:open / vibay:close / vibay:closed (lifecycle mirrors of PhoneKit)
--
-- PhoneKit remains app-agnostic; viBay registers the `vibay` app through
-- PhoneKit.register_app and receives generic phonekit:* lifecycle/key events.

local ViBay = {}

local deps = {
    config = nil,
    native = nil,
    economy = nil,
    catalog = nil,
    store = nil,
    phonekit = nil,
}

local S = {
    inited = false,
    app_registered = false,
    listeners = {},
}

local function log(msg: any): ()
    local n = deps.native
    if type(n) == "table" and type(n.log) == "function" then
        n.log("[viBay] " .. tostring(msg))
    else
        vise.log("[viBay] " .. tostring(msg))
    end
end

local function safe_emit(name: string, payload: any?): ()
    if type(vise) == "table" and type(vise.events) == "table" and type(vise.events.emit) == "function" then
        pcall(vise.events.emit, name, payload)
    end
end

local function get_phonekit(): any
    if deps.phonekit ~= nil then
        return deps.phonekit
    end
    local ok, mod = pcall(require, "phonekit")
    if ok and type(mod) == "table" then
        deps.phonekit = mod
        return mod
    end
    return nil
end

local function get_store(): any
    if deps.store ~= nil then
        return deps.store
    end
    local ok, mod = pcall(require, "mf_store")
    if ok and type(mod) == "table" then
        deps.store = mod
        return mod
    end
    return nil
end

function ViBay.info(): any
    return {
        api = 1,
        id = "vibay",
        name = "viBay",
        version = "0.3.0",
        phonekit_app = "vibay",
    }
end

local function on_app_open(payload: any): ()
    local source = "tile"
    if type(payload) == "table" and type(payload.source) == "string" then
        source = payload.source
    end
    local store = get_store()
    if store ~= nil and type(store.set_ui_phone_open) == "function" then
        pcall(store.set_ui_phone_open, true)
    end
    log("app opened source=" .. tostring(source))
    safe_emit("vibay:open", { source = source })
end

local function on_app_close(reason: any): ()
    local why = if type(reason) == "string" and reason ~= "" then reason else "closed"
    local store = get_store()
    if store ~= nil and type(store.set_ui_phone_open) == "function" then
        pcall(store.set_ui_phone_open, false)
    end
    log("app closed reason=" .. tostring(why))
    safe_emit("vibay:close", { reason = why })
    safe_emit("vibay:closed", { reason = why })
end

function ViBay.init(opts: any): boolean
    if S.inited then
        return true
    end
    if type(opts) ~= "table" then
        return false
    end
    deps.config = opts.config
    deps.native = opts.native
    deps.economy = opts.economy
    deps.catalog = opts.catalog
    deps.store = opts.store or get_store()
    deps.phonekit = opts.phonekit or get_phonekit()

    local store = deps.store
    local phonekit = deps.phonekit
    if type(store) ~= "table" or type(store.init) ~= "function" then
        return false
    end
    if type(phonekit) ~= "table" or type(phonekit.register_app) ~= "function" then
        return false
    end

    local ok_s, err_s = pcall(store.init, deps.config, deps.native, deps.economy, deps.catalog)
    if not ok_s then
        log("store init failed: " .. tostring(err_s))
        return false
    end

    pcall(phonekit.init)

    -- Register the viBay app with PhoneKit's generic phone bridge.
    if not S.app_registered then
        local ok_r, registered = pcall(phonekit.register_app, {
            id = "vibay",
            label = "viBay",
            icon = "vibay/icon.png",
            token = 0x56494241, -- legacy overlay lock token 'VIBA'
            hotkey = "F8",
            on_open = on_app_open,
            on_close = on_app_close,
        })
        if ok_r and registered == true then
            S.app_registered = true
        else
            log("PhoneKit app registration failed: " .. tostring(registered))
            return false
        end
    end

    S.inited = true
    log("module ready (store=ok phonekit=ok app=vibay)")
    return true
end

function ViBay.is_ready(): boolean
    return S.inited
end

function ViBay.tick(dt: number): ()
    if not S.inited then
        return
    end
    local store = deps.store
    if store ~= nil and type(store.tick) == "function" then
        store.tick(dt)
    end
end

function ViBay.purchase(product_id: string, mode: string?): boolean
    if not S.inited then
        return false
    end
    local store = deps.store
    if store == nil or type(store.queue_purchase) ~= "function" then
        return false
    end
    local m = if type(mode) == "string" then mode else "buy"
    return store.queue_purchase(product_id, m)
end

function ViBay.request_state(): ()
    local store = deps.store
    if store ~= nil and type(store.emit_full_state) == "function" then
        store.emit_full_state()
    end
end

function ViBay.get_view(): any
    local store = deps.store
    if store ~= nil and type(store.get_view) == "function" then
        return store.get_view()
    end
    return nil
end

function ViBay.get_state(): any
    local store = deps.store
    local view = ViBay.get_view()
    local last = if store ~= nil and type(store.get_last_txn) == "function" then store.get_last_txn() else nil
    local wallet = if type(view) == "table" and type(view.wallet) == "number" then view.wallet else -1
    local busy = type(view) == "table" and view.busy == true
    return {
        app = "vibay",
        ready = S.inited,
        phonekit_app = "vibay",
        wallet = wallet,
        busy = busy,
        phone_open = type(view) == "table" and view.phone_open == true,
        last_txn = last,
        owned_vehicles = type(view) == "table" and view.owned_vehicles or {},
        owned_weapons = type(view) == "table" and view.owned_weapons or {},
        owned_properties = type(view) == "table" and view.owned_properties or {},
        catalog = deps.catalog,
    }
end

function ViBay.is_owned(product_id: string): boolean
    local view = ViBay.get_view()
    if type(view) ~= "table" then
        return false
    end
    return (type(view.owned_vehicles) == "table" and view.owned_vehicles[product_id] == true)
        or (type(view.owned_weapons) == "table" and view.owned_weapons[product_id] == true)
        or (type(view.owned_properties) == "table" and view.owned_properties[product_id] == true)
end

function ViBay.emit(name: string, payload: any?): ()
    safe_emit(name, payload)
end

function ViBay.on(name: string, fn: any): any?
    if type(vise) ~= "table" or type(vise.events) ~= "table" or type(vise.events.on) ~= "function" then
        return nil
    end
    local ok, token = pcall(vise.events.on, name, fn)
    if ok then
        return token
    end
    return nil
end

return ViBay
