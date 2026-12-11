"""The verification harness without game data: every scenario reads, the
checker gives the right answers on a made-up observation log, grades follow
the rules, and docs/SEMANTICS.md rows use the allowed words.
(docs/VERIFICATION.md; real runs need an imported game and happen outside CI.)"""

import json
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "verify"))
import verify  # noqa: E402

failures = []


def expect(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL:", what)


# Every scenario in the repository reads.
if verify.tomllib is None:
    print("skipping scenario lint: Python 3.11+ needed for tomllib")
else:
    everything = verify.all_scenarios()
    expect(len(everything) >= 1, "there are scenarios")
    for s in everything.values():
        expect(s.grade() in "ABC", f"{s.id} has a grade")
        for c in s.checks:
            verify.parse_expr(c.expr, s.id)
    # A load scenario is no stronger than the run that made its save.
    for s in everything.values():
        if s.load_from:
            expect(verify.effective_grade(s, everything) >= everything[s.load_from].grade(),
                   f"{s.id} inherits the grade of {s.load_from}")

# Grades.
def scen(start="new-game", inputs=(), skip=False):
    return verify.Scenario(id="x", title="x", path=Path("x.toml"), start=start, seconds=10, inputs=list(inputs),
                           checks=[], skip_cutscenes=skip)

expect(scen().grade() == "A", "menus and keys only is A")
expect(scen(skip=True).grade() == "B", "skipped cutscenes is B")
expect(scen(inputs=["warp 1 2 3 4"]).grade() == "C", "a warp is C")
expect(scen(inputs=["trigger 5 Foo"]).grade() == "C", "a trigger is C")
expect(scen(inputs=["exec 5 savegame 3"]).grade() == "A", "exec savegame is a player action")
expect(scen(inputs=["exec 5 set Foo bar 1"]).grade() == "C", "other exec is C")
expect(scen(start="map:HP3_Adv1Express").grade() == "C", "a map start is C")
expect(scen(inputs=["aim 3 Foo", "route 4 A+B"]).grade() == "A", "aim and route are player inputs")

# The checker on a made-up log.
events = [
    {"t": 0.1, "k": "level", "map": "HP_Preamble", "serial": 1, "from_save": False},
    {"t": 10, "k": "music", "op": "start", "song": "hud_music"},
    {"t": 16, "k": "level", "map": "HP3_Adv1Express", "serial": 2, "from_save": True},
    {"t": 17, "k": "log", "msg": "saved Save0.lapsave: HP3_Adv1Express"},
    {"t": 18, "k": "state", "actor": "Harry0", "class": "harry", "state": "stateIdle"},
    {"t": 19, "k": "spawn", "actor": "AlohomoraSpell5", "class": "AlohomoraSpell", "at": [0, 0, 0]},
    {"t": 20, "k": "destroy", "actor": "AlohomoraSpell5", "class": "AlohomoraSpell", "age": 1},
    {"t": 20, "k": "prop", "actor": "Player", "prop": "Health", "value": "75", "found": True},
    {"t": 36, "k": "text", "text": "25", "x": 218, "y": 400, "covered": False},
    {"t": 36, "k": "text", "text": "OK", "x": 380, "y": 390, "covered": True},
]
for i in range(40):
    t = 16 + i * 0.5
    frozen = t >= 30
    events.append({"t": t, "k": "sample", "map": "HP3_Adv1Express", "pawn": "Harry0", "pawn_class": "harry",
                   "health": 75, "loc": [t * 10, 0, 0], "anim": "run", "frame": 0.5 if frozen else (t % 1),
                   "controller_state": "PlayerWalking", "fov": 85.0,
                   "songs": ["hogwarts_intro"] if t >= 25 else [],
                   "effects": [{"actor": "Emitter9", "class": "SpellHit", "particles": 3, "age": t - 16, "placed": False,
                                "blends": ["Additive", "Darken"]}]})
with tempfile.TemporaryDirectory() as d:
    p = Path(d) / "o.jsonl"
    p.write_text("\n".join(json.dumps(e) for e in events) + "\n{\"t\": 99, \"k\": \"sam")  # a cut-off last line
    log = verify.Log.read(p)


def ok(expr):
    c = verify.Check("c", expr)
    verify.check(c, log)
    return c.ok


expect(ok("level HP3_Adv1Express by 20"), "level by")
expect(not ok("level HP3_Adv1Express by 10"), "level too late")
expect(ok("loaded HP3_Adv1Express"), "loaded from save")
expect(not ok("loaded HP_Preamble"), "not loaded from save")
expect(ok("no-level HP3_GroundsDADA"), "no-level")
expect(ok("log /saved Save0/ by 20"), "log")
expect(ok("no-log /saved Save0/ from 18"), "no-log after")
expect(ok("music hogwarts_intro at 26"), "music at")
expect(not ok("no-music hogwarts_intro from 18"), "no-music sees the song")
expect(ok("no-music hogwarts_intro to 24"), "no-music before it starts")
expect(ok("state Harry0 stateIdle by 20"), "state by name")
expect(ok("state harry stateIdle"), "state by class")
expect(ok("spawned AlohomoraSpell by 20"), "spawned")
expect(ok("destroyed AlohomoraSpell"), "destroyed")
expect(ok("prop Player.Health >= 50"), "prop compare")
expect(not ok("prop Player.Health > 80"), "prop compare fails")
expect(ok("moved 100 from 16 to 30"), "moved")
expect(not ok("moved 1000 from 16 to 20"), "moved too little")
expect(ok("near 200 0 0 10"), "near")
expect(ok("animates from 16 to 29"), "animates")
expect(not ok("animates from 16 to 35"), "frozen animation found")
expect(ok("health == 75 at 20"), "health")
expect(ok("fov <= 90 at 20"), "fov")
expect(ok("controller PlayerWalking at 20"), "controller")
expect(ok("pawn-class harry at 20"), "pawn class")
expect(not ok("effects-settle 10"), "a lingering effect is found")
expect(ok("effects-settle 10 to 25"), "effects settle within the window")
expect(ok("effect-blend SpellHit Darken"), "effect blend")
expect(not ok("effect-blend SpellHit Modulated"), "effect blend not drawn")
expect(ok("text /^25$/"), "text shown")
expect(not ok("text /^OK$/"), "covered text is not shown")

for bad in ("levle X", "music", "prop Foo > 3", "near 1 2 3"):
    try:
        verify.parse_expr(bad)
        expect(False, f"'{bad}' is refused")
    except verify.ScenarioError:
        pass

# docs/SEMANTICS.md rows use the allowed words.
kinds = {"script", "ue2", "lewis", "data", "binary", "inferred"}
statuses = {"verified", "matches-source", "open", "inferred"}
rows = [l for l in (ROOT / "docs" / "SEMANTICS.md").read_text().splitlines() if l.startswith("| ")][2:]
expect(rows, "the ledger has rows")
for row in rows:
    cells = [c.strip() for c in row.strip("|").split("|")]
    if len(cells) != 6:
        expect(False, f"ledger row has 6 cells: {row[:60]}")
        continue
    found = set(re.findall(r"\b(script|ue2|lewis|data|binary|inferred):", cells[2]))
    expect(found and found <= kinds, f"ledger row names a source kind: {cells[0]}")
    expect(re.match(r"(verified \([ABC]\)|matches-source|open|inferred)$", cells[4]) is not None,
           f"ledger row has a known status: {cells[0]} ({cells[4]})")
    if cells[4].startswith("verified"):
        expect(cells[5] not in ("", "none yet"), f"a verified row names its scenario: {cells[0]}")

if failures:
    print(f"{len(failures)} failures")
    sys.exit(1)
print("verify harness: ok")
