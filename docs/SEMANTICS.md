# Engine behaviour ledger

What the original engine does, where that knowledge comes from, and how far
Lapifors has been checked against it. Read [VERIFICATION.md](VERIFICATION.md)
first: it defines the evidence words used here. Add a row **before** changing
engine behaviour, and update it when a scenario confirms or contradicts it.
Older fixes with their reasoning are in [ENGINE_AUDIT.md](ENGINE_AUDIT.md);
move an item here when it is next touched.

Columns:

- **Source kinds:** `script` (the game's own compiled scripts, decompiled),
  `ue2` (UE2-era UnrealScript or C++ source and headers, Epic docs; name the
  file and function), `lewis` (Lewis's observation of the original, dated),
  `data` (values in the game's maps and packages), `inferred` (reasoning
  only; say what would confirm it).
- **Status:** `verified` (a scenario passes on it; give the grade),
  `matches-source` (code follows the source, no scenario yet), `open` (a
  known difference), `inferred` (no source beyond reasoning).

`tests/test_verify.py` checks that every row has a source kind and a
status from these lists.

| Behaviour | What the original does | Source | Lapifors | Status | Scenario |
|---|---|---|---|---|---|
| Music across Load Game | A saved game remembers the song playing when it was saved and plays it again when loaded; a song started without looping (the intro's `PlayMusic hogwarts_intro Loop=False`, 93 s) is over once played through, so a save made after that does not bring it back | script: `HGame.HGame.PreSaveGame` (`FindCurrentMusic`) and `PostLoadGame` (`PlayMusic(LastPlayingMusic)`); data: `system/Cutscenes/0010Intro.int` line_13; lewis: 2026-12-09 (the intro cue played after Load Game) | A song that does not loop leaves the playing list when its length has played (`GameEngine::tick`), so `FindCurrentMusic` no longer names it | verified (C) | train-06-save-book-late, train-03-load-save-book |
| The level-start autosave | On a level's first tick the hero controller saves to slot 0, and to the PlayerStart's bookmark slot (1 on the train) | script: `KWGame.KWHeroController.OnEnginePreFirstTick` (per the PlayerStart's AutoSaveToSlot0 and BookMarkSaveSlot) | Calls `OnEnginePreFirstTick` before the first world tick; the train's save lands while the intro cutscene is running | matches-source | train-01-new-game |
| Save books save on touch | `SavePoint.Touch` by the hero (if bActive and `SaveOnTouchingSavePoint`) calls `OnSaveGame`; `SaveBook` saves slot 0 from its Saving state | script: `KWGame.SavePoint.Touch`, `HGame.SaveBook` state Saving | Touch from walking physics; save written after the tick | verified (C) | train-02-save-book |
| Spawned emitters die out | An `Emitter` with `AutoDestroy` destroys itself once every ParticleEmitter has finished; `Emitter.Kill` stops every emitter spawning (no respawn, no auto reset), lets the particles already out live their lives, and sets AutoDestroy | ue2: `AEmitter::Kill` / `AEmitter::Tick` (UT2004 Engine source); script: `HGame.SpellCursorEmitter.lockOn` (`SetOwner(Target); Kill()`), `DoTargeting(false)` | `ParticleSystem::kill` marks every emitter of the actor killed (including ones not ticked yet), clears its spawning properties; the actor goes once its particles are gone | verified (C) | train-04-alohomora-effects |
| Riding movers | An actor whose `Base` is a mover moves with it: when the mover moves, UE2 moves every actor based on it; walking sets `Base` to the floor actor | ue2: `AActor::SetBase`, `ULevel::MoveActor` moving `Attached` actors, `physWalking` floor base (UT2004 headers UnActor.h, UnLevel.h) | Not checked; Lewis saw Ron stay put and fall off a moving platform in Carpe Retractum | open | none yet (levels thread) |
| Field of view at wide screens | UE2's `FOVAngle` is horizontal, so at 16:9 a given FOV shows less height than at 4:3 | inferred: from UE2's camera code; confirm what PoA did at wide resolutions (which resolutions its own options offered, or footage) | View keeps the horizontal FOV at every size; Lewis saw cutscene faces cut off at 1920x1080 | inferred | none yet |
| Chest height on the floor | Placed and spawned chests rest on the floor; `CT_Cylinder` collision is centred on Location (KW's comment calls CollisionWidth a "vertical offset", but the maps show none in use) | data: gold chest spawners sit with Location - CollisionHeight 3 units above the floor (z -72.6, H 20, floor -96) and their saved ColLocation equals Location; the crate stack KWPawn6 is placed at z 5 (ColLocation), which with no offset puts it on the floor with its top at the ScabbersWalks volume (z 100); lewis: 2026-12-09 (chests half sunk) | `cylinder_drop` is 0. The stack had been lifted to z 67 by walking physics snapping it onto `BlockingVolume3` (top -32) inside its own cylinder; walking floors are now looked for from at most a step above the feet | inferred | none yet (a world shot shows the chest on the floor; climbing the crates still passes) |
| Gargoyle glow | No red light comes out of the gargoyle's chest | lewis: 2026-12-09 ("certain" it is not meant to be there) | The Lumos cast locks the spell cursor's sparkle emitter onto the gargoyle (its Location is the chest) and `Kill`s it, which left it alive; fixed with `Emitter.Kill` above. Not seen in a scenario yet | inferred | none yet |
| Bertie Botts beans from chests | Beans fly well clear of the chest before landing | lewis: 2026-12-09 (they used to bounce much further); script: `KWGenericSpawner` launch (horizontal 1..2 x StartVelMultiplier 75 = 75..150 u/s, up (1..2) x 75), `KWPickup.HitWall` (velocity halved and mirrored per bounce); data: gravity -800 | The VM's flights follow those numbers (about 30 to 55 units out, 0.2 to 0.4 s) | open | none yet (nothing in the scripts makes them go further: compare with footage) |
| Walking acceleration | `calcVelocity`: acceleration capped to AccelRate, friction bends velocity, braking | ue2: `APawn::calcVelocity`, `physWalking` | PR 76 | matches-source | train-01-new-game (walks 900 units in 3 s) |
| Dying in the Dementor encounter | Losing all health reloads the last save | inferred: train-05 reloads the level's save every ~110 s when nobody plays; confirm in the hero's death script | Reloads from save happen | inferred | train-05-dementor-fight (XFAIL: the encounter has not been won by play) |
