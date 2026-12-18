# Phone render-target native rendering notes (GTA VI 1.0.2.1 Xbox / `game_scarlett_master.exe`)

Static reverse-engineering notes for rendering viBay/PhoneKit UI through the game's own
phone screen render target instead of an external overlay. Read-only analysis of
the local game executable `game_scarlett_master.exe`
(SHA-256 `e95020b2fa4a721db3df59fdecf75621730ac559d8835252f6c3b658d5a08993`) and
`VISE repo: docs/re-deep/phone-3d-apps-1.0.2.1.md`.

Everything below is static unless explicitly marked **unverified/live**. No game files
or repo code were modified; this file is the only output.

> **Implementation outcome (live, verified):** PhoneKit implements this through the T1
> descriptor texture override. `GRAPHICS::_ALLOCATE_RENDER_TARGET` / `_UPDATE_RENDER_TARGET_ON_ENTITY`
> hooks identify the 512x512 `0x1C` phone RT id; while viBay is open, the T1 descriptor's
> texture/view pointers (`+0x40`/`+0x50`) are swapped for a game RGBA8 texture built with the
> same create/make-view/release primitives VISE uses for pictures, and the original pointers
> are restored on app close. Earlier experiments with DX12 command-list hooks and fullscreen
> shader injection into host resources were abandoned because the host resource identity and
> draw timing are not reliable; the descriptor override renders through the game's own phone
> script render path and was verified live in-game.

## 0. Conventions / PE mapping

* Image base `0x140000000`. All addresses are **RVAs** unless written as `0x14...` VA.
* Sections used here:

  | Section | RVA | Raw offset | Raw size | File offset formula |
  |---|---|---|---|---|
  | `.text` | `0x001000` | `0x000400` | `0x05F3FA00` | `file_off = RVA - 0xC00` |
  | `.rdata` | `0x5F41000` | `0x5F3FE00` | `0x008A0E00` | `file_off = RVA - 0x1200` |
  | `.data` | `0x67E2000` | `0x67E0C00` | `0x00622E00` | `file_off = RVA - 0x1400` (rest is BSS, zero in file) |
  | `.pdata` | `0xABCF000` | `0x6E03A00` | `0x0036CC00` | function table (12-byte `RUNTIME_FUNCTION`) |

* `.data` virtual size is `0x043EC398` but only `0x622E00` is file-backed. Globals at
  `0x7650BE0`, `0x765F6A8`, `0x765F9D8`, `0x7661208`, `0x7661210`, `0x7662770`, `0x75DF048`
  are all in BSS and are populated at runtime.
* Static callers are found by scanning `.text` for `E8/E9 rel32` and RIP-relative
  disp32 references. Script/native metadata references are in `.data` (`0x6864xxx`).
* Line numbers / function starts come from `.pdata`.

## 1. Executive summary

1. **`GRAPHICS::_ALLOCATE_RENDER_TARGET` does not create a GPU resource.** The native stub
   `0x03C052D0` calls `0x03C37740`, which is only `jmp 0x02615F50`. `0x02615F50` inserts a
   **0x80-byte render-target descriptor object** into a global hash table (call it **T1**,
   base pointer at `0x7661210`) keyed by a 16-bit sign-extended **RT id**, and returns that id.
   Descriptor fields: width at `+0x30`, height at `+0x34`, format at `+0x28` (dword) and
   `+0x2C` (byte; `0x1C` = `DXGI_FORMAT_R8G8B8A8_UNORM`).
2. **`_UPDATE_RENDER_TARGET_ON_ENTITY` (0x03C17F90)** resolves the entity (`CEntity*` via
   `0x350170`), then `0x03C21A80 -> jmp 0x026175A0 -> 0x01A01960` attaches an RT binding to the
   entity's ECS render-target component (`0x54868D0(entity, 0)`), allocating/copying a slot
   from the 40-entry descriptor pool at `0x7662770+8` (stride `0x80`). The native's `p2`
   ends up in the slot's `+0x74` dword and in the entity record; `p1` is passed to
   `0x260DDB0` (slot/type selector). `-1` clears/detaches.
3. **The GPU texture is created lazily**, not at allocation. Per-frame code
   `0x02611090` (called from a tiny frame callback at `0x03D95E20`) walks T1 and the
   entity RT tables and calls `0x05264A70` on each 0x80-byte descriptor. The state machine
   in `0x05264A70` / `0x0423C20` resolves the descriptor when needed and calls
   `0x00876250`, which calls `0x0260C730` to build a 14-byte `grcTexture` description from
   `+0x2C/+0x30/+0x34` and run the **normal engine texture creation path**:
   `0x0260C730 -> 0x05204E60 (jmp) -> 0x0034BEB0 -> 0x0193DE10 (grcTextureD3D12::Init)`.
   `0x0193DE10` builds a `D3D12_RESOURCE_DESC` (via `0x004ECC940`) and calls
   **`ID3D12Device` virtual slot `+0x428` (index 133)** of the object in `[0x75DF048]`
   (created by `D3D12XboxCreateDevice`, IAT `0x6793C18`), passing `IID_ID3D12Resource`
   (`0x063FA690`), and writes the `ID3D12Resource*` to `grcTexture+0x20`. Views use
   **device virtual slot `+0x3F8` (index 127)**.
4. **Probe caveat:** texture/resource creation uses the Xbox GDK extended device virtuals
   `+0x428` / `+0x3F8`, not the Windows-standard `CreateCommittedResource` slot 27
   (`0xD8`) / `CreateRenderTargetView` slot 20 (`0xA0`). A probe that only detours standard
   slots 27/20 will not see the 512x512 phone target being created even when it is. The
   512x512 target may also only be created the first time the phone UI actually renders.
   Hook `0x0193DE10` (entry) or the device vtable at `+0x428`/`+0x3F8` instead of slot 27.
5. **Pointer chain (best static answer):**
   `RT id (int32, sign-extended from 16-bit) -> T1[E] (E = bucket + 0x10 + slot*0x88;
   bucket = base + bucketIdx*0x890; base = *(void**)0x7661210; key at E+0x00) ->
   0x80-byte descriptor at E+0x08 -> +0x40 = grcTexture* (created lazily) ->
   grcTexture+0x20 = ID3D12Resource*`; `descriptor+0x50` = view/handle (created by
   `0x00CC2840` from the texture). The same 0x80-byte object layout is used by the
   entity slot pool at `0x7662778 + idx*0x80` (fields `+0x40/+0x50` copied from a backing
   slot by `0x0423C20`).
6. **Where the phone UI movie is drawn into the 512x512 target is not pinned statically.**
   The UI metadata hashes (`uiRenderTargetModelBehavior` `0xB1B0768B` at `0x06864EC8`,
   `RenderTargetId` property `0xF03FAB38` at `0x06864C29`) exist only as compiled metadata
   descriptors; the behavior implementation is data-driven/registered and could not be
   located by hash constant or string (no code reference exists). The per-frame
   clear/draw site must be found live (Section 4 gives concrete probe hooks).
7. **Recommended reliable path today:** do **not** start with a raw DX12 draw into the
   render target. Use the game's own phone UI texture pipeline: a live RGBA8 picture
   (`VISE picture_rgba` / `0x0034BEB0` texture creation, asset override hook `0x04037A10`)
   displayed inside the phone by (a) substituting the entity RT binding's texture pointer
   with our own live `grcTexture`, or (b) far simpler, binding the picture key to a stock
   full-screen phone screen image field (e.g. `UiCallScreen._backgroundTiledTextureId`,
   VM `+0x48`, class `0x15D17818`) and hiding its stock label/icon fields. Both are
   rendered by the game's own UI into the phone's render target and sampled by the 3D
   phone model; no external window and no overlay canvas.

---

## 2. Allocation path (`_ALLOCATE_RENDER_TARGET`, hash `0x1C97BB4B57671734`)

### 2.1 Native stub `0x03C052D0`

```
cmp dword [rcx+0x10], 0 ; js 0x3C0531E (argument-count error path writes 0x1c97bb4b57671734)
rsi = rcx
rax = [rcx]                  ; script argument cells
ecx = [rax+0x00]  ; arg1  -> width
edx = [rax+0x08]  ; arg2  -> height
r8d = [rax+0x10]  ; arg3  -> format (0x1C for RGBA8 UNORM)
r9b = [rax+0x18] != 0 ; arg4 (bool)
call 0x03C37740
rax = (int32 sign-extended result)
[[rsi+8]] = rax
```

* `0x03C37740` = `E9 0B E8 9D FE` -> `jmp 0x02615F50`. There is nothing else at
  `0x03C37740` (next function `0x03C37750` is another native trampoline).
* `0x03C05210` (sibling native) calls `0x03C37760`, which is a different, much larger
  function (creates a *named/2D* object via `0x1B8FD10`, `0x1B8FDE0`, `0x23DC510`,
  `0x29EA680`). Not the phone RT path.

### 2.2 `0x02615F50` – allocate descriptor + id

Stack descriptor `D = rsp+0x50` (rdi = `rsp+0x4C`):

* `D+0x08` = `D+0x0C` = arg3 (format)  -> later object `+0x28` dword, `+0x2C` byte
* `D+0x10` = arg1 (width)              -> object `+0x30`
* `D+0x14` = arg2 (height)             -> object `+0x34`
* `D+0x38` = `0x80000000`; `D+0x4E` word masked `0x3F`; `D+0x4F` = `(orig&0x80)|1`;
  `D+0x4A` = `r12w` (base id); `D+0x52` = `0xFFFF`; `D+0x58` = `0xFFFF`; rest zero.
* **Id formula** (`0x02615F6E..0x026160A5`):
  * if arg4 (`r9b`) == 0: `r12w = *(u16*)0x765F6A8`; else `r12 = 0`.
  * `al = *(u8*)0x765F9DC` (low byte of the count of texture pool A, see §3.4)
  * return `sign_extend_16(r12w + (i8)(al + 3))` (stored as int32; `-1` = invalid sentinel).
  * Note `0x02610C70` and `0x05087A20` add a selector `0..3` to the same 16-bit sum:
    `id = base + (u8 poolCount + 3) + selector`. IDs are therefore 16-bit values in a
    32-bit cell (the sign-extension at `0x02616131` matters).
* Inserts the object into **T1** using `0x0260F1A0` (which calls `0x0260F270` hash/grow).
  `0x0260F1A0` writes key `u32` at `entry+0`, initializes the 0x80-byte object fields
  (all zero + constants) and resets `E+0x48`/`E+0x58` (written later lazily).

### 2.3 T1 hash table layout

Globals (BSS):

| Address | Meaning |
|---|---|
| `0x07661208` | bucket count (power of two; mask = count-1) |
| `0x0766120C` | item count |
| `0x07661210` | base pointer of bucket array (allocated by `0x004D9C140`, `buckets*0x890`) |

Bucket = `base + bucketIdx*0x890`:

* `+0x00..+0x0F`: 16 tag bytes (one per slot, low 7 bits = hash tag; bit 7 = occupied/empty
  flag, see `0x0260F40B` init and `vpbroadcastb xmm6` with tag byte `0x80`).
* `+0x10 + i*0x88` (i = 0..15): slot. `slot_stride = 0x88`.

Slot / 0x80-byte descriptor object layout (object pointer `O = E + 8`; `E = bucket+0x10+i*0x88`):

| Offset from `O` | Offset from `E` | Size | Meaning |
|---|---|---|---|
| key (before O) | `E+0x00` | u32 | RT id |
| `O+0x00` | `E+0x08` | 8 | 0 (header) |
| `O+0x08` | `E+0x10` | u32 | `0x326EE401` (type/tag constant, only occurrence in the binary) |
| `O+0x10` | `E+0x18` | 8 | 0 |
| `O+0x18` | `E+0x20` | 8 | `0x800000000FFFFFFF` (empty handle) |
| `O+0x20` | `E+0x28` | u32 | 0 |
| `O+0x28` | `E+0x30` | u32 | format (`0x1C`) (also byte at `O+0x2C`) |
| `O+0x2C` | `E+0x34` | u8 | format |
| `O+0x30` | `E+0x38` | u32 | **width** (512) |
| `O+0x34` | `E+0x3C` | u32 | **height** (512) |
| `O+0x40` | `E+0x48` | ptr | **grcTexture\*** (lazily created; 0 initially) |
| `O+0x50` | `E+0x58` | ptr | view / secondary handle (returned by `0x0260C980`, `0x009660F0`; 0 initially) |
| `O+0x58` | `E+0x60` | u32 | `0x80000000` |
| `O+0x68` | `E+0x70` | 8 | 0 |
| `O+0x6A` | `E+0x72` | u16 | base id word (for entity bindings; 0xFFFF free) |
| `O+0x6C` | `E+0x74` | u8 | flag (0 = normal) |
| `O+0x6D` | `E+0x75` | u8 | state flags: `0x40` resolved, `0x01/0x02/0x04/0x08` copy/wait bits, `0x10/0x20`? |
| `O+0x6E` | `E+0x76` | u8 | flags (`0x10` = source-bound, `0x20` = ?, `0x40` = ?, `0x01` etc.) |
| `O+0x6F` | `E+0x77` | u8 | `(x & 0x80) | 1`; sign bit set means "use default texture index" |
| `O+0x70` | `E+0x78` | u8 | default texture type index (`0`=global at `0x7663C78`? `1`=pool, via `0x001CDAB0`) |
| `O+0x71` | `E+0x79` | u8 | ? (0) |
| `O+0x72` | `E+0x7A` | u16 | backing slot index into `0x7662778` pool (0xFFFF = none) |
| `O+0x74` | `E+0x7C` | u32 | RT id of backing slot |
| `O+0x78` | `E+0x80` | u16 | `0xFFFF` (default) |

`0x0260F270`/`0x0260F1A0` do open-addressing insert/rehash and copy the 0x80-byte object
into the slot; `0x02616190` is the removal path invoked by `_DEALLOCATE_RENDER_TARGET`.
`0x02616710`/`0x02616860` are related table helpers (called from natives `0x03C23280`
and `0x015B91F0`).

### 2.4 `_DEALLOCATE_RENDER_TARGET` (hash `0xB349B42239365CDF`)

* Stub `0x03C06EF0` -> `0x03C35500` -> `jmp 0x02616190` with `ecx = id`.
* `0x02616190` finds the T1 entry, frees associated pool slots (word arrays at
  `0x765F6A8`, count `0x765F9D4`/next `0x765F9CC`), compacts/deletes the T1 slot
  (robin-hood-style movement at `0x026164B1..`).

---

## 3. Entity association, lookup and lazy D3D12 creation

### 3.1 `_UPDATE_RENDER_TARGET_ON_ENTITY` (`0x03C17F90`, hash `0x8322B5196D98C143`)

```
arg cells [rax]: +0x00 16B entity handle; +0x10 int p1; +0x18 int p2
0x350170(&handle) -> CEntity*
call 0x03C21A80(rcx=entity, edx=p1, r8d=p2)
ret 1 (hardcoded)
```

* `0x03C21A80` = `jmp 0x026175A0`.
* `0x026175A0(rcx=entity, edx=p1, r8d=p2)`:
  `r9d=p1; edx=p2; r8d=0; stack=[out:&int, 0x20=0, ...]; call 0x01A01960`.
* `0x01A01960(rcx=entity, edx=p2, r8d=0, r9d=p1, [rsp+0xe0]=0, [rsp+0xe8]=&out, [rsp+0xf0]=0)`:
  * locks global `0x76663CC0` (`0x004B40`), validates entity.
  * `r14 = entity`; `ebp = p1`; `esi = p2`; `ebx = 0`.
  * `0x54868D0(entity, 0)` gets the entity's render-target ECS component.
  * Slot selection/update via `0x260DDB0(..., r8d=ebp)` and `0x260E570(entity, ...)`;
    those use the 0x2110-bucket / 0x210-byte entity RT hash table (`0x02610C70` later).
  * `0x2608730` allocates/fills a 0x80-byte slot in the pool at `0x7662778` (see §3.2).
    Copies fields from the source descriptor (`rdi`): `+0x6C`, 16 bytes at `+0x28`,
    `+0x6E`, `+0x08`, `+0x00`, `+0x38`, `+0x71`; sets `slot+0x6A = baseWord` (allocated
    from the u16 pool at `0x765F6A8`), `slot+0x6C`, `slot+0x72 = slot index`,
    `slot+0x74 = esi = p2`, `slot+0x78 = 0xFFFF`, marks ECS component `+0x6E |= 0x80`.
  * Writes the record dword `= esi (p2)` and flags into the entity RT record; returns
    the 16-bit slot index in out.
  * `p2` is the RT id written into the slot object (`+0x74`) and the entity record.
    `p1` is the selector/type argument (`0x260DDB0` / `0x260E570`); `-1` clears.
    (Argument *order* matches the static data flow; the exact meaning of p1 = 0..3 vs
    other enum is unverified live.)
* `_GET_ENTITY_RENDER_TARGET_ID` (`0x03C1AB20` -> impl `0x03C1C1B0` -> jmp `0x015B9640`):
  resolves entity -> ECS component (`0x15B9663..`) -> `0x02610C70` with selector `esi`.
  `0x02610C70` searches the 0x2110/0x210 table for one of four 0x80-byte slots per record
  (`+0x08`, `+0x88`, `+0x108`, `+0x188`; selector 0..3). If `+0x6D & 0x40` is clear, it
  reads `word[slot+0x72]` -> `0x02608710(idx) = 0x7662778 + idx*0x80`; if that slot exists
  and flags `+0x6D & 0xC == 0`, returns
  `sign_extend_16(word[slot+0x6A] + (u8[0x765F9DC]+3)) + selector`.
* `_ENTITY_IS_RENDER_TARGET_OF_TYPE_READY` (`0x03C08130` -> `jmp 0x02617590` ->
  `jmp 0x01BF49E0` with `r8b=1`): looks up the 0x2110/0x210 entity RT table and checks
  flags `+0x0C == type`, `+0x0D` bit1/bit2, `dword[+0x08] != 0`. The slot pool object at
  `0x7662778` has `+0x75` flags (`0x40` exists, `0x02`, `0x04`, `0x01`).
* `_SKIP_DEFAULT_RENDER_TARGET_ON_ENTITY` (`0x03C16C50` -> `0x03C23280` -> jmp
  `0x02616860`), `_SET_ENTITY_RENDER_TARGETS` (`0x03C14BC0` -> `0x03C24720` ->
  `0x260E570`), `_REMOVE_PER_ENTITY_RENDER_TARGET` (`0x03C11520` -> `0x03C296B0`) are
  the sibling natives in this subsystem.

### 3.2 The 40-slot descriptor pool at `0x7662770`

* `0x02608710(idx)` returns `0x7662778 + idx*0x80` (`lea rcx,[0x7662770]; shl idx,7; lea rax,[rax+rcx+8]`).
* `0x02608730(srcDesc, rc)` allocates a free index `0..0x27` (checks word pool at
  `0x765F...` / count globals) and copies the 0x80-byte object from `srcDesc` to the slot
  via `0x026089E0`; used by `0x01A01960` (entity bind) and `0x016553B0` (source/streaming
  side).
* `0x0260D750` is the alternate "set render target on entity" path (used by
  `0x026175D0` = detach with `r8b=1`, and from `0x03C24720`); it allocates a word id from
  `0x765F6A8`, fills slot object fields, writes `[slot+0x74] = esi` (RT id) at
  `0x0260DA2D`, marks flags.
* `0x0260E570` / `0x0260DDB0` maintain the per-entity records in the 0x2110/0x210 table
  (the `0x02610C70` lookup); fields of the record slots: `dword +0x08 = rt id`,
  `byte +0x0C = type`, `byte +0x0D` flags, `dword +0x0E?` etc.

### 3.3 Lazy GPU resource creation (the actual D3D12 call)

Per-frame driver `0x02611090` (called only from `0x03D95E20`, a frame callback that
`call 0x2611090; mov al,1; ret`):

* calls `0x02608AC0` (creates a 1024x512 RGBA8 debug/global texture via
  `0x501F4A0` + `0x501FBD80` + `0x1420E90` + `0x5204E60`), several other `0x26xxxxx`
  update helpers, then:
* iterates the entity RT table (`0x2110`/`0x210`) and for each of the 4 slots:
  `0x0260F660(...)` then `0x05264A70(rcx=table, rdx=slotObject)`;
* iterates T1 buckets and calls `0x05264A70(0, T1object)` for every live T1 RT descriptor;
* iterates the `0x7662778` pool and calls `0x05264A70(0, slot)`.

`0x05264A70(obj, flags...)` – resolve state machine for the 0x80-byte descriptor:

```
al = obj[0x6D]
if al & 0x40:                      ; resolved/needs refresh?
    obj[0x40] = 0; obj[0x50] = 0
    if (al & 3)==1 -> obj[0x6D] = (al&0xF8)|2 ...
    if al & 4 -> ...
    if al & 2 -> call 0x0423C20(rcx, obj)  ; <-- actual resolve/copy
else if al & 0x08: ...
else:
    ; check source readiness:
    call 0x0423A80(rcx=key?, rdx=obj, r8b=1, r9b=(obj[0x71]-1 < 2))
    ...
    call 0x00876250(obj)           ; create texture/view if missing (below)
```

`0x0423A80` checks the streaming/picture table at `0x76611F8` (0x110 buckets, 0x10
entries; hash from `rcx` key) and marks `obj[0x6D] |= 0x40` via `0x025C7EB0` when the
referenced texture is ready.

`0x0423C20(rcx, rdx=obj)`:
* `al = obj[0x6D]`; if `0x40` set: clears `obj+0x40`, `obj+0x50`.
* if `(al & 0xA) == 2` (bit1 set, bit3 clear) and `word[obj+0x72] != 0xFFFF`:
  * `idx = word[obj+0x72]`; `rtid = *(u32*)(0x7662770 + idx*0x80 + 0x7C)` = backing
    slot's `+0x74`.
  * `obj+0x40 = 0x025D76D0(rtid)` -> first 0x90-byte texture-pool entry `+0x48`.
  * `obj+0x50 = 0x0260C980(rtid)` -> same pool entry `+0x58` (if flags `[+0x75] & 0xC == 0`).
  * if non-null, clears `obj[0x6F] &= 0xC0`, backing slot `[+0x77] &= 0xC0`.
* else if `(al & 7)==0` and `word[obj+0x72] != 0xFFFF`: allocates/frees pool slot id,
  resets `obj[0x72]=0xFFFF`, `obj[0x74]=0`, etc.
* After the T1 branch (`0x0423EC2..0x04240AC`) when `obj[0x6C]==1` etc. it also checks
  `E+0x48` (obj `+0x40`) and falls back to default texture via `0x001CDAB0(obj[0x70])`
  if `obj[0x77]` sign bit is set.

`0x00876250(obj)` (lazy create):
```
if obj[0x40] == 0:
    if obj[0x71] == 1: rax = 0x02608BC0()       ; special 1024x512 RGBA8 debug texture
    else:              rax = 0x0260C730(obj)     ; general path
    obj[0x40] = rax
    if rax == 0: return 0
if obj[0x50] == 0:
    viewDesc = { qword 0, dword 0xFFF, byte = obj[0x28 + (obj[0x6E]&2 ? 0 : 4)] }
    obj[0x50] = 0x00CC2840(rax, &viewDesc, 0)
0x0260C950(1)  ; mark state
return 1
```

`0x0260C730(obj)`:
* builds a 14-byte texture description with `0x00501F4A0(desc, fmt=obj[0x2C], width=[obj+0x30] u16,
  height=[obj+0x34] u16, mips=1, flags)`; `desc+0xD |= 3`.
* `0x0051FBD80(desc, 0x28, &a, &b)` computes the largest mip/row size; `0x01420E90`
  builds a D3D12 resource/heap descriptor.
* creates an 8-byte resource-holder object (`0x004F97130(8)`, `0x017840F0(holder, &desc)`),
  stores it at `obj+0x60`; gets a D3D12 resource/upload object via `0x00F83C30`.
* calls `0x005204E60` (a fixed thunk `jmp 0x0034BEB0`) = general `grcTexture` creation
  from description + optional source pixels. Returns the created `grcTexture*`.
* `0x0034BEB0(key=0, &desc, ..., &source, ...)` creates the `grcTexture` object
  (`0x00501F390`), fills it (`0x0164DB0`), then calls **`0x0193DE10(grcTexture*,
  sourceDesc)`** which creates the D3D12 resource and views.

`0x0193DE10(grcTexture* rsi, source rdi)`:
* field `+0x18` = backing memory (direct-storage path), `+0x20` = **ID3D12Resource\***,
  `+0x28` = companion/views object, `+0x38` = 14-byte description copy, `+0x10` = flags
  (bit 2 = created, bit 3/4 ...), `+0x44` = flags, `+0x46` = refcount.
* builds `D3D12_RESOURCE_DESC` at `rsp+0x90` via `0x004ECC940` (mip/format/size).
* heap properties: picks default vs upload heap (`0x02474690` allocates/returns a CPU
  pointer when direct storage; `0x02474690` also called at `0x0193E243`).
* **first creation call** (`0x0193DFF8`):
  `rcx = *(void**)0x75DF048` (ID3D12Device created by `D3D12XboxCreateDevice`,
  `[rax] -> vtable`), `r8 = rsp+0x90` (desc), `r9d = 6`, stack:
  `[rsp+0x20]=0`, `[rsp+0x28]=0x063FA690` (IID_ID3D12Resource*),
  `[rsp+0x30]=rsi+0x20` (output).
  `call qword ptr [vtable + 0x428]`  (device vtable index **133**).
* **second creation call** (`0x0193E2D4`): same virtual `[r10+0x428]` with
  `rcx = *(void**)0x75DF040` (alias of the same device pointer, set at `0x024785DB`),
  `rdx = resource`, `r8 = rsp+0x90` (desc), `r9d = r14d`, stack IID/out.
* **view creation** (`0x0193E1B4`):
  `rcx = *(void**)0x75DF040` (device), `r8d = 8`, stack args -> `call [vtable + 0x3F8]`
  (device vtable index **127**), returns HRESULT.
* Source-upload path uses `0x016F7100`/`0x016F70F0` (linear upload/tiler). For a render
  target with no initial pixels the direct-storage branch (`0x0193DFC2`) is taken.
* `0x0034BEB0` is called from ~93 sites, mostly `0x005204E60` thunks. The VISE picture
  path (`picture_load`/`picture_rgba`) uses this same `0x0193DE10` creation path, proving
  the `+0x428` call is the real resource-creation point even though it is not standard
  slot 27.

The two 0x90-byte lookup tables used by `0x025D76D0` / `0x0260C980`
(`0x006C0E90` search):

* Pool A: count `0x765F9DC`, base `0x765F9E0`, stride `0x90`, key dword at `+0`.
* Pool B: count `0x7650BE4`, base `0x7650BE8`, stride `0x90`, key dword at `+0`.
* Entry fields: `+0x48` = grcTexture* (0x25D76D0), `+0x58` = view/handle (0x260C980),
  `+0x60` = holder, `+0x75` flags (`&0xC` must be 0 to use), `+0x77` sign = default
  flag, `+0x78` default texture index. `0x001CDAB0(cl)` returns the fallback/default
  texture for `cl`: `cl == 0` -> `*(void**)0x7663C78`; `cl == 1` -> `*(void**)0x7663C80`
  (via `jmp 0x25D7730`); otherwise 0.
* `0x05087A20` (`0x001CDA20`/`0x006D8C50` callers) gathers descriptors from both T1 and
  the `0x7662778` pool into records `{+0x00 = [obj+0x58], +0x08 = [obj+0x48],
  +0x10 = computed id, +0x14 flags}` using `0x001CDAB0(obj[0x70])` fallbacks.
* `0x009660F0` / `0x018502D0` resolve an RT id via T1 to `+0x58` / `+0x48` respectively;
  `0x009660F0` is called from the metadata binding object constructor `0x00965A50`
  (`[obj+0x70] = resolve(rtid)`), where `rtid` comes from a binding/config field
  `[rcx+0xE0]`. `0x018502D0` is an "is render target ready" check (reads T1 `+0x48` and
  entity flags `+0x6E & 0x20`).

### 3.4 Bottom line pointer chain

```
rtid (i32, sign-extended from i16)
  -> T1 base = *(void**)0x7661210, buckets = *(u32*)0x7661208 (mask = buckets-1, must be pow2)
     hash(id) (0x0260F270/0x0260F2C8: x ^= x>>16; x *= 0x85EBCA6B; x ^= x>>13;
              x *= 0xC2B2AE35; x ^= x>>16) -> bucket, tag byte -> slot i
     E = base + bucket*0x890 + 0x10 + i*0x88      (E+0 = rtid)
     O = E + 8                                     (0x80-byte descriptor)
  -> O+0x30 = width (512), O+0x34 = height (512), O+0x28/0x2C = format (0x1C)
  -> O+0x40 = grcTexture*  (lazy: 0x00876250 -> 0x0260C730 -> 0x0034BEB0 -> 0x0193DE10)
  -> grcTexture+0x20 = ID3D12Resource*   (written by device virtual [dev+0x428])
  -> O+0x50 = view/handle (0x00CC2840 from grcTexture, device virtual [dev+0x3F8])
```

Entity side: `CEntity*` -> ECS component (`0x54868D0(entity,0)`) -> 0x2110/0x210 entity RT
table -> 4 slots per record (selector 0..3) -> 0x7662778 slot pool object (`O`) whose
`+0x74` = RT id and whose `+0x40/+0x50` are resolved from a backing slot via
`0x0423C20`.

**Uncertainty:** which exact T1 writes populate `O+0x40`/`O+0x50` for a *script-allocated*
T1 object (as opposed to a pool object) could not be proved statically: only readers of
T1 (`0x009660F0`, `0x018502D0`, `0x0423C20`, per-frame `0x02611090`) were found, and the
direct writers may go through `0x0423C20`'s resolve branch / `0x00876250`. The
`O+0x40 -> +0x20` chain is verified for the grcTexture path; the link from a T1 object to
`0x00876250` for the phone RT should be confirmed live (log `0x00876250` calls with
width==512 && height==512 && fmt==0x1C).

## 4. Rendering into the phone target: what is known, what to probe, where to inject

### 4.1 Known metadata (no implementation found statically)

* `uiRenderTargetModelBehavior` hash `0xB1B0768B` stored at `0x06864EC8`; `RenderTargetId`
  (property) hash `0xF03FAB38` at `0x06864C29`. Those 32-bit values occur **only once**
  in the image (in the compiled UI metadata blob) and have no code reference.
* `0x0233D1C0` (`mov eax,[0x6864EC8]; ret`) is a metadata type-hash getter, called from
  metadata property accessor thunks `0x0233CEE0`/`0x0233CF20`; the surrounding functions
  (`0x0233C000..0x02345xxx`) are a generated UI metadata/binding table. The behavioral
  code is registered via the metadata/binding layer, not by a literal hash constant in
  `.text`; no plain string `uiRenderTargetModelBehavior`/`RenderTargetId` exists in `.exe`
  (the names are hashed in the `. #mt` blobs).
* `0x00965A50` is a metadata binding object constructor: it copies a model/config record
  and resolves a "render target" value: `[obj+0x70] = 0x009660F0(rtid)` where `rtid` is
  `[src+0xE0]` (via T1 `+0x58`); alternative sources: `0x00965DB0` (ECS) or
  `0x00965C90` (0x2110/0x210 table) resolving `[+0x58]`. So the UI model behavior gets a
  resolved render target handle from the same RT-id/T1 registry; the actual "clear and
  draw" happens elsewhere in the UI renderer (not found statically).
* `0x02611090` is a frame preparation pass (called from `0x03D95E20`); it resolves RT
  descriptors and creates textures, but contains **no** clear/draw calls, and is not the
  point where the UI movie is drawn into the target.

### 4.2 Live probe hooks recommended

1. **Capture the 512x512 target creation / resource:**
   * hook `0x0193DE10` entry (or `0x0034BEB0`) and log `grcTexture` (rcx), resulting
     `ID3D12Resource*` at `[rcx+0x20]`; filter descriptor width/height from
     `[rcx+0x38]`/`[rcx+0x3A]` (desc copy) or from the caller `0x0260C730`'s object
     `+0x30/+0x34` (`fmt +0x2C == 0x1C`).
   * or detour the device vtable **slot `+0x428` (index 133)** (creation) and **`+0x3F8`
     (index 127)** (view) of the object at `[0x75DF048]` (`D3D12XboxCreateDevice` output).
     The live probe currently only sees standard `CreateCommittedResource` slot 27; also
     hooking 133/127 should reveal the 512x512 resource. Log the desc
     (`[r8]` D3D12_RESOURCE_DESC fields: Dimension, Width/Height, Format, Flags) and output
     `ID3D12Resource*` from the stack arg.
   * hook `0x02615F50` (or native `0x03C052D0`) to record allocated RT ids whose
     width==512 && height==512 && fmt==0x1C (and their `arg4`).
2. **Capture the phone entity binding:** hook `0x01A01960` / `0x0260D750` and log
   `(entity, p1, p2, slotIndex, slot+0x74)`; filter for `p2`/slot `+0x74` == captured RT
   id. Alternatively hook `0x03C17F90` (`_UPDATE_RENDER_TARGET_ON_ENTITY`) and log
   `(entity, p1, p2)`; the entity whose `p2` is the phone RT id is the MV_Phone/UI model.
   Also log `0x02610C70` calls returning that id (gives selector + component).
3. **Find the UI movie draw into the target:** with the 512x512 `ID3D12Resource*` known,
   hook `ID3D12GraphicsCommandList` vtable methods (the probe already hooks the list
   vtable): `OMSetRenderTargets` (probe: slot 46) / `ClearRenderTargetView` (slot 48) /
   `DrawIndexedInstanced` (13) / `DrawInstanced` (12) / `ResourceBarrier` and note which
   command list has an RTV/DSV for that resource (compare RTV handle -> descriptor heap ->
   resource by `CreateRenderTargetView` hook or by `ClearRenderTargetView` args) and
   record the command list pointer + queue execution order (`ExecuteCommandLists`).
   The list that clears/draws the phone target each frame is the UI/movie pass; record
   the `Close()`/`ExecuteCommandLists` sequence and where the 3D phone model draw (which
   samples the target) happens relative to it.

### 4.3 Injection proposals (ranked by risk/effort)

**A. Texture substitution at the entity/RT binding (no GPU copy, no extra sync).**
* Idea: keep the game's UI/movie render into its 512x512 RT untouched (or let it render
  to its own resource), but make the 3D phone model sample **our** live 512x512 RGBA8
  `grcTexture` instead.
* Create our texture via the same engine path: call `0x0034BEB0` (or reuse VISE
  `picture_rgba`'s texture) with 512x512 fmt `0x1C`; keep/update its pixels (`+0x20`
  resource / `+0x18` backing / upload path, or re-create with `picture_rgba`).
* After the game has resolved the entity RT slot (in the frame update `0x02611090` or
  by detouring `0x05264A70`/`0x0423C20`), overwrite the phone entity's resolved slot
  `O+0x40` (grcTexture*) and `O+0x50` (view handle) with our texture/view. Do this
  every frame after `0x02611090` and before the 3D draw (or detour `0x0423C20` return).
* Pros: only one pointer write per frame; no command-list/resource-state/fence work; the
  phone model samples our texture in the same way it samples the RT. This is the
  cleanest "real in-phone" path with static knowledge.
* Caveats: (1) confirm the model material actually re-reads `O+0x40`/`O+0x50` each frame
  (a cached SRV/descriptor would defeat it); (2) if the UI pass itself uses the same
  0x80-byte object as its render target, substitute only the entity slot object, not the
  T1 object; (3) texture lifetime/refcount — keep the texture alive for the whole
  session; (4) validate format/size (512x512 RGBA8) and that the model's screen UV/alpha
  matches; (5) the game may reset the slot on phone open/close or when
  `_UPDATE_RENDER_TARGET_ON_ENTITY` is called again — re-apply every frame.

**B. True draw/copy into the game's RT (after UI draw, before model samples).**
* Once step 3 above identifies the command list that renders the phone UI into the RT:
  * append a small command list (or draw calls at the end of that list before `Close`)
    that transitions the RT (`ResourceBarrier`: previous state -> `COPY_DEST`), calls
    `CopyTextureRegion` from a persistent 512x512 RGBA8 upload/default texture we own
    (uploaded via our own command list or `ID3D12Device` + `Map`), transitions back to
    the state the game expects (track `ResourceBarrier` calls or restore
    `PIXEL_SHADER_RESOURCE`/`RENDER_TARGET` matching its last transition), and executes
    it on the **same** command queue immediately after the UI list (or inside the same
    list). Same-queue execution gives GPU ordering; a fence is only needed if we read
    back or reuse an upload buffer before the GPU finishes.
  * Alternatively, inject a fullscreen draw (own PSO/root signature/descriptor) using the
    game's device; must match the RT's format (`0x1C`), sample count 1, and viewport,
    and respect the game's root signature/barrier state. Higher risk.
* Open questions: exact resource state after the UI pass, whether RT is ever a
  RENDER_TARGET vs PIXEL_SHADER_RESOURCE between passes, where the model draw is
  submitted relative to the UI pass (same list? different list on same queue?), sRGB
  view/format. All must be observed live from the probe hooks in 4.2.

**C. Replace the RT resource at creation.**
* Hook `0x0193DE10` / device `+0x428` and substitute our own pre-created resource for
  the 512x512 RT. The game's UI would then draw into our resource (so we cannot also
  upload independent pixels into it without racing), but it gives us the exact
  `ID3D12Resource*`/RTV/SRV handles for an external pass. Not recommended over A/B.

## 5. Simpler native-UI alternatives (no raw DX12 draw)

### 5.1 Hijack a stock phone app screen's full-screen `TiledTextureId` with a live RGBA picture (recommended for first working in-phone UI)

The phone UI is a script-heap object graph rendered by the game's own UI metadata
(`.#mt`) into the phone render target. Several stock screens expose a full-screen
texture field bound to an `IMG_*` element (`TiledTextureId`), and VISE already has all
the pieces to write those fields and supply live RGBA pictures inside the phone:

* **Live RGBA picture:** `vise.gameui.picture_rgba(name, w, h, pixels)` / `picture_load`.
  VISE creates a texture through the title's own path (`0x0034BEB0` ->
  `0x0193DE10`, format `0x1C`, descriptor layout `0x501F4A0`, dictionary via
  `0x4F97130`/`0x1D5A370`/`0x5C061F0`, TxdStore `0x4AB42E88`) and hooks the asset
  resolver `0x04037A10` (+ picture gate `0x13B8A20` / `0x15BE960`) so phone icons,
  wallpapers and screens resolve our key. Documents: `VISE-src/docs/ui/pictures.md`.
  Re-uploading the same name replaces the texture and keeps the key.
* **Concrete stock surface:** `UiCallScreen` (screen `000175_7ba9590e4eceb520.#mt`,
  registration name `0xDD4396C6`, class hash `0x15D17818`; see
  `VISE-src/core/src/game_ui.cpp` lines 574-583 / 9228+):
  * fields are VM-field offsets from object+8:
    `_callerNameLabel` `+0x30` (u32 label hash `0xB2A51B8C`),
    `_callStatusLabel` `+0x38` (`0x0D958DF4`),
    `_callIconTiledTextureId` `+0x40` (`0x0874F7D3`),
    `_backgroundTiledTextureId` `+0x48` (`0x6BDC8A65`, u64 picture key),
    `_isOnCall` `+0x50` (`0x9225F6BC`).
  * VISE `phone.call_show` already writes these fields under the script UI lock
    (`0x4AAD44E0`) and notifies via `0x01517F10`, and validates picture keys ≤ 512×512.
  * For a custom full-screen app surface: set `_backgroundTiledTextureId` to our
    512×512 live RGBA picture key; blank caller/status label hashes (0 or a harmless
    hash); set icon key 0; set `_isOnCall = 1`; override the same fields when the call
    screen registers/refreshes (VISE already hooks `_REGISTER_OBJECT` and field notify).
  * Draw the entire viBay UI on CPU into a 512×512 RGBA8 buffer (or 512×1024 if the
    screen accepts taller pictures; VISE's CallScreen check caps at 512×512) and
    re-upload only when the UI state changes (selection, category, status, balance), not
    every frame. Input comes from our own key/pad hook (or phone event queue), not from
    the stock CallScreen controls.
  * Result: the game's phone render path (same 512×512 RT sampled by the phone model)
    displays our pixels. No overlay window, no 16:9 canvas, no DX12 injection needed.
* **Caveats:** the CallScreen layout may draw stock decorations/text over the
  background; confirm visually which widgets remain when labels are blanked. Picture
  re-upload while the screen holds the previous texture may keep showing the old texture
  until the binding re-resolves the key (docs note: "An image that already holds the
  previous texture can continue displaying it until it resolves the key again") — use
  `picture_bind`/field notify or re-set the key to force a rebind, and measure upload
  cost. Input focus/exit: the call screen's own buttons are not our app's UI; we should
  intercept Back/Esc ourselves and restore/end with `phone.call_end` or equivalent.
* **Other stock surfaces:** home wallpaper (`home+0x50`, key `0x1DB2724F`, picture key
  bound to `IMG_Wallpaper`) is below status/grid/tiles, so only usable as a backdrop,
  not a full-screen app. Other app screens (`UiContactsApp` etc.) have item lists and
  icon TiledTextureIds; steering them is more invasive. A custom screen is not possible
  without the game's UI metadata (`. #mt` assets, read-only).

### 5.2 Hijack the UI metadata binding `RenderTargetId` / model behavior

* The metadata binding for the phone app's `_renderTargetId` (hash `0x25925CD0`) is
  what `uiRenderTargetModelBehavior`'s `RenderTargetId` property (`0xF03FAB38`) reads.
  `0x00965A50` resolves it to T1 `+0x58`. One could write the script object's binding
  value or T1 entry to point to another target, but the consumer (UI renderer) is not
  located statically and the binding is a GC-managed script object (VISE notes the
  object graph is owned by the phone script, with handle/registration constraints).
  Higher risk than 5.1; only worth it if texture substitution (4.3 A) proves the model
  consumes `O+0x40/O+0x50` and we want to feed a custom target.

### 5.3 Recommendation

1. **Shortest reliable route to a real in-phone viBay UI:** 5.1 (live RGBA picture on a
   stock full-screen phone screen field, e.g. `UiCallScreen._backgroundTiledTextureId`)
   with CPU-rendered 512×512 RGBA frames uploaded on change. It uses the game's own
   phone render target and model sampling; it is compatible with the "no external
   overlay / no 16:9 canvas calibration" requirement.
2. **If the stock screen chrome cannot be hidden cleanly (or picture refresh is too
   slow):** 4.3 A (swap the phone entity RT slot's `grcTexture*`/view pointers to our
   own live 512×512 RGBA `grcTexture` created through `0x0034BEB0`). This requires the
   live probes in 4.2 to confirm the entity slot object and that the model samples it
   each frame; it avoids all GPU-pass synchronization.
3. **Only if a true in-target draw is required** (e.g., to compose with the game's own
   UI drawing into the RT): 4.3 B, after the live probe identifies the command list and
   resource state for the 512×512 target.

## 6. Quick reference / open items

Verified RVAs (image base `0x140000000`):

| RVA | Role |
|---|---|
| `0x03C052D0` | `GRAPHICS::_ALLOCATE_RENDER_TARGET` stub (width, height, fmt, bool) -> RT id |
| `0x03C37740` | `jmp 0x02615F50` |
| `0x02615F50` | allocate RT descriptor + id, insert into T1 |
| `0x0260F1A0` / `0x0260F270` | T1 slot init / hash insert + rehash |
| `0x02616190` | T1 lookup/remove (`_DEALLOCATE_RENDER_TARGET` impl via `0x03C35500`) |
| `0x03C06EF0` | `GRAPHICS::_DEALLOCATE_RENDER_TARGET` stub |
| `0x03C17F90` | `GRAPHICS::_UPDATE_RENDER_TARGET_ON_ENTITY` stub |
| `0x03C21A80` | `jmp 0x026175A0` |
| `0x026175A0` | RT-on-entity wrapper -> `0x01A01960` |
| `0x01A01960` | attach RT binding to entity ECS component / slot pool |
| `0x0260D750` | alternate attach path (detach via `0x026175D0`) |
| `0x03C1AB20` -> `0x015B9640` -> `0x02610C70` | `HUD::_GET_ENTITY_RENDER_TARGET_ID` chain |
| `0x03C08130` -> `0x02617590` -> `0x01BF49E0` | `_ENTITY_IS_RENDER_TARGET_OF_TYPE_READY` |
| `0x02608710` | slot ptr = `0x7662778 + idx*0x80` |
| `0x02608730` / `0x026089E0` | allocate/copy 0x80-byte slot descriptor |
| `0x02611090` | per-frame RT resolve driver (called from `0x03D95E20`) |
| `0x05264A70` | per-descriptor resolve state machine |
| `0x0423A80` | streaming/picture ready check (table `0x76611F8`, 0x110/0x10) |
| `0x0423C20` | resolve `O+0x40/O+0x50` from backing slot / default |
| `0x00876250` | lazy create texture+view for descriptor (`O+0x40`, `O+0x50`) |
| `0x0260C730` | build 14-byte grcTexture desc, call `0x005204E60` |
| `0x005204E60` | `jmp 0x0034BEB0` (grcTexture create from desc/source) |
| `0x0034BEB0` | general grcTexture create -> calls `0x0193DE10` |
| `0x0193DE10` | grcTextureD3D12::Init; device virtual `+0x428` (resource, IID `0x63FA690`, out `+0x20`), `+0x3F8` (view) |
| `0x025D76D0` / `0x0260C980` | lookup 0x90-byte texture pool entry -> `+0x48` / `+0x58` |
| `0x006C0E90` | search pools (`0x765F9E0` count `0x765F9DC`; `0x7650BE8` count `0x7650BE4`) |
| `0x009660F0` / `0x018502D0` | resolve RT id via T1 -> `+0x58` / `+0x48` |
| `0x001CDAB0` | default texture by type |
| `0x00501F4A0` | 14-byte texture desc builder (u16 w, u16 h, u16 mips, byte fmt at +7) |
| `0x05F3FD80` thunk / IAT `0x6793C18` | `d3d12_xs.dll!D3D12XboxCreateDevice` -> device at `[0x75DF048]` |

Globals: `0x7661210` T1 bucket ptr, `0x7661208` T1 bucket count, `0x766120C` T1 item
count, `0x765F6A8` u16 pool, `0x765F9CC/D0/D4` pool counters, `0x765F9DC` pool A count,
`0x765F9E0` pool A entries, `0x7650BE4` pool B count, `0x7650BE8` pool B entries,
`0x7662770` slot pool base (+4 count at `0x7662774`, entries at `0x7662778`),
`0x75DF048` ID3D12Device pointer, `0x75DF040` alias used by view creation,
`0x76611F8/FC/00` streaming-ready table, `0x76663CC0` RT manager lock.

Still unverified / next live steps:
* Which writer fills `T1 E+0x48`/`E+0x58` (`O+0x40/O+0x50`) for the script-allocated
  phone RT (confirm at runtime when `0x00876250` runs for 512x512 fmt `0x1C`).
* The UI movie pass that clears/draws into the 512x512 target (hook
  `OMSetRenderTargets`/`ClearRenderTargetView`/`ResourceBarrier` with the known
  resource; see 4.2).
* Whether the model's material samples the RT via entity slot `O+0x40` or via another
  cached SRV (decides 4.3 A feasibility).
* Phone screen UV orientation / alpha when feeding a 512×512 picture via 5.1, and
  whether remaining stock CallScreen widgets can be fully suppressed.
* Xbox GDK device vtable indices `+0x428` (133) and `+0x3F8` (127): names unknown, but
  argument shapes and IIDs prove they are resource-create and view-create calls.
* `0x03C37760` (sibling of `_ALLOCATE_RENDER_TARGET`) creates a different kind of named
  object; not traced further.
