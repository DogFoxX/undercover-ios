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

## Start screen (`src/runtime/startup.cpp`)

- `XenonBootFlowStateManager` (vtable `82114DD0`, update `824EAE98`): +4 its state: 28 EA logo, 21, 22 Start screen, 16 after START; +97 set once the prompt is shown.
- The Start screen isn't an FEng package but `OVERLAY_1` of the second UI. Its prompt comes with the command `ShowPressStart` (text at `82101E58`), sent through `8248A140` (r3 the screen, r4 the command), about 4 s after state 22 begins. START before that does nothing.
  Its three senders (`82421F88`, `82443E00`, `824EAE98`) use the same text, so the hook compares the address.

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

- **Controllers**: `8261D898` reads one (index at +36) through `82E4FC30` (`XamInputGetState`) and ignores its result: the state must be zeros when there is none. `82619558` turns it into events (`82619810`, a queue for each of four controllers; +620 its index, +656 whether it is active).
- **Menu sliders**: `82409DD8` goes through the four queues (51-54: down, up, left, right by value) and gives the axes: +20 across, +24 up and down. Audio `82427C38` (script `UpdateSlider`), Tuning `824688E8` and `82478950` (`CanSlideRight`, `SlideRight`); both times the frame's time (`832D08A8`).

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

## What the game works out from the records and keeps (`mods_effects.cpp`)

- **Effects** (class `emitterdata` B30B18AF): an emitter's object is made once, when first shown (`8277D988`: r3 object, r4 record); `8277B858` makes its
  curves of colour (at +16, four floats a step, R G B A) and size from the record; `8277BAF8` multiplies the colours by r4 (smoke, by the scene's light).
- **Car materials** (407B81C8): list at `831BAF3C` (+0 next, +12 numbers, +32 key); `82735020(numbers, key)`; the game does all in `827372D8`. A car part's
  paint is mixed from two of them by `828E31A8` (copy `828E37D8`; a material's end `82735FC8`).
- **Light flares** (C7C5806D): `82738CB8` makes the table when `831A9974` isn't 0.
- **World materials** (`shader_parameters` 85A7698F and others): `827434C0(reference, material)`; the reference is at +16 of an object whose +128 is the
  material; its end `8278B650`. `render_param_car_lighting` (F6D7D6F5) is never used.
- **The nitrous flame** (`emcar_nos_fire` 78F47BF0, `emcar_nos_fire2` FB75C5EE; four colours from +268 of the values) is a strip drawn by `82774FD8`, a piece at a
  time by `8277A488` (r4: corners, colours at +128). It packs A<<24|B<<16|G<<8|R and the second reads bytes: on this processor red and opacity, green and blue
  change places. So the console's own flame isn't in its data's colours.
- Read from the live record each time: police box-ins `82242DC8`, patrols `82223128`, a race's song `82271680`, the route's colour `82780DF8`.
- `zone_visual_style`: AmbientColour, SpecularColour, SunColour light the world by night, `SHColour` only the cars.

## Undercover Exposed's rest (map, vinyls, lights, challenge series; prototypes in `out/`)

- **Cars' lights**: `82898938` draws a car's flares (r3 the car's render object: box +0x370 and +0x380, x forward; ground position +1008, collider +1216, lights on +21264, broken +21268, connection +1092, and its kind at `[connection+0xE44]`:
- **Quads** (`[832AABA8]+104`): two lists, +220 the one written now, +216 the one drawn; `82779828` changes them over, in the 3D view's routine `8275E1F0` before `828A1D60` (the flares of all cars, r3 the view `836D89F0`). +132 the layer they go into.
- **Which cars have flares**: `828A1D60` goes through `[837CF36C+4]`, `[+12]` of them: +36 state (3: there), +96 hidden, +64 the render object, vtable +28 its matrix (r4: where to). The car the camera is in (hood, bumper) is left out.
- **The ground under a point**: `8290F008` (r3 a 72-byte search: three corners, +12 how far above it begins, +48 the plane, +64 found; r4 a collider or 0 for the whole world, r5 the point as -y, z, x, r6 keep the face if the point is over it).
  With a collider the point is first moved into its box. `8290F4B0` does that and goes on with the last plane if there is nothing.
- **Chase camera**: `8232F8E0` (r3 it, f1 seconds), by default `8232EDF8`: +208 the car as it sees it (+32 place, +48 axes), eye and aim in the car's space at +328 and +332 (x, y, z at +0, +44, +88), +480 what the views' values come to. Look-at matrix `823C46A0`
  (a column an axis, the last row the place), then shaking `8262CF00` and `823302C0`, walls and ground `8231EC20` and `8231E630`, and `8231B5A8` hands it on. `823C4C40` turns such a matrix back, for axes of length 1 only. Sine `822FA998` (r3 65536 a turn; five terms: 1.0000036 at most).
- **Dodge effect**: `82332398` (r3 the effect, f1 seconds, r8 the camera's car, the caller's stack +84 the camera's upward direction, which it adds to). Class `cameradodge` `24247EE2`, record in use `8377C6C4` (+4 its values): +4 Enable (0 on the disc),
  +8, +C speed differences, +10, +14 gaps, +18 the gap of full effect.
  0 player, 1 online, 2 rival, 3 police, 4 traffic). Quads: renderer `[[832AABA8]+104]`, begin `8277ADB8`, texture `8277ABB8`, quad `8277A488` (made by `82760DE0`, colour RRGGBBAA), end `8277AF28`. Ground height `8290E278`.
- **`SunHazeSize`** is an exponent: 15-100 in the game, higher is smaller, 0 draws black.
- **Vinyls**: `828BC908` (r3 table, r4 name's hash) finds one's place and size in `VINYLS.BIN`. Tables `831C3E94` (the disc's, 1051 entries at `830F8478`) and `831C3E8C` (the challenge pack's): 12-byte entries sorted by hash; places in steps of 2048.
- **Hint pictures**: `823B1AF0` finds an entry of `DYNTEX.BIN` by name (r3 name, r4 list, r5 count, r7 stride); loader `831B9FA0`.
- **Map sections**: list in chunk `34110` of `L8R_MW2.BUN`, 92 bytes each: +8 number, +20 place in `STREAML8R_MW2.BUN`, +24 and +32 size unpacked, +28 packed. Solids `80134010`, places `80034100` (infos 72 bytes with 4 solid keys, instances 96 bytes).
- **D3D's constants**: `8292ABF8` (r3 the device) tells the GPU what it owes before a draw: +0, +8 vertex and pixel constants (a bit for four, the first the highest; copies at +1920 and +6016), then +16 states, of which `001E0000` the shaders (`8293F848`),
  with their own numbers. `82754110` draws a part (r3: +0 the part, +36 its place, +184 its piece: +16 parts, +32 and +48 its box), `8263B968` is the draw itself (r4 the device).
- **The cones of light** (material `170E6EBF`): pixel shader `ECFDB98636CDC222`, opacity = texture * c247.y (3) * |view . normal| ^ 4.3; c32 the camera seen from the piece.
- **What casts shadows**: asked of each placed object as a whole. `82857B18` (r4 view, r5 what it wants; 0x200: casters) goes through what a view sees; an instance (+12 its flags) casts with `40000000`, or with `100000` or `200000` and
  without `04000000`. `8276DAB8` then takes all parts of the piece (256 bytes each, count `[[model]+16]`), `82746140` puts one on the view's list (r5 part: +56 flags, +232 material; pass flags on the caller's stack +84: `10000` casters),
  `82754110` draws it. Views 15 to 17 are the near, middle and far map, techniques 18 to 20 their kinds. What a view sees goes by the instance's box (+0, +16), not by the mesh.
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
- **Street lamps' cones** (World Map Patch): a part whose +232 is `170E6EBF`, as `82746140` puts it on a view's list: r5 the part, r6 the object, on the stack +84 the view's flags, +92 the object's matrix (rows at 0, 16, 32, place at 48).
  Its vertices: part +28 (address), +36 (bytes), +40 (stride, low byte), place first (3 floats); the top is the lamp, half the width across the radius. Its picture: `[[r6+44] + 12 * byte part+192]`, `9FDC9792` blue, `A88497A6` orange.
- **A view's matrices**: `823C8678` (r4 the view: +4 which, 1 the picture; +64 its camera, place at +64) writes world to clip at r3 +192, before the frame's draws. The car's matrix read then is the one it is drawn with.
- **Districts' looks**: `828AAE30` asks for the district at the camera's place, its look's name, or the default look `EEC2271A` (daylight). A new district is only looked up once the running change is done; a jump of the camera changes it at once.
  UCE's nights: `night_1` to `_7` and, in districts 7 and 17, `night_audition`.
  A camera (`[836D8A30]` +64) over 10 m from where it was when last asked (`837B9860`) gets the due look at once, also in the middle of a change.
- **A car's fade by distance**: +22584 of its render object, 1 to 0 from about 165 to 200 m.
- **Drawing states**: `82755B30` sets a depth and blend state (r3: byte +5 depth test, +6 depth write; r4 context, +36 the one that is on; r5 all of it), `82747CE8` all of a pass's (its state at `[[pass+64]]+8`), `8274C8E8` draws a piece of quads (r3, +164 its texture).
- **A car's texture on its own** (packed pieces of `TEXTURES.BIN`): record of 89 bytes, name (length at +88), its platform part always at 0x7C (format word at 0x90), the picture at 0x1000 (PC: format at 0x88, picture at 0x100).
- **Music**: `NFS09RC.MPF` (map) and `.MUS` in `05SOUND.BIN` and `06SOUND.BIN`, read straight from there. Event ids `08xxxxxx` are the 24-bit id in the map's events. Layouts: `src/modbuild/music.cpp`. Streamed music may be XAS (codec 4).
  The `.MUS`'s list (28 bytes each from +40: +4 number << 16, +8 its header's place / 16, +12 the song's place / 128) must go by place: `8297CC38` takes the first entry whose place isn't before the one wanted. `8297BF00` finds one by number, in any order.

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

## ProStreet handling (`src/runtime/prostreet`, `tools/gen_prostreet.py`)

ProStreet's addresses are marked PS. Its image is at `90000000` here (+`0E000000`), only the pages its routines read; tables' entries keep their old addresses, which `Dispatch` looks up.

- **PS**: SuspensionHuman made `82220A60` (size 1200 hex), simulate `822224F8`; engine made `82228CE0` (290 hex), simulate `8222C288`, nitrous `8222B6F8`; wheels at +7E0, D0 each; IChassis at +50, ITransmission +50, IEngine +58,
  IInductable +64. Its curves are mixed by `825EA718`. An interface of a car: `821F16A0`; attributes: `8234E998` (a field), `82354038` (a record), `82351F90` (by reference). Time `82BC3DA4`.
- **Undercover**: interfaces' keys for `824F1668`: rigid body `821E2EB8`, collision body `821E31E0`, input `821E3AC8`, IVehicle `821E7AD8`, human AI `82208830`, tyre damage `8221C588`. Engine's nitrous step `826FB1E0` (fills up again by
  itself; meter at +10C). Height of the ground: `8290F008` (collider 0: the whole world), then `8290E278`.
- **Upgrades**: `82697418` mixes a car's record from the stock (`<car>_track`) and the best (`_highend`) one: r3 result, r4 stock, r7 a tree of weights by field (key +14, weight +1C). `upgrades.inc`: which weight each PS value goes by.
  The body reads turning resistance and mass from the car's own record as the vehicle is made (`82684B60`): written there.
- **Slipstream**: the cone behind a car is the same in both games (35 m, up to 70 at speed). PS `82219D18` works out one pair of cars, `8221A0A0` the sum (interface +58 in its chassis; +424: 0-1, drag is x (1 - it); +428: a tenth of what followers have). Undercover: interface at chassis +928, slot 1 updates the
  cone, 6 gives it, 9 the vehicle; list of all cars `837C289C` (+4 begin, +12 count; no traffic). Its own sum `826A30E0` is called by nobody.
- **Centre of gravity**: `ROLL_CENTER` (+532; Undercover +1600, a curve by speed) is its height above the road in inches; set each step by PS `82218C80`, `826E4300`. Undercover's lowers it a little more in the first second after a jump.
- **ProStreet's starting car**: `presetRide` `player_d_day`: 240SX, drivetrain and tyre package 2, nitrous 5. What a package level is worth: `car_part` -> `part_physics` `UpgradeDescriptions` (engine level 1-3: 0.25). `upgrades.inc`'s last number is the kind of part (hash of the name in small letters).
- **Aids** (PS): chassis' interface slots 47/48 anti-lock brakes, 50/51 stability; engine's 25/26 traction. King, the only style without a racing line's help: 2, 1, 2.
- **Steering** (PS): `822268C0` picks what steers by the kind of race (object at chassis +1108: its +4 the wheels' degrees): grip `822339C8` (the city always), drift `82232018`, drag `82234980`, speed challenge `82235818`; how fast the wheels turn: `82233FE0`,
  `82232768`, `82234E88`, `82235DB8`. Tables of class `E1800567` (`table_data`), read by `825EDFC0` (r4 name, f1 where), looked up anew each time: count at +2, up to 100 numbers from +8, from and to at +408, +412.
- **The stick's deadzone** is data (class `controller`, the number at +12 of an entry): steering 0.1 in PS, 0.3 in Undercover (a stick at 0.6 gives 0.556 and 0.429). Fields `37B1B6A8`, `B3A37C41` (GAMEACTION_STEERLEFT, STEERRIGHT) of the layouts `73928352`,
  `00671CBA`, `2D2FBB07`, `3BC5A090`.
- **How the camera follows**: `8232F8E0` (PS `82503B88`) is ProStreet's update; if the view's bool `259D7DA3` and the camera's byte +160 are 0 it calls the newer `8232EDF8`, whose direction `8232DF98` trails the car. Direction in PS's way: `8232DC50`
  (`82503148`), smoothing `8232E3A0`, springs `82330B68`, axes `8232D9B0`.
- **Shake**: `823302C0`, four layers; the first three (PS `82504538`) times 0.0 (`820DC124`). Applied by `8231BF78`.
- **Speed blur's strength**: `82751238` (PS `822836B8`): speed +0, strength +4, from and to in mph +108, +112 (40, 140); in PS 10 and 130 m/s in the code. At most 0.5 of the way counts.
- **Cameras**: `8232E768` works out one table of a view (r3 camera, r4 table's name, f1 result), the same in both games. Camera: record +1DC (key at +16), speed +130 (m/s), body +D0, motion +128 (acceleration +20, in g), column +154.
  A row goes by 0 or 1 or 2: speed in mph (added, times, added), 3: pull forward, 4: sideways (hundredths of a g). Views: close `C6ECEB8C`, far `18EC50C6`, hood `201893D0`, bumper `1F4B1746`, and a hood for most cars.
- **Rivals and police**: Undercover gives driver classes 2 to 8 `ChassisSimple` and the same engine as the player's (`826847D0`). ProStreet's picker (PS `8262C040`) gives 3 to 8 its full chassis, so its physics is made for the computer's drivers too; they
  steer by PS `82226A90` -> `822267B8`, the stick straight to an angle. Class 5 is a police car that drives as traffic.
- **What PS asks of a computer's driver**: key `82143ED0` (kept at chassis +976; slot 98: far away, simpler physics) and `82144DF0` (engine +308; slot 1: catch-up, 0 to 1). Undercover's: `821E2D88`, slot 98 the same, slot 69 gives a struct
  with the catch-up at +8. PS `82216438` (what damage does to downforce, slot 1, and drag, slot 2; not burst tyres) is used without a look whether it is there.
- **Damage**: PS takes a level, 0 to 2, from the worst of 25 body parts (`821A2300`, +1832), then `physicsdamage`'s `damage_level_1` or `_2`: engine +0 (nothing asks for it), drag +4, downforce +8. Undercover has the same three states for 10 zones,
  3 bits each at +72 of `IDamageable` (key `821EDB80`), set by `826DF0F0`, cleared by `826DFA30`. Its strength (slot 5) only counts for racers in some missions: their `damagespecs` has no hit points.
- **Tables Undercover has but never reads** (none read in a race and a pursuit): `performancematch`, `aggression`, `mistakes`, `physicsdamage`.
- **A car's stock and best record in ProStreet**: its `pvehicle` has a list of 9 references to `vehicle`: 0 stock, 2 best (Veyron: 8). Mods rename and delete `vehicle` records, so go by that list.
- **Which values**: rivals' records are mixed as the player's (`82697418`, at boot); bosses' aren't (`lex_is_f_08_track_boss`, `bmw_m6_stk_08_boss`). Police cars' records hang under a normal car's: `maz_rx8_stk_06_cop_civic`,
  `for_mus_gt_06_cop_state`, `por_911_tur_06_cop_federal`, `nis_gtr_r35_08_cop_superstate`, `bug_vey_164_08_cop_suv`, `por_911_tur_06_highend_cops`.
- **Hood cameras**: `LatOffset` (class `82DB3963`, field `DDF7170C`) is how far to the side: 0 in Undercover's, but -0.35 in the common `hood`; about -0.35 m in ProStreet's.
- **ProStreet's packed archives** (`50BOOST.BIN`, magic `0FF512ED`): from +10 a table of unpacked sizes, one for each 128 KB of the file; each of those is LZX (window 17) in frames of 32 KB with the packed size before each.

## The driving HUD

FEng (`HUD_SingleRace.fng`), used by `touch_drive.cpp`.

- **FEngHud**: made in `824A5F80`, its 28 parts in `824A6158` (list at +2F8). Mask of the parts shown at +368 (64 bits), +370 loaded, +28 the package's name. `824A7928` (hud, player) works the mask out, `824A81E0` shows and hides, `824A6CE0` (hud, player, dt) updates each frame.
- **Parts, by bit**: 0 tachometer (`824A0D58`), 2 nitrous (`824A06C8`), 3 speedbreaker (`824ABD78`), 4 radar detector, 5 race over, 6 message, 8 race info, 9 pursuit info, 10 distance, 11 style points, 12 cops and robbers, 13 and 14 lists of drivers, 15 fade to black, 16 time extension, 17 wrong way, 18 minimap (`82498470`, also at `[832AA298]`, update `82499960`), 19 event marker (`824A8F28`, by `[83778D64]`), 20 countdown, 21 split time, 22 heat, 23 damage, 26 infractions, 27 phone. 6, 7 and 15 are on whenever the HUD is. Seen: free `C4C88DD`, race `C76A9FD`, scene `100000`.
- **Tachometer**: its values at +68, read again by the function at +8 of their table (`82390CC8`): +C speed, +10 1 = km/h, +14 gear (0 R, 1 N, 2 first).
- **Values** (`831B9D70`): groups at +10 car, +14 race, +2C online. A group's function +10 gives a float, +20 an int: (object, number, where to, player, -1, -1). 2007 nitrous left, 2008 it may be used (not without a kit, below ~10 mph, right after use, in a race's first seconds), 2009 speedbreaker left, 3010 in an event, 9009 online.
- **Race Now**: `824A7110` takes action 73 if 9009 is 0, `[83778D64]` has an event and there is no 3010. The actions' names: `831ADD88`.
- **Minimap**: its middle at +BC, +C0, which tiles, icons and route go by. The game moves it 120 to the left once itself (`8249B268`, 16:9), so take the place it has now as the base. The group `1603009E` around it is held in place by its script `WIDE`: move the group in it, `157C5B37`. `1722D698` in that is a text parked below the screen: move it back.
- **Objects**: event marker `2F5A213E`; busted and cooldown bars `BUST_BOARD`. `823FDD18` (package, hash) finds one. +4 next, +10 hash, +18 type, +1C flags (1 hidden, `02400000` work out again), +2C data (+1C x, +20 y), +54 script (+30 its name), +64 first child.

## The menus' movies (`apt_screens.cpp`, `touch_menu.cpp`)

The menus, map and results are EA's Apt (Flash-like) movies, `_level0.OVERLAY_<n>`; places in 1280x720.

- **Pieces**: `a = [832ABB54]`, `[a+24]`, `[+32]`, `[+0]` the first. +8 name (its text 8 further), +24 next, +28 parent, +32 character: `[ch+8] >> 26` its kind (1 shape, 2 text, 4 button, 5 sprite, 9 movie), `[ch+28]` a sprite's first piece, `[ch+4]` how it is drawn: +8 matrix (none: `8329D7D4`), +12 colour (+4 opacity), +28 top bit: shown, +44 a text's string (`~KEY` or `^text`). `82B12E68` (piece, `[8329D7D0]`, matrix, out) gives its box.
- **A script's value**: lock `82A05850` (`83778470`, `8207CF5C`), make a string `82B1D9B0`, look it up `82B23480` (`837784D0`, root from `82B1F290`(0), 0, string, 1, 1, 0), to text `82B18640`, free `82B1B670`, unlock (`[83778470+32]` minus 1, `83096BF4`). **Call a function**: `82B20570` (name, result, path, number of arguments, arguments).
- **Lists** (`mTree`, class `NFS_Tree`): `mnDataY` the entry, `mnOffset` the first that shows, `mnDataRange` how many, `meInputState` 1 = takes input; rows `mLeaf<i>`. `GoUp`, `GoDown` are one step, 67 ms with its animation. By buttons 0.2 s at best: a press while one is under way is lost. `TextList`: `listItem<n>`, `DataY`, `Offset`.
- **Pictures** (`mPicker`, `ThumbnailPicker`): `mnDataX/Y` the first that shows, `mnSelectionX/Y` the marked one from there, `mbInputEnabled`, `MoveSelectionLeft/Right/Up/Down`, 6 columns and 2 rows, `thumb<row><column>`.
- **Prompts**: `helpbtn_<button>` beside `helptext_<button>`. Dialogs: `popup_mc`, `button1` to `3`, `_global.Dialog.mCurrentSelection`. Results after a race: `mHelpBox`. Loading: overlay 601. Paint: `mcWheel` turned by the triggers, `colour_selected` moved by the left stick.
- **Map**: near `[832A9C08]` (its table `82110498`), World View `[832A9C0C]` (`821105A0`). +196 the cursor (+152, +156 place), +216, +220, +224 stick and zoom, +228 the icons (next at +4), +236 the icon under the cursor (0 in the World View), +412 the map: +40, +84 its middle, +48, +92 where that is going, +128 zoom, +136 where that is going. `823E7BD0` moves it, `823E7CD0` zooms, `823EADF8` moves the cursor each frame, `823E9730` whether an icon shows.
- **Code Entry** (Options) asks the console's keyboard (`XamShowKeyboardUI`), which we answer "cancelled".

## The garage's camera, vinyls and colours (`touch_menu.cpp`)

- **Camera that turns around the car** (mover, table `820EE5B0`, each frame `82337DF0`): garage `[832AA2F0]`+24, Photo Mode `[832AA268]`+112 (its object: +8 the kind of view, +133 on while it can zoom). +208 state (1: moved by hand), +224 tilt
  (between +232 and +228), +236 turn (+240, +244 its limits), +248 distance, +252 roll, +256 field of view, +280 the height it looks at. Degrees and metres. In the garage turn 26 is the car's right side, 116 its back, 206 its left, 296 its front.
- **Vinyl screen** `[83778C1C]`: +132 the vinyl, +136 what is done (0 move, 1 scale, 2 rotate, 3 skew), +140 the side the camera is on (`82473668` works it out). Stick: `82473978`, by the table `831B1188`; let go: `82473A78`.
- **A vinyl**: +36 on while it changes (a quick preview), +38 s16 across the car, +40 s16 along it (back positive), +42 turn, +43, +44 sizes, +45 skew (7 bits), +58 mirrored, +61. `824E8AC8(vinyl, what, steps)` changes one: 0 across, 1 along, 2 turn, 3 skew,
  5 and 6 the sizes (both at once if it has one). `824E98F0` says what kind it is (+13 of the answer: one size, no skew). Shown by `824DE5F8(832CA3F0, vinyl)` and garage +188 = 1.
- **Car paint** (`8246D790` each frame): `8246DDC0` the ring's hue, `8246DD20` the shade, kept in `832AB109`, `832AB14C`, `832AB150`; Apply `8246D9C0`. A vinyl's: its movie's `PreviewHue` and `Apply`.
- **Photo Mode's snapshot** goes to EA Nation, nowhere else.
- **Calling a movie's function** (`apt::Call`): `82B20570`, its arguments as texts, with their number. A piece is shown by the top bit of its instance's +28.

## The mixer (`audio.cpp`, `guest_dsp.cpp`)

Works as ProStreet's, instruction for instruction.

- **Thread** "RWAudioCore Dac": entry `829B5888`, loop `829B5620`, one buffer mixed by `829B54C0`. Two buffers of 6144 bytes. In its object: +12356 which is played, +12360 which is filled, +12364 the event it waits for, +64 the voice; the states at (index + 3136) * 4: 0 free, 1 full, 2 handed over; XAudio buffers of 88 bytes at +12368.
- **Hand-over** `82FB0A90` (from the loop), **played** `829B5960`: these two say how many frames the mixer is ahead.
- **Heaviest routines**, done natively, each equal to the bit: `8297F6E8` filter of four, `8298B680` biquad, `8297FEE8` one pole, `8298B928` resampler, `82982948` gain, `8298C580` mix and add, `82E4F208` memcpy. Constants: `8216C7F4` (1e-18), `8216C844` (about 1/65536).

## Steering and the driving camera (`gyro.cpp`)

- **Input map** `82619090` (map, device; the controller's number at device +24): a list at map +274, an entry at node +8: +0 kind (0 a ramp), +4 lower deadzone, +8 upper, +C action, +10 axis (0 left stick left, 1 right). The ramp is `821E1408`. While driving the menus' and the debug camera's actions are in it too, on the same axes with 0.4 and 0.3: go by the action (1 `GAMEACTION_STEERLEFT`, 2 `STEERRIGHT`; names at `831ADD88`).
- **Camera**: both driving cameras give their matrix to `8231B5A8` last: `8232F8E0` (ProStreet's way; back at `823302A8`) and `8232EDF8` (Undercover's; `8232F8CC`). Row vectors, x right, y down, z ahead. r31 the mover: +1C 1 = the first player's, +151 looking back. r26 or r23 is 0 when the camera is fixed to the car. Scenes and the pause menu don't come this way.

## Finding ProStreet's routines here

The engine is the same with other addresses. D3D's device has the same layout (the fence's address at `+0x2A90`, the last fence issued at `+0x2A9C`, checked in `8292E530`), so has much of the code: compare the two programs' instructions with the addresses and offsets masked out.
