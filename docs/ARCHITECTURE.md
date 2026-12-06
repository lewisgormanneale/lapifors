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
| Audio / video | miniaudio + stb_vorbis; FFmpeg for Bink (sounds and movies) | FFmpeg built by CMake with only the Bink parts, LGPL, shared |
| Reference version | US disc first; EU language packs later | |
| License | MIT | |

## Milestones

1. Scaffold and guardrails (this repo layout, CI, game-file checks) (done)
2. Importer: `lapifors import <disc.cue | .iso | folder>` (done)
3. Package inspector: `lapifors pkg <file>` and `lapifors pkg --scan <folder>` (done)
4. Asset decoders and viewers: textures (done: `lapifors tex`, `lapifors view`), static meshes (done: `lapifors mesh`), sounds (done: `lapifors sound`), skeletal meshes and animations (done: `lapifors mesh`, `lapifors anim`)
5. First light: fly through a level's BSP and static meshes (done: `lapifors level`, `lapifors fly`, including terrain)
6. UnrealScript VM: `Entry.unr` and the main menu run (script reader done: `lapifors script`; runtime started: `lapifors vm`)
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

## Level notes

- `lapifors level --scan` reads all 34 maps: each Level object and all 11,743 Model
  objects (level BSPs, brushes, volumes) pass the checks. The level BSPs hold 114,582
  nodes and 306,297 visible triangles.
- Level ("myLevel"): actor list (count, capacity, then references), the URL it was
  saved with (protocol, host, map, portal, options, port, valid), then the BSP Model.
  The rest of the Level (reach specs and so on) is not read yet.
- Model (UE2, worked out from these maps starting from SurrealEngine's UE1 reader):
  vectors, points, nodes, surfaces, verts, shared sides, zones (each with a trailing
  float), polys, node bounds, leaf hulls, leaves, lights, root-outside and linked
  flags, then render sections. Light maps and light-map textures follow and are not
  read yet.
- Nodes add an exclusive sphere bound, 16 always-zero bytes, and three ints after the
  leaves: section, first vertex within that section, and light map.
- Surfaces lost texture panning and the UE1 light-map index; they gained the plane
  and a light-map scale.
- Sections hold the editor-built render vertices (position, UV, light-map UV,
  normal), then revision, material, node count, poly flags and light-map texture.
  Each drawn node is a fan of `NumVertices` vertices from its section.
- The vert pool can contain stale entries that point past the points array; no node
  uses them.

## Renderer notes

- `src/render`: a small SDL_GPU renderer (textured, tinted triangles, depth buffer,
  mipmaps, alpha test), drawing to a window or to an offscreen image that tests read
  back. Offscreen rendering starts SDL's offscreen video driver when there is no
  display, so Linux CI tests it with Mesa's software Vulkan (lavapipe).
- `src/scene/level_scene`: builds what to draw from a map, with no GPU: BSP sections
  fanned into triangles, and every actor with `DrawType` static mesh (Location,
  Rotation, DrawScale, DrawScale3D). Materials are followed to their diffuse texture
  (Shader.Diffuse, Combiner.Material1, FinalBlend and TexModifier .Material,
  MaterialSwitch.Current); imports into other packages resolve through
  `unreal::PackageSet`. Section and static-mesh UVs are already normalised.
- Terrain (15 of the 34 maps, mostly outdoors) is rebuilt from each TerrainInfo's
  G16 heightmap: vertex (x, y) sits at Location + TerrainScale * (x - W/2, y - H/2,
  (height - 32768) / 256). QuadVisibilityBitmap and EdgeTurnBitmap give holes and
  the diagonal per quad. Layers come from the `Layers` fixed array of TerrainLayer
  structs (texture, alpha map, TerrainMatrix for UVs); for now layer 0 is drawn
  solid and later layers are alpha-tested by their alpha map, with no smooth blend.
- In the US maps every material resolves; for example HP3_InsideHub draws 29,428 BSP
  triangles and 1,374 static mesh actors (147,798 triangles) with 209 textures.
- Unreal is left-handed (X forward, Y right, Z up); the view matrix maps it to a
  right-handed view space, and the test scene checks that +Y lands on screen right.

## Skeletal mesh and animation notes

- `lapifors mesh --scan` reads all 169 skeletal meshes (8,817 bones) and 142 animation
  sets (3,468 sequences) in a US import. Every object is read to its last byte.
- Layouts follow UE Viewer's notes on UE2 meshes (umodel, MIT); this game uses the
  generic UE2 path with mesh version 4 and animation version 4.
- SkeletalMesh: UPrimitive bounds, ULodMesh fields (textures, scale, origin, rotation,
  materials, LOD settings, impostor, tesselation), then bones, default animation,
  attachment names, LOD models (skipped), then the full-detail points, wedges,
  triangles and influences as lazy arrays, and collision data at the end.
- MeshAnimation: bones, then one motion chunk per sequence. Each chunk ends with an
  extra, always empty array after its root track (not in UE Viewer's notes).
- Rotations: a child bone's stored quaternion is the conjugate of its rotation
  relative to its parent; the root's is not. Key tracks follow the same rule. Key
  times are in frames. Posing and skinning are in `unreal/pose.cpp`, checked by
  rendering posed frames of Harry, Buckbeak and the Lapifors rabbit.
- Reference poses are not upright for every mesh (Harry's lies along an axis); the
  root bone's animation turns it upright. The game also applies the mesh's
  rotation origin.
- A few meshes carry points with no influences (the Whomping Willow has 1,576);
  they follow the root bone. Materials can name skin slots past the mesh's own
  textures; actors fill those from their `Skins` property.
- Dialogue sounds carry lip-sync data, and the character animations have viseme
  sequences (`AI`, `E`, `O`, `U`, ...) that it probably drives.

## Script notes

- `lapifors script --scan` reads all 12 US script packages exactly: 1,685 classes, 131 structs,
  546 states, 8,090 functions (67,804 statements, 1,088,997 bytes of bytecode), every
  property, constant, enum and the 1,770 source text buffers.
- Struct (version 129): super, next, script text, children, friendly name, C++ text,
  line, text position, in-memory script size, then the bytecode. Functions add native
  index (u16), operator precedence (u8), flags (u32) and, for net functions, a
  replication offset. States add probe and ignore masks (u64 each), label table
  offset (u16) and state flags (u32).
- Classes have no tagged properties before their struct data. After the state part:
  class flags, GUID, dependencies (class, deep, script CRC), package imports (names),
  within, config name, hidden categories (names), then the default properties.
- Properties: super, next, array dimension (i32), flags (u32), category (name),
  replication offset when the property is replicated, then the class-specific
  reference(s).
- Bytecode is stored with compact indices but its offsets (jumps, labels, sizes)
  count the in-memory form, where object and name references take 4 bytes. Parsing
  tracks that size and must land exactly on the recorded script size, which catches
  any wrong token layout. Tokens that differ from UE1: 0x0E EatString takes only an
  expression; 0x36 struct member, 0x37 dynamic array length, 0x38 global function,
  0x39 primitive cast (u8 type), 0x40/0x41 dynamic array insert/remove (array,
  index, count), 0x43 delegate call (property, name, arguments), 0x44 delegate
  value (name), 0x45 delegate assignment.

## Script runtime notes

- `src/vm`: classes are linked on demand from their packages (imports resolve through
  `PackageSet`): property layout in slots (inherited first, then own, each taking
  `ArrayDim` slots), functions with parameters and return value, states, script
  structs and enums. Each class gets a default object built from its super class's
  defaults plus its own tagged default properties.
- Values are one `Value` type for every property kind; structs and dynamic arrays
  hold their members or elements by value.
- The interpreter walks the parsed expression trees. Jumps go through a map from
  in-memory offset to statement. Out parameters are passed by reference, omitted
  optional parameters are flagged for natives, and `&&`/`||` short-circuit.
- Natives are registered by class and function name (for example `Object.Add_IntInt`);
  bytecode that calls a native by index finds the function through the index it was
  declared with. Core's Object natives (operators, maths, vectors, rotators, strings,
  names, states) are in `natives_core.cpp`.
- Linking never builds a class's property layout while its super class is half
  linked: object, class and delegate property types are not resolved during
  linking, and function and state lookups walk the class chain.
- Classes that exist only inside the engine (Core.Class and friends) are made up on
  demand when scripts refer to them.
- `foreach`: the iterator native returns every step up front; IteratorNext assigns
  the next step and jumps back to the body, and on exhaustion jumps past the
  closing IteratorPop (the iterator's end offset + 1), as the original engine does.
- State code: GotoState starts the state's code at its label (Begin by default)
  from the nearest state in the chain that has code; it runs each tick until it
  ends or a latent function (Sleep) makes it wait. GotoState from inside state code
  replaces the running frame.
- `src/vm/world`: a running level. Map actors become objects with their saved
  properties; the game (Level.DefaultGameType or HGame.HGame) is created with
  Level.Game set before it starts; then PreBeginPlay, BeginPlay, PostBeginPlay and
  PostNetBeginPlay run for every actor, followed by SetInitialState. Each tick
  runs Tick, timers, LifeSpan and state code. Engine natives so far: spawning and
  destroying, timers, location/rotation/owner/base/physics/collision setters,
  controller and pawn lists, the actor iterators, and stubs for animation, sound
  and traces until those systems exist.
- `src/vm/decompile`: prints bytecode as UnrealScript-like text, each statement
  with its offset so jumps can be followed. Only Core and Engine carry their
  source; everything else (GUI, kwGame, HGame) is read this way.
- Engine-only classes that scripts cast to (Engine.Viewport, Engine.Client) are
  made up as subclasses of their script parent (Player, Object).
- Status: all 1,669 linked US classes link with their defaults (3 struct defaults
  still log a problem). `lapifors vm <system> --map HP_Preamble.unr --seconds 10`
  starts the game and its cutscene factory (66 actors), with 4 natives still
  missing. Not yet: config/ini values, collision and movement, animation, sound,
  rendering from the scripts' point of view, GC.

## Sound notes

- `lapifors sound --scan` decodes all 3,791 sounds in a US import (206 minutes): 3,722
  Bink audio and 69 PCM WAVE, mostly 22,050 Hz mono. Every decoded Bink sound is as long
  as its Bink header says, to within one video frame.
- `.uax` Sound layout: properties (none in this game), the file type as a name (`bik` or
  `wav`), then a lazy array (uint32 position after the data, compact-index size, the
  file), then extra bytes.
- The extra bytes: 8 for sound effects; for dialogue (`alldialog.uax`) a block of
  lip-sync data, 26 floats per frame after a short header. Not decoded yet.
- Bink audio inside sounds is a whole Bink file (`BIKi`) with no video frames. FFmpeg's
  `bink` demuxer and `binkaudio_rdft` decoder read it from memory through a custom
  `AVIOContext`. Music is separate Ogg Vorbis files in `Music/`.
- FFmpeg is pinned to a release tag in `cmake/FFmpegBink.cmake` and configured with
  `--disable-everything`, so only the Bink demuxer and decoders are built.

## Game data rules

- Never commit game files or anything extracted from them. `.gitignore`, the
  pre-commit hook (`tools/install-hooks.sh`) and CI all enforce this.
- Tests that need game data read its location from `LAPIFORS_GAME_DATA` and are
  skipped when it is unset, so CI never needs the game.
