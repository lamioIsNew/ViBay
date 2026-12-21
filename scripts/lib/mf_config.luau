-- MoreFun (MF) configuration (Phase 2 - viBay vehicle store)
-- Loaded via `require("mf_config")` from scripts/lib/mf_config.luau.
-- Zero native calls, zero side effects.

local MFConfig = {
    mod = "MoreFun",
    version = "0.2.0",
    phase = "phase2-vibay",

    debug = true,

    log = {
        prefix = "[MF]",
        probe_prefix = "[MF][PROBE]",
        txn_prefix = "[MF][TXN]",
        max_bytes = 220,
    },

    -- Read-only Phase 1 probe remains available for diagnostics.
    probe = {
        enabled = true,
        delay_ms = 1200,
        include_presence_scan = false,
        include_currency_reads = false,
    },

    modules = {
        economy = { enabled = true },
        vehicles = { enabled = true },
        weapons = { enabled = false },
        properties = { enabled = false },
        ui = { enabled = true },
    },

    -- viBay external overlay / phone app settings.
    store = {
        menu_id = "morefun",
        currency_item = 0x7C407083,
        pathset_wallet = 0x96F2DE61,
        -- Pickup point within 1 mile of the player (vehicle is handed over at this point).
        spawn_offset_m = 75.0,
        max_balance_entries = 8,
        sync_interval_s = 0.25,
        pending_timeout_s = 12.0,
        verify_delay_s = 0.25,
        -- Vice City International Airport restricted area (world XY bounds).
        -- Owned viBay aircraft inside these bounds suppress airport law incidents;
        -- on foot, in vehicles, or in unowned aircraft the vanilla restriction applies.
        airport = {
            min_x = -3500.0,
            max_x = -1600.0,
            min_y = -2100.0,
            max_y = -300.0,
        },
    },

    -- Vehicle catalog. Models are existing base-game vehicle archetypes only;
    -- no custom vehicle or art assets are added. Prices are chosen by MoreFun.
    -- md5/sha256 (not security-critical) irrelevant; hash = mm3_64(model_name).
    catalog = {
        vehicles = {
            { id = "futo", name = "Futo", brand = "Karin", category = "car", model = "futo", hash = "0x4C4015FEB328AF2C", price = 18000, shot = "futo.png" }, -- vise-validate: model-hash
            { id = "sanchez", name = "Sanchez", brand = "Maibatsu", category = "bike", model = "sanchez", hash = "0x10D323D555AC74DB", price = 7500, shot = "sanchez.png" }, -- vise-validate: model-hash
            { id = "manchez", name = "Manchez", brand = "Maibatsu", category = "bike", model = "manchez", hash = "0x502184DCCEADEC47", price = 9500, shot = "manchez.png" }, -- vise-validate: model-hash
            { id = "dinghy", name = "Dinghy", brand = "Nagasaki", category = "sea", model = "dinghy", hash = "0xCA0D7CD291657C2A", price = 32000, shot = "dinghy.png" }, -- vise-validate: model-hash
            { id = "buffalo", name = "Buffalo", brand = "Bravado", category = "car", model = "buffalo", hash = "0x4A107770FE63D53A", price = 42000, shot = "buffalo.png" }, -- vise-validate: model-hash
            { id = "sultan", name = "Sultan", brand = "Karin", category = "car", model = "sultan", hash = "0x17E47FD641C94862", price = 55000, shot = "sultan.png" }, -- vise-validate: model-hash
            { id = "banshee", name = "Banshee", brand = "Bravado", category = "car", model = "banshee", hash = "0x4892BE1F9E76DE37", price = 145000, shot = "banshee.png" }, -- vise-validate: model-hash
            { id = "comet7", name = "Comet", brand = "Pfister", category = "car", model = "comet7", hash = "0xF061C09618DF81F2", price = 185000, shot = "comet7.png" }, -- vise-validate: model-hash
            { id = "cheetah2", name = "Cheetah", brand = "Grotti", category = "car", model = "cheetah2", hash = "0xA7F6AF9F0637077C", price = 295000, shot = "cheetah2.png" }, -- vise-validate: model-hash
            { id = "akane", name = "Akane", brand = "Karin", category = "car", model = "akane", hash = "0x81C17FD1616D25F4", price = 65000, shot = "akane.png" }, -- vise-validate: model-hash
            { id = "sandking_4dr", name = "Sandking", brand = "Vapid", category = "car", model = "sandking_4dr", hash = "0x5414B212485DF7C9", price = 135000, shot = "sandking_4dr.png" }, -- vise-validate: model-hash
            { id = "marquis", name = "Marquis", brand = "Dinka", category = "sea", model = "marquis", hash = "0xBACEFD457E065833", price = 240000, shot = "marquis.png" }, -- vise-validate: model-hash
            { id = "dodo", name = "Dodo", brand = "Mammoth", category = "air", model = "dodo", hash = "0xAFBE251620DAF34D", price = 480000, shot = "dodo.png" }, -- vise-validate: model-hash
            { id = "maverick", name = "Maverick", brand = "Western", category = "air", model = "maverick", hash = "0x7261F9EAA39B720E", price = 950000, shot = "maverick.png" }, -- vise-validate: model-hash
            { id = "buzzard", name = "Buzzard", brand = "Western", category = "air", model = "buzzard", hash = "0x964E35F77D2E6F77", price = 1850000, shot = "buzzard.png" }, -- vise-validate: model-hash
            { id = "airgator", name = "Airgator", brand = "Mammoth", category = "air", model = "airgator", hash = "0x10880FEC5B245C35", price = 720000, shot = "airgator.png" }, -- vise-validate: model-hash
            { id = "lazer", name = "P-996 Lazer", brand = "Western", category = "air", model = "lazer", hash = "0x6C0088BE0B1440A1", price = 6500000, shot = "lazer.png" }, -- vise-validate: model-hash
            { id = "rhino", name = "Rhino", brand = "HVY", category = "car", model = "rhino", hash = "0x833F7939ECB6A4E3", price = 3200000, shot = "rhino.png" }, -- vise-validate: model-hash
        },
    },

    ui = {
        entry = "vibay_phone_app",
        menu_id = "morefun",
        menu_title = "viBay",
        -- Normalized (0..1) phone screen rect; matches VISE 0.8.0 default for 16:9.
        -- Calibrate here if the in-phone app does not align with the phone screen.
        phone_rect = { x = 0.775, y = 0.445, w = 0.175, h = 0.485 },
    },
}

return MFConfig
