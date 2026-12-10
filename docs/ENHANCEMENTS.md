# Lapifors' own options

Quality-of-life additions that are not in the original game. Every one is
optional, defaults to the original's behaviour, and never changes the game's
logic: it changes how the game is drawn, heard or controlled around the
original scripts. They are saved in `LapiforsUser.ini`, section
`[Lapifors.Enhanced]`, in the game data folder.

## Where they appear

In the game's own Options pages. Each tab lays its options out in a grid of
three columns and four rows (`Tab_Options`: `OptionLabel[i]` at
`ControlLoc[2i]`, its control at `ControlLoc[2i + 1]`), and each tab leaves
some places empty. After a tab's `InitComponent`, `EnhancedOptions`
(`src/vm/enhanced_options.cpp`) fills empty places with controls of the same
classes the tab uses (copied from one of its own combo or check boxes, or the
Sound & Video slider style), so they look and work like the game's. Their
changes reach the tab's own OnChange handler and are taken there before the
script sees them (`Runtime::register_script_before` / `register_script_after`).

## Options

| Tab | Option | Values | Default (original) | Applies |
|---|---|---|---|---|
| Advanced | Frame Rate | 60, 75, 90, 120, 144, 165, 240, Unlimited | 60 | at once |
| Advanced | Vertical Sync | on, off | on | at once |
| Advanced | Field of View | 80 to 120 | 90 | at once, outside cutscenes |
| Advanced | Texture Filtering | Original, 2x to 16x anisotropic | Original | at once |
| Advanced | Anti-aliasing | Off, 2x, 4x, 8x MSAA (the most the GPU offers) | Off | at once |
| Advanced | Spell Cursor | Original, Colour-blind (blue in range instead of orange) | Original | at once |
| Sound & Video | Voice Volume | 0 to 100% of Effects Volume | 100% | new lines |
| Sound & Video | Subtitles | Cutscenes (original), All speech | Cutscenes | at once |

The game logic always ticks 60 times a second, as the original did with vsync
at 60 Hz; frames drawn between ticks are blended (see `docs/SEMANTICS.md`,
"Game tick rate"). Field of View scales the game's own field of view (so a
script's zoom still shows) and is left alone while a cutscene runs.

Voice Volume uses the game's own, unused, "Voice Volume" label
(`optionsmenu_36`). Speech is told apart by where the game loads it from:
every spoken line is a sound in the `AllDialog` package.

Subtitles: the game shows a line's words in its cutscene bars unless the
script asks for none (`DeliverLocalizedDialog`'s `bNoSubtitle`, the cutscene
command `Say ... NoSubTitleText`). With "All speech", Lapifors shows those
lines itself, low on the screen in the HUD's font, for the line's length. It
leaves out the "...Emotes" lines (grunts and gasps, whose text only
describes the sound) and strips the mood tag each line starts with
(`[_Calm]`).

`lapifors run --fps N --no-vsync` overrides the frame options for a run;
the console command `enhanced` lists the options and `enhanced KEY VALUE`
sets one (a testing aid); `caption LINE_ID` shows a line's caption.
