#!/usr/bin/env python3
"""Lapifors verification harness: runs scenarios on real game data and checks
what the engine did against each scenario's checkpoints.

    python3 tools/verify/verify.py --data DATA --lapifors build/lapifors [SCENARIO-ID ...]
    python3 tools/verify/verify.py --lint            # parse every scenario (no game data needed)
    python3 tools/verify/verify.py --check-log FILE.jsonl --scenario ID   # re-check a saved log

DATA is an imported game folder (the one holding system/, maps/, music/ ...).
Each scenario runs in its own copy of DATA (hard links, so it costs nothing)
with its own Save folder, so runs never share saves. A scenario that starts
from a saved game names the scenario whose saves it loads; that one runs first.

Scenarios live in tools/verify/scenarios/*.toml. The rules for writing them
and for reporting results are in docs/VERIFICATION.md.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path

try:
    import tomllib
except ModuleNotFoundError:  # Python < 3.11
    tomllib = None

HERE = Path(__file__).resolve().parent
SCENARIOS = HERE / "scenarios"

# Inputs a player could give. Anything else changes the game from outside and
# makes the run a shortcut run (docs/VERIFICATION.md, "Evidence grades").
PLAYER_INPUTS = {"key", "look", "aim", "route", "react", "click", "mouse", "pad", "stick"}
SHORTCUT_INPUTS = {"warp", "trigger", "goto", "exec"}
# exec commands a player could type at the game's own console, or that only
# save and load (the menus do the same).
PLAYER_EXECS = re.compile(r"^(savegame|loadgame)\b", re.I)

# The front end at the default size (640x480): New Game then the first slot
# starts a new game; Load Game then the first slot's picture loads it.
NEW_GAME_CLICKS = ["click 150 268 14", "click 134 160 16"]
LOAD_GAME_CLICKS = ["click 140 299 14", "click 134 160 16"]
MENU_READY = 16.0  # the level starts loading just after the second click


class ScenarioError(Exception):
    pass


@dataclass
class Check:
    name: str
    expr: str
    # Filled when checked.
    ok: bool | None = None
    detail: str = ""


@dataclass
class Scenario:
    id: str
    title: str
    path: Path
    start: str
    seconds: float
    inputs: list[str]
    checks: list[Check]
    skip_cutscenes: bool = False
    fps: float = 30
    watch: list[str] = field(default_factory=list)
    samples: list[str] = field(default_factory=list)
    reports: list[str] = field(default_factory=list)
    expect: str = "pass"  # or "known-failure": reproduces an open bug
    covers: list[str] = field(default_factory=list)
    sources: list[str] = field(default_factory=list)
    load_from: str | None = None  # scenario id whose Save folder this one loads
    load_slot_click: str | None = None

    def grade(self) -> str:
        """The evidence grade (docs/VERIFICATION.md)."""
        shortcut = self.start.startswith("map:")
        for line in self.inputs:
            verb = line.split()[0]
            if verb == "exec":
                if not PLAYER_EXECS.match(line.split(None, 2)[2] if len(line.split()) > 2 else ""):
                    shortcut = True
            elif verb in SHORTCUT_INPUTS:
                shortcut = True
        if shortcut:
            return "C"
        return "B" if self.skip_cutscenes else "A"


def _need_toml():
    if tomllib is None:
        raise ScenarioError("Python 3.11 or later is needed (tomllib)")


def load_scenario(path: Path) -> Scenario:
    _need_toml()
    with open(path, "rb") as f:
        d = tomllib.load(f)
    for key in ("id", "title", "start", "seconds"):
        if key not in d:
            raise ScenarioError(f"{path.name}: missing '{key}'")
    if d["id"] != path.stem:
        raise ScenarioError(f"{path.name}: id '{d['id']}' must match the file name")
    checks = []
    for c in d.get("check", []):
        if "expr" not in c or "name" not in c:
            raise ScenarioError(f"{path.name}: each [[check]] needs name and expr")
        parse_expr(c["expr"], path.name)  # fails early on typos
        checks.append(Check(c["name"], c["expr"]))
    if not checks:
        raise ScenarioError(f"{path.name}: a scenario needs at least one [[check]]")
    s = Scenario(
        id=d["id"], title=d["title"], path=path, start=d["start"], seconds=float(d["seconds"]),
        inputs=list(d.get("inputs", [])), checks=checks, skip_cutscenes=bool(d.get("skip_cutscenes", False)),
        fps=float(d.get("fps", 30)), watch=list(d.get("watch", [])), samples=list(d.get("samples", [])),
        reports=list(d.get("reports", [])), expect=d.get("expect", "pass"), covers=list(d.get("covers", [])),
        sources=list(d.get("sources", [])),
    )
    if s.expect not in ("pass", "known-failure"):
        raise ScenarioError(f"{path.name}: expect must be 'pass' or 'known-failure'")
    if s.expect == "known-failure" and not s.reports:
        raise ScenarioError(f"{path.name}: a known-failure scenario must name the report it reproduces")
    m = re.fullmatch(r"load:([\w.-]+)(?::(\d+))?", s.start)
    if m:
        s.load_from = m.group(1)
    elif s.start not in ("new-game", "menu") and not s.start.startswith("map:"):
        raise ScenarioError(f"{path.name}: start must be new-game, menu, load:SCENARIO or map:MAP")
    for line in s.inputs:
        to_args(line, path.name)
    return s


def all_scenarios() -> dict[str, Scenario]:
    out = {}
    for p in sorted(SCENARIOS.glob("*.toml")):
        s = load_scenario(p)
        out[s.id] = s
    for s in out.values():
        if s.load_from and s.load_from not in out:
            raise ScenarioError(f"{s.path.name}: loads from unknown scenario '{s.load_from}'")
    return out


def to_args(line: str, where: str = "") -> list[str]:
    """One input line ("key 13 45 45.2") as lapifors vm options."""
    p = line.split()
    if not p:
        raise ScenarioError(f"{where}: empty input")
    verb, rest = p[0], p[1:]
    try:
        if verb == "pad" and len(rest) == 3:
            return ["--pad", ",".join(rest)]
        if verb == "stick" and len(rest) == 5:
            return ["--stick", ",".join(rest)]
        if verb == "key" and len(rest) == 3:
            return ["--key", ",".join(rest)]
        if verb == "look" and len(rest) == 4:
            return ["--look", ",".join(rest)]
        if verb == "click" and len(rest) == 3:
            return ["--click", ",".join(rest)]
        if verb == "mouse" and len(rest) == 2:
            return ["--mouse", ",".join(rest)]
        if verb == "warp" and len(rest) == 4:
            return ["--warp", ",".join(rest)]
        if verb == "aim" and len(rest) == 2:
            return ["--aim", f"{rest[0]},{rest[1]}"]
        if verb == "route" and len(rest) == 2:
            return ["--route", f"{rest[0]},{rest[1]}"]
        if verb == "react" and 5 <= len(rest) <= 8:
            return ["--react", ",".join(rest)]
        if verb == "trigger" and len(rest) == 2:
            return ["--trigger", f"{rest[0]},{rest[1]}"]
        if verb == "goto" and len(rest) == 3:
            return ["--goto", f"{rest[0]},{rest[1]},{rest[2]}"]
        if verb == "exec" and len(rest) >= 2:
            return ["--exec", f"{rest[0]}," + " ".join(rest[1:])]
    except IndexError:
        pass
    raise ScenarioError(f"{where}: cannot read input '{line}'")


# ---------------------------------------------------------------- checks ---
#
# Each check is one line. Times are game seconds from the start of the run.
#
#   level MAP [by T]                 a level MAP started (new or travelled to)
#   loaded MAP [by T]                MAP was loaded from a saved game
#   no-level MAP                     MAP never started
#   log /REGEX/ [by T]               the engine or a script logged a match
#   no-log /REGEX/ [from T] [to T]   ... never did
#   music SONG at T                  SONG was playing at T
#   no-music SONG [from T] [to T]    SONG never played in that span
#   state ACTOR STATE [by T]         ACTOR (name or class) entered STATE
#   no-state ACTOR STATE [from T] [to T]
#   controller STATE at T            the player's controller was in STATE at T
#   spawned CLASS [by T]             an actor of CLASS (or named so) was spawned
#   destroyed ACTOR [by T]           ACTOR (name or class) was destroyed
#   prop ACTOR.PROP OP VALUE         a --sample of it compares (OP: == != < <= > >= ~ contains)
#   near X Y Z R [by T]              the player's pawn came within R units of X Y Z
#   moved D from T0 to T1            the pawn moved at least D units (straight line)
#   animates from T0 to T1           the pawn's animation advanced throughout (no freeze over 1 s)
#   health OP N at T                 the pawn's Health
#   fov OP N at T                    the view's horizontal field of view
#   no-effect ACTOR [from T] [to T]  ACTOR (name or class) had no particles drawn in that span
#   fire-texture ACTOR [from T] [to T]  ACTOR's particles drew with a fire texture whose frame was
#                                    partly lit (not blank, not solid) and moved on in that span
#   effects-settle S [from T] [to T] no spawned effect kept particles alive longer than S seconds
#   pawn-class CLASS at T            the player's pawn was of CLASS
#   effect-blend ACTOR BLEND [from T] [to T]  ACTOR's particles drew with BLEND (Darken, Additive, ...)
#   text /REGEX/                     the last frame drew a matching line of text that nothing covers

_OPT = r"(?:\s+(?:by|at|from|to)\s+[-\d.]+)*"
EXPRS = {
    "level": r"level\s+(\S+)" + _OPT,
    "loaded": r"loaded\s+(\S+)" + _OPT,
    "no-level": r"no-level\s+(\S+)",
    "log": r"log\s+/(.+)/" + _OPT,
    "no-log": r"no-log\s+/(.+)/" + _OPT,
    "music": r"music\s+(\S+)" + _OPT,
    "no-music": r"no-music\s+(\S+)" + _OPT,
    "state": r"state\s+(\S+)\s+(\S+)" + _OPT,
    "no-state": r"no-state\s+(\S+)\s+(\S+)" + _OPT,
    "controller": r"controller\s+(\S+)" + _OPT,
    "spawned": r"spawned\s+(\S+)" + _OPT,
    "destroyed": r"destroyed\s+(\S+)" + _OPT,
    "prop": r"prop\s+(\S+)\.(\S+)\s+(==|!=|<=|>=|<|>|~|contains)\s+(.+?)" + _OPT,
    "near": r"near\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([\d.]+)" + _OPT,
    "moved": r"moved\s+([\d.]+)" + _OPT,
    "view-moved": r"view-moved\s+([\d.]+)" + _OPT,
    "turned": r"turned\s+([\d.]+)" + _OPT,
    "menu": r"menu\s+(\S+)" + _OPT,
    "animates": r"animates" + _OPT,
    "health": r"health\s+(==|!=|<=|>=|<|>)\s+([-\d.]+)" + _OPT,
    "fov": r"fov\s+(==|!=|<=|>=|<|>)\s+([-\d.]+)" + _OPT,
    "effects-settle": r"effects-settle\s+([\d.]+)" + _OPT,
    "pawn-class": r"pawn-class\s+(\S+)" + _OPT,
    "effect": r"effect\s+(\S+)\s+(\d+)(?:\s+reach\s+([\d.]+))?" + _OPT,
    "effect-tip": r"effect-tip\s+(\S+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([\d.]+)" + _OPT,
    "no-effect": r"no-effect\s+(\S+)" + _OPT,
    "sound-gain": r"sound-gain\s+(\S+)\s+(\S+)\s+(<=|>=|<|>)\s+([-\d.]+)(?:\s+beyond\s+([\d.]+))?(?:\s+radius\s+([\d.]+))?" + _OPT,
    "fire-texture": r"fire-texture\s+(\S+)" + _OPT,
    "effect-blend": r"effect-blend\s+(\S+)\s+(\S+)" + _OPT,
    "text": r"text\s+/(.+)/",
    "opacity": r"opacity\s+(\S+)\s+(==|!=|<=|>=|<|>)\s+([-\d.]+)" + _OPT,
    "mesh": r"mesh\s+(\S+)\s+(top|bottom)\s+(==|!=|<=|>=|<|>)\s+([-\d.]+)" + _OPT,
}


def parse_expr(expr: str, where: str = ""):
    verb = expr.split()[0] if expr.split() else ""
    pat = EXPRS.get(verb)
    m = re.fullmatch(pat, expr.strip()) if pat else None
    if not m:
        raise ScenarioError(f"{where}: cannot read check '{expr}'")
    # The time words come after the arguments: take them from the tail only.
    tail = re.search(r"((?:\s+(?:by|at|from|to)\s+[-\d.]+)*)$", expr.strip()).group(1)
    times = {k: float(v) for k, v in re.findall(r"\b(by|at|from|to)\s+([-\d.]+)", tail)}
    return verb, m.groups(), times


def cmp(a, op, b) -> bool:
    try:
        fa, fb = float(a), float(b)
        a, b = fa, fb
    except (TypeError, ValueError):
        a, b = str(a), str(b)
    return {
        "==": lambda: a == b, "!=": lambda: a != b, "<": lambda: a < b, "<=": lambda: a <= b,
        ">": lambda: a > b, ">=": lambda: a >= b, "~": lambda: re.search(str(b), str(a)) is not None,
        "contains": lambda: str(b) in str(a),
    }[op]()


def ieq(a: str, b: str) -> bool:
    return a.lower() == b.lower()


class Log:
    def __init__(self, events: list[dict]):
        self.events = events
        self.samples = [e for e in events if e["k"] == "sample"]
        self.end = max((e["t"] for e in events), default=0.0)

    @staticmethod
    def read(path: Path) -> "Log":
        events = []
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                line = line.strip()
                if line:
                    try:
                        events.append(json.loads(line))
                    except json.JSONDecodeError:
                        pass  # a line cut off when the run was killed
        return Log(events)

    def sample_at(self, t: float) -> dict | None:
        best = None
        for s in self.samples:
            if s["t"] <= t + 0.26:
                best = s
            else:
                break
        return best

    def kinds(self, k: str):
        return (e for e in self.events if e["k"] == k)


def in_span(t, times, default_to=math.inf):
    lo = times.get("from", -math.inf)
    hi = times.get("by", times.get("to", default_to))
    return lo <= t <= hi


def check(c: Check, log: Log) -> None:
    verb, g, times = parse_expr(c.expr)
    ok, detail = False, ""
    ev = log.events

    def first(pred):
        for e in ev:
            if pred(e) and in_span(e["t"], times):
                return e
        return None

    if verb in ("level", "loaded"):
        e = first(lambda e: e["k"] == "level" and ieq(e["map"], g[0]) and (verb == "level" or e["from_save"]))
        ok = e is not None
        levels = [f"{x['map']}@{x['t']:.1f}{'(save)' if x['from_save'] else ''}" for x in log.kinds("level")]
        detail = f"at {e['t']:.1f} s" if e else "levels seen: " + (", ".join(levels) or "none")
    elif verb == "no-level":
        e = first(lambda e: e["k"] == "level" and ieq(e["map"], g[0]))
        ok, detail = e is None, (f"started at {e['t']:.1f} s" if e else "never started")
    elif verb in ("log", "no-log"):
        rx = re.compile(g[0])
        e = first(lambda e: e["k"] == "log" and rx.search(e["msg"]))
        ok = (e is not None) == (verb == "log")
        detail = f"at {e['t']:.1f} s: {e['msg'][:160]}" if e else "no match"
    elif verb == "music":
        t = times.get("at", times.get("by", log.end))
        s = log.sample_at(t)
        songs = s.get("songs", []) if s else []
        ok = any(ieq(x.split(" ")[0], g[0]) for x in songs)
        detail = f"playing at {t:.1f} s: {songs}"
    elif verb == "no-music":
        hits = [s for s in log.samples if in_span(s["t"], times) and any(ieq(x.split(" ")[0], g[0]) for x in s.get("songs", []))]
        ok = not hits
        detail = f"playing from {hits[0]['t']:.1f} s to {hits[-1]['t']:.1f} s" if hits else "never playing"
    elif verb in ("state", "no-state"):
        e = first(lambda e: e["k"] == "state" and (ieq(e["actor"], g[0]) or ieq(e.get("class", ""), g[0]))
                  and ieq(e["state"], g[1]))
        ok = (e is not None) == (verb == "state")
        seen = [f"{x['state']}@{x['t']:.1f}" for x in ev if x["k"] == "state"
                and (ieq(x["actor"], g[0]) or ieq(x.get("class", ""), g[0]))][:12]
        detail = (f"{e['actor']} at {e['t']:.1f} s" if e else "states seen: " + (", ".join(seen) or "none (add it to watch?)"))
    elif verb == "controller":
        t = times.get("at", log.end)
        s = log.sample_at(t)
        ok = bool(s) and ieq(s.get("controller_state", ""), g[0])
        detail = f"at {t:.1f} s: {s.get('controller_state') if s else 'no sample'}"
    elif verb == "spawned":
        e = first(lambda e: e["k"] == "spawn" and (ieq(e["class"], g[0]) or ieq(e["actor"], g[0])))
        ok, detail = e is not None, (f"{e['actor']} at {e['t']:.1f} s" if e else "never spawned (add it to watch?)")
    elif verb == "destroyed":
        e = first(lambda e: e["k"] == "destroy" and (ieq(e["class"], g[0]) or ieq(e["actor"], g[0])))
        ok, detail = e is not None, (f"{e['actor']} at {e['t']:.1f} s" if e else "never destroyed")
    elif verb == "prop":
        actor, prop, op, value = g[0], g[1], g[2], g[3].strip().strip('"')
        hits = [e for e in log.kinds("prop") if ieq(e["actor"], actor) and ieq(e["prop"], prop) and in_span(e["t"], times)]
        if not hits:
            detail = f"no --sample of {actor}.{prop} (add 'T {actor}.{prop}' to samples)"
        else:
            e = hits[-1]
            ok = e["found"] and cmp(e["value"], op, value)
            detail = f"at {e['t']:.1f} s: {e['value'] if e['found'] else 'no such actor or property'}"
    elif verb == "near":
        x, y, z, r = map(float, g[:4])
        best = None
        for s in log.samples:
            if "loc" in s and s["loc"] and in_span(s["t"], times):
                d = math.dist(s["loc"], (x, y, z))
                if best is None or d < best[0]:
                    best = (d, s["t"])
                if d <= r:
                    ok = True
                    break
        detail = f"closest {best[0]:.0f} units at {best[1]:.1f} s" if best else "no pawn samples"
    elif verb == "moved":
        lo, hi = times.get("from", 0), times.get("to", log.end)
        a, b = log.sample_at(lo), log.sample_at(hi)
        if a and b and a.get("loc") and b.get("loc"):
            d = math.dist(a["loc"], b["loc"])
            ok, detail = d >= float(g[0]), f"moved {d:.0f} units from {a['t']:.1f} to {b['t']:.1f} s"
        else:
            detail = "no pawn samples there"
    elif verb == "view-moved":
        # The camera travelled at least D units in total over the span.
        lo, hi = times.get("from", 0), times.get("to", log.end)
        views = [x["view"] for x in log.samples if lo <= x["t"] <= hi and x.get("view")]
        d = sum(math.dist(p, q) for p, q in zip(views, views[1:]))
        ok = d >= float(g[0])
        detail = f"the view travelled {d:.0f} units over {len(views)} samples"
    elif verb == "menu":
        s = log.sample_at(times.get("at", times.get("by", log.end)))
        shown = (s or {}).get("menu", "none")
        ok = s is not None and (ieq(g[0], "none") and shown == "none" or not ieq(g[0], "none") and
                                (ieq(g[0], "any") and shown != "none" or g[0].lower() in shown.lower()))
        detail = f"menu at {s['t']:.1f} s: {shown}" if s else "no samples there"
    elif verb == "turned":
        lo, hi = times.get("from", 0), times.get("to", log.end)
        a, b = log.sample_at(lo), log.sample_at(hi)
        if a and b and "yaw" in a and "yaw" in b:
            d = abs((b["yaw"] - a["yaw"] + 32768) % 65536 - 32768) * 360 / 65536
            ok, detail = d >= float(g[0]), f"turned {d:.0f} degrees from {a['t']:.1f} to {b['t']:.1f} s"
        else:
            detail = "no pawn samples there"
    elif verb == "animates":
        lo, hi = times.get("from", 0), times.get("to", log.end)
        span = [s for s in log.samples if lo <= s["t"] <= hi and "anim" in s]
        frozen_since, worst = None, (0.0, None)
        prev = None
        for s in span:
            key = (s["anim"], round(s["frame"], 3))
            if prev is not None and key == prev[0]:
                frozen_since = frozen_since if frozen_since is not None else prev[1]
                if s["t"] - frozen_since > worst[0]:
                    worst = (s["t"] - frozen_since, s)
            else:
                frozen_since = None
            prev = (key, s["t"])
        ok = bool(span) and worst[0] <= 1.0
        detail = (f"frozen {worst[0]:.1f} s on {worst[1]['anim']} frame {worst[1]['frame']:.2f} until {worst[1]['t']:.1f} s"
                  if worst[1] else ("animating" if span else "no animation samples"))
    elif verb in ("health", "fov"):
        t = times.get("at", log.end)
        s = log.sample_at(t)
        key = "health" if verb == "health" else "fov"
        v = s.get(key) if s else None
        ok = v is not None and cmp(v, g[0], g[1])
        detail = f"at {t:.1f} s: {v}"
    elif verb == "effects-settle":
        limit = float(g[0])
        bad = {}
        for s in log.samples:
            if not in_span(s["t"], times):
                continue
            for e in s.get("effects", []):
                if not e["placed"] and e["age"] > limit:
                    bad.setdefault(e["actor"], (e["class"], e["age"], s["t"]))
                    bad[e["actor"]] = (e["class"], max(bad[e["actor"]][1], e["age"]), s["t"])
        ok = not bad
        detail = ("; ".join(f"{a} ({c}) alive {age:.0f} s, still at {t:.0f} s" for a, (c, age, t) in list(bad.items())[:5])
                  if bad else "every spawned effect died out")
    elif verb == "effect":
        need, need_reach = int(g[1]), float(g[2]) if g[2] else 0.0
        best = (0, 0.0, None)
        for s in log.samples:
            if not in_span(s["t"], times):
                continue
            for e in s.get("effects", []):
                if not (ieq(e["class"], g[0]) or ieq(e["actor"], g[0])):
                    continue
                cand = (e["particles"], e.get("reach", 0.0), s["t"])
                good = cand[0] >= need and cand[1] >= need_reach
                if good or (best[2] is None or cand[:2] > best[:2]):
                    best = cand
                if good:
                    break
            if best[2] is not None and best[0] >= need and best[1] >= need_reach:
                break
        ok = best[2] is not None and best[0] >= need and best[1] >= need_reach
        detail = (f"{best[0]} live particles reaching {best[1]:.0f} units at {best[2]:.1f} s" if best[2] is not None
                  else "never seen with live particles")
    elif verb == "effect-tip":
        # The effect's farthest live particle comes within R of a point: it
        # reaches the right place, not only far enough.
        want, radius = [float(g[1]), float(g[2]), float(g[3])], float(g[4])
        best = None
        for s in log.samples:
            if not in_span(s["t"], times):
                continue
            for e in s.get("effects", []):
                if (ieq(e["class"], g[0]) or ieq(e["actor"], g[0])) and "far_at" in e:
                    d = sum((a - b) ** 2 for a, b in zip(e["far_at"], want)) ** 0.5
                    if best is None or d < best[0]:
                        best = (d, e["far_at"], s["t"])
        ok = best is not None and best[0] <= radius
        detail = (f"farthest particle at ({best[1][0]:.0f},{best[1][1]:.0f},{best[1][2]:.0f}), {best[0]:.0f} units from the point at {best[2]:.1f} s"
                  if best else "never seen with live particles")
    elif verb == "sound-gain":
        # Every start of a sound (name prefix) by actors (name prefix), at
        # least `beyond` units from the listener, compared by its starting
        # gain: the loudest for <, <=, the quietest for >, >=.
        snd, actor, op, value = g[0].lower(), g[1].lower(), g[2], float(g[3])
        beyond = float(g[4]) if g[4] else 0.0
        seen = [e for e in log.kinds("sound") if in_span(e["t"], times) and e["sound"].lower().startswith(snd)
                and (not g[5] or abs(e.get("radius", 0) - float(g[5])) < 0.5)
                and e["actor"].lower().startswith(actor) and (e["dist"] >= beyond or (beyond == 0 and e["dist"] < 0))]
        pick = (max if op in ("<", "<=") else min)(seen, key=lambda e: e["gain"]) if seen else None
        ok = pick is not None and cmp(pick["gain"], op, value)
        detail = (f"{len(seen)} starts; {'loudest' if op in ('<', '<=') else 'quietest'} {pick['gain']:.3f} "
                  f"({pick['sound']} by {pick['actor']}, {pick['dist']:.0f} units{', flat' if pick['flat'] else ''}, {pick['t']:.1f} s)"
                  if pick else "never started")
    elif verb == "no-effect":
        seen = [(s["t"], e["particles"]) for s in log.samples if in_span(s["t"], times)
                for e in s.get("effects", []) if ieq(e["class"], g[0]) or ieq(e["actor"], g[0])]
        ok = not seen
        detail = f"drawn with {seen[0][1]} particles at {seen[0][0]:.1f} s" if seen else "never drawn"
    elif verb == "fire-texture":
        seen = [(s["t"], e) for s in log.samples if in_span(s["t"], times)
                for e in s.get("effects", []) if (ieq(e["class"], g[0]) or ieq(e["actor"], g[0])) and "fire_lit" in e]
        lit = [(t, e["fire_lit"]) for t, e in seen if 0.0 < e["fire_lit"] < 0.95]
        frames = {e["fire_frame"] for _, e in seen}
        ok = bool(lit) and len(frames) > 1
        if not seen:
            detail = "never drawn with a fire texture"
        else:
            detail = (f"{len(seen)} samples, lit {min(e['fire_lit'] for _, e in seen):.0%}"
                      f"..{max(e['fire_lit'] for _, e in seen):.0%} of the frame, {len(frames)} different frames")
    elif verb == "mesh":
        actor, edge, op, value = g[0], g[1], g[2], float(g[3])
        seen = [e for e in log.kinds("mesh") if ieq(e["actor"], actor)]
        e = seen[0] if seen else None
        ok = e is not None and cmp(e[edge], op, value)
        detail = (f"drawn from z {e['bottom']:.0f} to {e['top']:.0f}" if e else "never drawn (add it to watch?)")
    elif verb == "opacity":
        actor, op, value = g[0], g[1], float(g[2])
        seen = [e for e in log.kinds("opacity") if ieq(e["actor"], actor)]
        # The opacity in force at each moment of the span: the last change
        # before it starts, and every change inside it.
        lo = times.get("from", -math.inf)
        span = [e for e in seen if in_span(e["t"], times)]
        before = [e for e in seen if e["t"] < lo]
        if before:
            span.insert(0, before[-1])
        e = next((e for e in span if cmp(e["value"], op, value)), None)
        ok = e is not None
        detail = (f"{e['value']} at {e['t']:.1f} s" if e else
                  "opacities: " + (", ".join(f"{x['value']}@{x['t']:.1f}" for x in span[:12]) or f"none (watch {actor})"))
    elif verb == "effect-blend":
        seen = [(s["t"], e.get("blends", [])) for s in log.samples if in_span(s["t"], times)
                for e in s.get("effects", []) if ieq(e["class"], g[0]) or ieq(e["actor"], g[0])]
        hit = next(((t, b) for t, b in seen if any(ieq(x, g[1]) for x in b)), None)
        ok = hit is not None
        blends = sorted({x for _, b in seen for x in b})
        detail = (f"drawn with {g[1]} at {hit[0]:.1f} s" if hit else
                  f"blends seen: {', '.join(blends) or 'none'}" if seen else "never drawn")
    elif verb == "text":
        rx = re.compile(g[0])
        hits = [e for e in log.kinds("text") if rx.search(e["text"])]
        shown = [e for e in hits if not e["covered"]]
        ok = bool(shown)
        detail = (f"'{shown[0]['text']}' at ({shown[0]['x']:.0f}, {shown[0]['y']:.0f})" if shown else
                  f"'{hits[0]['text']}' drawn but covered by a later picture" if hits else
                  "no such text in the last frame (" + ", ".join(repr(e["text"]) for e in log.kinds("text")[:8]) + ")")
    elif verb == "pawn-class":
        t = times.get("at", log.end)
        s = log.sample_at(t)
        ok = bool(s) and ieq(s.get("pawn_class", ""), g[0])
        detail = f"at {t:.1f} s: {s.get('pawn_class') if s else 'no sample'}"
    c.ok, c.detail = ok, detail


# ------------------------------------------------------------------ runs ---

def make_data_copy(data: Path, dest: Path) -> None:
    """A private copy of the game data: hard links (or copies across file systems)."""
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    for child in data.iterdir():
        if child.name.lower() == "save" or child.name.lower().startswith("lapifors"):
            continue  # saves and Lapifors' own settings start fresh
        if child.is_dir():
            try:
                shutil.copytree(child, dest / child.name, copy_function=os.link)
            except OSError:
                shutil.copytree(child, dest / child.name)
        else:
            shutil.copy2(child, dest / child.name)
    (dest / "Save").mkdir()


def command_for(s: Scenario, exe: Path, data: Path, observe: Path) -> list[str]:
    inputs = list(s.inputs)
    if s.start == "new-game":
        boot = data / "maps" / "HP_Preamble.unr"
        inputs = NEW_GAME_CLICKS + inputs
    elif s.start == "menu":
        boot = data / "maps" / "HP_Preamble.unr"
    elif s.load_from:
        boot = data / "maps" / "HP_Preamble.unr"
        inputs = LOAD_GAME_CLICKS + inputs
    else:
        boot = data / "maps" / (s.start[4:] + ("" if s.start.endswith(".unr") else ".unr"))
    cmd = [str(exe), "vm", str(data / "system"), "--boot", str(boot), "--seconds", str(s.seconds), "--observe", str(observe)]
    if s.skip_cutscenes:
        cmd.append("--skip-cutscenes")
    for line in inputs:
        cmd += to_args(line, s.path.name)
    for w in s.watch:
        cmd += ["--watch", w]
    for sm in s.samples:
        t, what = sm.split(None, 1)
        cmd += ["--sample", f"{t},{what.strip()}"]
    return cmd


def run_one(s: Scenario, exe: Path, data: Path, work: Path, timeout: float) -> dict:
    run_dir = work / s.id
    game = run_dir / "data"
    make_data_copy(data, game)
    if s.load_from:
        src = work / s.load_from / "data" / "Save"
        if not src.exists() or not any(src.iterdir()):
            return result(s, "not-run", f"needs the saves of '{s.load_from}', which made none", run_dir)
        for f in src.iterdir():
            shutil.copy2(f, game / "Save" / f.name)
    observe = run_dir / "observe.jsonl"
    cmd = command_for(s, exe, game, observe)
    (run_dir / "command.txt").write_text(" ".join(f"'{a}'" if " " in a else a for a in cmd) + "\n")
    env = dict(os.environ)
    env["LAPIFORS_VM_FPS"] = str(s.fps)
    began = time.time()
    with open(run_dir / "stdout.txt", "w") as out:
        try:
            code = subprocess.run(cmd, stdout=out, stderr=subprocess.STDOUT, env=env, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            code = "timeout"
    wall = time.time() - began
    if not observe.exists():
        return result(s, "error", f"no observation log (exit {code}); see {run_dir / 'stdout.txt'}", run_dir)
    log = Log.read(observe)
    for c in s.checks:
        check(c, log)
    passed = all(c.ok for c in s.checks)
    if s.expect == "pass":
        status = "PASS" if passed else "FAIL"
    else:
        status = "XPASS" if passed else "XFAIL"
    note = f"exit {code}, {log.end:.0f} s game in {wall:.0f} s"
    if code not in (0,) and status in ("PASS", "XPASS"):
        note += " (the run did not end cleanly)"
    return result(s, status, note, run_dir)


def effective_grade(s: Scenario, everything: dict[str, Scenario] | None = None) -> str:
    """A scenario that loads another's save is only as strong as that save's run."""
    g = s.grade()
    seen = set()
    while everything and s.load_from and s.load_from not in seen:
        seen.add(s.load_from)
        s = everything[s.load_from]
        g = max(g, s.grade())
    return g


EVERYTHING: dict[str, Scenario] = {}


def result(s: Scenario, status: str, note: str, run_dir: Path) -> dict:
    return {
        "id": s.id, "title": s.title, "status": status, "grade": effective_grade(s, EVERYTHING), "expect": s.expect, "note": note,
        "run_dir": str(run_dir), "reports": s.reports, "covers": s.covers,
        "checks": [{"name": c.name, "expr": c.expr, "ok": c.ok, "detail": c.detail} for c in s.checks],
    }


def order(selected: list[Scenario], everything: dict[str, Scenario]) -> list[list[Scenario]]:
    """Waves: a scenario runs after the one whose saves it loads."""
    need = {}
    todo = list(selected)
    while todo:
        s = todo.pop()
        if s.id in need:
            continue
        need[s.id] = s
        if s.load_from:
            todo.append(everything[s.load_from])
    waves, done = [], set()
    while len(done) < len(need):
        wave = [s for s in need.values() if s.id not in done and (not s.load_from or s.load_from in done)]
        if not wave:
            raise ScenarioError("scenarios load from each other in a circle")
        waves.append(sorted(wave, key=lambda s: s.id))
        done |= {s.id for s in wave}
    return waves


GRADE_TEXT = {"A": "A (played from the menus, every cutscene played)", "B": "B (played from the menus, cutscenes skipped)",
              "C": "C (shortcuts: warp, trigger, goto, exec or a map start)"}


def report_md(results: list[dict], meta: dict) -> str:
    lines = ["# Lapifors verification report", "",
             f"Commit {meta.get('commit', '?')}, data {meta.get('data', '?')}, {meta.get('when', '')}.", "",
             "| Scenario | Result | Grade | Notes |", "|---|---|---|---|"]
    for r in results:
        lines.append(f"| {r['id']} | {r['status']} | {r['grade']} | {r['note']} |")
    lines.append("")
    for r in results:
        lines += [f"## {r['id']}: {r['status']}", "", r["title"], "", f"Evidence grade: {GRADE_TEXT[r['grade']]}.", ""]
        if r["reports"]:
            lines += ["Reports: " + "; ".join(r["reports"]), ""]
        for c in r["checks"]:
            mark = "ok" if c["ok"] else ("FAILED" if c["ok"] is False else "not checked")
            lines.append(f"- {mark}: {c['name']} (`{c['expr']}`): {c['detail']}")
        lines += ["", f"Run folder: {r['run_dir']}", ""]
    return "\n".join(lines)


def git_commit() -> str:
    try:
        return subprocess.run(["git", "-C", str(HERE), "rev-parse", "--short", "HEAD"], capture_output=True, text=True).stdout.strip()
    except OSError:
        return "?"


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ids", nargs="*", help="scenario ids or globs (default: all)")
    ap.add_argument("--data", type=Path, help="imported game folder (holds system/, maps/ ...)")
    ap.add_argument("--lapifors", type=Path, help="the lapifors executable")
    ap.add_argument("--work", type=Path, default=Path(tempfile.gettempdir()) / "lapifors-verify",
                    help="where runs and the report go (never inside the source folder: runs hold game data)")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    ap.add_argument("--timeout", type=float, default=1800, help="wall seconds per run")
    ap.add_argument("--lint", action="store_true", help="only read every scenario")
    ap.add_argument("--list", action="store_true", help="list scenarios with grade and expectation")
    ap.add_argument("--check-log", type=Path, help="check a saved observe.jsonl against --scenario")
    ap.add_argument("--scenario")
    args = ap.parse_args(argv)

    try:
        everything = all_scenarios()
        EVERYTHING.update(everything)
    except ScenarioError as e:
        print(f"verify: {e}", file=sys.stderr)
        return 2
    if args.lint:
        print(f"verify: {len(everything)} scenarios read")
        return 0
    if args.list:
        for s in everything.values():
            print(f"{s.id:40} grade {effective_grade(s, everything)}  {s.expect:13}  {s.title}")
        return 0
    if args.check_log:
        s = everything.get(args.scenario or "")
        if not s:
            print("verify: --check-log needs --scenario ID", file=sys.stderr)
            return 2
        log = Log.read(args.check_log)
        for c in s.checks:
            check(c, log)
            print(f"{'ok    ' if c.ok else 'FAILED'} {c.name}: {c.detail}")
        return 0 if all(c.ok for c in s.checks) else 1

    if not args.data or not args.lapifors:
        ap.error("--data and --lapifors are needed to run scenarios")
    import fnmatch
    if args.ids:
        selected = [s for s in everything.values() if any(fnmatch.fnmatch(s.id, p) for p in args.ids)]
        if not selected:
            ap.error("no scenario matches " + " ".join(args.ids))
    else:
        selected = list(everything.values())
    data, exe, work = args.data.resolve(), args.lapifors.resolve(), args.work.resolve()
    if work == HERE.parents[1] or HERE.parents[1] in work.parents:
        ap.error("--work must be outside the Lapifors source folder (each run holds a copy of the game data)")
    work.mkdir(parents=True, exist_ok=True)
    results = []
    for wave in order(selected, everything):
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
            futs = {pool.submit(run_one, s, exe, data, work, args.timeout): s for s in wave}
            for f in concurrent.futures.as_completed(futs):
                r = f.result()
                results.append(r)
                print(f"{r['status']:7} grade {r['grade']}  {r['id']}  ({r['note']})", flush=True)
                for c in r["checks"]:
                    if not c["ok"]:
                        print(f"         failed: {c['name']}: {c['detail']}", flush=True)
    results.sort(key=lambda r: r["id"])
    meta = {"commit": git_commit(), "data": str(data), "when": time.strftime("%Y-%m-%d %H:%M %Z")}
    (work / "report.json").write_text(json.dumps({"meta": meta, "results": results}, indent=1))
    (work / "report.md").write_text(report_md(results, meta))
    print(f"verify: report in {work / 'report.md'}")
    # Exit status: 1 when a scenario expected to pass failed (or did not run).
    return 1 if any(r["status"] in ("FAIL", "error", "not-run") and r["expect"] == "pass" for r in results) else 0


if __name__ == "__main__":
    sys.exit(main())
