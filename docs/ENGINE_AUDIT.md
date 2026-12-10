# Engine audit: Lapifors against Unreal Engine 2

The game's behaviour lives in its UnrealScript, which Lapifors runs as it is.
What Lapifors must reproduce is everything the scripts expect *the engine* to
do: the native functions they call, the events the engine sends them, and the
engine-side systems (physics, collision, animation, time) whose results they
read. This file lists where Lapifors differs from UE2 (build 2110-era, as KW's
PoA uses), ordered by how much gameplay depends on it. Fix the general cause,
never one level's symptom.

How fixes are checked against the original, and the words used to report
them, are in [VERIFICATION.md](VERIFICATION.md); new findings about UE2
behaviour go in the ledger, [SEMANTICS.md](SEMANTICS.md).

## How to re-run the audit

```
lapifors vm <data>/system --audit > audit.txt
```

prints every native function and event the script packages declare, marks
the natives Lapifors does not implement (`MISSING`), and totals them. The
decompiled packages (`lapifors vm <data>/system --decompile HGame` and so on)
show where the game calls each one. On the US data (Dec 2026): 499 natives
declared, 167 not implemented, of which about 30 are called by the game's own
packages (the rest are Karma, network, editor and UT-only code); 694 events.

Engine-only events are the ones no script ever calls: the engine must send
them or the script handlers never run. Checking each against the C++ is how
the event gaps below were found.

## Priority 1: breaks gameplay in many places

Items marked *(fixed)* are done; the text says what the gap was.

1. *(fixed: src/vm/volumes.cpp)* **Volumes are not volumes.** Actors keep the level's default
   PhysicsVolume for ever; volumes take part in Touch as if they were small
   cylinders at their origin instead of by their brush shape; none of these
   events is sent: `PhysicsVolumeChange`, `ActorEnteredVolume`,
   `ActorLeavingVolume`, `PawnEnteredVolume`, `PawnLeavingVolume`,
   `HeadVolumeChange`, `NotifyPhysicsVolumeChange`, `NotifyHeadVolumeChange`,
   `ZoneChange`, `ZoneInfo.ActorEntered/ActorLeaving`. `Volume.Encompasses`
   is missing. Depends on it: MountVolume (ledge climbing finds its volume with
   `TouchingActors`, 71 in 13 maps), SlidingVolume (37), water and
   swimming (BiterFish switches to PHYS_Swimming in PhysicsVolumeChange),
   SpellLightVolume, CameraBlockingVolume and BaseCam (`Encompasses`),
   LadderVolume, pain volumes, PhysicsVolume gravity, Tab_Maps' current floor.
2. *(fixed: src/vm/bones.cpp; GetBoneCoords, GetBoneRotation, HasBone, GetRootLocation/Rotation, AttachToBone use the posed skeleton)* **No skeleton in the VM.** `GetBoneCoords` (46 calls in the game) returns
   the actor's own location with no turn; `GetBoneRotation`, `HasBone`,
   `GetRootLocation` are missing; `AttachToBone` holds items at a fixed spot in
   front of the owner. Depends on it: the new ledge-mount code (moves Harry by
   the root bone of a hidden actor playing the climb), the camera target
   (`body_root`), students' item handover, Patronum moves, Bundimun goo.
   The renderer already poses bones (`unreal/pose`), so the VM can use the
   same posing at the animation state it keeps.
3. *(fixed)* **Rotation is pawn-yaw only.** UE2's `physicsRotation` turns *any* actor
   with `bRotateToDesired` toward `DesiredRotation` at `RotationRate` (pitch,
   yaw and roll), spins `bFixedRotationDir` actors, and sends `EndedRotation`.
   Lapifors turned AI pawns toward their Focus or move goal and the player's
   pawn toward its controller's DesiredRotation, yaw only, and spun every
   PHYS_Rotating actor at its RotationRate, so cameras (HPCam, BaseCamTarget),
   poxies and flying books that should turn to DesiredRotation spun instead.
   Fixed: `World::physics_rotation` (any actor) and `World::pawn_rotation`
   (pitch when flying or swimming, roll for bRollToDesired pawns).
4. **Physics modes missing:** Flying (Dementors, KWPawn movement physics),
   Swimming, Spider, Ladder, Interpolating (KW spline paths:
   `KWPawnNative.FollowSplinePath` with an `InterpolationManager` and
   `KWInterpolationPoint`s), Karma and KarmaRagdoll. Only Walking, Falling,
   Rotating, Projectile, Trailer and MovingBrush (movers) run.
   *Interpolating fixed:* an InterpolationManager carries its Owner along a
   cubic Bezier between KWInterpolationPoints (StartControlPoint and
   EndControlPoint are the handles; the map's PathDist matches the curve's
   length exactly), at the owner's IPSpeed, with pauses and
   `KWInterpolateEnd` at each point. Only the Patronus finale (9120DemEncBExit)
   uses it; it now plays through and travels to HP3_DarkTower. Test with
   `--boot maps/HP3_DementorBattle.unr --trigger 150,DemEncBExit --seconds 300`
   (LAPIFORS_SPLINE_LOG=1 logs the path).
5. **`Move`, `MoveSmooth`, `SetLocation` ignore collision.** UE2's `Move`
   sweeps the cylinder and stops at what it hits (Bump/Touch on the way),
   `MoveSmooth` also slides and steps, and `SetLocation` refuses a spot that
   would overlap blocking geometry or actors (returns false) and updates
   Touching and the actor's volume at once. KWPawn's mount code, the spell
   cursor's gestures, FlyToDelegate, Retractum and the fire crabs use them.
   *Partly fixed:* `SetLocation` now runs Unreal's FindSpot for actors that
   collide with the world (nudged out of a wall, or refused, which KWPawn's
   MountSetLocation relies on) and updates Touching at once. `Move` and
   `MoveSmooth` now sweep the cylinder against world geometry too (stop,
   or slide for MoveSmooth). They had stalled the crate climb because
   **`Trace` ignored its Extent**: KWPawn.Mount traces the pawn's box down
   onto the ledge and stands it where the box stops (`HitLocation.Z + 0.8`),
   but got the surface point, so the climb aimed Harry's centre at the
   crate's top. Trace now sweeps the box (lines from its leading faces) and
   returns where its centre stops. LAPIFORS_NO_MOVE_COLLIDE=1 turns the
   Move sweep off for comparisons.
6. *(fixed)* **Pause and time dilation are ignored.** The game pauses with
   `Level.Pauser` (the Marauder's Map, the debug pause button, menus through
   `SetPause`); UE2 then stops game time and ticks only the player's
   controller. `Level.TimeDilation` (slow motion) should scale every tick.

## Priority 2: specific features or visible differences

7. *(fixed)* **Animation natives simplified:** `TweenAnim` did nothing (so a
   following `FinishAnim` did not wait), `AnimIsInGroup` was always false,
   `FinishAnim` slept for the time left when called instead of following
   the channel, PlayAnim/LoopAnim ignored their TweenTime, and arguments
   left out used Unreal's defaults instead of KW's per-actor
   `fDefaultAnimRate`, `fDefaultTweenTime` and `DefaultAnimChannel`
   (salamanders animate on channel 13; creatures play at 0.77 to 1.06 speed;
   characters tween in over 0.2 s). (`SetAnimFrame`, `SetAnimTime`,
   `GetAnimFrame`, `GetAnimRate`, `SetAnimRate` fixed earlier.)
8. *(fixed for SetCollision, SetCollisionSize and SetBase; SetLocation still
   touches on the next tick, which costs a full touch pass per call)*
   **Collision changes apply a tick late.** UE2's `SetCollision`,
   `SetCollisionSize` and `SetLocation` update Touching immediately (Touch
   and UnTouch run inside the call); `SetBase` should send `Attach`/`Detach`
   to the old and new base.
9. **Perception:** `PlayerCanSeeMe` always said yes (fixed: UE2's
   TestCanSeeMe distance and line-of-sight test from each player's view); `MakeNoise` does
   nothing, so `HearNoise`/`AIHearSound` never run; `EnemyNotVisible`,
   `SeeMonster`, `MayFall`, `LongFall` are never sent. *Checked: no class
   in the game's own packages (HGame, kwGame) handles any of these events*
   (only UT's HerdAnimal and Controller's empty defaults), so they change
   nothing in this game. Not needed.
10. **Missing natives the game calls:** (`Object.Copy`,
    `PlayerController.ClientTravel` and `IsUTracing/SetUTracing` fixed)
    `Controller.EndClimbLadder`, `GUIMultiColumnList.SortList` (bookmarks tab), `Actor.SetBoneScale` (BoneScaleTrigger),
    `LevelInfo.DetailChange` (advanced options), `KWBeamSegment.UpdateChain`
    (beam effects). *Checked 2026-12-09:* DetailChange now stores DetailMode.
    The rest are not reachable in this game: no map places a LadderVolume,
    BoneScaleTrigger or KWBeamSegment, and nothing spawns them;
    `SortList` is only on the developer menu's bookmarks tab. The Karma
    natives (`KAddImpulse`, `KSleep` and others) are the train thread's.
11. `Pawn.Floor` (the floor normal, read by KW's sliding) is now set by
    walking physics. **Brush scale ignored** for BlockingVolume collision (MainScale,
    PostScale), and movers do not take part in Touch.
12. **Tick order.** UE2 runs, per actor, state code and timers, then `Tick`,
    then that actor's physics; Lapifors runs every actor's script first and
    then all physics. Rarely visible; matters for scripts that read a
    position right after setting velocity.

## Second pass: natives that exist but behave differently

After the third playtest (seat trap, flapping doors, upside-down spell
icon, vanishing spell cursor, missing beans) the walking, collision and
mover code was compared line by line with UE2's `physWalking`,
`MoveActor`, `calcVelocity` and `AMover` encroachment.

1. **Pawn against pawn.** Lapifors pushed a walker out of any cylinder it
   overlapped, sideways, which could leave it inside furniture (the train
   seat trap). UE2 sweeps the cylinder, stops at the first blocking actor
   and slides along it, and never pushes. *Fixed (PR 71): swept stop and
   slide, one Bump per contact.*
2. **Walker against mover.** Walking probes the move along the centre line
   at three heights, so the side of a cylinder could slip into the edge of
   a half-open sliding door. The door then encroached on the pawn,
   reversed, and replayed its sound (Mover9 and Mover14 flapped 35 times in
   one train run). UE2's swept cylinder never lets a walker cut into a
   mover. *Fixed: the cylinder at the target is tested against blocking
   movers, and only the clear axis of the move is kept.*
3. **calcVelocity.** UE2 bends velocity toward the acceleration direction
   with GroundFriction, adds Acceleration x DeltaTime and clamps to the
   ground speed; Lapifors sets velocity straight to the acceleration
   direction. With the game's AccelRate (the pawn reaches full speed in
   about a tenth of a second) the difference is a few frames of turning.
   *Fixed:* walking now runs calcVelocity: Acceleration bounded to
   AccelRate (the game's scripts set it far above, e.g. `* 10000`, so the
   engine must bound it), velocity bent toward it by GroundFriction, capped
   at GroundSpeed x DesiredSpeed (x WalkingPct), braking by twice the
   friction (or by AccelRate with KW's bUseAccelRateForWalkingBrake).
4. **Stepping.** Lapifors steps onto anything below MaxStepHeight (35) by
   looking for a floor under the target; UE2 steps up, moves, and steps
   down again, failing the step if the top is a wall. The two agree except
   on ledges narrower than the cylinder. Open, low priority.
5. **Spell cursor drawing, texture orientation and pickup spawning** (the
   upside-down Alohomora icon, the cursor sparkle vanishing while looking
   around, the missing Bertie Botts beans): the train-level thread.

## Being handled elsewhere

- `NotifyBump`, `NotifyLanded`, `NotifyHitWall` routing through the
  controller, and HitWall for walking actors: the train-level thread.
- Karma natives (falling crates) and head look (`SetBoneRotation`,
  HeadLookManager): the train-level thread.

## Not needed

Network replication, voice chat, demo recording, vehicles, editor and
commandlet natives, UT gameplay (inventory paths, weapons' bot aiming),
`FileLog` (debug logs), `ScriptedTexture` drawing beyond what the HUD uses.
