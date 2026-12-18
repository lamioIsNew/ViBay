-- MoreFun (MF) viBay in-phone app for VISE 0.8.0+
-- Registers a viBay tile on the game's phone home screen (VISE native phone
-- hooks), handles launches via phone.app_poll, and draws the store clipped to
-- the calibrated phone screen rectangle using VISE's in-game DX12 UI canvas.
-- No external window/process and no separate window overlay.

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
    active_category = "all",
    selected = 1,
    page_size = 3,
    status = "Select a vehicle and press ENTER to buy.",
    status_kind = "info",
    last_txn_seq = 0,
    rect_init = false,
    tile_retry = 0.0,
    logged_no_overlay = false,
    logged_tile = false,
}

local CATEGORIES = {
    { id = "all", label = "All" },
    { id = "car", label = "Cars" },
    { id = "bike", label = "Bikes" },
    { id = "air", label = "Air" },
    { id = "sea", label = "Sea" },
}

local function ui_log(msg: any): ()
    local n = deps.native
    if type(n) == "table" and type(n.log) == "function" then
        n.log("[UI] " .. tostring(msg))
    else
        vise.log("[MF][UI] " .. tostring(msg))
    end
end

local function format_money(v: number): string
    local neg = v < 0
    local s = tostring(math.floor(math.abs(v)))
    local out = ""
    while #s > 3 do
        local split = #s - 3
        local tail = string.sub(s, split + 1)
        s = string.sub(s, 1, split)
        out = if out == "" then tail else (tail .. "," .. out)
    end
    out = if out == "" then s else (s .. "," .. out)
    return if neg then ("-" .. out) else out
end

local function friendly_reason(r: string): string
    if r == "insufficient_funds" then
        return "not enough cash"
    elseif r == "phone_closed" then
        return "phone closed"
    elseif r == "model_timeout" then
        return "vehicle model not ready"
    elseif r == "spawn_timeout" then
        return "delivery timeout"
    elseif r == "spawn_refused" or r == "spawn_unavailable" then
        return "delivery failed"
    elseif r == "deduct_unverified" or r == "deduct_mismatch" then
        return "payment not confirmed"
    elseif r == "busy" then
        return "another order is processing"
    elseif string.sub(r, 1, 12) == "spend_failed" then
        return "payment failed"
    end
    return r
end

local function filtered_indices(): { number }
    local cfg = deps.config
    local list = cfg.catalog.vehicles
    local out = {}
    for i = 1, #list do
        local v = list[i]
        if UI.active_category == "all" or v.category == UI.active_category then
            out[#out + 1] = i
        end
    end
    return out
end

local function category_label(id: string): string
    for i = 1, #CATEGORIES do
        if CATEGORIES[i].id == id then
            return CATEGORIES[i].label
        end
    end
    return id
end

local function close_app(reason: string): ()
    if not UI.app_open then
        return
    end
    UI.app_open = false
    pcall(vise.gameui.phone.overlay_set, TOKEN, false, "viBay")
    ui_log("closed: " .. tostring(reason))
end

local function open_app(): ()
    if UI.app_open then
        return
    end
    UI.app_open = true
    UI.status = "Select a vehicle and press ENTER to buy."
    UI.status_kind = "info"
    pcall(vise.gameui.phone.overlay_set, TOKEN, true, "viBay")
    ui_log("opened")
end

local function switch_category(delta: number): ()
    local cur = 1
    for i = 1, #CATEGORIES do
        if CATEGORIES[i].id == UI.active_category then
            cur = i
            break
        end
    end
    local n = #CATEGORIES
    cur = ((cur - 1 + delta) % n + n) % n + 1
    UI.active_category = CATEGORIES[cur].id
    UI.selected = 1
    UI.status = "Browse " .. CATEGORIES[cur].label
    UI.status_kind = "info"
end

local function move_selection(delta: number): ()
    local list = filtered_indices()
    local n = #list
    if n == 0 then
        UI.selected = 1
        return
    end
    local s = UI.selected
    if s < 1 then
        s = 1
    elseif s > n then
        s = n
    end
    s = ((s - 1 + delta) % n + n) % n + 1
    UI.selected = s
end

local function try_buy_selected(): ()
    local list = filtered_indices()
    if #list == 0 then
        return
    end
    local s = math.clamp(UI.selected, 1, #list)
    local v = deps.config.catalog.vehicles[list[s]]
    if deps.store.is_busy() then
        UI.status = "Order in progress..."
        UI.status_kind = "busy"
        return
    end
    local ok = deps.store.queue_purchase(v.id)
    if ok then
        UI.status = "Ordering " .. v.name .. "..."
        UI.status_kind = "busy"
    else
        UI.status = "Order in progress..."
        UI.status_kind = "busy"
    end
end

function MFUi.init(config: any, store: any, native: any): ()
    deps.config = config
    deps.store = store
    deps.native = native
    vise.ui.on_hud(function()
        local ok, err = pcall(MFUi.draw)
        if not ok then
            local n = deps.native
            if type(n) == "table" and type(n.log) == "function" then
                -- pcall prevents a draw error from breaking the HUD callback
            end
        end
    end)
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

    if not vise.ui.available() then
        if not UI.logged_no_overlay then
            UI.logged_no_overlay = true
            ui_log("vise.ui unavailable; set enable_overlay = true in vise.ini")
        end
        return
    end

    if type(vise.gameui) ~= "table" or not vise.gameui.available() then
        return
    end

    -- Optional phone screen rect calibration from config.
    if not UI.rect_init then
        UI.rect_init = true
        local pr = deps.config.ui.phone_rect
        if type(pr) == "table" and type(vise.gameui.phone.set_screen_rect) == "function" then
            local okc, errc = vise.gameui.phone.set_screen_rect(pr.x, pr.y, pr.w, pr.h)
            ui_log("set_screen_rect ok=" .. tostring(okc) .. " " .. tostring(errc))
        end
    end

    -- Register the home-screen tile (retry until GameUI has the phone open/tracked).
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
            local id, reason = vise.gameui.phone.app_add("vibay", "viBay", UI.icon_key)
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

    local phone = vise.gameui.phone
    local phone_open = phone.is_open()

    if UI.app_id ~= nil then
        local okp, count = pcall(phone.app_poll, UI.app_id)
        if okp and type(count) == "number" and count > 0 then
            open_app()
        end
    end

    if UI.app_open and not phone_open then
        close_app("phone_closed")
    end
    if type(deps.store.set_ui_phone_open) == "function" then
        deps.store.set_ui_phone_open(UI.app_open and phone_open)
    end

    -- Debug/diagnostic hotkeys while developing: F8 queues the viBay tile launch
    -- through VISE (same path as selecting the tile), F7 logs the focused app.
    if phone_open and vise.input.just_pressed("F8") then
        local oko, reaso = vise.gameui.phone.open_app("vibay")
        ui_log("F8 open_app ok=" .. tostring(oko) .. " r=" .. tostring(reaso))
    end
    if phone_open and vise.input.just_pressed("F7") then
        local app, reas = vise.gameui.phone.selected_app()
        local nm = if type(app) == "table" then tostring(app.display_name) else "?"
        local aid = if type(app) == "table" then tostring(app.id) else "?"
        ui_log("F7 focused name=" .. nm .. " id=" .. aid .. " r=" .. tostring(reas))
    end

    -- Reflect transaction completion from the store view.
    local view = deps.store.get_view()
    if type(view) == "table" and view.last_txn ~= nil then
        local t = view.last_txn
        if type(t.seq) == "number" and t.seq ~= UI.last_txn_seq then
            UI.last_txn_seq = t.seq
            if t.ok then
                UI.status = string.format("Purchased %s for $%s!", tostring(t.name), format_money(t.price))
                UI.status_kind = "ok"
            else
                UI.status = "Failed: " .. friendly_reason(tostring(t.reason))
                UI.status_kind = "err"
            end
        end
    end

    if UI.app_open and phone_open then
        if vise.input.just_pressed("UP") or vise.input.pad_just_pressed("DPAD_UP") then
            move_selection(-1)
        elseif vise.input.just_pressed("DOWN") or vise.input.pad_just_pressed("DPAD_DOWN") then
            move_selection(1)
        elseif vise.input.just_pressed("LEFT") or vise.input.pad_just_pressed("DPAD_LEFT") or vise.input.pad_just_pressed("LB") then
            switch_category(-1)
        elseif vise.input.just_pressed("RIGHT") or vise.input.pad_just_pressed("DPAD_RIGHT") or vise.input.pad_just_pressed("RB") then
            switch_category(1)
        elseif vise.input.just_pressed("ENTER") or vise.input.pad_just_pressed("A") then
            try_buy_selected()
        elseif vise.input.just_pressed("BACKSPACE") or vise.input.pad_just_pressed("B") then
            close_app("back")
        end
    end
end

local function normalized_color(kind: string): (number, number, number)
    if kind == "ok" then
        return 0.31, 0.90, 0.67
    elseif kind == "err" then
        return 1.0, 0.47, 0.47
    elseif kind == "busy" then
        return 1.0, 0.86, 0.55
    end
    return 0.71, 0.75, 0.80
end

local function get_phone_rect(): (number, number, number, number)
    local vw, vh = vise.ui.viewport_size()
    if vw <= 0 or vh <= 0 then
        vw, vh = 1920, 1080
    end
    local cfg_pr = deps.config and deps.config.ui and deps.config.ui.phone_rect
    local nx, ny, nw, nh = 0.775, 0.445, 0.175, 0.485
    if type(cfg_pr) == "table" then
        nx, ny, nw, nh = cfg_pr.x or nx, cfg_pr.y or ny, cfg_pr.w or nw, cfg_pr.h or nh
    end
    local ok, rx, ry, rw, rh = pcall(vise.gameui.phone.screen_rect)
    if ok and type(rx) == "number" and type(ry) == "number" and type(rw) == "number" and type(rh) == "number" then
        nx, ny, nw, nh = rx, ry, rw, rh
    end
    local x = math.floor(nx * vw + 0.5)
    local y = math.floor(ny * vh + 0.5)
    local w = math.max(64, math.floor(nw * vw + 0.5))
    local h = math.max(96, math.floor(nh * vh + 0.5))
    return x, y, w, h
end

function MFUi.draw(): ()
    if not UI.app_open then
        return
    end
    if not vise.ui.available() then
        return
    end
    local x, y, w, h = get_phone_rect()
    local cfg = deps.config
    local list = cfg.catalog.vehicles
    local view = deps.store.get_view()
    local wallet = if type(view) == "table" and type(view.wallet) == "number" then view.wallet else -1

    vise.ui.push_clip_rect(x, y, w, h)

    -- Background
    vise.ui.draw_rect(x, y, w, h, 0.06, 0.075, 0.11, 0.97, 12)
    vise.ui.draw_rect_outline(x, y, w, h, 0.16, 0.19, 0.26, 0.95, 12, 1.0)

    -- Header
    local header_h = 34
    vise.ui.draw_rect(x, y, w, header_h, 0.09, 0.11, 0.16, 0.98, 0)
    vise.ui.draw_rect(x, y + header_h - 2, w, 2, 0.0, 0.82, 0.71, 1.0, 0)
    vise.ui.draw_text(x + 8, y + 8, "viBay", 0.95, 0.98, 1.0, 1.0)
    local cash_text = if wallet >= 0 then ("CASH $" .. format_money(wallet)) else "CASH $---"
    local cw = vise.ui.measure_text(cash_text)
    vise.ui.draw_text(x + w - 8 - math.floor(cw + 0.5), y + 8, cash_text, 0.47, 0.94, 0.78, 1.0)

    -- Category tabs
    local tabs_y = y + header_h + 3
    local tabs_h = 21
    local tabs_x = x + 5
    local tabs_w = w - 10
    local tab_w = math.floor(tabs_w / #CATEGORIES)
    for i = 1, #CATEGORIES do
        local cat = CATEGORIES[i]
        local tx = tabs_x + (i - 1) * tab_w
        local sel = cat.id == UI.active_category
        if sel then
            vise.ui.draw_rect(tx + 1, tabs_y, tab_w - 2, tabs_h, 0.0, 0.59, 0.55, 1.0, 4)
        else
            vise.ui.draw_rect(tx + 1, tabs_y, tab_w - 2, tabs_h, 0.13, 0.16, 0.23, 0.95, 4)
        end
        local tw = vise.ui.measure_text(cat.label)
        local tcol = if sel then 1.0 else 0.74
        vise.ui.draw_text(
            tx + math.floor((tab_w - math.floor(tw + 0.5)) / 2),
            tabs_y + 3,
            cat.label,
            tcol, tcol, tcol, 1.0
        )
    end

    -- Vehicle rows
    local indices = filtered_indices()
    local n = #indices
    local pages = if n == 0 then 1 else math.floor((n + UI.page_size - 1) / UI.page_size)
    if UI.selected < 1 then
        UI.selected = 1
    end
    if UI.selected > math.max(1, n) then
        UI.selected = math.max(1, n)
    end
    local page = if n == 0 then 0 else math.floor((UI.selected - 1) / UI.page_size)
    local footer_h = 32
    local pager_h = 16
    local rows_y = y + header_h + 3 + tabs_h + 5
    local rows_bottom = y + h - footer_h - pager_h - 2
    local rows_h = rows_bottom - rows_y
    local gap = 4
    local row_h = math.floor((rows_h - gap * (UI.page_size - 1)) / UI.page_size)
    if row_h < 28 then
        row_h = 28
    end
    for slot = 0, UI.page_size - 1 do
        local pos = page * UI.page_size + slot + 1
        if pos > n then
            break
        end
        local veh = list[indices[pos]]
        local ry = rows_y + slot * (row_h + gap)
        local rx = x + 6
        local rw = w - 12
        local sel = pos == UI.selected
        if sel then
            vise.ui.draw_rect(rx, ry, rw, row_h, 0.12, 0.21, 0.26, 0.98, 7)
            vise.ui.draw_rect_outline(rx, ry, rw, row_h, 0.0, 0.82, 0.71, 1.0, 7, 1.5)
        else
            vise.ui.draw_rect(rx, ry, rw, row_h, 0.11, 0.14, 0.20, 0.94, 7)
            vise.ui.draw_rect_outline(rx, ry, rw, row_h, 0.18, 0.22, 0.30, 0.9, 7, 1.0)
        end
        local img_w = 64
        local img_h = math.min(44, row_h - 10)
        local img_x = rx + 5
        local img_y = ry + math.floor((row_h - img_h) / 2)
        local drawn = vise.ui.draw_image(
            "vibay/shots/" .. tostring(veh.shot),
            img_x, img_y, img_w, img_h,
            1.0, 1.0, 1.0, 1.0
        )
        if not drawn then
            vise.ui.draw_rect(img_x, img_y, img_w, img_h, 0.18, 0.21, 0.28, 1.0, 4)
        end
        local tx = img_x + img_w + 6
        local max_w = rx + rw - tx - 4
        local name = tostring(veh.name)
        local nw = vise.ui.measure_text(name)
        while #name > 3 and nw > max_w do
            name = string.sub(name, 1, #name - 2)
            nw = vise.ui.measure_text(name)
        end
        local name_y = ry + math.max(5, math.floor((row_h - 34) / 2))
        vise.ui.draw_text(tx, name_y, name, 0.97, 0.98, 1.0, 1.0)
        vise.ui.draw_text(tx, name_y + 19, "$" .. format_money(veh.price), 0.47, 0.94, 0.78, 1.0)
    end
    if n == 0 then
        vise.ui.draw_text(x + 16, rows_y + 20, "No vehicles in catalog.", 0.72, 0.75, 0.80, 1.0)
    end

    -- Pager
    local page_text = string.format("Page %d / %d", page + 1, pages)
    local pw = vise.ui.measure_text(page_text)
    vise.ui.draw_text(
        x + math.floor((w - math.floor(pw + 0.5)) / 2),
        rows_bottom + 2,
        page_text,
        0.66, 0.71, 0.79, 1.0
    )

    -- Footer
    local footer_y = y + h - footer_h
    vise.ui.draw_rect(x, footer_y, w, footer_h, 0.08, 0.10, 0.14, 0.98, 0)
    local sr, sg, sb = normalized_color(UI.status_kind)
    vise.ui.draw_text(x + 8, footer_y + 3, UI.status, sr, sg, sb, 1.0)
    vise.ui.draw_text(x + 8, footer_y + 18, "UP/DN Select  ENTER Buy  L/R  BKSP", 0.48, 0.53, 0.62, 1.0)

    vise.ui.pop_clip_rect()
end

return MFUi
