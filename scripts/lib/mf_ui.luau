-- viBay phone UI bridge (VISE 0.8.0+ PhoneKit integration)
-- Registers the viBay tile on the game's phone home screen through VISE's
-- native phone hooks, detects launches, and communicates app open/close and
-- gamepad input to the PhoneKit native plugin (which renders the real in-phone
-- UI into the game's phone render target). No VISE UI canvas/window overlay is
-- used here.

local MFUi = {}

local deps = {
    config = nil,
    store = nil,
    native = nil,
}

local TOKEN = 0x56494241 -- 'VIBA'

local UI = {
    app_id = nil,
    icon_key = nil,
    app_open = false,
    rect_init = false,
    tile_retry = 0.0,
    logged_tile = false,
    closed_hook = nil,
}

local function ui_log(msg: any): ()
    local n = deps.native
    if type(n) == "table" and type(n.log) == "function" then
        n.log("[UI] " .. tostring(msg))
    else
        vise.log("[MF][UI] " .. tostring(msg))
    end
end

local function safe_emit(name: string, payload: any?): ()
    if type(vise) == "table" and type(vise.events) == "table" and type(vise.events.emit) == "function" then
        pcall(vise.events.emit, name, payload)
    end
end

local function close_local(reason: string): ()
    if not UI.app_open then
        return
    end
    UI.app_open = false
    pcall(vise.gameui.phone.overlay_set, TOKEN, false, "viBay")
    ui_log("closed: " .. tostring(reason))
    safe_emit("vibay:close", { reason = reason })
end

local function open_local(): ()
    if UI.app_open then
        return
    end
    UI.app_open = true
    pcall(vise.gameui.phone.overlay_set, TOKEN, true, "viBay")
    ui_log("opened")
    safe_emit("vibay:open", { source = "tile" })
end

function MFUi.init(config: any, store: any, native: any): ()
    deps.config = config
    deps.store = store
    deps.native = native
    -- PhoneKit tells us when its own Back key closed the app UI.
    if type(vise) == "table" and type(vise.events) == "table" and type(vise.events.on) == "function" then
        local ok, token = pcall(vise.events.on, "vibay:closed", function(payload: any)
            UI.app_open = false
            pcall(vise.gameui.phone.overlay_set, TOKEN, false, "viBay")
            ui_log("plugin closed app")
        end)
        if ok then
            UI.closed_hook = token
        end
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

function MFUi.tick(dt: number): ()
    if deps.config == nil or deps.store == nil then
        return
    end
    local step = if type(dt) == "number" and dt > 0.0 then dt else (1.0 / 60.0)
    if step < 0.001 then
        step = 0.001
    elseif step > 0.25 then
        step = 0.25
    end

    if type(vise.gameui) ~= "table" or not vise.gameui.available() then
        return
    end
    local phone = vise.gameui.phone

    -- Register the home-screen tile (retry until GameUI has the phone ready).
    if UI.app_id == nil then
        UI.tile_retry -= step
        if UI.icon_key == nil then
            local key, kreason = vise.gameui.picture_load("vibay/icon.png")
            if type(key) == "string" then
                UI.icon_key = key
            elseif UI.tile_retry <= 0.0 then
                ui_log("icon not ready: " .. tostring(key) .. " " .. tostring(kreason))
                UI.tile_retry = 2.0
            end
        end
        if UI.icon_key ~= nil and UI.tile_retry <= 0.0 then
            local id, reason = phone.app_add("vibay", "viBay", UI.icon_key)
            if type(id) == "number" then
                UI.app_id = id
                if not UI.logged_tile then
                    UI.logged_tile = true
                    ui_log("phone tile tracked id=" .. tostring(id))
                end
            else
                UI.tile_retry = 2.0
                if not UI.logged_tile then
                    UI.logged_tile = true
                    ui_log("phone tile queued: " .. tostring(id) .. " " .. tostring(reason))
                end
            end
        end
    end

    local phone_open = phone.is_open()

    if UI.app_id ~= nil then
        local okp, count = pcall(phone.app_poll, UI.app_id)
        if okp and type(count) == "number" and count > 0 then
            open_local()
        end
    end

    if UI.app_open and not phone_open then
        close_local("phone_closed")
    end

    -- Diagnostic hotkey: F8 queues the viBay tile launch through VISE.
    if phone_open and type(vise.input) == "table" and type(vise.input.just_pressed) == "function" then
        if vise.input.just_pressed("F8") then
            local oko, reaso = phone.open_app("vibay")
            ui_log("F8 open_app ok=" .. tostring(oko) .. " r=" .. tostring(reaso))
        end
    end

    if UI.app_open and phone_open then
        local k = pad_key()
        if k ~= nil then
            safe_emit("vibay:key", { key = k })
        end
    end
end

return MFUi
