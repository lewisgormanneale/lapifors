# Verifying Lapifors against the original game

Lapifors is only useful if it plays like Harry Potter and the Prisoner of
Azkaban did. This file is the process every change follows to show that, and
the harness that does the showing. It applies to every agent and every person
working on the engine. Lewis's rule stands over all of it: **a fix changes
general engine behaviour, never one scenario.** Quality-of-life features come
later and must sit on top of behaviour that has been checked this way, so
that what is original and what is added stay apart.

## Why this exists

By December 2026 several pieces of work had been reported done and then
failed the first time Lewis played them:

- The train level was "verified" to its end, but the run reached
  HP3_GroundsDADA by warping Ron onto the encounter's exit trigger. Nobody
  had won the Dementor encounter by playing it, and it could not be won.
- Effects and spells were checked in short runs that started at the map,
  not from New Game and not after Load Game, where they behaved differently.
- Test recipes were kept in notes and not re-run; some no longer reproduce
  (a Carpe Retractum recipe in the project notes no longer moves Ron).
- Engine behaviour was sometimes guessed ("my guess of falloff") and the
  guess later reported as fact.

The process below closes each of those gaps: runs that start where a player
starts, checkpoints that must be reached, saves that must load, sources for
every claim about how UE2 behaves, and words that say how strong the
evidence is.

## The words for results

Every claim in a pull request, a thread reply, a doc or a memory note uses
one of these:

| Word | Meaning |
|---|---|
| **Verified (A)** | A scenario played it from the front end with player inputs only (keys, mouse, menu clicks; `aim`, `route` and `react` count, since they only move the mouse and press keys), every cutscene playing, and every check passed. |
| **Verified (B)** | As A, but cutscenes were skipped with `--skip-cutscenes` (which also lets Enter skip the ones the game marks unskippable). |
| **Verified (C)** | A scenario passed but used shortcuts: `warp`, `trigger`, `goto`, `exec` (other than savegame/loadgame), or started at a map instead of the front end. It shows the mechanism works; it does **not** show the level can be played. |
| **Inferred** | Reasoned from code, scripts or sources, but no run checked it. |
| **Not checked** | Say so. |

A scenario that loads another scenario's save is only as strong as the run
that made the save (the runner reports the weaker grade).

Rules for using them:

1. A level is **playable** only with a Verified (B) or better scenario that
   starts at New Game (or at Load Game of a save made the same way), plays
   to the level's end, and checks the travel to the next level.
2. Never call something fixed, done or working without the word and the
   scenario id. "Fixed (Verified B, `train-03-load-save-book`)" or "Fixed
   (Inferred: no scenario reaches it yet)".
3. A warp, trigger or goto may find a bug faster. It never closes one that a
   player can reach: the scenario that closes it plays to it.
4. Copy the runner's report lines into the PR description; do not
   paraphrase a FAIL into a pass.

## The workflow for a bug or a feature

1. **Reproduce it as a scenario first.** Each report from a playtest becomes
   a scenario in `tools/verify/scenarios/` with `expect = "known-failure"`
   and the report quoted in `reports`. Run it and see it fail (XFAIL) for
   the reason reported. If it passes, the scenario does not capture the
   report yet: make it reach the same place the same way (New Game, or Load
   Game if the report came after a load).
2. **Find the engine behaviour behind it.** Ask what the game's scripts
   expect the engine to do (decompile the classes involved:
   `lapifors vm <system> --decompile Package.Class[.Function]`) and what
   UE2 does there. Write the answer in [SEMANTICS.md](SEMANTICS.md) with its
   source, before changing code. A row whose only source is reasoning is
   marked `inferred`.
3. **Fix the general behaviour.** The test of generality: the change would
   be right in any map and for any class that uses the same native or
   event. Names of maps, actors or cutscenes do not appear in engine code.
4. **Flip the scenario to `expect = "pass"`** and run the whole suite, not
   only the new scenario: a pass that breaks another scenario is not a fix.
5. **Report** with the grade words and the runner's output. If anything
   was not checked (no data for a level, the scenario stops before the
   point), say what.

## What a scenario checks

A scenario is a TOML file: where the run starts, the inputs at given game
times, and checks on what the engine did. The engine writes what it did to
an observation log (`lapifors vm ... --observe FILE`, one JSON object per
line): levels started and loaded (and whether from a save), music started
and stopped by song name, spawns, destroys and state changes of the
player's pawn and controller, of every effect (Emitter and Projectile
classes) and of any actor or class the scenario watches, script and engine
log lines, the inputs fed, and every half second a sample of the player's
pawn (class, location, velocity, physics, state, health, animation and
frame, base), the controller's state, the view (location, rotation, field
of view), the songs playing and every effect with live particles and its
age.

```toml
id = "train-03-load-save-book"          # = the file name
title = "Load Game from the front end puts Harry back at the save book"
covers = ["HP3_Adv1Express", "load game"]
reports = ["Lewis 2026-12-09: after Load Game ... the opening music played"]
expect = "known-failure"                # or "pass" (the default)
start = "load:train-02-save-book"       # new-game | menu | load:SCENARIO | map:MAP
seconds = 40
skip_cutscenes = false
fps = 30                                # LAPIFORS_VM_FPS for the run
watch = ["SaveBook4"]                   # more actors or classes to follow
samples = ["25 Player.Health"]          # property reads: T ACTOR.Prop (Player, Controller or an actor name)
sources = ["where the expected behaviour comes from"]
inputs = [
  "key 87 30 33",                       # hold key code 87 (W) from 30 s to 33 s
]

[[check]]
name = "the intro music does not play after loading"
expr = "no-music hogwarts_intro from 18"
```

Starts: `new-game` clicks New Game and the first slot (the level starts at
about 16 s); `load:ID` copies that scenario's Save folder into this run and
clicks Load Game and the first saved game; `menu` boots the front end and
does nothing; `map:MAP` boots a map directly (grade C).

Inputs (times in game seconds from the start of the run):
`key CODE FROM TO`, `look DX DY FROM TO` (mouse pixels per tick, about 56 a
degree), `aim T ACTOR` (turns the view onto an actor over 1.5 s),
`route T A+B+C` (holds W and steers to each actor in turn), `click X Y T`,
`mouse X Y`, `react T0 T1 ACTOR STATE TARGET [KEY [DEGREES [HOLD]]]` (from
T0 to T1, whenever ACTOR is in STATE, turn onto TARGET and press KEY, fire
by default, once within DEGREES, 1.5 unless given, holding it HOLD seconds,
0.8 unless given: a player reacting to something they can see, such as a
crate opening; key it only on states the player can see. A spell is cast
when fire is let go, so a short HOLD is a quick click; ACTOR may be a
class, meaning the first of its actors in STATE, and TARGET `self` (that
actor) or `pawn` (its Pawn, when it is a controller), for enemies the
level spawns), `pad BUTTON FROM TO`
(a virtual game controller: a, b, x, y, start, back, lb, rb, lt, rt, up,
down, left, right, rs), `stick left|right X Y FROM TO` (-1 to 1; up is
negative Y); shortcuts: `warp X Y Z T`, `trigger T EVENT`,
`goto T ACTOR STATE`, `exec T COMMAND`. Samples can name `PlayerInput`
(the player's input object) as well as `Player` and `Controller`.

Checks (one line each; `by T` / `at T` / `from T` / `to T` bound the time):

| Check | Passes when |
|---|---|
| `level MAP [by T]` | MAP started (new, travelled to or loaded) |
| `loaded MAP [by T]` | MAP was loaded from a saved game |
| `no-level MAP` | MAP never started |
| `log /REGEX/ [by T]`, `no-log /REGEX/ [from T] [to T]` | a log line matched / none did |
| `music SONG at T`, `no-music SONG [from T] [to T]` | SONG was playing / never played then |
| `state ACTOR STATE [by T]`, `no-state ...` | ACTOR (name or class) entered STATE / never did |
| `controller STATE at T` | the player's controller was in STATE |
| `spawned CLASS [by T]`, `destroyed ACTOR [by T]` | an actor of that class or name was spawned / destroyed |
| `prop ACTOR.PROP OP VALUE` | the last `samples` read compares (`== != < <= > >= ~ contains`) |
| `near X Y Z R [by T]` | the player's pawn came within R units |
| `moved D from T0 to T1` | the pawn moved at least D units |
| `view-moved D [from T0] [to T1]` | the view (camera) travelled at least D units in all over the span |
| `turned DEG from T0 to T1` | the pawn's yaw changed by at least DEG degrees |
| `menu PAGE at T` | a menu page whose class contains PAGE was open (`any`: any menu, `none`: no menu) |
| `animates from T0 to T1` | the pawn's animation never stood still more than 1 s |
| `health OP N at T`, `fov OP N at T` | the pawn's Health / the view's horizontal FOV |
| `effects-settle S [from T] [to T]` | no spawned effect kept live particles longer than S s |
| `pawn-class CLASS at T` | the player's pawn was of CLASS |
| `effect-tip ACTOR X Y Z R [from T] [to T]` | that effect's farthest live particle came within R units of (X,Y,Z): it reaches the right place, not only far enough (`effect ... reach` only measures distance) |
| `sound-gain SOUND ACTOR OP G [beyond D] [radius R] [from T] [to T]` | sounds whose name starts SOUND, started by actors whose name starts ACTOR (at least D units from the listener, with radius R if given), start at gain OP G: the loudest is compared for `<`/`<=`, the quietest for `>`/`>=`. Gain is the script's volume times the distance fall-off (none when the sound plays flat) |
| `no-effect ACTOR [from T] [to T]` | that effect (actor name or class) had no particles drawn in any sample of the span |
| `fire-texture ACTOR [from T] [to T]` | that effect drew with a fire texture whose frame was partly lit (neither blank nor solid) and changed frame within the span |
| `opacity ACTOR OP N [from T] [to T]` | a watched Lumos surface was drawn at an opacity (0 hidden, 1 solid) that compares, at some moment of the span |
| `effect-blend ACTOR BLEND [from T] [to T]` | that effect (actor name or class) drew live particles with BLEND (`Darken`, `Additive`, `Modulated`, `Translucent`, `Alpha`, `Masked`) |
| `text /REGEX/` | the run's last frame drew a matching line of text (HUD or menu) that no later picture covers |
| `mesh ACTOR top\|bottom OP Z` | a watched actor drawn as a skeletal mesh had the top (or bottom) of its reference pose drawn at a height that compares, where it was first seen |
| `effect CLASS N [reach R] [from T] [by T]` | an effect of that class (or actor name) had at least N live particles in a sample, the farthest at least R units from the effect's actor |

Write checks for what a player would notice, and for the engine behaviour
the fix is about. Prefer outcomes the game itself reports (a level travel,
a save written, a state entered) over positions.

## Running it

Game files are never committed and never go to CI (Lewis's rule), so
scenarios run where an imported copy of the game is: the cloud container,
Lewis's Linux VM or his Mac.

```
cmake -S . -B build -DLAPIFORS_VIEWER=OFF -DLAPIFORS_BINK=OFF   # headless is enough
cmake --build build -j
python3 tools/verify/verify.py --data DATA --lapifors build/lapifors --work /tmp/verify
python3 tools/verify/verify.py --data DATA --lapifors build/lapifors 'train-*'   # some scenarios
python3 tools/verify/verify.py --list        # grades and expectations
python3 tools/verify/verify.py --check-log RUN/observe.jsonl --scenario ID      # re-check a log
```

DATA is the imported game folder (it holds `system/`, `maps/`, `music/` and
so on). Each scenario gets its own hard-linked copy of it with an empty
`Save/`, so parallel runs never load each other's saves. The report goes to
`WORK/report.md` and `report.json`; each run's folder keeps the exact
command, the console output and `observe.jsonl`. Exit status 1 means a
scenario expected to pass did not. Results: PASS, FAIL, XFAIL (a known
failure still fails, as expected), XPASS (a known failure now passes: flip
it to `expect = "pass"` and say so).

Without FFmpeg (`LAPIFORS_BINK=OFF`) Bink sounds and movies are skipped;
music (Ogg) still plays, so music checks work. A train-level suite takes
about 4 minutes of wall time with 4 jobs.

Where the data comes from:

- **Cloud container:** Lewis's Mac holds tarballs of the preinstalled game
  in `vm-transfer/audit/` (`sys.tar`, `a.tar`, `b.tar`, `music.tar`); stage
  them and unpack all four into one folder.
- **Linux VM:** `lapifors import <the .cue> --dest ~/data/us`, then
  `--data ~/data/us`.
- **Mac:** `~/Library/Application Support/Lapifors/hp3`.

CI runs `tests/test_verify.py`, which reads every scenario (`--lint`),
checks the checker on a made-up log and checks the ledger's format. It
cannot run the scenarios themselves.

## Where the expected behaviour comes from

Every check and every row of [SEMANTICS.md](SEMANTICS.md) names its source,
strongest first:

1. **The game's own scripts.** What the scripts call and expect is the
   ground truth for what the engine must do; decompile with
   `lapifors vm <system> --decompile`. The game's Engine and Core packages
   also carry UnrealScript source text for UE2's own classes.
2. **UE2 sources of the same era:** the public UT2003/UT2004 UnrealScript
   sources and C++ headers (UnActor.h, UnLevel.h and others), and Epic's
   UDN pages. Cite the file and the function.
3. **Lewis's observations of the original**, or reference footage, with the
   date or the video and timestamp. Treat it as the truth about what the
   original looks and plays like; it does not say why.
4. **Measured data:** values in the maps and classes (a property default, a
   placed location, a sound's length).
5. **Inferred:** reasoning only. Allowed, but labelled, and it must say
   what would confirm it.

Screenshots: `--shot-at T,FILE` keeps the 2D layer (HUD, menus) and
`--world-shot FILE` the 3D world at the end of a run. Where reference
footage of the original exists, put the reference (video and timestamp)
in the scenario's `sources` and compare by eye, side by side, in the PR.
A picture that "looks right" is never on its own Verified: pair it with a
check on what the engine did.

## Keeping it honest

- Run recipes come from scenario files, not from notes. A recipe worth
  keeping becomes a scenario.
- A scenario that can only pass with a shortcut says so in its title and
  grade; replace the shortcut with player inputs when you can.
- Known failures stay in the suite until fixed. Do not delete a scenario
  because it fails.
- When a check turns out to be wrong about the original, fix the check and
  say where the correction came from (a source, or Lewis).
