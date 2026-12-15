# 20-option trainer plan (target game: re3)

This is the working plan that proves HexForge can build a 20-option trainer
without any external tool. It is deliberately honest about what exists and what
is still an address to find: a row marked **planned** is an AOB/pointer to
locate, a row marked **existing** already runs today, and **prepped** means the
engine support is in place and only the target address remains.

Each option names the mechanism the tool now supports:

- **freeze** — scoped value write on the per-frame tick (`umf.on_frame`).
- **pointer** — a value reached through a pointer chain, re-resolved per session.
- **nop** — an AOB-scoped byte patch with exact undo (`umf.nop` / `umf.restore`).
- **cave** — an Auto Asm body published through the B1 effect model, Expert ack.
- **mutable hook** — a B3 opt-in `{mutate=true}` Lua hook that writes captured
  registers/floats and can skip the original.
- **timing** — the reversible clock scale (`umf.speed`).

Exportability is the standalone `.exe` rule from ADR-027: value/freeze (kind 2),
pointer (kind 3) and AOB NOP (kind 3) and admitted code caves (kind 4) export;
Lua-authored logic stays Studio-only until it has a cave form.

## Options

| # | Option | Mechanism | Address source | Script form | Exportable | Status |
|---|---|---|---|---|---|---|
| 1 | Infinite Ammo | freeze | i32 ammo, scanner | `on_frame` clamp write | yes | existing |
| 2 | Infinite Health | pointer + freeze | float health via player chain | `on_frame` clamp write | yes | planned |
| 3 | No Reload | nop | AOB on the reload/ammo decrement | `nop` 2-3 bytes | yes | planned |
| 4 | No Recoil | cave | AOB on the recoil accumulator update | Auto Asm: zero the stored float | yes (Expert) | planned |
| 5 | One Hit Kill | mutable hook | damage-calc entry (B2 hit context) | `ctx` writes damage arg | no (Lua) / cave later | prepped |
| 6 | Super Speed | timing | none (engine hook) | `umf.speed(2.0)` / `speed_off()` | no (Studio) | existing |
| 7 | Infinite Stamina | freeze | float stamina | `on_frame` clamp write | yes | planned |
| 8 | Infinite Points | freeze | i32 score/currency | `on_frame` set value | yes | planned |
| 9 | Rapid Fire | cave | AOB on the fire cooldown subtract | Auto Asm: zero the cooldown | yes (Expert) | planned |
| 10 | Damage Multiplier | mutable hook | damage-calc entry | `ctx.xmm0 = ctx.xmm0 * N` | no (Lua) | prepped |
| 11 | No Damage (god) | nop | branch after the damage compare | `nop` the conditional jump | yes | planned |
| 12 | Infinite Grenades | freeze | i32 grenade count | `on_frame` clamp write | yes | planned |
| 13 | Unlimited Fuel | freeze | float fuel/resource | `on_frame` clamp write | yes | planned |
| 14 | Freeze Timer | freeze | i32 countdown | `on_frame` set value | yes | planned |
| 15 | No Clip | cave | AOB on the collision test | Auto Asm: force the pass path | yes (Expert) | planned |
| 16 | Teleport to Waypoint | pointer | position vector via player chain | `write_ptr` + float writes | yes | planned |
| 17 | No Spread | cave | AOB on the spread accumulator | Auto Asm: zero the spread float | yes (Expert) | planned |
| 18 | Instant Reload | cave | AOB on the reload timer init | Auto Asm: zero the timer | yes (Expert) | planned |
| 19 | Unlock Weapons | nop / freeze | AOB on the unlock flag test | `nop` + flag write | yes | planned |
| 20 | XP Multiplier | mutable hook | XP-add entry | `ctx.rdx = ctx.rdx * N` | no (Lua) | prepped |

## Required six in detail

These are the rows that exercise every Part B capability end to end.

### 1. Infinite Ammo (existing)

Scanner finds the i32; `umf.on_frame` re-clamps it to the magazine size. This is
the baseline that already works and proves the per-frame tick path.

### 2. Infinite Health (pointer + freeze)

1. Find the health float with a typed scan; take damage and narrow on decrease.
2. Find Writes on the value and read the `[reg+offset]` expression (B2).
3. Walk that register back to the player object to get a stable pointer chain.
4. Re-clamp on the frame tick. Export as a pointer cheat that re-resolves each
   session.

### 3. No Reload (nop)

Find Writes on the ammo decrement to get the reload routine, then AOB the
instruction that clears or decrements the magazine. `umf.nop` the minimum bytes
and keep the undo blob; export as an AOB NOP.

### 4. No Recoil (B1 float cave)

Hook the recoil accumulator update with Find Writes, then Auto Asm a cave body
that writes `0.0f` to the accumulator and returns. The B1 effect model must
admit the body (it touches no stack and only a proven leaf); it runs under the
Expert acknowledgement. Export as a kind 4 code cave.

### 5. One Hit Kill (B3 mutable hook)

Hook the damage-calc entry with `{mutate=true, allow_any=true}`. The callback
receives `(rcx, rdx, r8, r9, ctx)`; write the damage value through `ctx` (integer
in a GP slot or a float in `ctx.xmm0`) and, where the entry is proven, set
`ctx.skip` with `ctx.rax` to bypass the original. This is the in-Studio form;
the export form is the same cave once the arithmetic is written in Auto Asm.

### 6. Super Speed (existing)

`umf.speed(n)` scales the reversible clock; `umf.speed_off()` restores it. This
is Expert-gated and stays Studio-only, which is acceptable for the demo.

## Method for a new option

1. Attach and find the value by typed scan, or the code by Find Writes.
2. For a value, freeze it on the frame tick; for code, read the B2 hit context
   and choose `nop`, `cave`, or a mutable hook.
3. If it is a cave, write the Auto Asm body and let B1 admit it under Expert.
4. If it is a hook, keep the default observation until the ABI is proven, then
   opt into `{mutate=true}` and validate with `umf.unhook` restoring the bytes.
5. Export only the kinds ADR-027 allows; mark the rest Studio-only in the
   trainer document.

## Safety and status

- Every write stays behind the existing cert/admission/thread-stop path; the
  mutable hook only widens *what a callback may write*, never the admission
  gate, and `skip` is refused off a proven entry unless `allow_any` is set.
- `umf.unhook` returns true only after the target bytes are verified restored;
  a failed restore leaves the slot reserved rather than freeing live code.
- Rows 5, 6, 10 and 20 are the Studio-only Lua options; rows 4, 9, 15, 17 and 18
  are the Expert cave options. The remaining rows are plain value/pointer/NOP
  cheats, which is the bulk of a real trainer.
- This plan is a schedule, not a claim: addresses marked **planned** still need
  to be found in a live session, and each one gets a test or a fixture before
  it is marked complete.
