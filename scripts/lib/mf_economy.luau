-- MoreFun (MF) economy module: wallet snapshot + real inventory deduction.
-- Uses the game's INVENTORY pathset iteration + SPEND_ITEM transaction with a
-- script-array GUID list produced by TRY_GET_ITEMS_BY_PATHSET in the same tick.

local MFEconomy = {}

local STATE = {
    req_buf = nil,
    out_buf = nil,
    inv_id = nil,
}

local function ensure_buffers()
    if STATE.req_buf == nil then
        STATE.req_buf = buffer.create(0x200)
    end
    if STATE.out_buf == nil then
        STATE.out_buf = buffer.create(0x100)
    end
end

local function to_number(v: any): number?
    if type(v) == "number" then
        return v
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

local function read_u64(buf: any, off: number): number
    local lo = buffer.readu32(buf, off)
    local hi = buffer.readu32(buf, off + 4)
    return lo + hi * 4294967296
end

local function write_u64(buf: any, off: number, value: number): ()
    local lo = value % 4294967296
    local hi = math.floor(value / 4294967296)
    buffer.writeu32(buf, off, lo)
    buffer.writeu32(buf, off + 4, hi)
end

local function buf_data_addr(buf: any): number
    local obj = tonumber(string.match(tostring(buf), "0x(%x+)"), 16)
    return obj + 8
end

function MFEconomy.to_number(v: any): number?
    return to_number(v)
end

function MFEconomy.get_inventory_id(): number?
    if STATE.inv_id ~= nil then
        return STATE.inv_id
    end
    local okp, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if not okp or type(ped) ~= "string" then
        return nil
    end
    local oki, inv = pcall(vise.native.call, "INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED", "h->i32", ped)
    if not oki or type(inv) ~= "number" or inv == 0 or inv == -1 then
        return nil
    end
    STATE.inv_id = inv
    return inv
end

-- Returns (ok, balance, script_array_ptr). The script array lives on the script
-- stack for this tick and must be consumed (SPEND_ITEM) in the same tick.
function MFEconomy.wallet_snapshot(currency_item: number, pathset_wallet: number, max_entries: number): (boolean, number, number)
    ensure_buffers()
    local inv = MFEconomy.get_inventory_id()
    if inv == nil then
        return false, 0, 0
    end
    local out = STATE.out_buf
    for o = 0, 0x80, 4 do
        buffer.writeu32(out, o, 0)
    end
    local ok, res = pcall(
        vise.native.call,
        "INVENTORY::_INVENTORY_TRY_GET_ITEMS_BY_PATHSET",
        "i32,u32,u32,buf->b",
        inv,
        pathset_wallet,
        currency_item,
        out
    )
    if not ok or res ~= true then
        return false, 0, 0
    end
    local p0 = read_u64(out, 0)
    if p0 == 0 then
        return false, 0, 0
    end
    local total = 0
    local entries = 0
    for i = 0, max_entries - 1 do
        local ptr = p0 + 0x28 + i * 16
        local okq, q = pcall(
            vise.native.call,
            "INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_WITH_GUID",
            "i32,u64,b->u64",
            inv,
            ptr,
            false
        )
        if not okq then
            break
        end
        local qn = to_number(q)
        if qn == nil then
            break
        end
        if qn <= 0 then
            break
        end
        entries += 1
        total += qn
    end
    return entries > 0, total, p0
end

function MFEconomy.get_balance(currency_item: number, pathset_wallet: number, max_entries: number): number?
    local ok, total, _ = MFEconomy.wallet_snapshot(currency_item, pathset_wallet, max_entries)
    if not ok then
        return nil
    end
    return total
end

-- Spends `amount` from wallet currency stacks. Returns (call_ok, raw_status, old_balance).
function MFEconomy.spend(
    amount: number,
    currency_item: number,
    pathset_wallet: number,
    max_entries: number
): (boolean, any, number?)
    ensure_buffers()
    local inv = MFEconomy.get_inventory_id()
    if inv == nil then
        return false, "no_inventory", nil
    end
    local ok_snap, old_balance, p0 = MFEconomy.wallet_snapshot(currency_item, pathset_wallet, max_entries)
    if not ok_snap or p0 == 0 then
        return false, "no_wallet_stack", nil
    end
    if old_balance < amount then
        return false, "insufficient", old_balance
    end
    local req = STATE.req_buf
    for o = 0, 0x1ff, 4 do
        buffer.writeu32(req, o, 0)
    end
    local P = buf_data_addr(req)
    local L = P + 0x80
    -- SPEND_ITEM only checks descriptor+0x10 for the request type tag; a fake
    -- descriptor within our own buffer is sufficient and avoids hardcoded heap
    -- addresses across game launches.
    write_u64(req, 0x00, P + 0x180)
    buffer.writeu32(req, 0x190, 0x18D0F6AD)
    buffer.writeu32(req, 0x194, 0x23D14701)
    buffer.writeu32(req, 0x08, 0x73988b76)
    write_u64(req, 0x0C, 0)
    buffer.writeu32(req, 0x14, 0xed5c756f)
    buffer.writeu32(req, 0x18, math.floor(amount))
    buffer.writeu32(req, 0x1C, 0x39094f0)
    write_u64(req, 0x20, L)
    buffer.writeu32(req, 0x80 + 0x08, 1)
    buffer.writeu32(req, 0x80 + 0x10, 0x40)
    buffer.writeu32(req, 0x80 + 0x28, currency_item)
    write_u64(req, 0x80 + 0x30, p0)
    local ok, res = pcall(vise.native.call, "INVENTORY::_INVENTORY_SPEND_ITEM", "i32,buf->i32", inv, req)
    if not ok then
        return false, res, old_balance
    end
    return true, res, old_balance
end

function MFEconomy.reset()
    STATE.inv_id = nil
end

return MFEconomy
