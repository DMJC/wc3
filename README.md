# wc3w_ffb: force feedback for Wing Commander III (Kilrathi Saga / 30th Anniversary)

A `winmm.dll` proxy. It forwards all 186 winmm exports to the system DLL. When the host is
`WC3W.EXE` (PE timestamp 843155300, SHA-256 `1fffd184…cd91f`), it also hooks the game.

The output depends on the device:
- **XInput rumble** for Xbox-style pads: low and high frequency motors.
- **DirectInput force feedback** for sticks and wheels: directional constant-force kicks plus two
  sine rumble channels, with an optional centering spring.

It works alongside the Enhancement Patch (`wc3en.dll`), which patches none of the same addresses.

![Wing Commander 3 Hangar Bay]([https://wcmods.com/media/images/wc3_hangar.png])


## Install
Copy `build/winmm.dll` and `wc3w_ffb.ini` next to `WC3W.EXE`. Under Wine/Proton/Lutris, add the
DLL override `winmm=n,b`. On Windows nothing else is needed.

`wc3w_ffb.log` shows which hooks and devices were found. Set `LOG_EVENTS=1` to log every effect.

To test without the game, run `ffb_test.exe` in the folder that holds the proxy
(`WINEDLLOVERRIDES=winmm=n,b wine ffb_test.exe`).

## Build
`ZIG=/path/to/zig ./build.sh` (zig 0.11+ provides the i386 Windows clang and mingw headers).

## Hooks (all check the original bytes first and are skipped on mismatch)
| What | Where | How |
|---|---|---|
| Shield/armour hit on a fighter | vtable slot `0x49D130` → `0x4585A0` `thiscall(shield, int *dir, int dmg)` → leftover damage | vtable |
| Internal (hull) damage | vtable slot `0x49D210` → `0x45BB30` `thiscall(dmg, section, amount)` → destroyed | vtable |
| Per-frame ship update (heartbeat, afterburner, eject) | vtable slot `0x49D570` → `0x46AE10` `thiscall(ship)` | vtable |
| Object explodes | 20 vtable slots → `0x46D040` `thiscall(expl, obj, arg)` | vtable |
| Gun fires | call at `0x40C67F` → `0x4431B0` `fastcall(gun)` | call site |
| Missile launches | calls at `0x40C72F`, `0x40C7E0` → `0x45DBE0` `fastcall(hardpoint)` | call site |

## Game data notes
- Player ship pointer: `0x4AB3C0`. Ejecting flag: byte `0x4A2DA0`. Main HWND: `0x4A5AAC`.
- Ship instance (built by `0x469A40`, vtable `0x49D568`):
  - `+0x24` type template (`+0x54` afterburner ramp length)
  - `+0x28` position (24.8 fixed point)
  - `+0x34` orientation matrix
  - `+0x58` velocity
  - `+0x94..+0xA4` component instances: control, dynamics, weapons, shields, damage
  - `+0xAC` afterburner ramp
- Ship type template (`0x4694C0` loads it from IFF): `+0x38` CTRL, `+0x3C` DYNM, `+0x40` WEAP,
  `+0x44` SHLD, `+0x48` DAMG.
- Shield instance: `+4` owner, `+0x20` shields[4], `+0x40` armour[4]. The sector is chosen from
  the angle between the hit and the ship. The default mapping is 0 front, 1 right, 2 rear, 3 left
  (`SECTOR_DIRECTIONS` in the ini).
- Ship type template `+0x2D`: the object name it was loaded as, up to 8 characters. The player's fighters are
  `ARROW`, `EXCAL`/`EXCALK`/`EXCALT` (Excalibur), `HELLCAT`, `TBOLT` (Thunderbolt) and `IMPERA` (Longbow).
  This comes from the ship/cockpit table at `0x451740`, where `IMPERA` pairs with the bomber cockpit `BOMPIT`.
  The per-ship stick stiffness in `[STIFFNESS]` is keyed on this name.
- Gun: `+0x24` owner, byte `+9` type. Missile hardpoint: `+0x28` owner, `+0x14` x offset (<0 = left).
- Sound IDs (`0xDEAF00xx` via `0x438F60` / positional `0x438D20`):
  - `03` decoy
  - `07`/`08` missile lock achieved/locking
  - `0B` boot-up chatter
  - `12`/`30` afterburner
  - `14`/`16` explosion
  - `16+type` gun fire
  - `24` player shield hit, `2A` player hit with shields down, `26`/`27` other ships
  - `2C` missile launch
  - `3A` autopilot


## Cloak
- Ship bytes: `+0xC6` is set while a cloak transition runs; `+0xC5` = cloaked.
- `+0xC5` being 0 during a transition means the cloak is engaging.
- While a transition runs, the DLL adds a light pulsing rumble (`CLOAK` in the ini).

## Always-open hangar bays (`[VISUAL] HANGARS_ALWAYS_OPEN`)
Carriers and bases seal each landing bay with polygons whose `ATTR` record has byte 6 set. The
loader copies that byte into the face attribute (`+0x0E` byte). Both polygon draw routines skip
such a face only while a global "hangar open" flag is set (`0x4A3C88`). The object draw routine raises that flag only when the camera passes a proximity test.
The patch NOPs the `je` (`74 0C`) that bypasses the face check, so these faces are never drawn: `0x48A4C1`, `0x48DF31`.

Flagged models: `VICTORYX`, `KCARX`, `KDRED`, `BAB6X`, `ABASEFIX`. These patches apply even when
`[MAIN] ENABLED=0` turns force feedback off.

## Always full detail (`[VISUAL] ALWAYS_FULL_DETAIL`)
Models carry up to 8 detail levels (`DETA`/`LVLn`; switch distances at model `+0x5C`). The level is
picked by `thiscall(model, distance) -> level` (`0x487AC0`), clamped by the in-game detail setting. The carriers' distant levels have their own
unflagged cap polygons and no bay interior. The routine's first 6 bytes become
`xor eax,eax; ret 4`, so every model always draws `LVL0`, which every model has.

### Hangar portals
The bay opening is itself a portal face. `SUPR` records (face index + model name, e.g. `VICTORYX`
face 441 → `VICTEST3`) make the loader build a portal face (vtable `0x49CA50`) instead of a
normal quad. When visible, the portal draws itself as a solid lid, or, when the camera is close
enough, draws the attached hangar model and hides itself. Two modes: distance (attribute range
`>= 0`) or camera-in-volume (`< 0`). The `jge` that picks the mode becomes a `jmp` straight to
the "draw the hangar model, hide the lid" block. That skips the facing and range tests, so the bay
draws from any direction, including from inside it: quad `0x43F8FD` → `0x43FA6E`, tri `0x42BECD` → `0x42C034`.

The interior model is only in `LVL0` of the parent, so this needs `ALWAYS_FULL_DETAIL=1`.

## Bold conversation choices (`[VISUAL] CHOICE_TEXT_BOLD`)
The choice object's draw routine (`0x414AF0`, thiscall `ret 8`) draws both
choices with the bitmap-font string routine `cdecl(buf, x, y, font, text, pal)` (`0x4753E1`). The colour map is inside the choice object: `+0x170` normal / `+0x70` highlight. It maps the ink index `0xFF` to the colour and everything else
to 0, so glyph cells are opaque. `0xFF` in a map means transparent.
The Enhancement Patch re-points the three call sites but still call the same string routine, so
both function entries are hooked instead: the choice routine's entry stores `this`. The string
routine, when the map belongs to that object, draws once normally and then 1-3 more times
shifted right, with the background index mapped to `0xFF`. Other text is untouched.

The Wing Commander IV version lives at https://github.com/DMJC/wc4.
