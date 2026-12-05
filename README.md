# Lapifors

A cross-platform native reimplementation of the engine behind *Harry Potter and the Prisoner of Azkaban* (PC, 2004), so the game runs natively on macOS (Apple Silicon), Linux and Windows.

Named after the spell that turns things into rabbits: the goal is to make the game fast.

**This repository contains no game content.** Lapifors reads the data files from your own copy of the game (disc image or installed folder) at runtime. Never commit game files or anything extracted from them.

Status: scaffolding. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the plan.

## Building

Requires CMake 3.24+ and a C++20 compiler (Xcode 15+, GCC 12+, Clang 15+ or MSVC 2022).

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
./build/lapifors --help
```

## Contributing

Run this once per clone to enable the hook that refuses game files:

```sh
tools/install-hooks.sh
```
