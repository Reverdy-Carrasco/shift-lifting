# shift-lifting

An [open-field](https://github.com/LaP0573/open-field) pack for the OP-1 Field
that makes **SHIFT+LIFT preserve the clip structure of the LOOP section** and
**DROP restore it identically**, without overwriting the gaps between clips.

## The problem

Stock OP-1 Field behaviour:

- **SHIFT+LIFT** copies the raw audio of the LOOP section from every track
  that has a clip inside. The clip table (which segments are clips, which are
  gaps) is lost in the copy.
- **DROP** then pastes the audio as a single contiguous block per track,
  overwriting everything in the target zone — gaps included.

Result: you can't use LIFT/DROP as a faithful "section copy-paste".

## What this pack does

- At SHIFT+LIFT, snapshots the clip bounds of every clip inside the loop
  section, keyed by their relative offset from the start of the loop.
- At DROP, edits the clip table firmware-side so that each pasted clip is
  reshaped to its original bounds (relative to the new paste position), and
  creates the missing clips on tracks that hold several clips in the section.
  Gaps between clips are recreated as empty space: nothing is written over
  audio that wasn't part of a clip in the source section.
- Multi-paste: one SHIFT+LIFT, several DROPs — the structure is restored at
  every paste.
- Persistence: the restored structure is written to the tape's `tape.json`,
  so it survives a tape switch and a reboot, and stays in place if the pack
  is removed (only the standard `start`/`stop` fields of the clips change).

## State

**Pack version 27** (20 Dec 2026). Persistence in `tape.json` validated on
hardware: structure intact after another tape edit and after a reboot.

Earlier, validated on hardware with sections up to 5 clips across 2 tracks,
multiple pastes at different playhead positions, preserved gaps and
leading-silence (the `silence_prefix` between LOOP-IN and the first clip).

Known limitations:

- Clips dropped with a pack version before 26 stay as full-section blocks.
- Writing a CREATE (several clips on one track) into `tape.json` is not yet
  verified on hardware.
- A DROP onto a section that contains a standalone recording
(no clip) still erases that audio over the full length of the section — this
is stock firmware behaviour for `do_drop`. Fixing it requires a firmware
patch hook on `do_drop` to only paste over the clip zones, which is out of
scope for the current pack (level 2, zero firmware changes).

## How it works

Pack level 2. No firmware modification. Hooks only the base's frame callback
and the input dispatch.

- Frame callback polls the clip bitmap at
  `s_clips_instance + 0x3800` (512 bits, one per slot). Transitions from
  "present" to "absent" mark a lift; from "absent" to "present" mark a drop.
  Clips are read as 28-byte structs (`ch` at +0x00, `start` at +0x14,
  `stop` at +0x18).
- Input function (level 2) watches for `SHIFT+LIFT` (key 10, DOWN_SHIFT) and
  `DROP` (key 11, DOWN) to disambiguate a genuine section lift from a plain
  lift, and to arm a window for the drop's `do_drop` calls.
- `loop_in` is captured from the firmware's live variable at
  `*0x84c62220` (`loop_out` lives at `*0x84c62224`) — not from
  `*0x84bdd8bc`, which stores the start of the last `do_lift` call and is
  overwritten by every tape operation.
- At the drop, when a session matches the snapshot (same channel mask, same
  section length within the stash tolerance), the pack edits each pasted
  clip's `start`/`stop` in place to its relative offset from the new paste
  position, and clones extra clips for tracks that held several clips. The
  original fades and volume metadata are preserved (the full 28-byte struct
  is copied, only the bounds are overridden).
- Persistence: the firmware writes `tape.json` from an in-memory JSON
  document that it fills with the `do_drop` arguments, not from the clip RAM
  (the clip object at `*0x8401ebe4` is the tape's live undo record). Two
  seconds after the last edit, the pack copies the RAM bounds into the
  document's `clips` list with the firmware's own JSON library (the same
  calls open-field's base uses for its tape values), sets it back under the
  document's lock, then asks the firmware to save the tape.

## Build

The pack is built inside an [open-field](https://github.com/LaP0573/open-field)
checkout (or the `green-field` fork). Copy or symlink
`examples/shift-lifting/` into the open-field tree, then:

```bash
python3 -I tools/pack_build.py card \
    --recipe examples/shift-lifting/recipe.json \
    --out examples/shift-lifting/shift-lifting_card.s

python3 -I tools/pack_build.py build3 \
    --recipe examples/shift-lifting/recipe.json \
    --profile profiles/op1f-1.7.3.json \
    --out out/shift-lifting.pack
```

Drop `out/shift-lifting.pack` into `user/pk/` on the unit and reboot.

Base firmware: OS `1.7.3+0`. Framework: [`open-field`](https://github.com/LaP0573/open-field).

## Reconnaissance

The firmware mapping that this pack relies on is documented in
[`docs/`](docs/):

- [`reconnaissance-2026-12-17.md`](docs/reconnaissance-2026-12-17.md) — code
  walk, VMAs, Blackfin+ encoding notes (LDP32, CALL abs32, LINK/UNLINK),
  the `s_clips_instance` / `s_slite_status` layout.
- [`call-graph-2026-12-17.md`](docs/call-graph-2026-12-17.md) — call sites
  for `slite_lift` / `slite_drop` / `slite_commit`, and the real
  `do_lift` / `do_drop` under the assert wrappers.
- [`plan-sonde-2026-12-17.md`](docs/plan-sonde-2026-12-17.md) — the original
  logging-probe plan used to characterise the state machine.

## Tools

The `tools/` scripts were written for the reverse engineering phase; they
are kept because they're small enough to be useful for other packs:

- [`ldrmem.py`](tools/ldrmem.py) — home-grown Blackfin+ LDR parser (XOR=0,
  FILL/DATA/FINAL bits) → sparse memory image + VMA↔file-offset mapping.
- [`dis.py`](tools/dis.py) — minimal Blackfin+ disassembler targeted at
  LDP32 Rx (prefix D8/D9) and Px (prefix DA/DB), CALL abs32 (prefix 0x00de),
  LINK/UNLINK/RTS, short-immediate loads, pc-relative JUMP/CALL. Enough to
  hunt callers of a known address without a full objdump.
- [`hunt.py`](tools/hunt.py) — scan callers by string / VMA / zone.
- [`build_sonde.py`](tools/build_sonde.py) — **obsolete**: built a probe as a
  direct LDR patch. Never flash this on a Field that runs open-field — it
  would wipe the open-field loader, `base.pack` and every installed pack.
  Kept for historical reference; the pack version in
  [`examples/shift-lifting/`](examples/shift-lifting/) is what the project
  uses.

No firmware binary is committed (`.gitignore`). Work against your own stock
`os.ldr`, SHA-256
`d134eb1ac7ad88e8370d988329cd5d7419f016005b1d269034f9cf7166fad0ec`.
