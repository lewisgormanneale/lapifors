// Settings the player changes are written as an ini file and read back over
// the game's own: IniFile::text and IniFile::apply.

#include <cstdio>
#include <string>

#include "unreal/ini.h"

using lapifors::unreal::IniFile;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

}  // namespace

int main() {
    IniFile game = IniFile::parse(
        "[Engine.Input]\nW=MoveForward\nA=StrafeLeft\n"
        "[ALAudio.ALAudioSubsystem]\nMusicVolume=0.5\nReverseStereo=False\n");

    IniFile changed;
    changed.set("Engine.Input", "W", "Jump");
    changed.set("ALAudio.ALAudioSubsystem", "MusicVolume", "0.8");
    changed.set("WinDrv.WindowsClient", "WindowedViewportX", "800");

    // Written and read back, then laid over the game's settings.
    const IniFile reread = IniFile::parse(changed.text());
    game.apply(reread);
    check(game.get("Engine.Input", "W").value_or("") == "Jump", "a changed key binding wins");
    check(game.get("Engine.Input", "A").value_or("") == "StrafeLeft", "unchanged bindings stay");
    check(game.get("alaudio.alaudiosubsystem", "musicvolume").value_or("") == "0.8", "sections and keys ignore case");
    check(game.get("ALAudio.ALAudioSubsystem", "ReverseStereo").value_or("") == "False", "other values stay");
    check(game.get("WinDrv.WindowsClient", "WindowedViewportX").value_or("") == "800", "new sections are added");
    if (failures == 0) std::printf("ini settings: ok\n");
    return failures == 0 ? 0 : 1;
}
