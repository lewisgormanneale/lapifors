# Lapifors

A cross-platform native reimplementation of the engine behind *Harry Potter and the Prisoner of Azkaban* (PC, 2004), so the game runs natively on macOS (Apple Silicon), Linux and Windows.

Named after the spell that turns things into rabbits: the goal is to make the game fast.

**This repository contains no game content.** Lapifors reads the data files from your own copy of the game (disc image or installed folder) at runtime. Never commit game files or anything extracted from them.

Status: the game boots in a window (`lapifors run`): the intro movies play and the main menu works, all driven by the game's own scripts. Next is New Game, which needs the 3D world drawn under the menus and HUD. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the plan.

## Building

Requires CMake 3.24+ and a C++20 compiler (Xcode 15+, GCC 11+, Clang 15+ or MSVC 2022). CMake downloads and builds SDL3 the first time, which takes a minute or two. On Linux, install [SDL3's build dependencies](https://wiki.libsdl.org/SDL3/README-linux#build-dependencies) first, or pass `-DLAPIFORS_VIEWER=OFF` to build only the command-line tools.

The game's sounds and movies are Bink files, so CMake also builds a small FFmpeg (only the Bink parts, LGPL, as shared libraries; about 10 seconds). That needs a shell and `make`, which macOS and Linux have. On Windows, install [MSYS2](https://www.msys2.org/) to `C:\msys64`, run `pacman -S make diffutils` in it, rename `C:\msys64\usr\bin\link.exe` (it hides MSVC's linker), and run CMake from a "x64 Native Tools Command Prompt for VS 2022". Pass `-DLAPIFORS_BINK=OFF` to build without Bink support.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
./build/lapifors --help
```

On Windows the build also compiles the shaders for Direct3D 12 with `dxc`, which
comes with the Windows SDK (Visual Studio installs it). Without it the game uses
Vulkan only.

### Packages

`cpack --config build/CPackConfig.cmake -B build/package` makes an archive to copy to
another machine: `lapifors-<version>-macos-arm64.tar.gz`, `-linux-x64.tar.gz` or
`-windows-x64.zip`, with FFmpeg's libraries and the licences inside. CI builds one for
each platform on every push (download them from the run's artifacts) and attaches
them to a GitHub release when a `v*` tag is pushed. On macOS the package holds
`Lapifors.app` (its command line is `Lapifors.app/Contents/MacOS/lapifors`). It is
signed ad hoc only, so the first time, right-click it and choose Open, or run
`xattr -dr com.apple.quarantine lapifors-*` on the unpacked folder.

## The launcher

Start `lapifors` on its own (or open `Lapifors.app` on macOS, which the build also
makes as `build/Lapifors.app`) and the launcher opens:

- **First run:** drop your disc image (`.cue`, `.bin` or `.iso`), a copy of the disc's
  files or an installed copy on the window, or choose it with the buttons. The
  launcher imports it (the same as `lapifors import`; EU discs ask for a language)
  and then offers **Play**.
- **Settings:** window or full screen, resolution (the same sizes as the game's own
  Video options), the dev tools menu, the developer console, and whether the
  launcher minimises while you play. They are passed to `lapifors run` and saved in
  `launcher.ini` in the per-user data folder.
- **Game files:** check the imported files against the import's checksums, import
  again (saved games and settings are kept), remove the data, open the data and
  saves folders, and see your saved games.
- **Logs:** the game's output, live while it runs; each run is kept in `logs/`.
- **Updates:** the launcher looks for a newer release on GitHub (at start, or with
  *Check now*) and, for a downloaded package, installs it after checking its SHA-256.
  `lapifors launcher --update` does the same from a terminal. A copy built from source
  only says that a release is out. How releases are made: [docs/RELEASING.md](docs/RELEASING.md).
- Tabs for *Philosopher's Stone* and *Chamber of Secrets*, which are still to come.

Its rabbit icon and backdrops are painted by code (`src/launcher/art.cpp`), so the
repository holds no images; its fonts (EB Garamond and Fira Sans, SIL Open Font
License) are downloaded when building. `lapifors launcher --screenshot FILE` draws it
without a window.

## Playing

After importing (below, or in the launcher), `lapifors run` plays the imported
game. To play from another copy, give its `System` folder:

```sh
./build/lapifors run
./build/lapifors run ~/Library/Application\ Support/Lapifors/hp3/System
./build/lapifors run path/to/System --seconds 15 --screenshot ~/Desktop/menu.png   # no window
```

The intro movies play with sound, then the main menu opens; the mouse and keys work
as in the original. New Game travels to the first level, whose static geometry is
drawn under the HUD (characters, the game's own camera and cutscenes come next).
`--map` starts from another map.

### Dev tools

With `--dev-tools` (the launcher's *Dev tools menu* switch), F1 or `` ` `` opens a
menu over the game, which holds still while it is open: go to any level, teleport
(to where you look, to a remembered spot, or to any player start, character or
trigger, filtered as you type), skip the cutscene playing, restart the level, god
mode (Harry, Ron and Hermione take no damage), noclip (WASD, Space up, Ctrl down,
Shift faster), game speed, collision shapes, frame rate and position read-outs,
and items (health, beans, wizard cards, the map). Arrow keys and Enter, or the
mouse; Esc goes back. It is Lapifors' own and changes no game file.

## Importing your game

Point Lapifors at your disc image (`.cue`, `.bin` or `.iso`), a folder copied from the disc, or an installed copy:

```sh
./build/lapifors import "/path/to/HPPoA.cue"
./build/lapifors import "/path/to/HPPoA.cue" --list        # just show what it found
./build/lapifors import "/path/to/EU disc.cue" --language nl
```

The data goes to a per-user folder (`~/Library/Application Support/Lapifors/hp3` on macOS, `~/.local/share/lapifors/hp3` on Linux, `%APPDATA%\Lapifors\hp3` on Windows), or wherever `--dest` says. Executables and DLLs from the disc are never copied, and Lapifors refuses to import into its own source folder.

## Inspecting packages

```sh
./build/lapifors pkg ~/Library/Application\ Support/Lapifors/hp3/system/HGame.u
./build/lapifors pkg path/to/Package.utx --exports
./build/lapifors pkg --scan ~/Library/Application\ Support/Lapifors/hp3
```

## Exporting textures

```sh
./build/lapifors tex path/to/HP3_Floors.utx                    # list textures
./build/lapifors tex path/to/HP3_Floors.utx --out ~/Desktop/tex # export as PNG
./build/lapifors tex --scan ~/Library/Application\ Support/Lapifors/hp3
```

Exported images are game data: keep them outside the repository.

To browse textures in a window (Left/Right to step through, Up/Down to zoom, B to change the background):

```sh
./build/lapifors view ~/Library/Application\ Support/Lapifors/hp3/textures/HP3_Floors.utx
```

## Meshes and animations

```sh
./build/lapifors mesh path/to/HP3_Furniture_SM.usx                   # list meshes and materials
./build/lapifors mesh path/to/HP3_Furniture_SM.usx --obj ~/Desktop/obj # export as .obj
./build/lapifors anim path/to/HPCharacters.ukx                        # list animation sequences
./build/lapifors mesh path/to/HPCharacters.ukx --name LapiforsRabbit --obj ~/Desktop/obj --pose Idle@30
./build/lapifors mesh --scan ~/Library/Application\ Support/Lapifors/hp3
```

`--pose SEQUENCE@FRAME` writes a skeletal mesh posed at that frame of its animation.

## Levels

```sh
./build/lapifors level path/to/HP3_GroundsHub.unr                     # actors and BSP summary
./build/lapifors level path/to/HP3_GroundsHub.unr --obj ~/Desktop/grounds.obj
./build/lapifors level --scan ~/Library/Application\ Support/Lapifors/hp3
```

## Flying through a level

`lapifors fly` opens a window on the GPU (Metal on macOS, Vulkan on Linux, Direct3D 12
on Windows with Vulkan as the fallback; `SDL_GPU_DRIVER=vulkan` picks Vulkan) and draws a map's BSP, terrain and static meshes with their textures.
Lighting is a fixed key light for now; light maps and characters come later.

```sh
./build/lapifors fly path/to/HP3_Adv1Express.unr        # WASD + mouse, Space/C up/down, Shift fast, Esc quits
./build/lapifors fly path/to/HP3_Adv1Express.unr --screenshot ~/Desktop/express.png
./build/lapifors fly --test ~/Desktop/gpu-check.png     # built-in scene, no game data
./build/lapifors level path/to/HP3_Adv1Express.unr --scene   # what fly would draw, without a GPU
```

Shaders are written in GLSL (`src/render/shaders/`) and compiled to SPIR-V and Metal
by `tools/build_shaders.py` (needs `glslangValidator` and `spirv-cross`), which also
writes the HLSL that Windows builds compile for Direct3D 12; the generated files are
committed, so building Lapifors does not need either tool.

## Scripts

The game's logic is compiled UnrealScript inside its `.u` packages. `lapifors script`
reads it all (classes, states, functions with their bytecode, properties, constants,
enums) and checks that every piece parses exactly.

```sh
./build/lapifors script path/to/system/HGame.u
./build/lapifors script --scan path/to/system
```

The script runtime (`src/vm`) links those classes and runs their bytecode. For
now it can call individual functions:

```sh
./build/lapifors vm path/to/system --link-all
./build/lapifors vm path/to/system --call Engine.GameInfo.ParseOption "?Name=Harry?Team=1" Name
./build/lapifors vm path/to/system --map path/to/maps/HP_Preamble.unr --seconds 10 --dump MovieTrigger
```

Most of the game's packages ship without their script source, so `--decompile`
prints compiled script as readable text: a whole package, a class, or one
function or state.

```sh
./build/lapifors vm path/to/system --decompile HGame.HPPageFrontend
./build/lapifors vm path/to/system --decompile GUI > gui.txt
```

`--boot` runs the game the way the engine does: it loads a map, logs the player
in, sets up the console and the menu system, and ticks the world. From
`HP_Preamble` the intro sequence plays (movies are timed stand-ins for now) and
opens the main menu, which `--screenshot` saves as a PNG drawn on the CPU.

```sh
./build/lapifors vm path/to/system --boot path/to/maps/HP_Preamble.unr --seconds 20 --screenshot menu.png
```

`--click X,Y,SECONDS` clicks the menus at a moment of the run, so
`--click 150,268,14 --click 134,160,16 --seconds 30` starts a new game and travels
to the first level.

`--world-shot FILE` saves the 3D view, level and characters, drawn on the CPU (no
GPU needed), and each `--look-at ACTOR[,DISTANCE]` adds a picture taken from in
front of that actor. `--actors` lists every skeletal mesh actor and the material
each part of its mesh draws with (the actor's `Skins` or the mesh's own).

```sh
./build/lapifors vm path/to/system --boot path/to/maps/HP_Preamble.unr --seconds 60 \
    --click 150,268,14 --click 134,160,16 --world-shot train.png --look-at Hermione2,90
```

`LAPIFORS_TRACE=PostLogin,TriggerEvent` logs every call of the named script
functions.

## Sounds

```sh
./build/lapifors sound path/to/soundeffects.uax                      # list sounds
./build/lapifors sound path/to/soundeffects.uax --wav ~/Desktop/wav  # decode to .wav
./build/lapifors sound --scan ~/Library/Application\ Support/Lapifors/hp3
```

## Movies

```sh
./build/lapifors movie path/to/Movies/wb_640.bik                       # size, rate, length, sound
./build/lapifors movie path/to/Movies/wb_640.bik --at 3 --png wb.png --wav wb.wav
```

## Contributing

Run this once per clone to enable the hook that refuses game files:

```sh
tools/install-hooks.sh
```
