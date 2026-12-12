// Subtitles for every spoken line (Options > Sound & Video > Subtitles).
//
// The game shows a line's words in its cutscene bars (KWHud.SetSubtitleText,
// KWCutTextController) unless the script asks for none (DeliverLocalizedDialog's
// bNoSubtitle: ambient chatter, random remarks, some scripted lines). With
// "All speech" on, Lapifors shows those lines' words itself, low on the
// screen in the HUD's own font, for as long as the line plays. It reads the
// same text the game would (Localize("all", DlgID, IntFileName or
// "HPdialog")) and changes nothing the scripts see.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "vm/game_engine.h"
#include "vm/names.h"

namespace lapifors::vm {

namespace {
// Debug logs, switched on by environment variables (read once: some are
// asked many times a tick).
const bool kCaptionLog = std::getenv("LAPIFORS_CAPTION_LOG") != nullptr;
}  // namespace

void GameEngine::register_caption_hooks() {
    // KWPawn.DeliverLocalizedDialog(DlgID, bPlaySound, fDisplayDuration,
    //   IntFileName, ExplicitString, No3D, fVolume, bNoSubtitle, ...)
    rt_.register_script_after("KWPawn", "DeliverLocalizedDialog", [this](Frame&, Object*, std::vector<Value*>& a, Value& r) {
        if (a.size() < 8 || !a[7]->as_bool()) return;
        std::string text = a[4]->s;
        if (text.empty()) text = rt_.localize("all", a[0]->s, a[3]->s.empty() ? "HPdialog" : a[3]->s);
        show_caption(a[0]->s, text, r.as_float());
    });
    // KWCutController.DeliverLocalizedDialog(DlgID, bPlaySound, fDisplayDuration,
    //   IntFileName, No3D, soundSource, bDefeatFacialAnim, bNoSubtitle)
    rt_.register_script_after("KWCutController", "DeliverLocalizedDialog", [this](Frame&, Object*, std::vector<Value*>& a, Value& r) {
        if (a.size() < 8 || !a[7]->as_bool()) return;
        show_caption(a[0]->s, rt_.localize("all", a[0]->s, a[3]->s.empty() ? "HPdialog" : a[3]->s), r.as_float());
    });
}

void GameEngine::show_notice(const std::string& text) {
    caption_ = text;
    caption_left_ = 2.0f;
}

void GameEngine::show_caption(const std::string& line, std::string text, float seconds) {
    if (!enhanced_.settings.subtitles_all) return;
    // The game's "...Emotes_N" lines are grunts and gasps: their text
    // describes the sound ("hitting ground after a fall"), not words.
    std::string id = line;
    for (char& ch : id) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (id.find("emotes") != std::string::npos) return;
    // Each line starts with its mood for the face animation ("[_Calm]").
    while (!text.empty() && text[0] == '[' && text.find(']') != std::string::npos) text.erase(0, text.find(']') + 1);
    while (!text.empty() && text[0] == ' ') text.erase(0, 1);
    if (text.empty() || text[0] == '<') return;  // "<?...?>": no such line
    caption_ = text;
    caption_left_ = std::clamp(seconds > 0 ? seconds : 3.0f, 1.0f, 20.0f);
    if (kCaptionLog) std::fprintf(stderr, "caption: %.1f s: %s\n", caption_left_, text.c_str());
}

void GameEngine::tick_captions(float dt) {
    if (caption_left_ > 0 && (caption_left_ -= dt) <= 0) caption_.clear();
}

void GameEngine::draw_caption(DrawList& out) {
    if (caption_.empty() || !enhanced_.settings.subtitles_all || gui_.active()) return;
    Object* hud = player_ ? rt_.prop(player_, "myHUD").o : nullptr;
    Object* font = hud ? rt_.prop(hud, "KWMedFont").o : nullptr;
    if (!font) font = hud ? rt_.prop(hud, "KWSmallFont").o : nullptr;
    if (!font) return;
    const float W = static_cast<float>(out.width), H = static_cast<float>(out.height);
    const std::vector<std::string> lines = canvas_.wrap(font, caption_, W * 0.8f);
    const float line_h = canvas_.measure(font, "Ag")[1];
    float y = H * 0.86f - line_h * static_cast<float>(lines.size());
    for (const std::string& line : lines) {
        const float w = canvas_.measure(font, line)[0];
        const float x = std::floor((W - w) / 2);
        canvas_.draw_text(font, line, x + 1, y + 1, {0, 0, 0, 200}, kStyleAlpha);  // a shadow, for light backgrounds
        canvas_.draw_text(font, line, x, y, {255, 255, 255, 255}, kStyleAlpha);
        y += line_h;
    }
}

}  // namespace lapifors::vm
