# Working on Lapifors

Lapifors runs Harry Potter and the Prisoner of Azkaban's own compiled
scripts on a new engine. The goal is to play identically to the original;
quality-of-life additions come later, on top of checked behaviour.

- **Never commit game files** or anything extracted from them
  (`tools/check_no_game_files.py` and CI enforce it). Test data lives
  outside the repository.
- **Fix general engine behaviour, never one scenario.** No map, actor or
  cutscene names in engine code.
- **Follow [docs/VERIFICATION.md](docs/VERIFICATION.md)** for every bug fix
  and feature: reproduce it as a scenario in `tools/verify/scenarios/`
  first, record the expected UE2 behaviour and its source in
  [docs/SEMANTICS.md](docs/SEMANTICS.md), fix, run the whole suite
  (`python3 tools/verify/verify.py --data DATA --lapifors build/lapifors`),
  and report with the evidence words: Verified (A/B/C), Inferred or Not
  checked. A level is playable only with a Verified (B) or better run from
  New Game to its travel. A warp or trigger never closes a bug a player can
  reach.
- Engine gaps found so far: [docs/ENGINE_AUDIT.md](docs/ENGINE_AUDIT.md).
  Architecture: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).
