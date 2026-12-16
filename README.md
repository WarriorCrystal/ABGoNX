<h1 align="center">ABGo!NX</h1>

An unofficial port of **Angry Birds Go!** (v1.8.7) to **Windows PC** and **Nintendo Switch** (homebrew NRO or installable NSP).

The game's engine is a 32-bit ARM library, `libABK.so`. This project turns that machine code into portable C (static recompilation), then runs it on a small "fake Android" layer built on SDL2. The game logic is the original. What's new is the platform layer, controller support, offline fixes and performance work.

From my personal testing, the game seems to be fully playable and completable with minor to no issues.

This repository contains **no game code or files**. The build makes everything from your own copy of the game's APK.

> Not affiliated with or endorsed by Rovio Entertainment or Exient. Angry Birds is a trademark of Rovio Entertainment Corporation. Use your own legally obtained copy of the game.

## Controls

### PC

| Input | Action |
|---|---|
| Left mouse button | Touch (click and drag to swipe) |
| Esc / Backspace | Back |
| A / D | Steer in races |
| E | Bird's ability |
| F11 or Alt+Enter | Toggle borderless fullscreen |
| Ctrl+F | Cycle the frame-rate cap: 30, 60, 90, 120, 144, 165, 180, 240, no cap |
| F3 | FPS counter |
| F12 | Screenshot (saved in `screenshots\` next to `abgo.exe`) |

Any SDL2 game controller works (Xbox layout shown; Nintendo and PlayStation controllers use their own labels):

| Where | Input | Action |
|---|---|---|
| Menus | Left stick / D-pad | Move the pointer |
| | A | Tap where the pointer is (hold to drag) |
| | Right stick | Swipe and scroll lists |
| | B, Back | Back |
| Races | Left stick / D-pad | Steer |
| | A (at the start) | Grab the slingshot; the left stick aims and sets the power; release to launch |
| | RT | Bird's ability |
| | Right stick + RB | Move the pointer and tap (power-up picks, HUD buttons) |
| | Start | Pause menu |
| Anywhere | R3 (click the right stick) | FPS counter |

### Switch

| Where | Input | Action |
|---|---|---|
| Anywhere | Touch screen | Touch, as on the phone (first finger) |
| Menus | Left stick / D-pad | Move the pointer |
| | A | Tap where the pointer is (hold to drag) |
| | Right stick | Swipe and scroll lists |
| | B, − | Back |
| Races | Left stick / D-pad | Steer |
| | A (at the start) | Grab the slingshot; the left stick aims and sets the power; release to launch |
| | ZR | Bird's ability |
| | Right stick + R | Move the pointer and tap (power-up picks, HUD buttons); the pointer shows while you use it |
| | + | Pause menu |
| Anywhere | R3 | FPS counter |

Every connected controller drives the game: handheld, Pro Controller, or a Joy-Con pair.

**Tilt steering:** choose tilt as the steering mode in the game (the first race asks; the pause menu changes it). Tilting only does something in that mode. It reads the console in handheld mode, or player 1's Pro Controller or right Joy-Con.

## Extra features and changes

- **Plays offline.** Rovio's servers are gone. The update check always reports "up to date", and analytics uploads are dropped.
- **Free purchases.** The in-game store can no longer take payments, so anything bought (gems, coins, karts) is granted at once.
- **Jenga mode is unlocked**, since it used to be a purchase.
- **Gem-priced karts cost a tenth** (rounded to 5), as gems are otherwise slow to earn offline. Coin prices are unchanged.
- **Higher frame rates.** The engine's own 30 fps limit is off:
  - On PC, you choose the cap, up to no cap.
  - The Switch runs at 60 fps with vsync.
- **Controller support** on both platforms, including the slingshot, abilities, pause, and a pointer for the touch-only screens.
- **Switch:**
  - Touch screen and motion controls.
  - Docking and undocking at any time; the game stays at 1280x720 and the dock scales it up.
  - A performance setting (see below).
- **Window and display (PC):** resizable window, borderless fullscreen, and scaling with black bars when the window's shape differs from the game's.

### Settings

Settings are saved in `settings.ini`. On PC it's next to `abgo.exe`; on Switch it's `sdmc:/switch/abgo/settings.ini`.

| Setting | Values |
|---|---|
| `fullscreen` | `0` windowed, `1` borderless fullscreen (PC) |
| `fps` | Frame-rate cap, `0` = none (PC; the Switch is fixed at 60) |
| `show_fps` | `1` shows the FPS counter |
| `tilt_invert` | `1` mirrors tilt steering, if it goes the wrong way |
| `performance` | `0` full detail (PC default). `1` (Switch default): the other racers' karts skip their "wobbly bits" physics (the springy loose parts), about 15% less CPU time in big races. `2`: also runs the physics at 60 Hz instead of 120 Hz, a few % more, and the handling may feel slightly different |

### Where saves go

- **PC:** in `fs\` next to `abgo.exe`. Keep that folder when you update.
- **Switch:** in `sdmc:/switch/abgo/fs/` on the SD card, for both the NRO and the NSP.

## How to build

The build is one PowerShell command. It downloads its own toolchains into this folder (nothing is installed system-wide) and builds both versions from your APK.

### What you need

- **Windows 10 or 11** (64-bit), **16 GB of RAM**, about **15 GB** of free disk space, and an internet connection for the first build.
- **The game's APK, version 1.8.7.** The build checks that its `libABK.so` is exactly v1.8.7's.
- **The game's downloadable content.** After installing, the game used to download its karts, tracks, characters and music from Rovio's servers, which no longer exist. Either:
  - use the widely shared repacked v1.8.7 APK that includes this content in `assets/data.save` (the build finds and extracts it automatically, taking only the game content, never the save inside it); or
  - give the build the `files` folder of an installed copy that has already downloaded everything (from `/data/data/com.rovio.angrybirdsgo/files` on an Android device) with `-Content`.
- **For the Switch NSP only:** your console's `prod.keys`, dumped from your own console with Lockpick_RCM. The NRO doesn't need keys.

### Steps

1. Download this repository (Code → Download ZIP, or `git clone`) to a folder **without spaces in its path**, for example `C:\abgo-port`.
2. Open PowerShell in that folder and run:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\build.ps1 -Apk C:\path\to\game.apk
   ```

   Options:
   - `-Target pc` or `-Target switch`: build only one version. The default is both.
   - `-Keys C:\path\to\prod.keys`: also make the Switch NSP. The keys are read in place; the NSP step uses a filtered temporary copy that is deleted when it finishes.
   - `-Content C:\path\to\files`: take the downloadable content from an installed copy instead of `data.save`.
   - `-Clean`: redo every step (the downloaded toolchains are kept).

3. Wait. The first build takes roughly an hour: about 3 GB of downloads, then the Ghidra analysis and the translation (about 20 minutes), then compiling about 28,000 functions for each platform. Later builds skip the steps that are already done.

### The results

- **PC:** `dist\pc\`. Run `abgo.exe`, and keep the folder together: `gen\` is the engine, `assets\` and `fs\` are the game's data, and the DLLs are SDL2 and ANGLE.
- **Switch NRO:** `dist\switch\abgo.nro` (about 1 GB, with all the game data inside).
  1. Copy it to `sdmc:/switch/` on your SD card.
  2. Start the Homebrew Menu by holding **R** while launching a game, not from the Album. The port needs the memory of a full application.
- **Switch NSP:** `dist\switch\abgo.nsp`. Install it with an NSP installer; it appears on the Home menu with the game's icon.

If something fails, the error names the step, and every step writes a log to `work\`.

### What the build does

1. **Toolchains** go into `tools\`, at pinned versions:
   - a Java runtime and Ghidra 12.2;
   - llvm-mingw (clang) and SDL2;
   - MSYS2, which provides bash, Python with Pillow, and ANGLE;
   - devkitPro (devkitA64, libnx, SDL2 and mesa for Switch);
   - hacBrewPack (built from source, only with `-Keys`).
2. **Your APK** is read into `work\`:
   - `libABK.so`, checked by SHA-256;
   - the assets, without `data.save`;
   - the launcher icon, made into the PC and Switch icons;
   - the downloadable content.
3. **Ghidra** imports and analyzes `libABK.so` into a project in `work\ghidra`.
4. **The translator** (`scripts/ghidra/Recompile.java`, run inside Ghidra) writes the engine as C in `port\gen\`. Then `scripts/regcache.py` rewrites each function to keep the ARM registers in C local variables.
5. **The compilers** build the engine and the platform layer for each target, and the results are put together in `dist\`.

## How it works

### Static recompilation

The engine (Exient's XGS engine) is 8 MB of 32-bit ARM code: about 28,000 functions, with their symbol names. A PC can't run 32-bit ARM code, and neither can the Switch's 64-bit CPU. There were three ways to fix that:

| Approach | Work | Result |
|---|---|---|
| Rewrite the game by hand from decompiled code | Every function by hand | Years away |
| Emulate ARM at run time | A JIT per platform | Slower, and homebrew can't use JIT on the Switch in practice |
| **Translate the machine code to C, once** | One translator and one runtime | Native code on every platform, from the same C |

The translator uses **Ghidra's P-code**. Ghidra already describes the exact effect of every ARM, VFP and NEON instruction as a list of simple micro-operations, so `Recompile.java` turns each game function into one C function that performs the same operations on a register file and a guest memory space. Branches become `goto`s. Calls become C calls, and indirect calls (virtual methods, function pointers) go through a hash table of every function's address. The C++ exception tables are kept, so the game's `try`/`catch` still works.

Done naively, that C is slow, because every register access is a memory access. `regcache.py` keeps the ARM registers and flags in C local variables inside each function, and writes them back only around calls. That lets the C compiler keep them in real registers, cutting about a third of the instructions and half the memory accesses. It's the single biggest speed-up on the Switch.

### The runtime (`port/rt`)

- **Guest memory:** the engine's view of memory, a 4 GB space on PC and 1.5 GB on the Switch. It holds the loaded library image and the game's heap. Guest addresses are 32-bit, as on the phone.
- **Imports:** the C library, math and pthread functions the engine imports from Android are implemented on the host.
- **Threads:** the game's threads run as real threads, but one at a time, under a single lock. That way the recompiled code never runs concurrently with itself, so its emulated atomic operations stay correct without per-access locking. The lock is handed over at waits and between frames, and the render thread gets priority, so loading threads don't freeze the picture.
- **NEON and VFP:** the ARM SIMD and floating-point instructions are implemented in `neon.h` and `vfp.h`.

### The platform layer (`port/host`)

The engine thinks it's running on an Android phone. The host layer plays every part of Android the engine talks to:

- the `NativeActivity` lifecycle and input queue: touch, keys, back button;
- a fake JNI environment that answers the engine's Java calls (device info, settings; store, ads and social calls do nothing);
- files: the APK's assets, and the app's data folder in `fs/`;
- OpenSL ES audio, played through SDL audio, with MP3 music decoded by dr_mp3;
- OpenGL ES 2 graphics: ANGLE (GLES2 on Direct3D) on PC, and mesa (nouveau) on the Switch.

### Changes to the game (`port/mods`)

Any engine function can be replaced with C:
1. List its address in `port/hooks.txt`.
2. The translator then emits the original as `f_<address>_orig`.
3. Write the replacement `f_<address>` in `port/mods/`. It can call the original.

All the offline fixes, controls and engine-side speed-ups are done this way:
- `offline.c`: the update check and analytics.
- `cheats.c`: free purchases, Jenga, kart prices.
- `input.c`: steering, slingshot, ability, pause.
- `perf.c`, `skin.c`, `atlas.c`, `aes.c`: speed-ups. These replace the frame limiter, the CPU skinning, the texture-name lookups and AES with native code.
- `devcfg.c`: the engine's own settings for slower devices.

### Layout

```
build.ps1                the one-command build
scripts/
  ghidra/Recompile.java  the translator (runs inside Ghidra)
  regcache.py            registers into C locals
  elf_imports.py         the library's imports, from its relocations
  landing_pads.py        C++ exception landing pads
  ExtractContent.java    the downloadable content from data.save
  make_icons.py          icons from the APK's launcher icon
port/
  rt/                    runtime: guest memory, dispatch, imports, NEON/VFP
  host/                  platform layer: Android, JNI, files, audio, GL, input, Switch motion
  mods/                  replacements for engine functions
  hooks.txt              which engine functions are replaced
  build_gen.sh           compiles the recompiled engine (port/gen, made by the build)
  build_host.sh          PC: runtime + platform layer + link
  build_switch.sh        Switch: same, packed as an NRO
  build_nsp.sh           Switch NSP
  switch/abgo.npdm.json  the NSP's permissions
third_party: port/third_party/dr_mp3.h (public domain / MIT-0)
```

### Debug switches

Set these as environment variables on PC, or as `NAME=value` lines in `sdmc:/switch/abgo/env.txt` on Switch. The log is `run.log` on Switch; on PC it goes to stderr.

- `ABGO_TRACE_HITCH=1`: per-frame timing every 5 s, slow frames, and the engine-lock time per frame (the game's CPU time).
- `ABGO_TRACE_SLOW=1`: frames over 50 ms, slow system calls, and a thread dump at the first stall.
- `ABGO_DUMP_DEVCFG=<frame>`: prints the engine's per-device settings at that frame. `ABGO_DEVCFG=name=value,...` overrides them.

## License

The code in this repository is under the [MIT License](LICENSE). It covers only this project's own code, not Angry Birds Go! or anything the build extracts from your APK, which stay Rovio's. `port/third_party/dr_mp3.h` keeps its own license (public domain or MIT-0).
