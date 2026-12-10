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
| Music across Load Game | Loading a save resumes the level's play without the opening cutscene's music | lewis: 2026-12-09 playtest (the intro cue played after Load Game to the first save book) | `GameEngine::load_game` keeps the songs that were playing, and `hogwarts_intro` starts again 0.9 s after the load | open | train-03-load-save-book (XFAIL) |
| The level-start autosave | On a level's first tick the hero controller saves to slot 0, and to the PlayerStart's bookmark slot (1 on the train) | script: `KWGame.KWHeroController.OnEnginePreFirstTick` (per the PlayerStart's AutoSaveToSlot0 and BookMarkSaveSlot) | Calls `OnEnginePreFirstTick` before the first world tick; the train's save lands while the intro cutscene is running | matches-source | train-01-new-game |
| Save books save on touch | `SavePoint.Touch` by the hero (if bActive and `SaveOnTouchingSavePoint`) calls `OnSaveGame`; `SaveBook` saves slot 0 from its Saving state | script: `KWGame.SavePoint.Touch`, `HGame.SaveBook` state Saving | Touch from walking physics; save written after the tick | verified (C) | train-02-save-book |
| Spawned emitters die out | An `Emitter` with `AutoDestroy` destroys itself once every ParticleEmitter has finished; emitters that respawn particles live until killed | ue2: `AEmitter::Tick` (UT2004 Engine source); script: `Engine.Emitter.AutoDestroy`, `Emitter.Kill` | PR 83: emitters stop once MaxParticles are spent. A `SpellCursorEmitter` spawned for an Alohomora cast still has live particles 31 s later, although `SpellCursor.Activate(false)` and `SpellCursorEmitter.lockOn` call `Kill()` on it (script), which in UE2 stops respawning and lets the actor go once its particles die | open | train-04-alohomora-effects (XFAIL) |
| Riding movers | An actor whose `Base` is a mover moves with it: when the mover moves, UE2 moves every actor based on it; walking sets `Base` to the floor actor | ue2: `AActor::SetBase`, `ULevel::MoveActor` moving `Attached` actors, `physWalking` floor base (UT2004 headers UnActor.h, UnLevel.h) | `World::move_mover` carries actors whose Base is the mover; `set_floor_base` makes a mover under a walking or landing pawn its Base. Lewis saw Ron stay put and fall off a moving platform in Carpe Retractum; Two runs ride the platform: landing on it at rest and letting go onto it from a Retractum hang. Lewis's fall was not reproduced (the first scenario's XFAIL was its own timing) | verified (C) | crb-02-ride-moving-platform, crb-03-drop-onto-platform |
| Actor.Touching | Every actor keeps the actors it touches in `Touching`: BeginTouch adds both to each other's list before the Touch events; EndTouch takes each out after its UnTouch | ue2: `AActor::BeginTouch`, `AActor::EndTouch` (UT2004 UnActor.cpp); script: `HGame.HPHeroPawn.Landed` and many triggers read `Touching` | `World::update_touching` keeps the arrays (it used to fire Touch/UnTouch only, so `Touching` held only what the map was saved with) | verified (C) | gh-01-spongify-pad-bounce |
| Landed sees what it lands in | A faller is moved (and its Touching updated) before `Landed` is called, so `Landed` sees actors it touches only where it lands | ue2: `APawn::physFalling` moves with `MoveActor` then calls `processLanded`; script: `HGame.HPHeroPawn.Landed` looks in Touching for an enabled `SpongifyPad` (a 4-unit-high cylinder) | `walk_or_fall` sets the landing location and runs the touch check before `Landed` (was: Landed ran with the previous tick's Touching, from up to a few units above the pad) | verified (C) | gh-01-spongify-pad-bounce |
| Actor render style | A mesh actor whose `Style` is not STY_Normal is drawn in that style (STY_Translucent: src + dst x (1 - src)); STY_Normal leaves each material its own | ue2: `ERenderStyle` and the mesh renderers' use of `Actor.Style` (UT2004 UnRenderUtil / UnMeshInstance); data: `HGame.SpongifySheet` is a skeletal rug with Style 3 | Skeletal and spawned static mesh actors take their Style's blend; Normal keeps the old choice | matches-source | gh-01-spongify-pad-bounce (spawns it; the look is not checked by a run) |
| Emitter line shape | KW adds `PTLS_Line` (3) to EParticleStartLocationShape, before `PTLS_All` (4). The Emitter actor's `LineExpression(alpha)` delegate gives a point on a line as coords; with `bAddOverTime` the line fills over `fTimeToFill` | script: Engine.u source text (Emitter: fTimeToFill, bAddOverTime, bDeleteOverTime, LineExpression; ParticleEmitter enum); `HGame.RetractumSpell.LineForFX` (Origin = alpha x -Y x distance, axes carry +-1 unit scatter and a 70-unit lasso swing); inferred: a particle starts at Origin + XAxis + YAxis + ZAxis for a random alpha in the filled part (the native code is not available) | `ParticleSystem::line_point`; the strand's particles now reach 200-520 units toward the target (2-4 before). Whether it looks like the original is not checked | inferred | crb-01-retractum-strand (passes, C) |
| Field of view at wide screens | UE2's `FOVAngle` is horizontal, so at 16:9 a given FOV shows less height than at 4:3 | inferred: from UE2's camera code; confirm what PoA did at wide resolutions (which resolutions its own options offered, or footage) | View keeps the horizontal FOV at every size; Lewis saw cutscene faces cut off at 1920x1080 | inferred | none yet |
| Chest height on the floor | Placed and spawned chests rest on the floor | lewis: 2026-12-09 (chests appear half sunk); data: the map's placed locations | PR 67 lowers `CT_Cylinder` actors by `CollisionWidth / 2`, a reading of KW's CollideType that was never confirmed; its note says gold chest spawners now sit 12 units lower | open | none yet (train thread) |
| Gargoyle glow | No red light comes out of the gargoyle's chest | lewis: 2026-12-09 ("certain" it is not meant to be there) | PR 83 decided the red glow is the gargoyle's own Red animation, which was an inference; Lewis's observation outranks it | open | none yet (train thread) |
| Bertie Botts beans from chests | Beans fly well clear of the chest before landing | lewis: 2026-12-09 (they used to bounce much further); script: the spawner's launch velocity | Falling uses the zone's gravity; launch speed and bounce not compared with the script's values | open | none yet (train thread) |
| Walking acceleration | `calcVelocity`: acceleration capped to AccelRate, friction bends velocity, braking | ue2: `APawn::calcVelocity`, `physWalking` | PR 76 | matches-source | train-01-new-game (walks 900 units in 3 s) |
| Dying in the Dementor encounter | Losing all health reloads the last save | inferred: train-05 reloads the level's save every ~110 s when nobody plays; confirm in the hero's death script | Reloads from save happen | inferred | train-05-dementor-fight (XFAIL: the encounter has not been won by play) |
