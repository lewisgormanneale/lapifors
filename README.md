# Lapifors

A cross-platform native reimplementation of the engine behind *Harry Potter and the Prisoner of Azkaban* (PC, 2004), so the game runs natively on macOS (Apple Silicon), Linux and Windows.

Named after the spell that turns things into rabbits: the goal is to make the game fast.

**This repository contains no game content.** Lapifors reads the data files from your own copy of the game (disc image or installed folder) at runtime. Never commit game files or anything extracted from them.

Status: the importer, package inspector and texture decoder work; next are meshes, sounds and a viewer window. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the plan.

## Building

Requires CMake 3.24+ and a C++20 compiler (Xcode 15+, GCC 12+, Clang 15+ or MSVC 2022).

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
./build/lapifors --help
```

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

## Contributing

Run this once per clone to enable the hook that refuses game files:

```sh
tools/install-hooks.sh
```
