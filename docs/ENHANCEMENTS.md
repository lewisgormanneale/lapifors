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
| Advanced | Enable Joystick | on, off | off | at once |
| Sound & Video | Voice Volume | 0 to 100% of Effects Volume | 100% | new lines |
| Sound & Video | Subtitles | Cutscenes (original), All speech | Cutscenes | at once |
| Sound & Video | Quick Save | on, off (F5 saves, F8 loads) | off | at once |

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

Enable Joystick uses the game's own, unused, label (`optionsmenu_17`). The
original binds no controller keys, so a controller (anything SDL knows as a
gamepad) acts as the keys and mouse the game already binds
(`src/app/gamepad.h`): the left stick is W/A/S/D, the right stick moves the
mouse (so Game Mouse Speed and Invert Mouse apply), A is Space (jump), B
Enter (use, skip a cutscene), X and the right trigger the left mouse button
(cast), the left trigger the right mouse button, Y and Back Tab (map),
Start Escape (menu), LB/RB the mouse wheel (choose a spell), the d-pad the
arrow keys and the right stick's click End (centre view). Rebinding those
keys in the Input tab changes what the controller does too. In a menu,
either stick moves the pointer, A clicks and B goes back. A button held
when a menu opens or closes counts again only once it is let go. Checked
with SDL's virtual controller (`vm --pad`, `--stick`; scenario
input-02-controller).

While a controller is connected and Enable Joystick is on, the game's hints
name its buttons: every localized string passes through
`EnhancedOptions::controller_text`, which rewrites whole control phrases
("Hold down the LEFT MOUSE BUTTON and aim your wand by moving the MOUSE"
becomes "Hold down the RIGHT TRIGGER and aim your wand by moving the RIGHT
STICK"). Key names on their own (the Input tab's "Spacebar") are left
alone. The spoken lines still say what they said.

Quick Save (`src/vm/quick_save.cpp`): F5 saves wherever the player is and
F8 loads it back, one quick save for each of the game's six games (slot 90
of the game's numbering, beside its level-start slot 0 and save-book slot
1). The save is the game's own `SaveSlottedGame`, as a save book calls it.
It refuses during a cutscene, in a menu or when Harry has no health left.
F5 and F8 are unbound in the original; a binding the player gives them
wins. Checked from New Game by scenario save-01-quick-save. The original
already saves at each level's start (slot 0), so autosave on a level change
needs nothing new, and its six games each keep their own saves.

`lapifors run --fps N --no-vsync` overrides the frame options for a run;
the console command `enhanced` lists the options and `enhanced KEY VALUE`
sets one (a testing aid); `caption LINE_ID` shows a line's caption.
