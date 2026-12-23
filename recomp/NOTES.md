# Recompilation notes (US default.xex with Title Update 3)

The app runs one build: the US disc's executable with Title Update 3 applied. TU3 is required to play (the launcher's Play stays disabled without it, and boot refuses to start).

Tools: XenonRecomp `ddd128b` (hedge-dev), with our changes in `recomp/xenonrecomp.patch`. `tools/build_ipa.py` applies the patch to the clone `toolchain.yml` names and builds it on Windows with clang-cl + Ninja in the VS 18 Build Tools environment, configured with `-DXENON_RECOMP_TARGET_APPLE=ON`.

## Pipeline

1. `python tools/tu3.py` reads `default.xex` from the ISO into `out/private/default.xex`, takes the package whose STFS header carries the disc executable's media ID (`37D3322A`) out of `TU3.zip` (`game.tu3` in `toolchain.yml`; six packages, one per disc version), writes its files to `out/private/tu3`, applies `default.xexp` (`out/xexpatch.exe`, `tools/xexdump/xexpatch.cpp`) and dumps the image.
2. `python tools/recomp.py`:
   - `XenonAnalyse` → `out/recomp/switch_tables.toml` then appends `recomp/manual_switch_tables.toml` and the word-table switches `tools/find_inline_switches.py` finds (22)
   - `XenonRecomp recomp/undercover.toml` → `out/recomp/ppc` (697 files), repeated while `tools/find_code_pointers.py` finds new code pointers
   - prints the recompiler's warnings and errors. Current result: **none**.
3. `python tools/build_guest.py --target <win|ios>` → `out/guest/<target>/`.

`out/xexdump.exe` (`tools/xexdump/xexdump.cpp`) dumps the decrypted image to `out/private/tu3/image.bin`.

## Image

TU3 is a relinked executable. Base `0x82000000`, size `0x1840000`, entry `0x82E51638`, `.text 821E0000` (size `0xEB89AC`), `.pdata` 48743 routines, `.data 830A0000`.

Register save/restore helpers (unique byte-pattern hits, in `undercover.toml`): restgprlr_14 `82E262F0`, savegprlr_14 `82E262A0`, restfpr_14 `82E26F5C`, savefpr_14 `82E26F10`, restvmx_14 `82E266A8`, savevmx_14 `82E26410`, restvmx_64 `82E2673C`, savevmx_64 `82E264A4`.

setjmp `82E27720`, longjmp `82E27000`: the game uses them while it boots (ProStreet doesn't). Recompiled as ordinary routines they crash it, so XenonRecomp is given their addresses.

memcpy `82E26940`, memset `82E26E70` (`src/runtime/guest_crt.cpp`).

## XenonRecomp changes (`recomp/xenonrecomp.patch`)

**Instructions added** (534 occurrences in this executable): `vaddsws`, `vandc`, `vsel128`, `vctuxs`, `vpkswss`/`vpkswss128`, `vpkuwus`/`vpkuwus128`, `vslo`, `vcmpgtuw`(.), `stfsu`, `eqv`(.), `bdnzt`, `dcbst`. `bdnzf` now tests the condition bit it names instead of always `eq`. Vector helpers live in `XenonUtils/ppc_context.h`.

**Also for Undercover:** `vcfpuxws128`, and `vsldoi128`, which the disassembler read as `mullhwu.` (a PowerPC 403 instruction): that set is off when VMX128 is on.

**Jump tables in function analysis.** `Function::Analyze` used to end a block at every `bctr`, so functions without `.pdata` lost their switch cases (156 sites, ~4,600 errors). It now:
- follows the labels of known jump tables, keyed by the table's `bctr` address. Table entries are keyed by the start of the jump sequence, so the recompiler scans forward for the `bctr`.
- tolerates gaps in the block list (inline table data, other entry points), but only up to labels of tables whose `bctr` is in the already-accepted part of the function, grown to a fixed point. Without that limit, tail calls into other functions pulled in their tables and produced runaway functions of up to 3 MB.

**Analysed entries without a size.** A `functions` entry with `size = 0` is not emitted as a fixed-size block: `Function::Analyze` runs on it inside its section, like a `.pdata` function.

**Switches on 32 bits.** Jump tables were emitted as `switch (rN.u64)`, but the guarded bounds check (`cmplwi`) only compares the low word. When the index register held a sign-extended negative value (for example `r4 = -4`, then `addi r11,r4,6`), the high word was set, no case matched and execution reached `__builtin_unreachable()`. They are now `switch (rN.u32)`. `tools/build_xenonrecomp.bat` rebuilds the tools.

**Apple output.** `XENON_RECOMP_TARGET_APPLE` stops `__attribute__((alias))` emission, which Darwin doesn't support. Before this, the option followed the host OS rather than the output target.

## Config fixes in `recomp/`

- `undercover.toml` `functions`: `823E47A8` (jump tables that jump backwards into it), `8261E848` (ends at a `bgt` to the very next instruction, then a second exit) and `82E26E70` (memset, cut at its first `bdzlr`).
- `undercover.toml` `invalid_instructions`: the table at the end of `.text` (`83098218`).
- `tools/recomp.py` fails on a branch the recompiler lost (it leaves `// ERROR <target>` and a bare return) and on a routine that ends on a conditional return or branch (`cut_short`).
- `code_pointers.txt` (5 entries, written by `tools/recomp.py`): `.text` addresses reached only through code pointers. `tools/find_code_pointers.py` finds them in data, or in runs of two or more code pointers inside `.text`, after `blr`, `bctr`, `b`, padding or another pointer. `recomp.py` adds them as `size = 0` functions to a generated `recomp/.undercover.gen.toml` and recompiles until no new ones appear (two rounds today). An indirect call to code that is still missing logs its address and aborts instead of jumping to 0. Addresses inside a `.pdata` routine are skipped: 15 of the first 20 found were constants or exception handlers, and analysing one ran XenonRecomp out of memory.
- `manual_switch_tables.toml`: seven offset tables without a bounds check, which XenonAnalyse misses.

## The render queue's order (`tools/recomp.py`, `ORDERED`)

The main thread hands frames to RenderThread through a command queue (`836D4150`) and a frame flag (`832AAD00`), with plain stores in many inlined places. The Xbox CPU shows them to the other core in order; ARM need not (ProStreet's port crashed so on the iPhone: a call through a stale pointer). `recomp.py` finds every routine that uses either address (92) and puts a release before each of its stores and an acquire after each load. It stops if it finds fewer than 90.

Queue: arrays for the two frames in flight, by the index at `+0x34`: entries written `+0`, entries run `+8`, "no more this frame" byte `+0x10`, buffer `+0x14`, end `+0x1C`, write pointer `+0x24`, read pointer `+0x2C`. RenderThread's loop is `8275A8D8`, it runs entries in `8263DE40`.

## Mid-function hooks

`[[midasm_hook]]` entries in `undercover.toml` (`src/runtime/waits.cpp`): the frame handoff's busy-waits sleep instead. The game's threads went from 218% to 40% of a core on desktop, at the same frame rate.

## Frame rate and game time

- `82947D98`: D3D's Swap. The present interval is at device `+13596` (1 = ONE, `0x80000000` = immediate), its threshold in bits 23-29 of `+11852`. `82947BE8` runs on the GPU's side and holds the swap for a vblank unless the interval is immediate and the threshold isn't passed. Overridden in `src/runtime/gpu.cpp`.
- `8263D2B8` (f1 = the frame's seconds): real time into game time, 1/3600 s ticks with the remainder carried; the ticks go to `832AA718`. Counted in `src/runtime/game_speed.cpp`.
- `82750DB8` (main thread): the sun's glare asks for its occlusion query's count, in a loop around D3D's GetData, `82941810` (r3 the query, 1 = not there yet). It sleeps in `src/runtime/waits.cpp`.

## Cheats (`src/runtime/cheats.cpp`)

Found from the game's strings, its Lua bindings and its tables. The addresses are functions unless they say otherwise.

- **Data**: `[832AA4D0]` the career (0: none). `[83778D6C]` the race status (table `8211D000`), 0 outside events: racers from
  +0x20, 0x460 each, how many at +0x2340; clock at +0x2358 (start ticks, 64-bit; +0xC it runs). Table: +0x20 the event, +0x30
  a car's racer, +0x98 is there a time limit, +0x11C is it the career's. `[837C455C]` the players, `[837C4564]` how many; table +4: the car.
- **An object's interfaces**: `[object + 4]` = {begin, end} of sorted pairs (name, object); `824F1668` looks one up. `821E7AD8`: vehicle.
- **Cash**: key `402FD74F` in the SQLite table `UserData`. `828426F0` reads a number, `82842AB0` sets it, `82842C80` adds.
- **Prices**: a car's `82381730` (the car lot's list, and also what a sold car brings; `82382140` is its tier); a part's `824E4870`,
  `824E4988` (performance, by tier), a vinyl's `824E90B0`, a visual package's `824E2D30`; a performance package's is only in its
  screen (`82468DA8`, +0x58). **Locks**: a car's showroom `82388930`, may it be bought `82382630`, part `824E6050` and `824E6188`
  (performance), vinyl `824E9198`.
- **Nitrous** `826FB1E0` (engine +0x10C, 0 to 1; its kit's data `[+0x138]`, capacity at +0xAF0). **Speedbreaker** `827B0D80` (+0x78, 0 to 1).
- **Pursuit**: `8221B678` steps the busted and evade meters (pursuit +0x2EC), `8221BB38` the evade part of it, with
  the developers' switch `832A93CB`. The state is at +0x2AC: 0 chased, 2 cooldown, 3 busted, 4 evaded; its step `82221B00` has r3 = pursuit + 4. `8221DA40` cost to state. `[pursuit + 0xCC]`: whom it is after.
- **Heat**: `82232938` lowers it each step (driver +0x13E0: +0x14 heat, +0x18 fixed; table +8 sets it, within what is allowed).
- **Reputation** `825556F8` (f1 the event's, f2 the bonus); the career's total at career +0x28. **Wheelman level**: `[career + 0xC]`: +4 the 19 levels, 0x18 each
  (+0x10 from how much reputation, +0x14 reached), +8 how many, +0xC the level, +0x10 the same with how far to the next. `8255A600` works it out.
- **The save's database**: `82843BD0` loads it, `82841980` saves it, `82841270` scrambles it either way (docs/SAVES.md). `82554800` writes the career's own numbers into it.
- **How a race ends**: racer +0x40: 6 finished, 0x102 won by lead, 0xA lost, 0x1A knocked out, 0x2A wrecked, 0x8A busted, 0x20A given up.
  `82531450` ends it, or the message `6BFF60A2` (code at +0x14) through `823D70A0`. `82536D98` gives the places (racer +0x38).
- **Collisions**: `826AB4F0`, Havok's filter: may two bodies touch (0: no). Runs on the physics threads.
- A car, an engine and a driver have the car they belong to at +0x2C.

## Picture settings and controls

In the port: `aspect.cpp` (the wider picture: down to "World to screen"), `picture.cpp`, `driving.cpp`, `remap.cpp`; the sizes in `metal_renderer.mm`.

- **The 3D view's x scale**: `823C8678` builds a view's projection (view +4: its id; 1 and 5 are the player's cameras, 2 and 6 a second player's). f1 from `823C8608` at
  `823C8904`; the culling planes come from it too. The game's widescreen flag is byte `830E6783`.
- **2D, the second UI and all 2D batches**: `82779580` writes the pixel-to-clip matrix at +0x30 of the batch object (`[832AABA8] + 0x68`): x scale at +0x30, offset at +0x60; multiply both.
  Called again only when the widescreen flag changes (`82779828`). FEng's own matrix: `8276C180`, x scale f13 at `8276C2DC` (0.69); nothing seen so far needs it.
- **A group of 2D pieces** ends at `8277AF28` (all of them; r3 the batch): corners at +0x14, words in each +0x24 (x, y, z, w, colour, u, v), how many +0x70, texture +0x7C (its name at +89).
  The screens' pieces come from lr `82869A40`, the career map's black from `8286E4D4`. `82779F28` leaves out triangles wholly outside +0x3FC (left) to +0x404 (right): 0 to 1280.
- **Quads straight on the screen** (-1 to 1): `82770ED0` (f1 x, f2 y, f3 width, f4 height); lr `8276EE54` is a video, the rest are effects over the whole screen.
- **Mirror**: `82751A00` (f1 x, f2 y, f3 width, f4 height; from `82758CB8`). Not seen drawn in any of the four driving views. **World to screen**: `828E2A28`, not seen used.
- **Motion blur**: `82751238` says whether to; the one that draws it asks at lr `8275CF54` (`8275CF10`).
- **Shadow maps**: drawn by `8275EBE0`, off when byte `830E696A` is 0 (it still clears and copies them); surface `827781C0`, copied by `82777FF0`, placed by `82777B40`.
- **Car reflections**: surfaces `827735E8`, sizes at `820D2964` (256 each), textures `82773490`, viewports `82773298`. A 512x512 one: `827738F0`, `82773790`.
- **Controls**: `82619810` gets each action (r4: id, port, value); names at `831ADD88` (pairs of id, name). While driving: RT 8 gas, LT 10 brake, A 11 handbrake, X 12 speedbreaker,
  B 23 nitrous, LB 46 look back, RB 43 view, right stick up 13 and down 14 shift, d-pad up 75 map, down 73 race now, View 24 reset. Y, L3, R3, d-pad left and right: nothing.
- **FEng's screens**: `[[832A9E94]] + 0xE0` the first, +4 the next, +0xC its name, +0x20 and +0x28 set: it takes input. `[832D0D68]`: 3 front end, 6 in the world.
  Updated once a frame by `824C72C0` (r3: `[[832A9E94]]`). `HUD_SingleRace.fng` is there in free driving and in a race, its introduction too.
- **Scenes** (NIS): `[8377A760]` is the one that plays, 0 without one. During it the game gives the car no actions; A is 78, skip.

## Music

EA's Pathfinder: `03SOUND.BIN`, `05SOUND.BIN` are the maps (`PFDx`), `04SOUND.BIN`, `06SOUND.BIN` very likely their streams.

- **Is the player's own music on?** The audio manager `[832A9634]`: +0x42 what the console says, +0x48 the game took the music (videos), +0x49 the answer used. Set at boot by
  `822D25C8` through `82E48E00` (message `7001B` to app FA: controller and locked, both 0 = the game has the music), later by notification `0A000003` (`822D4248`; 0 = the player's).
  When it is on, bit 0x4000 of the music's flags `[832A974C]` is set each frame (`822E96E8`) and nothing starts.
- **What plays**: a state machine in `SFXOBJ_MusicPlayer` (`822A8E38` each frame): `[[object + 0x38] + 0x30]`: +4 the state's routine, +0x1C its name (`Sound::MusicLogic::...`).
  `Ready` (`822EA150`) is "nothing on": it goes to the menus' music, map, car select, race, pursuit, chase, battle. **There is no state for free driving.**
- **Its numbers** (the object is updated by `822E96E8`): +0x2E0 pursuit (2: none), +0x2F4 the screen (0 driving, 6 a pursuit's result, 9 menus, 10 pause, 11 garage, 12 map), +0x2F8 the event (-1: none),
  +0x3C4 what to play next, +0x3C8 what `Custom` plays. `[831B4724]`: 0 menus, 1 pursuit's, 3 licensed songs. Flags `[832A974C]`: 4 play, 8 change project, 0x10 kept through a pause, 0x20 stop,
  0x200 leave, 0x1000 the song has ended, 0x40000 `Custom` is wanted.
- **`Custom` (`822EAFD0`)** is for a script's song (messages `822E9320` start, `822E9358` stop). It yields to pursuits, pause and map, and ends by itself outside events.
- **A race's song**: `822E9D08` (r3 the object, r4 2) shuffles without repeats, 27 songs; `82272150` ([[audio + 0xA4]], `ED621139`, index) gives the event. `82973048` plays it.
- In the port: `free_music.cpp` (Music in Free Roam) uses `Custom` and the shuffle.
- **To test pursuits**: `825BD668` (r3: heat) starts one, as a script does.

## Finding ProStreet's routines here

The engine is the same with other addresses. D3D's device has the same layout (the fence's address at `+0x2A90`, the last fence issued at `+0x2A9C`, checked in `8292E530`), so has much of the code: compare the two programs' instructions with the addresses and offsets masked out.
