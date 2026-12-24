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
- `82750DB8` (main thread, called by `82750AD0` once a frame for each query of the frame before): waits for an occlusion query's count, in a loop around D3D's GetData, `82941810` (r3 the query, 1 = not there yet). Since 0.1.1-1 the queries aren't begun, so it never waits (`src/runtime/waits.cpp`). The queries (36, table `836D9E10`, on: byte +1752) are the in-game adverts': begun and ended around their draws in `82753520` (`82750988`, `82750A00`), read only by `8274FEE8` for the ad client's impressions.
- `827774D8`: the sun's glare, min(1, samples / 1024). Its GetData (`82777040`) doesn't wait: not there yet = the strength stays.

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
  The world goes into them by vertex shader `6FD469E6EBDD044D`: position (3 floats, fetch 95) times c36-c39 + a0 (`src/gpu/shadow_cull.h`).
- **Car reflections**: surfaces `827735E8`, sizes at `820D2964` (256 each), textures `82773490`, viewports `82773298`. A 512x512 one: `827738F0`, `82773790`.
- **Controls**: `82619810` gets each action (r4: id, port, value); names at `831ADD88` (pairs of id, name). While driving: RT 8 gas, LT 10 brake, A 11 handbrake, X 12 speedbreaker,
  B 23 nitrous, LB 46 look back, RB 43 view, right stick up 13 and down 14 shift, d-pad up 75 map, down 73 race now, View 24 reset. Y, L3, R3, d-pad left and right: nothing.
- **FEng's screens**: `[[832A9E94]] + 0xE0` the first, +4 the next, +0xC its name, +0x20 and +0x28 set: it takes input. `[832D0D68]`: 3 front end, 6 in the world.
  Updated once a frame by `824C72C0` (r3: `[[832A9E94]]`). `HUD_SingleRace.fng` is there in free driving and in a race, its introduction too.
- **Scenes** (NIS): `[8377A760]` is the one that plays, 0 without one. During it the game gives the car no actions; A is 78, skip.
- **Hidden lists ("preculler")**: per map section one bit per object and 32 m tile (`((y>>5)&63)*64 + ((x>>5)&63)`, chunk `34107`, 512 bytes an object group), set = not drawn. `82856F90` gives each view its tile (-1: no list, also while `[832AB080]` > 0), `8285E858` uses it. Corrections: `82853250` reads `PrecullerBooBooScript.hoo` (9 tiles) into `8328D438`.
- **Map sections of a view**: `82856D78` makes the list: `82856A48` gives the candidates (the road stretch the camera is in, `8285B0E8`; its list: +12 number, +18 count, +20 the sections, halfwords; those loaded, plus 25000-25999), then
  `823C7EE0` tests each against the view. The loader asks for a stretch by the car's place and speed (`8284F638`, `8284E420`). `82851ED0`: big things that hide others.
- **Screen blur**: `8276B5E8` draws it, the type at +0x34 of its settings: 2 car, 4 turning, 8 whole picture; only 8 is asked for in play. No blur of the wheels.
- **Teleport**: `82555B58`, object r3: +148 place (-y, z, x), +160 degrees, byte +201 asks for it.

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
- In the port: `free_music.cpp` (Music in Free Roam) uses `Custom` and the shuffle. Switched off, it sets 0x200 in `Custom`; in `Ready` it takes 0x40000 and 0x10 away.
- **The card with the song's name ("chyron")**: `8247B738` (r3 text, r4 kind, 10 a song; r5 1: wait for a good moment, with an RS button on it, for online messages) queues one; its pictures are loaded for it
  (`8247B7E0`, `FRONTEND\CHYRONTEXTURES.BUN`) and freed after. `8247B468` updates it each frame, `8247B8A0` shows it; `832AA21F`: one is up. It goes by itself after one pass of the text (`8247BF38`), ~16 s.
  **A song's card is dropped at once while byte `830E69B7` is 1**, as it is everywhere but in the garage (`824DAF70` 0, `82505220` 1).
  Its texts: `824D89A0`, labels `CARS_MUSIC_CHYRON_*`, only the garage's 13 songs.
  They are written by format `82113420` ("%s %s  %s %s  %s %s"), a label's text by `8241B410` (r3 hash, r4 a word that is -1, r5 1).
- **The licensed songs are 24 pieces of `06SOUND.BIN`** (table at +0x28, 28 bytes each: +4 number << 16, +0xC place / 128, +0x14 size), pieces 0-23, 48 kHz, in order of artist but for the last two. The race
  list's 27 numbers use 23 of them. Number: piece, by length against published times of game rips (`out/music/len.py`, `pub.py`): 0 Airbourne, 1 Asian Dub Foundation, 3 Floor Thirteen, 4 From First To Last, 6 and 24 Hybrid,
  7 and 21 Justice, 8 Ladytron, 9 Mindless Self Indulgence, 10 Ojos De Brujo, 13 9,000 Miles, 14 and 25 Granite, 15 Tempest, 16 The Prodigy, 18 Supergrass, 20 The Fashion, 11 and 22 The Qemists (Spor), 23 The Whip,
  12 Tyga, 26 Qba Libre. Tricky is on the disc (piece 21) but in no race. **Numbers 2, 5, 17, 19 fit no published time** (2:33, 5:59, 2:55, 3:00); left for them: Kinky, Splitting Adam, The Pinker Tones, The Qemists' own Stompbox.
- **The screens' clips**: `82B32628` walks a row of them (r3 the first, +0x18 the next); called from `82B32884` the caller's r29 is the clip they are in, its name at [+8] + 8 (the card: `OVERLAY_901`).
  Its matrix is on top of a stack: [`832AB874`] + 0x58 * halfword [`832AB880`], x at +0x30, y at +0x34, in 1280x720.
- **To test pursuits**: `825BD668` (r3: heat) starts one, as a script does.

## Mods (attributes, textures)

Hooked by `src/runtime/mods.cpp` (databases, texts) and `hd_textures.cpp` (pictures, skies).

- **Attribute databases**: `82627CE8` registers one (r3 file, r4 its name, r8 copy it), ProStreet's `825D72B8`: `db` (ATTRIBUTES.BIN), `cars` (CARS_VAULT.BIN), `frontend` (FE_ATTRIB.BIN). `8250F508` turns a VPAK's header.
- **GAMEPLAY.BIN** (219 vaults): loaded by `8251A808` (r3 the object, the file at +20). **`8251FF60`** (r4 vault, r5 buffer for data, r6 for records) reads an event's vault from the disc again as it starts, by the
  places and sizes at vault +16 to +28; `82526BF0` then registers it. So a changed file has to be given there too.
- Names: Jenkins' hash (seed `ABCDEF00`) for attributes, x33 of capitals for textures.
- **Textures**: `82759D60` makes a texture's D3D header (ProStreet's `8225CA90`), also for those loaded while driving; `82759F68` gives it back, without waiting for the GPU. Record: +0 platform part (+24 the header, fetch
  constant at +28), +12 name's hash, +40 width, +42 height, +76 its pack (+16 pointer to the name, +24 the name's hash).
- **Texts**: `8241C880` gives a label's text (r3 the label's hash), 0 if there is none. (`8241B410` takes the hash in r3 too and adds a "missing" text.)
- **Skies**: `828ACCC0` (r3, r4 two styles, f1 how much of each) runs each frame. `828AC9E0` makes the names `SKY_STYLE_%02d_LAYER%d` (1-4) and `_ENVMAP`. A model keeps the record it found until the name changes.
  `823BDB50` looks a texture up by name (r3 its hash, r4: a default one if it isn't there). The disc has styles 2 and 6.
- **Project Reformed's installer** (8.0 v1.2): its choices are VltEd scripts run one after another on the PC's databases; a choice here is the difference between the installed copy and that copy after the choice's scripts
  (`out/mods/work/gen_opts.py`). The installed copy is Most Wanted handling, Normal, UCVE, Dynamic camera, 85/90 degrees, police 5.1. Fields of view: `camera` `close`, `far`, `long_a_close`, `long_a_far`, `Fov`, words at 8 (still) and 20 (fast).
- **The 3D view's depth** is copied to `18FA1000` (1280x720), with 1 near and 0 at the sky: the other way round from the PC. The ReShade presets read it.
- PC databases have the same classes and fields, little-endian. Nearly every type's words are swapped by 4; as they are: texts, bytes, colours like `16DCF3AF`+16. Curves (`B2D362A1`, `9DF6FF3B`, `414C4280`)
  point to arrays of floats (pointer, count); part lists (`3BD01332`) to 12-byte references. A record's parent must come before it in `ExpN`.
- The frontend's database (`frontend`: cars for sale, part lists) is only loaded in the garage.
- PC engine sounds (`.tmx`): the 360's file with its header swapped. PC car models: the same chunks, but meshes as `134900-134903` where the 360 has `134D00-134D03`. Converted by
  `out/mods/work/carconv.py` (vertices 32 -> 24 bytes) and `snd360.py` (`.tmx`: big-endian up to the offset in word 23; `SNR`/`GIN` entries; the 360 plays only codecs 3, XMA, and 4, XAS).
- **Packed car parts**: over 32 KB they are split into blocks (`0x55441122`) that `82637F08` unpacks in place. Order: 0x8000, 0x10000, ... and the block for offset 0 last, for the game stops at it.
- **New cars** (`new_cars.cpp`) need chunks of GLOBALB: `34600` types, `80034602` parts (loaded by `828AE518`, given back by `828AEC80`), `8003B900` collision shapes (`82691880`, `82691958`).
- **The career's car list**: 330 entries of 28 bytes at `[831E3D10]+136`: +0 number (-1 free), +4 frontend key, +8 pvehicle key, +16 kind, +20 owner (FF none). Filled for a new career by `8237FFA0` and `8237FA70`, after a
  save by `82486990`; `82380640` takes out cars the game has no data for. `8237DED8` finds a free entry, `823814C0` sets the flags.
- **Attribute arrays**: header room, count, size, flags (+6). Bit `8000`: 8 bytes of padding before the elements. Only `ecar` `5E39D209` (the tyres' places) has it (`82272150` reads it).
- **HUD screens** (chunk `30203`, in INGAMEB.LZC) are the same bytes on PC and 360. A texture record's +58 is how it is drawn: 0 copied, 1 blended, 2 added.
- The game asks for `cache:\<name>` before each read of a file of its archive, and `D:\<name>` for one that isn't in the archive's list (`SetModFiles`, `files.cpp`).
- The world's textures (`STREAML8R_MW2.BUN`) have the PC's names and mostly its sizes; 40 of the 99 that Project Reformed replaces are another size on the 360. They go through `82759D60` too, with the trees.
- **Car files' headers**: `GLOBAL\CARHEADERSMEMORYFILE.BIN` (loaded by `828BDF78`, registered by `828BDF40`) holds the first part of each disc car's files, with the table of its parts; 144 entries of 20 bytes: name's hash, offset,
  file size, header size, pointer. `826312B0` (r3 the path) finds one; the game then reads parts at those places. A changed car needs an entry of its own there.
- A car part's flag `200` (word 4 of its 24-byte entry): packed. Without it the part is stored as it is and must not be packed.
- **Colour tables** (`GLOBAL\DYNTEX.BIN`): 32x32x32, 8888, not tiled, 64 texels a row (256 KB), big-endian ARGB, x red. The PC's stock ones are the same. A visual style's `ColourCube` picks one.
- `zone_visual_style.SunHazeSize` 0 draws the whole scene black (an exponent, see the next section).
- **Vehicle parts by name** (`EngineRacer`, `ChassisHuman`, `RBVehicle`, ...): a list of {name's hash, constructor, next} at `83778D9C`, filled by static constructors (`83081A60` EngineRacer). `ChassisHuman` is `826E5D08`, `EngineRacer`
  `826FDE40`. `out/mods/uce/vt.py` lists all of them with their tables of functions.
- **Vinyl layers** (`DD0C923B`): bytes 0-3 swapped as one word, 4-5 as they are, 6-7 and 8-9 each swapped, the rest as it is.

- **A file's length comes from the game's list**, not from the file: `NFS\ZDIR.BIN` (and `update:\ZDIR.BIN`), 24-byte little-endian entries: name's hash, archive, sector, ?, size at +16, checksum. A longer replacement is cut there
  unless its size is put in (`GiveModSizes`, `files.cpp`).

## Attribute records while the game runs (`mods_live.cpp`, `mods_car.cpp`)

- **Database** `[832A9484]`. A record is 32 bytes: +0 its fields' table, +4 u16 room, +6 u16 how many, +8 u16 users, +10 longest way, +11 turn, +12 parent, +16 key, +20 class, +24 layout, +28 vault (0: made while running).
  A field is 12 bytes: +0 name, +4 value or pointer, +8 type, +10 way, +11 flags. Its place is a hash with PowerPC's shifts (32 or more gives 0). Texts are shared.
- `82272150` a field's data (r3 record, r4 field, r5 index), `8226F9C8` finds a field, `8226F718` adds one, `8227B7D0` puts a record in its class, `8227B888` finds its place, `8227C430` takes it out, `82270518` one user less,
  `82275A10` an instance's field, `82275C80` makes an instance's record its own.
- **Events**: object `[832AA378]`, +8 how many vaults, +12 their list (76 bytes: +0 vault, +36 room for records, +48 bytes and +52 number of objects, +56 records; measured by `8251AD10` and `8251CED8` as the game starts).
  Objects are found through a table (`8251C150`) and made only with their vault: `gpcore`'s at startup. `8251C1A8` goes from each to its parents by key, without a check for one that isn't there.
- **The player's car**: `828B90C0` (r3 what is fitted, on the stack; r4 instance of `4A97EC8F`) gives it a tuning record (class `F1E1032A`) of its own: no fields, all 2952 bytes in the layout, with arrays it owns.
- **Engine** (base constructor `826F8B38`): record +308, layout +312; `826F9C10` works out its shift points and torque again.
- **Chassis** (base constructor `826E1F50`): instance +1152; `826E6ED8` (r3 chassis, r4 instance) takes all values anew (nothing in the game calls it), and resets what the wheels are doing: keep that.
- **Body**: `[chassis+88]`, table `8213E650`: inertia +112 to +120, mass +140; `826D3B60` sets the mass (f1), `826D4A80` the inertia (r4).
- **Colour tables**: `82752DB0`, `82752D28`, `827528E8`, `82752B30`; the fourth slot is tinted from +44.

## Undercover Exposed's rest (map, vinyls, lights, challenge series; prototypes in `out/`)

- **Cars' lights**: `82898938` draws a car's flares (r3 the car's render object: box +0x370 and +0x380, x forward; ground position +1008, collider +1216, lights on +21264, broken +21268, connection +1092, and its kind at `[connection+0xE44]`:
  0 player, 1 online, 2 rival, 3 police, 4 traffic). Quads: renderer `[[832AABA8]+104]`, begin `8277ADB8`, texture `8277ABB8`, quad `8277A488` (made by `82760DE0`, colour RRGGBBAA), end `8277AF28`. Ground height `8290E278`.
- **`SunHazeSize`** is an exponent: 15-100 in the game, higher is smaller, 0 draws black.
- **Vinyls**: `828BC908` (r3 table, r4 name's hash) finds one's place and size in `VINYLS.BIN`. Tables `831C3E94` (the disc's, 1051 entries at `830F8478`) and `831C3E8C` (the challenge pack's): 12-byte entries sorted by hash; places in steps of 2048.
- **Hint pictures**: `823B1AF0` finds an entry of `DYNTEX.BIN` by name (r3 name, r4 list, r5 count, r7 stride); loader `831B9FA0`.
- **Map sections**: list in chunk `34110` of `L8R_MW2.BUN`, 92 bytes each: +8 number, +20 place in `STREAML8R_MW2.BUN`, +24 and +32 size unpacked, +28 packed. Solids `80134010`, places `80034100` (infos 72 bytes with 4 solid keys, instances 96 bytes).
- **A solid's mesh**: PC `134900-134903` -> `134D00-134D03`. Which vertex layout the 360 has goes by material and PC stride. A piece's index data can hold a second, shorter list after the main one (count at word 16 of the 256-byte record).
- **Animated textures**: `B3312004` in a texture pack: name, key, u8 frames, u8 fps, u8 time base, then 12 bytes a frame.
- **`GLOBALB.LZC` is read straight from `00GLOBAL.BIN`**, never asked for as a loose file: change its place and size in the list. The challenge pack brings its own copy.
- **The game's own allocator**: `8262A9A0` (r3 size, r5, r6 flags; 0 if there is no room, which the game doesn't check), `8262AB88` gives back. ~11 MB are left in a race, ~7-8 with UCE. GLOBALB's textures come out of it.
- **The DLC's file lists**: `ZDIR1`, `2`, `3`, `E`, `F.BIN` (as `ZDIR.BIN`), archive 22 is the pack's `50BOOST.BIN`.
- **How low a car's body sits** (inches): the suspension's setting between two of the car's values (record `[car+21676]` +64 to +72, share `[[car+1092]+3660]`), `828A7770` (the body, then not lower than its least clearance +52) and `82891348` (what hangs on it).
  The drawn car: `ecar` record +21672, body kit +4852.
- **Light and lamps**: environment `831C3210` (`SunColour` +96), updated by `828AAE30`; a look's name `82880370`, the zone at a place `8254BB68`; its blend `[+12]`: +4 target, +8 now, +12 last time, +20 seconds; `828AB120` its speed, `8288E878` begins a
  change. Game state `832D0D68` (6 driving). A car's lights: packet +224 to +236 (`828A70B0`), then car +21264 on, +21268 broken. Lamp glass `82897460`; the five effects that draw it `827863E0`, `82786510`, `827868D8`, `82786AD0`, `82786CC8`:
  piece flag `40000000`, draw flags +21704 `200000` brakes, `100000` headlights.
- **Music**: `NFS09RC.MPF` (map) and `.MUS` in `05SOUND.BIN` and `06SOUND.BIN`, read straight from there. Event ids `08xxxxxx` are the 24-bit id in the map's events. Layouts: `src/modbuild/music.cpp`. Streamed music may be XAS (codec 4).

## MW Physics (vehicle behaviours)

`src/runtime/mw/mw_physics.cpp` lets the constructors run and then swaps the objects' tables for copies whose entries are code addresses inside `82EE5250` (a long routine no call goes into the middle of), registered as host functions.

- **PVehicle**: IVehicle at +184 (table `8213C238`), attributes +208, class +280, driver class +332 (0 player, 2 police, 3 rival). IVehicle slots: name 26, class 24, driver class 31. A behaviour has its owner's ISimable at +44, IVehicle at +64.
- `826847D0` picks a behaviour by mechanic (r3 result, r4 vehicle, r5 pointer to the mechanic's hash). Hashes at: engine `832D762C`, suspension `832D7888`, rigid body `832D7778`, AI `832D779C`, damage `832D7840`; classes car
  `832D75E4`, helicopter `832D75E8`.
- **EngineRacer**: made `826FDE40` / `826FDED8`, destroyed `826FDF80`; tables `821403B0`, ITransmission +80 `82140478`, IEngine +88 `821404E0`, IAttributeable +96 `82140548`, IInductable +100 `82140550`, ITiptronic +108 `8214057C`,
  IRaceEngine +116 `82140584`, IEngineDamage +124 `8214058C`.
- **ChassisHuman**: `826E5D08` / `826E5DB8`, `826E6418`; `8213F888`, IChassis +80 `8213F8E0`, listener +936 `8213FA4C`; four wheels of 224 bytes from +1824. **ChassisSimple**: `826EE5B0` / `826EE648`, `826EE8A0`; `8213FAA0`,
  `8213FAE8`, `8213FC54`; pointers to its wheels at +1036. A race's introduction gives the player's car the simple one.
- **Wheels**: reset `8268EF90`; position `8268F098` (r3 wheel, then av, lv, matrix, cog; f1 time, f2 radius, r10 use the cache, collider on the stack at +84, f3 height). The sign of the height's plane is the PC's turned round.
- Interfaces are looked up by `824F1668` (object, key). Time of the simulation: `8327A1E8`. A collision's flags: +28 (type in the top 3 bits, `10000000` and `04000000`: A and B can't move).
- An attribute record: +12 parent, +16 name's hash, +24 its layout. `car_tuning`'s: TENSOR_SCALE 0, TRACK_WIDTH 2580, SECTION_WIDTH 2620, RIM_SIZE 2628, ASPECT_RATIO 2676, WHEEL_BASE 2688, MASS 2816, FRONT_AXLE 2844.
- PlayerSettings has a table at +0: its fields are 4 later than on the PC.

## Finding ProStreet's routines here

The engine is the same with other addresses. D3D's device has the same layout (the fence's address at `+0x2A90`, the last fence issued at `+0x2A9C`, checked in `8292E530`), so has much of the code: compare the two programs' instructions with the addresses and offsets masked out.
