-- PhoneKit Luau module: app-agnostic VISE 0.8.0 phone bridge.
--
-- Unified interface:
--   PhoneKit.init(opts)
--   PhoneKit.register_app({ id, label, icon, token?, hotkey?, on_open?, on_close?, on_key? })
--   PhoneKit.unregister_app(id)
--   PhoneKit.open_app(id)
--   PhoneKit.close_app(id, reason?)
--   PhoneKit.is_open(id) / PhoneKit.active_app() / PhoneKit.get_app(id)
--   PhoneKit.available() / PhoneKit.tick(dt)
--   PhoneKit.emit(event, payload) / PhoneKit.on(event, handler)
--
-- Generic VISE events (shared with the native PhoneKit module and apps):
--   phonekit:open   { app, source }    (this module -> native/apps)
--   phonekit:close  { app, reason }    (this module -> native/apps)
--   phonekit:closed { app, reason? }   (native PhoneKit -> this module/apps)
--   phonekit:key    { app, key }       (native keyboard / Luau gamepad -> apps)
--
-- No app names, catalog data, store logic or UI rendering live here.

local PhoneKit = {}

local S = {
    inited = false,
    apps = {},
    order = {},
    active_id = nil,
    hooks_installed = false,
}

local function log(msg: any): ()
    vise.log("[PhoneKit] " .. tostring(msg))
end

local function safe_emit(name: string, payload: any?): ()
    if type(vise) == "table" and type(vise.events) == "table" and type(vise.events.emit) == "function" then
        pcall(vise.events.emit, name, payload)
    end
end

local function hash_token(id: string): number
    local h = 5381
    for i = 1, #id do
        h = (h * 33 + string.byte(id, i)) % 4294967296
    end
    if h == 0 then
        h = 1347109200 -- 'PKAP'
    end
    return math.floor(h)
end

local function app_of(payload: any): string?
    if type(payload) == "table" then
        if type(payload.app) == "string" then
            return payload.app
        end
        if type(payload.id) == "string" then
            return payload.id
        end
    end
    return nil
end

local function on_native_closed(payload: any): ()
    local id = app_of(payload) or S.active_id
    if id == nil or id ~= S.active_id then
        return
    end
    local app = S.apps[id]
    S.active_id = nil
    if app ~= nil then
        pcall(vise.gameui.phone.overlay_set, app.token, false, app.label)
        log("closed by native app=" .. tostring(id))
        if type(app.on_close) == "function" then
            pcall(app.on_close, "app_closed")
        end
    end
end

local function on_key_event(payload: any): ()
    local id = app_of(payload)
    if id == nil or id ~= S.active_id then
        return
    end
    local app = S.apps[id]
    if app ~= nil and type(app.on_key) == "function" and type(payload) == "table" and type(payload.key) == "string" then
        pcall(app.on_key, payload.key)
    end
end

function PhoneKit.init(opts: any?): boolean
    if S.inited then
        return true
    end
    S.inited = true
    if type(vise) == "table" and type(vise.events) == "table" and type(vise.events.on) == "function" then
        pcall(vise.events.on, "phonekit:closed", on_native_closed)
        pcall(vise.events.on, "phonekit:key", on_key_event)
        S.hooks_installed = true
    end
    log("Luau module loaded")
    return true
end

function PhoneKit.available(): boolean
    return type(vise) == "table" and type(vise.gameui) == "table"
        and type(vise.gameui.available) == "function" and vise.gameui.available() == true
end

local function open_local(app: any, source: string): ()
    if S.active_id ~= nil then
        return
    end
    S.active_id = app.id
    pcall(vise.gameui.phone.overlay_set, app.token, true, app.label)
    log("opened app=" .. tostring(app.id) .. " source=" .. tostring(source))
    safe_emit("phonekit:open", { app = app.id, source = source })
    if type(app.on_open) == "function" then
        pcall(app.on_open, { app = app.id, source = source })
    end
end

local function close_local(app: any, reason: string): ()
    if S.active_id ~= app.id then
        return
    end
    S.active_id = nil
    pcall(vise.gameui.phone.overlay_set, app.token, false, app.label)
    log("closed app=" .. tostring(app.id) .. " reason=" .. tostring(reason))
    safe_emit("phonekit:close", { app = app.id, reason = reason })
    if type(app.on_close) == "function" then
        pcall(app.on_close, reason)
    end
end

local function pad_key(): string?
    if type(vise.input) ~= "table" or type(vise.input.pad_just_pressed) ~= "function" then
        return nil
    end
    local p = vise.input.pad_just_pressed
    if p("DPAD_UP") then
        return "up"
    elseif p("DPAD_DOWN") then
        return "down"
    elseif p("DPAD_LEFT") then
        return "left"
    elseif p("DPAD_RIGHT") then
        return "right"
    elseif p("A") then
        return "enter"
    elseif p("B") then
        return "back"
    elseif p("LB") then
        return "left"
    elseif p("RB") then
        return "right"
    end
    return nil
end

function PhoneKit.register_app(opts: any): boolean
    if type(opts) ~= "table" or type(opts.id) ~= "string" or opts.id == "" then
        return false
    end
    local id = opts.id
    if S.apps[id] ~= nil then
        return false
    end
    local label = if type(opts.label) == "string" and opts.label ~= "" then opts.label else id
    local icon = if type(opts.icon) == "string" and opts.icon ~= "" then opts.icon else nil
    local token = opts.token
    if type(token) ~= "number" then
        token = hash_token(id)
    end
    local app = {
        id = id,
        label = label,
        icon = icon,
        token = token,
        hotkey = if type(opts.hotkey) == "string" then opts.hotkey else nil,
        on_open = opts.on_open,
        on_close = opts.on_close,
        on_key = opts.on_key,
        tile_id = nil,
        icon_key = nil,
        tile_retry = 0.0,
        logged_tile = false,
    }
    S.apps[id] = app
    S.order[#S.order + 1] = id
    log("registered app=" .. id .. " label=" .. label)
    return true
end

function PhoneKit.unregister_app(id: string): boolean
    local app = S.apps[id]
    if app == nil then
        return false
    end
    if S.active_id == id then
        close_local(app, "unregistered")
    end
    if type(vise) == "table" and type(vise.gameui) == "table" and type(vise.gameui.phone) == "table"
        and app.tile_id ~= nil and type(vise.gameui.phone.app_remove) == "function" then
        pcall(vise.gameui.phone.app_remove, app.tile_id)
    end
    S.apps[id] = nil
    for i = 1, #S.order do
        if S.order[i] == id then
            table.remove(S.order, i)
            break
        end
    end
    return true
end

function PhoneKit.get_app(id: string): any?
    return S.apps[id]
end

function PhoneKit.active_app(): string?
    return S.active_id
end

function PhoneKit.is_open(id: string): boolean
    return S.active_id == id
end

function PhoneKit.open_app(id: string, source: string?): boolean
    local app = S.apps[id]
    if app == nil then
        return false
    end
    if not PhoneKit.available() then
        return false
    end
    local phone = vise.gameui.phone
    local ok, res, why = pcall(phone.open_app, id)
    log("open_app id=" .. id .. " ok=" .. tostring(ok) .. " res=" .. tostring(res) .. " why=" .. tostring(why))
    if ok and res then
        if type(source) == "string" then
            -- The actual open event arrives through app_poll; source is informational.
        end
        return true
    end
    return false
end

function PhoneKit.close_app(id: string, reason: string?): boolean
    local app = S.apps[id]
    if app == nil or S.active_id ~= id then
        return false
    end
    close_local(app, if type(reason) == "string" and reason ~= "" then reason else "closed")
    return true
end

function PhoneKit.emit(name: string, payload: any?): ()
    safe_emit(name, payload)
end

function PhoneKit.on(name: string, fn: any): any?
    if type(vise) ~= "table" or type(vise.events) ~= "table" or type(vise.events.on) ~= "function" then
        return nil
    end
    local ok, token = pcall(vise.events.on, name, fn)
    if ok then
        return token
    end
    return nil
end

function PhoneKit.tick(dt: number): ()
    if not S.inited then
        PhoneKit.init()
    end
    if not PhoneKit.available() then
        return
    end
    local step = if type(dt) == "number" and dt > 0.0 then dt else (1.0 / 60.0)
    if step < 0.001 then
        step = 0.001
    elseif step > 0.25 then
        step = 0.25
    end
    local phone = vise.gameui.phone
    local phone_open = phone.is_open()

    -- Register home-screen tiles only while the phone grid is open. Calling app_add while the
    -- phone is closed returns a numeric id with "pending fill=closed" but the tile never lands,
    -- which made the viBay app entry disappear after a script hot-reload.
    for i = 1, #S.order do
        local app = S.apps[S.order[i]]
        if app ~= nil and app.tile_id == nil and phone_open then
            app.tile_retry -= step
            if app.icon_key == nil and app.icon ~= nil then
                local key, kreason = vise.gameui.picture_load(app.icon)
                if type(key) == "string" then
                    app.icon_key = key
                elseif app.tile_retry <= 0.0 then
                    log("icon not ready app=" .. app.id .. ": " .. tostring(key) .. " " .. tostring(kreason))
                    app.tile_retry = 2.0
                end
            end
            if app.icon_key ~= nil and app.tile_retry <= 0.0 then
                local id, reason = phone.app_add(app.id, app.label, app.icon_key)
                if type(id) == "number" then
                    app.tile_id = id
                    log("phone tile tracked app=" .. app.id .. " id=" .. tostring(id))
                else
                    app.tile_retry = 2.0
                    if not app.logged_tile then
                        app.logged_tile = true
                        log("phone tile queued app=" .. app.id .. ": " .. tostring(id) .. " " .. tostring(reason))
                    end
                end
            end
        end
    end

    -- Consume tile launches.
    for i = 1, #S.order do
        local app = S.apps[S.order[i]]
        if app ~= nil and app.tile_id ~= nil and S.active_id == nil then
            local okp, count = pcall(phone.app_poll, app.tile_id)
            if okp and type(count) == "number" then
                if app.poll_baseline == nil then
                    -- First poll after registering the tile reports the registration/focus count;
                    -- treat it as the baseline so viBay does not auto-open or reopen after Ctrl-close.
                    app.poll_baseline = count
                    app.last_poll_count = count
                elseif count > app.last_poll_count then
                    app.last_poll_count = count
                    open_local(app, "tile")
                end
            end
        end
    end

    -- Phone closed from the game side.
    if S.active_id ~= nil then
        local active = S.apps[S.active_id]
        if active ~= nil and not phone_open then
            close_local(active, "phone_closed")
        end
    end

    -- Generic hotkey launch (e.g. F8 diagnostic).
    if phone_open and S.active_id == nil and type(vise.input) == "table" and type(vise.input.just_pressed) == "function" then
        for i = 1, #S.order do
            local app = S.apps[S.order[i]]
            if app ~= nil and app.hotkey ~= nil and vise.input.just_pressed(app.hotkey) then
                PhoneKit.open_app(app.id, "hotkey")
                break
            end
        end
    end

    -- Gamepad navigation forwarded as generic phonekit:key events.
    if S.active_id ~= nil and phone_open then
        local k = pad_key()
        if k ~= nil then
            safe_emit("phonekit:key", { app = S.active_id, key = k })
        end
    end
end

return PhoneKit
