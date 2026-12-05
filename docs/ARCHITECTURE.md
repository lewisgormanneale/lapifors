# Lapifors architecture

Lapifors is a clean-room reimplementation of the Unreal Engine 2 runtime used by
*Harry Potter and the Prisoner of Azkaban* (PC, 2004). It loads the game's own
packages and runs the game's own compiled UnrealScript, so the engine is new code
but the gameplay is the original.

## Why this works

- Every package on the disc is UE2 package version 129, licensee 0, uncompressed.
- Gameplay lives almost entirely in UnrealScript bytecode (`HGame.u`, `kwGame.u`).
  The game-specific native DLL exports only three script natives
  (`PersistentStore.CreateSlot`, `PersistentStore.FindSlot`,
  `KWBeamSegment.UpdateChain`). The remaining natives are the standard UE2
  Core/Engine set.
- The discs store data as plain deflate ZIPs inside an ISO 9660/Joliet image
  (raw MODE1/2352 `.bin`/`.cue` dumps are common), so importing needs no Windows tools.

Lapifors never runs or redistributes the original executable or DLLs.

## Layers

```
 disc image / install folder
        │  lapifors import
        ▼
 per-user game data folder  (~/Library/Application Support/Lapifors, XDG, %APPDATA%)
        │
 ┌──────┴──────────────────────────── Lapifors engine (C++20) ─┐
 │ package loader → object system → UnrealScript VM            │
 │                                     │ native calls          │
 │ natives: Core, Engine, 3 from KWGame                        │
 │ renderer · audio · movies · input · collision               │
 └──────┬──────────────────────────────────────────────────────┘
        ▼
 SDL3 + SDL_GPU  (Metal on macOS, Vulkan on Linux, D3D12 on Windows)
```

## Decisions

| Area | Choice | Notes |
| --- | --- | --- |
| Language | C++20, CMake | |
| SurrealEngine | Own codebase; borrow its UE1 VM/package code with credit | zlib-style license; credited in `NOTICE` |
| Platform + graphics | SDL3 + SDL_GPU | |
| UnrealScript | Interpret the original bytecode | compile-to-C++ only if profiling demands it |
| Audio / video | miniaudio + stb_vorbis; FFmpeg for Bink 1 movies | |
| Reference version | US disc first; EU language packs later | |
| License | MIT | |

## Milestones

1. Scaffold and guardrails (this repo layout, CI, game-file checks) (done)
2. Importer: `lapifors import <disc.cue | .iso | folder>` (done)
3. Package inspector: `lapifors pkg <file>` and `lapifors pkg --scan <folder>` (done)
4. Asset decoders and viewers: textures (done: `lapifors tex`, `lapifors view`), static meshes (done: `lapifors mesh`), then skeletal meshes and sounds
5. First light: fly through a level's BSP and static meshes
6. UnrealScript VM: `Entry.unr` and the main menu run
7. Playable first level (`HP3_Adv1Express`)
8. Full game, saves, movies, EU languages
9. Later: widescreen/high-res, UE1 mode for the first two Potter games

## Importer notes

- Both discs: `compressed.zip` holds the game; the EU disc adds `en-uk_`, `nl_` and
  `sv_compressed.zip` language packs. `System/kwGame.u` on the disc replaces the copy in
  `compressed.zip` (the installer does the same, per `common_filelist.txt`).
- Top-level folders are stored lower-case (`system/`, `maps/`, ...); file names keep
  their case. Engine file lookups must be case-insensitive.
- Checked on real discs: a US import is byte-identical to an installed copy (apart from
  the runtime `Running.ini`). The EU English import differs from the US one only in
  `system/kwGame.u` and `system/Version.txt`.
- `lapifors-import.json` in the data folder records edition, language and each file's
  size and CRC-32.

## Package notes

- `lapifors pkg --scan` reads all 110 packages of a US import without errors (159,093
  exports, 465 export classes). Most packages are version 129, licensee 0, but some
  older shared texture/mesh packages are versions 99 to 128 (four are 120 with licensee 28),
  so loaders must handle a range of versions, not just 129.
- Script packages carry `TextBuffer` exports (1,770 in total). These usually hold the
  UnrealScript source text, which will be useful for understanding behaviour while
  building the VM. Like all game data, it must never be committed.

## Texture notes

- `lapifors tex --scan` decodes 3,549 of the 3,552 textures in a US import (P8, DXT1/3/5,
  RGBA8, G16). Of the other three, two ship with no pixel data, and one uses a palette
  (`AmbientCreatures.Skins.Palette0`) that is not in the shipped package.
- As a check, the scan compares each decoded image's average colour with the
  `MipZero` average the editor stored: 3,036 of 3,046 match. `MipZero` is
  sometimes stored at a quarter of the true value, or with red and blue swapped
  (in older packages), and the check allows for both.
- Some textures ship without their top mip (`NormalLOD`), so use the first mip with data.
- Exported PNGs are game data: `tex --out` refuses to write inside the repo, and the
  guard blocks images.

## Static mesh notes

- `lapifors mesh --scan` reads all 923 static meshes in a US import (126,668 vertices,
  97,862 triangles), and every vertex lies inside its mesh's stored bounding box.
- Layout after the properties: UPrimitive bounds (box + valid byte, sphere), sections
  (`IsStrip` int32, then five uint16s), a second bounding box, vertex stream
  (position + normal), colour and alpha streams (B, G, R, A), UV streams (each with
  coordinate index and revision), index buffer, wireframe indices, collision model, and
  then collision data that the renderer does not need.
- Draw `NumPrimitives` triangles per section. `NumTriangles` can be larger (counted
  before some triangles were removed) and runs past the index buffer.
- The `Materials` property is an array of structs. Each element is its own tagged
  property list (`Material`, `EnableCollision`).

## Game data rules

- Never commit game files or anything extracted from them. `.gitignore`, the
  pre-commit hook (`tools/install-hooks.sh`) and CI all enforce this.
- Tests that need game data read its location from `LAPIFORS_GAME_DATA` and are
  skipped when it is unset, so CI never needs the game.
