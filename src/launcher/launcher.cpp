// The Lapifors launcher: a window to set up and start the games.
//
// First run: drop your disc image or game folder on it and it imports the
// game (the same import as `lapifors import`). Then Play starts the game
// (`lapifors run` in a child process, with the chosen settings), and the
// launcher keeps the game's log. There is a tab for each game: Prisoner of
// Azkaban, and the first two PC games, which are still to come.
//
// Everything is drawn with SDL's 2D renderer, immediate-mode style: each
// frame lays out and draws the whole window from the current state.

#include "launcher/launcher.h"

#include <lapifors/version.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <SDL3/SDL.h>

#include "import/importer.h"
#include "launcher/art.h"
#include "launcher/font.h"
#include "launcher/game_data.h"
#include "launcher/window_icon.h"
#include "platform/paths.h"
#include "platform/png.h"
#include "platform/text.h"

namespace lapifors {

namespace {

using namespace launcher;

constexpr const char* kRepoUrl = "https://github.com/lewisgormanneale/lapifors";
constexpr const char* kReleasesUrl = "https://github.com/lewisgormanneale/lapifors/releases";

// ---------------------------------------------------------------------------
// Colours

struct Col {
    float r, g, b, a = 1;
    operator SDL_FColor() const { return {r, g, b, a}; }
    Col alpha(float k) const { return {r, g, b, a * k}; }
};
constexpr Col rgb(std::uint32_t v, float a = 1) {
    return {static_cast<float>((v >> 16) & 255) / 255.0f, static_cast<float>((v >> 8) & 255) / 255.0f,
            static_cast<float>(v & 255) / 255.0f, a};
}
Col lerp(Col a, Col b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

const Col kInk = rgb(0x07081A);
const Col kRail = rgb(0x0A0B1D);
const Col kGlass = rgb(0x0E1030, 0.80f);
const Col kGlassHi = rgb(0x1A1D4A, 0.85f);
const Col kLine = rgb(0xD9B871, 0.22f);
const Col kGold = rgb(0xE8C77A);
const Col kGoldHi = rgb(0xFBE7B0);
const Col kGoldLo = rgb(0xB68A3C);
const Col kText = rgb(0xF2EEE3);
const Col kMuted = rgb(0xAAA7C4);
const Col kDim = rgb(0x6F6D8C);
const Col kGood = rgb(0x74D9A0);
const Col kBad = rgb(0xFF8A80);

SDL_FRect inset(SDL_FRect r, float d) { return {r.x + d, r.y + d, r.w - 2 * d, r.h - 2 * d}; }
bool inside(SDL_FRect r, float x, float y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

// ---------------------------------------------------------------------------
// Drawing

class Gfx {
public:
    explicit Gfx(SDL_Renderer* r) : r_(r) {}
    SDL_Renderer* renderer() const { return r_; }

    void rect(SDL_FRect rc, Col c) {
        SDL_SetRenderDrawColorFloat(r_, c.r, c.g, c.b, c.a);
        SDL_RenderFillRect(r_, &rc);
    }
    // Vertical gradient.
    void vgrad(SDL_FRect rc, Col top, Col bottom) { quad(rc, top, top, bottom, bottom); }
    void hgrad(SDL_FRect rc, Col left, Col right) { quad(rc, left, right, right, left); }

    void rrect(SDL_FRect rc, float rad, Col c) { rrect(rc, rad, c, c); }
    void rrect(SDL_FRect rc, float rad, Col top, Col bottom) {
        const auto pts = outline(rc, rad);
        verts_.clear();
        idx_.clear();
        verts_.push_back(vtx(rc.x + rc.w / 2, rc.y + rc.h / 2, lerp(top, bottom, 0.5f)));
        for (const auto& p : pts) verts_.push_back(vtx(p.x, p.y, lerp(top, bottom, rc.h > 0 ? (p.y - rc.y) / rc.h : 0)));
        const int n = static_cast<int>(pts.size());
        for (int i = 0; i < n; ++i) {
            idx_.push_back(0);
            idx_.push_back(1 + i);
            idx_.push_back(1 + (i + 1) % n);
        }
        flush();
    }
    void rrect_line(SDL_FRect rc, float rad, float w, Col c) {
        const auto outer = outline(rc, rad);
        const auto inner = outline(inset(rc, w), std::max(0.0f, rad - w));
        verts_.clear();
        idx_.clear();
        const int n = static_cast<int>(outer.size());
        for (int i = 0; i < n; ++i) {
            verts_.push_back(vtx(outer[i].x, outer[i].y, c));
            verts_.push_back(vtx(inner[i].x, inner[i].y, c));
        }
        for (int i = 0; i < n; ++i) {
            const int a = 2 * i, b = 2 * ((i + 1) % n);
            idx_.insert(idx_.end(), {a, a + 1, b, b, a + 1, b + 1});
        }
        flush();
    }
    void dashed(SDL_FRect rc, float rad, float w, float dash, float gap, float phase, Col c) {
        const auto pts = outline(rc, rad, 10);
        verts_.clear();
        idx_.clear();
        float along = -phase;
        const float period = dash + gap;
        const int n = static_cast<int>(pts.size());
        for (int i = 0; i < n; ++i) {
            const SDL_FPoint a = pts[i], b = pts[(i + 1) % n];
            const float len = std::hypot(b.x - a.x, b.y - a.y);
            if (len <= 0) continue;
            // Split the edge into dash pieces.
            float t = 0;
            while (t < len) {
                const float pos = std::fmod(std::fmod(along + t, period) + period, period);
                const bool on = pos < dash;
                const float step = std::min(len - t, on ? dash - pos : period - pos);
                if (on) segment({a.x + (b.x - a.x) * t / len, a.y + (b.y - a.y) * t / len},
                                {a.x + (b.x - a.x) * (t + step) / len, a.y + (b.y - a.y) * (t + step) / len}, w, c);
                t += std::max(step, 0.01f);
            }
            along += len;
        }
        flush();
    }
    void circle(float cx, float cy, float rad, Col c) { rrect({cx - rad, cy - rad, rad * 2, rad * 2}, rad, c); }
    void ring(float cx, float cy, float rad, float w, Col c) { rrect_line({cx - rad, cy - rad, rad * 2, rad * 2}, rad, w, c); }
    void line(SDL_FPoint a, SDL_FPoint b, float w, Col c) {
        verts_.clear();
        idx_.clear();
        segment(a, b, w, c);
        flush();
    }
    void tri(SDL_FPoint a, SDL_FPoint b, SDL_FPoint c, Col col) {
        verts_ = {vtx(a.x, a.y, col), vtx(b.x, b.y, col), vtx(c.x, c.y, col)};
        idx_ = {0, 1, 2};
        flush();
    }
    // A soft shadow under a rounded rectangle.
    void shadow(SDL_FRect rc, float rad, float spread, float strength) {
        for (int i = 6; i >= 1; --i) {
            const float k = static_cast<float>(i) / 6.0f;
            rrect({rc.x - spread * k, rc.y - spread * k + spread * 0.35f, rc.w + 2 * spread * k, rc.h + 2 * spread * k}, rad + spread * k,
                  rgb(0x000000, strength * 0.22f * (1 - k * 0.8f)));
        }
    }
    // Draws `tex` to fill `dst`, cropping (like CSS background-size: cover);
    // `focus_x` picks which part stays when it is cropped sideways.
    void cover(SDL_Texture* tex, SDL_FRect dst, float alpha = 1, float focus_x = 0.5f) {
        if (!tex) return;
        float tw = 0, th = 0;
        SDL_GetTextureSize(tex, &tw, &th);
        const float s = std::max(dst.w / tw, dst.h / th);
        const float sw = dst.w / s, sh = dst.h / s;
        const SDL_FRect src{(tw - sw) * focus_x, (th - sh) / 2, sw, sh};
        SDL_SetTextureAlphaModFloat(tex, alpha);
        SDL_RenderTexture(r_, tex, &src, &dst);
    }
    void image(SDL_Texture* tex, SDL_FRect dst, float alpha = 1) {
        if (!tex) return;
        SDL_SetTextureAlphaModFloat(tex, alpha);
        SDL_RenderTexture(r_, tex, nullptr, &dst);
    }
    void clip(const SDL_FRect* rc) {
        if (!rc) {
            SDL_SetRenderClipRect(r_, nullptr);
            return;
        }
        const SDL_Rect ir{static_cast<int>(std::floor(rc->x)), static_cast<int>(std::floor(rc->y)), static_cast<int>(std::ceil(rc->w)),
                          static_cast<int>(std::ceil(rc->h))};
        SDL_SetRenderClipRect(r_, &ir);
    }

private:
    static SDL_Vertex vtx(float x, float y, Col c) { return {{x, y}, {c.r, c.g, c.b, c.a}, {0, 0}}; }
    void quad(SDL_FRect rc, Col tl, Col tr, Col br, Col bl) {
        verts_ = {vtx(rc.x, rc.y, tl), vtx(rc.x + rc.w, rc.y, tr), vtx(rc.x + rc.w, rc.y + rc.h, br), vtx(rc.x, rc.y + rc.h, bl)};
        idx_ = {0, 1, 2, 0, 2, 3};
        flush();
    }
    void segment(SDL_FPoint a, SDL_FPoint b, float w, Col c) {
        const float dx = b.x - a.x, dy = b.y - a.y, len = std::max(1e-4f, std::hypot(dx, dy));
        const float nx = -dy / len * w / 2, ny = dx / len * w / 2;
        const int base = static_cast<int>(verts_.size());
        verts_.push_back(vtx(a.x + nx, a.y + ny, c));
        verts_.push_back(vtx(b.x + nx, b.y + ny, c));
        verts_.push_back(vtx(b.x - nx, b.y - ny, c));
        verts_.push_back(vtx(a.x - nx, a.y - ny, c));
        idx_.insert(idx_.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    static std::vector<SDL_FPoint> outline(SDL_FRect rc, float rad, int segs = 8) {
        rad = std::clamp(rad, 0.0f, std::min(rc.w, rc.h) / 2);
        std::vector<SDL_FPoint> pts;
        const float cx[4] = {rc.x + rc.w - rad, rc.x + rc.w - rad, rc.x + rad, rc.x + rad};
        const float cy[4] = {rc.y + rad, rc.y + rc.h - rad, rc.y + rc.h - rad, rc.y + rad};
        const float start[4] = {-90, 0, 90, 180};
        for (int c = 0; c < 4; ++c) {
            for (int i = 0; i <= segs; ++i) {
                const float a = (start[c] + 90.0f * static_cast<float>(i) / static_cast<float>(segs)) * 3.14159265f / 180.0f;
                pts.push_back({cx[c] + rad * std::cos(a), cy[c] + rad * std::sin(a)});
            }
        }
        return pts;
    }
    void flush() {
        if (!verts_.empty())
            SDL_RenderGeometry(r_, nullptr, verts_.data(), static_cast<int>(verts_.size()), idx_.data(), static_cast<int>(idx_.size()));
    }

    SDL_Renderer* r_;
    std::vector<SDL_Vertex> verts_;
    std::vector<int> idx_;
};

SDL_Texture* make_texture(SDL_Renderer* r, const art::Image& img) {
    if (img.w <= 0) return nullptr;
    SDL_Texture* t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, img.w, img.h);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, img.rgba.data(), img.w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    return t;
}

// ---------------------------------------------------------------------------
// Input, immediate-mode style

struct Ui {
    float mx = -1e9f, my = -1e9f;
    bool down = false, pressed = false, released = false;
    float wheel = 0;
    bool blocked = false;  // a popup is open: the rest of the window ignores the mouse
    std::string active;    // the control the mouse went down on
    bool pointer = false;  // show the hand cursor this frame
    float dt = 1.0f / 60;
    std::unordered_map<std::string, float> anim;

    bool hover(SDL_FRect r) const { return !blocked && inside(r, mx, my); }
    bool click(const std::string& id, SDL_FRect r, bool enabled = true) {
        const bool h = hover(r);
        if (h && enabled) pointer = true;
        if (h && pressed && enabled) active = id;
        return enabled && released && active == id && h;
    }
    float ease(const std::string& id, float target, float speed = 14) {
        auto [it, fresh] = anim.try_emplace(id, target);
        if (!fresh) it->second += (target - it->second) * std::min(1.0f, dt * speed);
        return it->second;
    }
};

// ---------------------------------------------------------------------------
// Background work

// Imports the game on a worker thread: first a look at the source (to find
// the edition and languages), then the import itself.
class ImportJob {
public:
    enum class Phase { Idle, Probing, Choose, Importing, Done, Failed };
    struct View {
        Phase phase = Phase::Idle;
        std::string source_name, step, error;
        int pct = -1;
        ImportReport report;
        std::vector<std::string> lines;
    };

    ~ImportJob() {
        if (th_.joinable()) th_.join();
    }

    View view() {
        std::lock_guard lock(m_);
        return v_;
    }
    bool busy() {
        std::lock_guard lock(m_);
        return v_.phase == Phase::Probing || v_.phase == Phase::Importing;
    }
    void reset() {
        if (busy()) return;
        std::lock_guard lock(m_);
        v_ = View{};
    }

    void probe(const fs::path& source) {
        if (busy()) return;
        if (th_.joinable()) th_.join();
        {
            std::lock_guard lock(m_);
            v_ = View{};
            v_.phase = Phase::Probing;
            v_.source_name = path_to_utf8(source.filename());
            source_ = source;
        }
        th_ = std::thread([this, source] {
            ImportOptions o;
            o.source = source;
            o.list_only = true;
            std::string error;
            auto rep = import_game(o, [](std::string_view) {}, error);
            std::lock_guard lock(m_);
            if (!rep) {
                v_.phase = Phase::Failed;
                v_.error = friendly(error);
            } else {
                v_.report = *rep;
                v_.phase = Phase::Choose;
            }
        });
    }

    void start(const std::string& language) {
        if (busy()) return;
        if (th_.joinable()) th_.join();
        fs::path source;
        {
            std::lock_guard lock(m_);
            source = source_;
            v_.phase = Phase::Importing;
            v_.step = "Starting";
            v_.pct = -1;
            v_.lines.clear();
        }
        th_ = std::thread([this, source, language] {
            ImportOptions o;
            o.source = source;
            o.dest = game_dir();
            o.language = language;
            o.force = true;
            std::string error;
            auto rep = import_game(
                o,
                [this](std::string_view line) {
                    std::lock_guard lock(m_);
                    std::string s(line);
                    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
                    if (!s.empty() && s.back() == '%') {
                        v_.pct = std::atoi(s.c_str());
                        return;
                    }
                    if (const auto colon = s.find(": "); colon != std::string::npos && s.find(" entries") != std::string::npos) {
                        v_.step = "Unpacking " + s.substr(0, colon);
                        v_.pct = 0;
                    } else {
                        v_.step = s;
                    }
                    v_.lines.push_back(s);
                    if (v_.lines.size() > 6) v_.lines.erase(v_.lines.begin());
                },
                error);
            std::lock_guard lock(m_);
            if (!rep) {
                v_.phase = Phase::Failed;
                v_.error = friendly(error);
            } else {
                v_.report = *rep;
                v_.phase = Phase::Done;
            }
        });
    }

    fs::path source() {
        std::lock_guard lock(m_);
        return source_;
    }

private:
    static std::string friendly(const std::string& e) {
        if (e.find("neither a disc copy") != std::string::npos)
            return "That folder isn't a copy of the disc or an installed game. Choose the folder that holds the disc's files "
                   "(with compressed.zip) or the installed game (with a System folder).";
        return e.empty() ? "The import failed." : std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(e[0])))) + e.substr(1) + ".";
    }

    std::mutex m_;
    View v_;
    fs::path source_;
    std::thread th_;
};

class VerifyJob {
public:
    ~VerifyJob() {
        cancel_ = true;
        if (th_.joinable()) th_.join();
    }
    void start() {
        if (running_) return;
        if (th_.joinable()) th_.join();
        running_ = true;
        done_ = total_ = 0;
        {
            std::lock_guard lock(m_);
            result_.reset();
        }
        cancel_ = false;
        th_ = std::thread([this] {
            auto r = verify_game([this](std::uint64_t d, std::uint64_t t) { done_ = d, total_ = t; }, cancel_);
            std::lock_guard lock(m_);
            result_ = r;
            running_ = false;
        });
    }
    bool running() const { return running_; }
    float progress() const { return total_ ? static_cast<float>(done_) / static_cast<float>(total_) : 0; }
    std::optional<VerifyResult> result() {
        std::lock_guard lock(m_);
        return result_;
    }
    void clear() {
        std::lock_guard lock(m_);
        if (!running_) result_.reset();
    }

private:
    std::mutex m_;
    std::thread th_;
    std::atomic<bool> running_{false}, cancel_{false};
    std::atomic<std::uint64_t> done_{0}, total_{0};
    std::optional<VerifyResult> result_;
};

// The game, running as `lapifors run ...` in a child process. Its output
// goes to a log file and to the Logs tab.
class GameRun {
public:
    ~GameRun() {
        if (proc_) {
            SDL_KillProcess(proc_, false);
            if (reader_.joinable()) reader_.join();
            SDL_DestroyProcess(proc_);
        }
    }

    bool start(const fs::path& exe, const std::vector<std::string>& args, std::string& error) {
        if (running_) return false;
        finish();
        std::vector<std::string> argv{path_to_utf8(exe)};
        argv.insert(argv.end(), args.begin(), args.end());
        std::vector<const char*> cargs;
        for (const auto& a : argv) cargs.push_back(a.c_str());
        cargs.push_back(nullptr);
        const SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, cargs.data());
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
        SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
#ifdef _WIN32
        // No console window for the game.
        SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
#endif
        proc_ = SDL_CreateProcessWithProperties(props);
        SDL_DestroyProperties(props);
        if (!proc_) {
            error = SDL_GetError();
            return false;
        }
        log_path_ = new_log_file();
        {
            std::lock_guard lock(m_);
            lines_.clear();
            partial_.clear();
            std::string cmd = "$ lapifors";
            for (const auto& a : args) cmd += " " + a;
            lines_.push_back(cmd);
        }
        running_ = true;
        exited_ = false;
        exit_code_ = 0;
        ++generation_;
        reader_ = std::thread([this] { read_output(); });
        return true;
    }

    void stop() {
        if (proc_ && running_) SDL_KillProcess(proc_, false);
    }
    bool running() const { return running_; }
    // True once, after the game has exited; `code` is its exit code.
    bool take_exit(int& code) {
        if (!exited_.exchange(false)) return false;
        code = exit_code_;
        finish();
        return true;
    }
    std::vector<std::string> lines() {
        std::lock_guard lock(m_);
        return {lines_.begin(), lines_.end()};
    }
    int generation() const { return generation_; }
    fs::path log_path() const { return log_path_; }

private:
    void read_output() {
        std::ofstream log(log_path_, std::ios::binary);
        SDL_IOStream* out = SDL_GetProcessOutput(proc_);
        char buf[4096];
        while (out) {
            const std::size_t n = SDL_ReadIO(out, buf, sizeof buf);
            if (n > 0) {
                log.write(buf, static_cast<std::streamsize>(n));
                log.flush();
                add(std::string_view(buf, n));
                continue;
            }
            const SDL_IOStatus st = SDL_GetIOStatus(out);
            if (st == SDL_IO_STATUS_NOT_READY) {
                SDL_Delay(20);
                continue;
            }
            break;  // end of output (or an error): the game has closed it
        }
        int code = 0;
        SDL_WaitProcess(proc_, true, &code);
        {
            std::lock_guard lock(m_);
            if (!partial_.empty()) lines_.push_back(partial_);
            partial_.clear();
            lines_.push_back(code == 0 ? "[the game closed]" : "[the game stopped with exit code " + std::to_string(code) + "]");
        }
        log << (code == 0 ? "[the game closed]\n" : "[the game stopped with exit code " + std::to_string(code) + "]\n");
        exit_code_ = code;
        running_ = false;
        exited_ = true;
    }
    void add(std::string_view s) {
        std::lock_guard lock(m_);
        for (char c : s) {
            if (c == '\r') continue;
            if (c == '\n') {
                lines_.push_back(partial_);
                partial_.clear();
                if (lines_.size() > 5000) lines_.pop_front();
            } else {
                partial_ += c;
            }
        }
    }
    void finish() {
        if (reader_.joinable()) reader_.join();
        if (proc_) SDL_DestroyProcess(proc_);
        proc_ = nullptr;
    }

    SDL_Process* proc_ = nullptr;
    std::thread reader_;
    std::mutex m_;
    std::deque<std::string> lines_;
    std::string partial_;
    std::atomic<bool> running_{false}, exited_{false};
    std::atomic<int> exit_code_{0};
    std::atomic<int> generation_{0};
    fs::path log_path_;
};

// Paints the three backdrops on worker threads.
class ArtJob {
public:
    explicit ArtJob(int w, int h, bool now) {
        for (int i = 0; i < 3; ++i) {
            auto work = [this, i, w, h] {
                art::Image img = art::backdrop(static_cast<art::Scene>(i), w, h);
                std::lock_guard lock(m_);
                ready_[i] = std::move(img);
            };
            threads_.emplace_back(work);
        }
        if (now) {
            for (auto& t : threads_) t.join();
            threads_.clear();
        }
    }
    ~ArtJob() {
        for (auto& t : threads_) t.join();
    }
    std::optional<art::Image> take(int i) {
        std::lock_guard lock(m_);
        auto r = std::move(ready_[i]);
        ready_[i].reset();
        return r;
    }

private:
    std::mutex m_;
    std::optional<art::Image> ready_[3];
    std::vector<std::thread> threads_;
};

// ---------------------------------------------------------------------------
// The games

enum class Game { Stone = 0, Chamber = 1, Azkaban = 2 };
enum class Tab { Overview, Settings, Files, Logs };

struct GameInfo {
    const char* numeral;
    const char* kicker;
    const char* title;
    const char* year;
    art::Scene scene;
    bool available;
};
constexpr GameInfo kGames[] = {
    {"I", "HARRY POTTER AND THE", "Philosopher's Stone", "PC \xC2\xB7 2001", art::Scene::Stone, false},
    {"II", "HARRY POTTER AND THE", "Chamber of Secrets", "PC \xC2\xB7 2002", art::Scene::Chamber, false},
    {"III", "HARRY POTTER AND THE", "Prisoner of Azkaban", "PC \xC2\xB7 2004", art::Scene::Azkaban, true},
};
const GameInfo& info(Game g) { return kGames[static_cast<int>(g)]; }

struct NewsItem {
    const char* date;
    const char* title;
    const char* body;
};
constexpr NewsItem kNews[] = {
    {"Launcher", "A home for the games",
     "Set up Prisoner of Azkaban by dropping in your disc, choose how it starts, and keep its logs and saves in reach."},
    {"8 Dec", "Later levels",
     "Carpe Retractum, the castle grounds, Care of Magical Creatures and the hippogriff flight now play through."},
    {"8 Dec", "Spells and combat", "The Glacius challenge plays through, fire turns floors to ice, and the game loop runs faster."},
    {"8 Dec", "Every platform", "Windows draws with Direct3D 12, and there are packages for macOS, Linux and Windows."},
    {"7 Dec", "Water, sky and particles", "Lakes ripple, skies draw behind the levels, and the game's particle effects fly."},
};

struct Option {
    std::string value, label;
};

// ---------------------------------------------------------------------------
// The launcher window

class Launcher {
public:
    Launcher(SDL_Window* w, SDL_Renderer* r, bool screenshot)
        : win_(w), ren_(r), g_(r), text_(r), screenshot_(screenshot) {
        settings_ = load_settings();
        game_ = Game::Azkaban;
        refresh_data();
        emblem_ = make_texture(r, art::rabbit_icon(160, false));
        // Painted at a 16:9 size big enough for the window; scaled to fit.
        art_ = std::make_unique<ArtJob>(screenshot ? 1024 : 1920, screenshot ? 576 : 1080, screenshot);
        pointer_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
        arrow_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    }
    ~Launcher() {
        for (auto* t : backdrop_)
            if (t) SDL_DestroyTexture(t);
        if (emblem_) SDL_DestroyTexture(emblem_);
        if (pointer_) SDL_DestroyCursor(pointer_);
        if (arrow_) SDL_DestroyCursor(arrow_);
    }

    void set_view(Game g, Tab t) {
        game_ = g;
        tab_ = t;
        if (t == Tab::Logs) load_log_file();
    }

    // For tests: starts `lapifors version` the way Play starts the game and
    // checks that its output reaches the log.
    bool check_run(std::string& report) {
        std::string error;
        if (!run_.start(executable_path(), {"version"}, error)) {
            report = "could not start: " + error;
            return false;
        }
        int code = -1;
        for (int i = 0; i < 1000 && !run_.take_exit(code); ++i) SDL_Delay(10);
        const auto lines = run_.lines();
        bool seen = false;
        for (const auto& l : lines) {
            report += l + "\n";
            if (l.rfind("lapifors ", 0) == 0) seen = true;
        }
        std::ifstream in(run_.log_path());
        std::string first;
        std::getline(in, first);
        report += "log file: " + path_to_utf8(run_.log_path()) + " starts \"" + first + "\"\n";
        return code == 0 && seen && first.rfind("lapifors ", 0) == 0;
    }
    // For tests and screenshots: import synchronously.
    bool import_now(const fs::path& src, std::string& error) {
        ImportOptions o;
        o.source = src;
        o.dest = game_dir();
        o.force = true;
        auto rep = import_game(o, [](std::string_view) {}, error);
        refresh_data();
        return rep.has_value();
    }

    bool handle(const SDL_Event& ev) {
        switch (ev.type) {
            case SDL_EVENT_QUIT: return false;
            case SDL_EVENT_MOUSE_MOTION: ui_.mx = ev.motion.x, ui_.my = ev.motion.y; break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (ev.button.button == SDL_BUTTON_LEFT) ui_.down = ui_.pressed = true;
                ui_.mx = ev.button.x, ui_.my = ev.button.y;
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (ev.button.button == SDL_BUTTON_LEFT) ui_.down = false, ui_.released = true;
                ui_.mx = ev.button.x, ui_.my = ev.button.y;
                break;
            case SDL_EVENT_MOUSE_WHEEL: ui_.wheel += ev.wheel.y; break;
            case SDL_EVENT_WINDOW_MOUSE_LEAVE: ui_.mx = ui_.my = -1e9f; break;
            case SDL_EVENT_DROP_BEGIN: drag_over_ = true; break;
            case SDL_EVENT_DROP_POSITION: drag_over_ = true, ui_.mx = ev.drop.x, ui_.my = ev.drop.y; break;
            case SDL_EVENT_DROP_FILE:
                if (ev.drop.data) dropped_.push_back(path_from_utf8(ev.drop.data));
                break;
            case SDL_EVENT_DROP_COMPLETE:
                drag_over_ = false;
                take_drop();
                break;
            case SDL_EVENT_KEY_DOWN:
                if (ev.key.key == SDLK_ESCAPE) popup_.reset();
                if ((ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER) && !ev.key.repeat && tab_ == Tab::Overview &&
                    game_ == Game::Azkaban && data_.present && !run_.running())
                    play();
                break;
            default: break;
        }
        return true;
    }

    // Background work: the import, the game's exit, file dialogs. Runs even
    // while the window is minimised (so it comes back when the game closes).
    void poll() { poll_background(); }

    void frame(float dt) {
        ui_.dt = dt;
        time_ += dt;
        poll_background();

        int ww = 0, wh = 0, pw = 0, ph = 0;
        if (win_) {
            SDL_GetWindowSize(win_, &ww, &wh);
            SDL_GetWindowSizeInPixels(win_, &pw, &ph);
        } else {  // drawing to an image
            SDL_GetCurrentRenderOutputSize(ren_, &pw, &ph);
            ww = pw, wh = ph;
        }
        const float density = ww > 0 ? static_cast<float>(pw) / static_cast<float>(ww) : 1;
        SDL_SetRenderScale(ren_, density, density);
        text_.set_density(density);
        W_ = static_cast<float>(ww), H_ = static_cast<float>(wh);

        SDL_SetRenderDrawColorFloat(ren_, kInk.r, kInk.g, kInk.b, 1);
        SDL_RenderClear(ren_);
        ui_.pointer = false;
        ui_.blocked = popup_.has_value();

        draw_main();
        draw_rail();
        if (popup_) {
            ui_.blocked = false;
            draw_popup();
        }
        draw_toast();

        if (!screenshot_) SDL_SetCursor(ui_.pointer ? pointer_ : arrow_);
        if (ui_.released) ui_.active.clear();
        ui_.pressed = ui_.released = false;
        ui_.wheel = 0;
    }

    bool animating() {
        // The Play button's glow pulses while the launcher is in front.
        const bool play_shown = tab_ == Tab::Overview && game_ == Game::Azkaban && data_.present && !run_.running() &&
                                win_ && (SDL_GetWindowFlags(win_) & SDL_WINDOW_INPUT_FOCUS);
        return job_.busy() || verify_.running() || drag_over_ || time_ - last_input_ < 1.5f || !art_done_ ||
               toast_until_ > time_ || play_shown || (run_.running() && tab_ == Tab::Logs);
    }
    void touched() { last_input_ = time_; }

private:
    // ---- state ----

    void refresh_data() {
        data_ = read_import_info();
        saves_ = list_saves();
        maps_ = list_maps();
    }

    void poll_background() {
        if (!art_done_) {
            bool all = true;
            for (int i = 0; i < 3; ++i) {
                if (!backdrop_[i]) {
                    if (auto img = art_->take(i)) backdrop_[i] = make_texture(ren_, *img);
                }
                all = all && backdrop_[i];
            }
            art_done_ = all;
        }
        const auto v = job_.view();
        if (v.phase == ImportJob::Phase::Choose && v.report.languages_available.size() <= 1 &&
            last_phase_ != ImportJob::Phase::Choose) {
            // One language (or an installed copy, which has the one it was installed with): no question to ask.
            job_.start(v.report.languages_available.empty() ? "en" : v.report.languages_available[0]);
        }
        if (v.phase == ImportJob::Phase::Done && last_phase_ != ImportJob::Phase::Done) {
            refresh_data();
            settings_.last_source = path_to_utf8(job_.source());
            save_settings(settings_);
            toast("Prisoner of Azkaban is ready to play");
            reimport_ = false;
        }
        last_phase_ = v.phase;
        int code = 0;
        if (run_.take_exit(code)) {
            if (minimized_for_game_ && win_) {
                SDL_RestoreWindow(win_);
                SDL_RaiseWindow(win_);
                minimized_for_game_ = false;
            }
            refresh_data();
            if (code != 0 && !stopped_by_user_) crashed_ = true;
            stopped_by_user_ = false;
        }
        std::lock_guard lock(dialog_m_);
        if (!dialog_pick_.empty()) {
            dropped_ = {dialog_pick_};
            dialog_pick_.clear();
            take_drop();
        }
    }

    void take_drop() {
        if (dropped_.empty()) return;
        // A .cue next to its .bin: either does; prefer the .cue.
        fs::path pick = dropped_.front();
        for (const auto& p : dropped_)
            if (ends_with_icase(path_to_utf8(p), ".cue")) pick = p;
        dropped_.clear();
        if (game_ != Game::Azkaban) game_ = Game::Azkaban;
        if (run_.running()) {
            toast("Close the game before importing");
            return;
        }
        reimport_ = true;
        tab_ = Tab::Overview;
        job_.probe(pick);
    }

    void play() {
        const fs::path exe = executable_path();
        std::string error;
        settings_.last_played = now_text();
        settings_.last_game = "hp3";
        save_settings(settings_);
        crashed_ = false;
        if (!run_.start(exe, run_arguments(settings_), error)) {
            toast("Could not start the game: " + error);
            return;
        }
        if (settings_.minimize_on_play && win_) {
            SDL_MinimizeWindow(win_);
            minimized_for_game_ = true;
        }
    }

    void toast(const std::string& s) {
        toast_ = s;
        toast_until_ = time_ + 3.5f;
    }

    static void SDLCALL on_dialog(void* self, const char* const* files, int) {
        auto* l = static_cast<Launcher*>(self);
        if (!files || !files[0]) return;
        std::lock_guard lock(l->dialog_m_);
        l->dialog_pick_ = path_from_utf8(files[0]);
    }
    void browse_file() {
        static const SDL_DialogFileFilter filters[] = {{"Disc images", "cue;bin;iso"}, {"All files", "*"}};
        SDL_ShowOpenFileDialog(on_dialog, this, win_, filters, 2, nullptr, false);
    }
    void browse_folder() { SDL_ShowOpenFolderDialog(on_dialog, this, win_, nullptr, false); }

    void open(const fs::path& p) {
        std::error_code ec;
        fs::create_directories(p, ec);
        SDL_OpenURL(file_url(p).c_str());
    }

    bool confirm(const char* title, const char* message, const char* yes) {
        const SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"},
            {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, yes},
        };
        const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, win_, title, message, 2, buttons, nullptr};
        int which = 0;
        return SDL_ShowMessageBox(&box, &which) && which == 1;
    }

    // ---- widgets ----

    enum class Style { Primary, Secondary, Danger, Ghost };

    bool button(const std::string& id, SDL_FRect r, std::string_view label, Style style = Style::Secondary, bool enabled = true) {
        const bool clicked = ui_.click(id, r, enabled);
        const float h = ui_.ease(id + "#h", ui_.hover(r) && enabled ? 1.0f : 0.0f);
        const bool held = ui_.active == id && ui_.down && ui_.hover(r);
        if (held) r = inset(r, 1);
        const float rad = 6;
        Col fg = kText;
        switch (style) {
            case Style::Primary:
                g_.rrect(r, rad, lerp(kGoldHi, rgb(0xFFF4D0), h).alpha(enabled ? 1 : 0.35f), lerp(kGoldLo, kGold, h).alpha(enabled ? 1 : 0.35f));
                fg = rgb(0x1A1230);
                break;
            case Style::Secondary:
                g_.rrect(r, rad, lerp(kGlassHi, rgb(0x2A2E66, 0.9f), h));
                g_.rrect_line(r, rad, 1, lerp(kLine, kGold.alpha(0.6f), h));
                fg = enabled ? kText : kDim;
                break;
            case Style::Danger:
                g_.rrect(r, rad, lerp(rgb(0x3A1420, 0.8f), rgb(0x5A1A2A, 0.9f), h));
                g_.rrect_line(r, rad, 1, kBad.alpha(0.35f + 0.3f * h));
                fg = rgb(0xFFC2BC);
                break;
            case Style::Ghost:
                if (h > 0.01f) g_.rrect(r, rad, rgb(0xFFFFFF, 0.06f * h));
                fg = lerp(kMuted, kText, h);
                break;
        }
        const float size = 14;
        const float tw = text_.width(FontId::Bold, size, label, 0.04f);
        const float lh = text_.line_height(FontId::Bold, size);
        text_.draw(FontId::Bold, size, r.x + (r.w - tw) / 2, r.y + (r.h - lh) / 2, label, fg, 0.04f);
        return clicked;
    }

    void toggle(const std::string& id, float x, float y, bool& value) {
        const SDL_FRect r{x, y, 46, 26};
        if (ui_.click(id, inset(r, -4))) {
            value = !value;
            save_settings(settings_);
        }
        const float t = ui_.ease(id, value ? 1.0f : 0.0f, 16);
        g_.rrect(r, 13, lerp(rgb(0x262A55), kGold, t), lerp(rgb(0x1C1F44), kGoldLo, t));
        g_.rrect_line(r, 13, 1, lerp(rgb(0x3A3F78), kGoldHi.alpha(0.7f), t));
        g_.circle(x + 13 + t * 20, y + 13, 10, lerp(kMuted, rgb(0xFFFDF5), t));
    }

    void segmented(const std::string& id, SDL_FRect r, const std::vector<Option>& opts, std::string& value) {
        g_.rrect(r, 7, rgb(0x0A0C26, 0.9f));
        g_.rrect_line(r, 7, 1, kLine);
        const float w = r.w / static_cast<float>(opts.size());
        int sel = 0;
        for (std::size_t i = 0; i < opts.size(); ++i)
            if (opts[i].value == value) sel = static_cast<int>(i);
        const float x = ui_.ease(id + "#x", r.x + w * static_cast<float>(sel), 18);
        g_.rrect({x + 3, r.y + 3, w - 6, r.h - 6}, 5, kGoldHi.alpha(0.95f), kGold.alpha(0.95f));
        for (std::size_t i = 0; i < opts.size(); ++i) {
            const SDL_FRect cell{r.x + w * static_cast<float>(i), r.y, w, r.h};
            if (ui_.click(id + std::to_string(i), cell)) {
                value = opts[i].value;
                save_settings(settings_);
            }
            const bool on = static_cast<int>(i) == sel;
            const float tw = text_.width(FontId::Bold, 13, opts[i].label);
            text_.draw(FontId::Bold, 13, cell.x + (cell.w - tw) / 2, cell.y + (cell.h - text_.line_height(FontId::Bold, 13)) / 2,
                       opts[i].label, on ? rgb(0x1A1230) : (ui_.hover(cell) ? kText : kMuted));
        }
    }

    void dropdown(const std::string& id, SDL_FRect r, std::vector<Option> opts, std::string* value) {
        const bool open = popup_ && popup_->id == id;
        if (ui_.click(id, r)) {
            if (open) popup_.reset();
            else popup_ = Popup{id, r, std::move(opts), value, 0};
            return;
        }
        const float h = ui_.ease(id + "#h", ui_.hover(r) || open ? 1.0f : 0.0f);
        g_.rrect(r, 7, lerp(rgb(0x0A0C26, 0.9f), rgb(0x161A44, 0.95f), h));
        g_.rrect_line(r, 7, 1, lerp(kLine, kGold.alpha(0.6f), open ? 1.0f : h));
        std::string label = *value;
        const auto& list = open ? popup_->options : opts;
        for (const auto& o : list)
            if (o.value == *value) label = o.label;
        label = text_.elide(FontId::Body, 14, label, r.w - 44);
        text_.draw(FontId::Body, 14, r.x + 14, r.y + (r.h - text_.line_height(FontId::Body, 14)) / 2, label, kText);
        // Chevron.
        const float cx = r.x + r.w - 20, cy = r.y + r.h / 2;
        g_.line({cx - 5, cy - 2}, {cx, cy + 3}, 1.8f, kGold);
        g_.line({cx, cy + 3}, {cx + 5, cy - 2}, 1.8f, kGold);
    }

    void draw_popup() {
        Popup& p = *popup_;
        const float row = 34;
        const float max_h = std::min(320.0f, H_ - (p.anchor.y + p.anchor.h + 6) - 16);
        const float full = row * static_cast<float>(p.options.size());
        const float h = std::max(row * 3, std::min(full, max_h));
        SDL_FRect r{p.anchor.x, p.anchor.y + p.anchor.h + 6, p.anchor.w, h + 12};
        if (r.y + r.h > H_ - 8) r.y = p.anchor.y - r.h - 6;
        g_.shadow(r, 8, 18, 0.9f);
        g_.rrect(r, 8, rgb(0x14173C, 0.98f), rgb(0x0E1030, 0.98f));
        g_.rrect_line(r, 8, 1, kGold.alpha(0.35f));
        if (inside(r, ui_.mx, ui_.my)) p.scroll = std::clamp(p.scroll - ui_.wheel * 40, 0.0f, std::max(0.0f, full - h));
        const SDL_FRect body{r.x, r.y + 6, r.w, h};
        g_.clip(&body);
        for (std::size_t i = 0; i < p.options.size(); ++i) {
            const SDL_FRect cell{r.x + 6, body.y + static_cast<float>(i) * row - p.scroll, r.w - 12, row};
            if (cell.y + cell.h < body.y || cell.y > body.y + body.h) continue;
            const bool hov = inside(cell, ui_.mx, ui_.my) && inside(body, ui_.mx, ui_.my);
            const bool sel = p.options[i].value == *p.target;
            if (hov) g_.rrect(cell, 5, rgb(0xFFFFFF, 0.07f));
            if (sel) g_.rrect({cell.x + 2, cell.y + 9, 3, row - 18}, 1.5f, kGold);
            text_.draw(FontId::Body, 14, cell.x + 14, cell.y + (row - text_.line_height(FontId::Body, 14)) / 2,
                       text_.elide(FontId::Body, 14, p.options[i].label, cell.w - 24), sel ? kGoldHi : kText);
            if (hov) ui_.pointer = true;
            if (hov && ui_.released) {
                *p.target = p.options[i].value;
                save_settings(settings_);
                popup_.reset();
                g_.clip(nullptr);
                return;
            }
        }
        g_.clip(nullptr);
        if (full > h) {  // scroll bar
            const float bh = h * h / full;
            const float by = body.y + (h - bh) * (p.scroll / (full - h));
            g_.rrect({r.x + r.w - 6, by, 3, bh}, 1.5f, kMuted.alpha(0.5f));
        }
        if (ui_.released && !inside(r, ui_.mx, ui_.my) && ui_.active != p.id) popup_.reset();
    }

    void draw_toast() {
        if (toast_until_ <= time_) return;
        const float t = std::min({1.0f, (toast_until_ - time_) * 3, (time_ - (toast_until_ - 3.5f)) * 5});
        const float tw = text_.width(FontId::Bold, 14, toast_);
        const SDL_FRect r{88 + (W_ - 88 - tw - 48) / 2, H_ - 64 + (1 - t) * 12, tw + 48, 40};
        g_.shadow(r, 20, 14, t);
        g_.rrect(r, 20, rgb(0x1E2252, 0.96f * t), rgb(0x161940, 0.96f * t));
        g_.rrect_line(r, 20, 1, kGold.alpha(0.5f * t));
        text_.draw(FontId::Bold, 14, r.x + 24, r.y + (r.h - text_.line_height(FontId::Bold, 14)) / 2, toast_, kText.alpha(t));
    }

    // ---- icons, drawn ----

    void gear(float cx, float cy, float r, Col c) {
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * 3.14159265f / 4;
            g_.line({cx + std::cos(a) * r * 0.55f, cy + std::sin(a) * r * 0.55f}, {cx + std::cos(a) * r, cy + std::sin(a) * r}, r * 0.38f, c);
        }
        g_.ring(cx, cy, r * 0.62f, r * 0.3f, c);
    }
    void folder(float x, float y, float s, Col c) {
        g_.rrect({x, y + s * 0.12f, s * 0.45f, s * 0.2f}, s * 0.06f, c);
        g_.rrect({x, y + s * 0.22f, s, s * 0.68f}, s * 0.08f, c);
    }
    void disc(float cx, float cy, float r, float spin) {
        g_.circle(cx, cy, r, rgb(0xC9CCE8, 0.9f));
        // A sheen that turns.
        for (int i = 0; i < 2; ++i) {
            const float a = spin + static_cast<float>(i) * 3.14159265f;
            g_.tri({cx, cy}, {cx + std::cos(a) * r, cy + std::sin(a) * r}, {cx + std::cos(a + 0.5f) * r, cy + std::sin(a + 0.5f) * r},
                   rgb(0xFFFFFF, 0.55f));
        }
        g_.ring(cx, cy, r, 1.5f, rgb(0xFFFFFF, 0.7f));
        g_.circle(cx, cy, r * 0.3f, rgb(0x8E92BE));
        g_.circle(cx, cy, r * 0.12f, kInk);
    }
    void check(float x, float y, float s, Col c) {
        g_.line({x, y + s * 0.55f}, {x + s * 0.38f, y + s * 0.9f}, s * 0.16f, c);
        g_.line({x + s * 0.36f, y + s * 0.9f}, {x + s, y + s * 0.15f}, s * 0.16f, c);
    }
    void spinner(float cx, float cy, float r, Col c) {
        for (int i = 0; i < 10; ++i) {
            const float a = time_ * 5 + static_cast<float>(i) * 0.33f;
            g_.circle(cx + std::cos(a) * r, cy + std::sin(a) * r, 1.2f + static_cast<float>(i) * 0.18f, c.alpha(static_cast<float>(i + 1) / 10));
        }
    }

    // ---- the left rail: the games ----

    void draw_rail() {
        const float w = 88;
        g_.rect({0, 0, w, H_}, kRail);
        g_.vgrad({w - 1, 0, 1, H_}, kLine.alpha(0.2f), kLine);
        g_.image(emblem_, {16, 16, 56, 56});

        // Series order, top to bottom.
        const Game order[] = {Game::Stone, Game::Chamber, Game::Azkaban};
        float y = 108;
        for (Game gm : order) {
            const GameInfo& gi = info(gm);
            const SDL_FRect tile{16, y, 56, 56};
            const std::string id = std::string("rail") + gi.numeral;
            if (ui_.click(id, tile)) {
                game_ = gm;
                if (!gi.available) tab_ = Tab::Overview;
                popup_.reset();
            }
            const bool sel = game_ == gm;
            const float h = ui_.ease(id + "#h", ui_.hover(tile) || sel ? 1.0f : 0.0f);
            const float s = ui_.ease(id + "#s", sel ? 1.0f : 0.0f);
            g_.rrect(inset(tile, -2), 12, kGold.alpha(0.0f + 0.9f * s));
            g_.clip(&tile);
            if (SDL_Texture* t = backdrop_[static_cast<int>(gi.scene)]) g_.cover(t, tile, 0.55f + 0.45f * h, 0.62f);
            else g_.rrect(tile, 10, rgb(0x1A1D44));
            g_.vgrad({tile.x, tile.y + 20, tile.w, 36}, rgb(0x000000, 0), rgb(0x000000, 0.7f));
            g_.clip(nullptr);
            g_.rrect_line(tile, 10, 1, kGold.alpha(0.15f + 0.35f * h));
            const float nw = text_.width(FontId::Title, 17, gi.numeral);
            text_.draw(FontId::Title, 17, tile.x + (tile.w - nw) / 2, tile.y + 30, gi.numeral, gi.available ? kGoldHi : kMuted);
            if (!gi.available) {
                // A small padlock.
                g_.rrect({tile.x + 41, tile.y + 9, 9, 7}, 1.5f, kMuted);
                g_.ring(tile.x + 45.5f, tile.y + 8.5f, 3.2f, 1.4f, kMuted);
            }
            if (ui_.hover(tile)) tooltip(gi.title, tile.x + tile.w + 12, tile.y + tile.h / 2);
            y += 72;
        }

        const std::string v = std::string("v") + kVersion;
        const float vw = text_.width(FontId::Body, 12, v);
        text_.draw(FontId::Body, 12, (w - vw) / 2, H_ - 30, v, kDim);
    }

    void tooltip(std::string_view s, float x, float cy) {
        pending_tooltip_ = {std::string(s), x, cy};
    }
    void draw_tooltip() {
        if (!pending_tooltip_) return;
        auto [s, x, cy] = *pending_tooltip_;
        pending_tooltip_.reset();
        const float tw = text_.width(FontId::Bold, 13, s);
        const SDL_FRect r{x, cy - 16, tw + 24, 32};
        g_.shadow(r, 6, 10, 0.8f);
        g_.rrect(r, 6, rgb(0x1B1F4C, 0.98f));
        g_.rrect_line(r, 6, 1, kGold.alpha(0.4f));
        text_.draw(FontId::Bold, 13, r.x + 12, r.y + (32 - text_.line_height(FontId::Bold, 13)) / 2, s, kText);
    }

    // ---- the main area ----

    void draw_main() {
        const SDL_FRect area{88, 0, W_ - 88, H_};
        const GameInfo& gi = info(game_);
        // Backdrop, fading in when painted.
        SDL_Texture* bg = backdrop_[static_cast<int>(gi.scene)];
        const std::string fade_id = std::string("bg") + gi.numeral;
        const float fade = ui_.ease(fade_id, bg ? 1.0f : 0.0f, 3);
        g_.vgrad(area, rgb(0x0B0E2A), kInk);
        if (bg) g_.cover(bg, area, fade, 0.7f);
        // Darker behind the panels on tabs other than the overview.
        const float dim = ui_.ease("dim", tab_ == Tab::Overview ? 0.0f : 1.0f, 10);
        if (dim > 0.01f) g_.rect(area, rgb(0x05061A, 0.62f * dim));

        draw_topbar(area);
        const SDL_FRect body{area.x + 40, 84, area.w - 80, H_ - 84 - 32};
        if (!gi.available) draw_placeholder(body);
        else if (tab_ == Tab::Overview) draw_overview(body);
        else if (tab_ == Tab::Settings) draw_settings(body);
        else if (tab_ == Tab::Files) draw_files(body);
        else draw_logs(body);
        draw_tooltip();
    }

    void draw_topbar(SDL_FRect area) {
        g_.vgrad({area.x, 0, area.w, 110}, rgb(0x04051A, 0.85f), rgb(0x04051A, 0));
        const GameInfo& gi = info(game_);
        float x = area.x + 40;
        const float y = 26;
        text_.draw(FontId::Title, 15, x, y + 2, "LAPIFORS", kGold, 0.18f);
        x += text_.width(FontId::Title, 15, "LAPIFORS", 0.18f) + 18;
        g_.rect({x, y + 2, 1, 18}, kLine);
        x += 18;
        if (!gi.available) {
            text_.draw(FontId::Bold, 13, x, y + 3, "OVERVIEW", kText, 0.12f);
            g_.rrect({x, y + 30, text_.width(FontId::Bold, 13, "OVERVIEW", 0.12f), 2}, 1, kGold);
        } else {
            const std::pair<Tab, const char*> tabs[] = {
                {Tab::Overview, "OVERVIEW"}, {Tab::Settings, "SETTINGS"}, {Tab::Files, "GAME FILES"}, {Tab::Logs, "LOGS"}};
            for (const auto& [t, name] : tabs) {
                const float tw = text_.width(FontId::Bold, 13, name, 0.12f);
                const SDL_FRect hit{x - 10, y - 8, tw + 20, 40};
                if (ui_.click(std::string("tab") + name, hit)) {
                    tab_ = t;
                    popup_.reset();
                    if (t == Tab::Logs) load_log_file();
                    if (t == Tab::Files || t == Tab::Settings) refresh_data();
                }
                const bool on = tab_ == t;
                const float h = ui_.ease(std::string("tab#") + name, on ? 1.0f : ui_.hover(hit) ? 0.5f : 0.0f);
                text_.draw(FontId::Bold, 13, x, y + 3, name, lerp(kMuted, on ? kGoldHi : kText, h), 0.12f);
                const float uw = tw * ui_.ease(std::string("tabu#") + name, on ? 1.0f : 0.0f, 16);
                if (uw > 0.5f) g_.rrect({x + (tw - uw) / 2, y + 30, uw, 2}, 1, kGold);
                x += tw + 32;
            }
        }
        // Status on the right.
        std::string status;
        Col dot = kDim;
        if (!gi.available) status = "Coming later";
        else if (run_.running()) status = "Playing", dot = kGood;
        else if (job_.busy()) status = "Preparing", dot = kGold;
        else if (data_.present) status = "Ready to play", dot = kGood;
        else status = "Not set up", dot = kGold;
        const float sw = text_.width(FontId::Bold, 13, status);
        const float sx = area.x + area.w - 40 - sw;
        const float pulse = run_.running() || job_.busy() ? 0.5f + 0.5f * std::sin(time_ * 4) : 1.0f;
        g_.circle(sx - 14, y + 10, 4, dot.alpha(0.4f + 0.6f * pulse));
        text_.draw(FontId::Bold, 13, sx, y + 3, status, kText);
    }

    void draw_title_block(float x, float bottom, const GameInfo& gi) {
        // Kicker, the big title, and a line under it.
        const float ts = std::clamp(W_ / 22, 38.0f, 62.0f);
        const float th = text_.line_height(FontId::Title, ts);
        const float y = bottom - th - 50;
        text_.draw(FontId::Bold, 13, x + 2, y - 22, gi.kicker, kGold, 0.22f);
        // A faint shadow for legibility over the art.
        text_.draw(FontId::Title, ts, x + 2, y + 3, gi.title, rgb(0x000000, 0.5f));
        text_.draw(FontId::Title, ts, x, y, gi.title, kText);
        std::string sub = gi.year;
        sub += gi.available ? "  \xC2\xB7  Running natively with Lapifors" : "  \xC2\xB7  Coming later";
        text_.draw(FontId::Body, 15, x + 2, y + th + 4, sub, kMuted);
    }

    void draw_overview(SDL_FRect body) {
        const GameInfo& gi = info(game_);
        const float side_w = W_ >= 1100 ? 330.0f : 0.0f;
        const auto jv = job_.view();
        const bool setting_up = !data_.present || reimport_ || jv.phase == ImportJob::Phase::Probing ||
                                jv.phase == ImportJob::Phase::Choose || jv.phase == ImportJob::Phase::Importing ||
                                jv.phase == ImportJob::Phase::Failed;

        if (side_w > 0) draw_side_panel({body.x + body.w - side_w, body.y + 8, side_w, body.h - 8});

        const float left_w = body.w - side_w - (side_w > 0 ? 40 : 0);
        if (setting_up) {
            const float pw = std::min(620.0f, left_w);
            const float ph = 330;
            const SDL_FRect panel{body.x, std::max(body.y + 8, body.y + (body.h - ph) * 0.42f), pw, ph};
            draw_setup(panel, jv);
            return;
        }

        draw_title_block(body.x, body.y + body.h - 96, gi);
        // Play.
        const SDL_FRect play{body.x, body.y + body.h - 76, 250, 66};
        draw_play_button(play);
        float x = play.x + play.w + 16;
        const SDL_FRect cog{x, play.y + 9, 48, 48};
        if (ui_.click("cog", cog)) tab_ = Tab::Settings;
        const float h = ui_.ease("cog#h", ui_.hover(cog) ? 1.0f : 0.0f);
        g_.rrect(cog, 24, lerp(rgb(0x0E1030, 0.7f), rgb(0x22265A, 0.85f), h));
        g_.rrect_line(cog, 24, 1, lerp(kLine, kGold.alpha(0.7f), h));
        gear(cog.x + 24, cog.y + 24, 11, lerp(kMuted, kGoldHi, h));
        x += 64;
        // What Play will do, in a line.
        std::string mode = settings_.display == "window"       ? "Window"
                           : settings_.display == "fullscreen" ? "Full screen"
                                                               : "Window mode from the game";
        if (!settings_.resolution.empty()) {
            std::string res = settings_.resolution;
            std::replace(res.begin(), res.end(), 'x', ' ');
            const auto sp = res.find(' ');
            if (sp != std::string::npos) res = res.substr(0, sp) + " \xC3\x97 " + res.substr(sp + 1);
            mode += "  \xC2\xB7  " + res;
        }
        std::string extra;
        if (settings_.debug_console) extra += "Developer console";
        if (settings_.skip_cutscenes) extra += std::string(extra.empty() ? "" : ", ") + "skip any cutscene";
        if (settings_.show_collision) extra += std::string(extra.empty() ? "" : ", ") + "collision shapes";
        if (settings_.dev_tools) extra += std::string(extra.empty() ? "" : ", ") + "dev tools (F1)";
        if (!settings_.start_map.empty()) extra += std::string(extra.empty() ? "" : ", ") + "starts at " + settings_.start_map;
        const float avail = body.x + left_w - x;
        text_.draw(FontId::Bold, 14, x, play.y + 14, text_.elide(FontId::Bold, 14, mode, avail), kText);
        text_.draw(FontId::Body, 13, x, play.y + 36, text_.elide(FontId::Body, 13, extra.empty() ? "Press Enter to play" : extra, avail),
                   kMuted);

        if (crashed_) {
            const SDL_FRect banner{body.x, body.y + 8, std::min(560.0f, left_w), 52};
            g_.rrect(banner, 8, rgb(0x3A1420, 0.88f));
            g_.rrect_line(banner, 8, 1, kBad.alpha(0.5f));
            text_.draw(FontId::Bold, 14, banner.x + 18, banner.y + 16, "The game stopped with an error.", rgb(0xFFD0CA));
            if (button("crash-log", {banner.x + banner.w - 196, banner.y + 10, 104, 32}, "View log", Style::Danger)) {
                tab_ = Tab::Logs;
                load_log_file();
                crashed_ = false;
            }
            if (button("crash-x", {banner.x + banner.w - 84, banner.y + 10, 72, 32}, "Dismiss", Style::Ghost)) crashed_ = false;
        }
    }

    void draw_play_button(SDL_FRect r) {
        const bool running = run_.running();
        const bool enabled = !running && data_.present && !job_.busy();
        if (ui_.click("play", r, enabled)) play();
        const float h = ui_.ease("play#h", ui_.hover(r) && enabled ? 1.0f : 0.0f);
        const float glow = enabled ? 0.55f + 0.25f * std::sin(time_ * 2.2f) + 0.3f * h : 0.15f;
        // Glow.
        for (int i = 4; i >= 1; --i) {
            const float k = static_cast<float>(i) * 5;
            g_.rrect({r.x - k, r.y - k, r.w + 2 * k, r.h + 2 * k}, 10 + k, kGold.alpha(0.05f * glow));
        }
        const bool held = ui_.active == "play" && ui_.down && ui_.hover(r);
        const SDL_FRect b = held ? inset(r, 2) : r;
        if (running) {
            g_.rrect(b, 10, rgb(0x2A2E66), rgb(0x1A1D48));
            g_.rrect_line(b, 10, 1.5f, kGold.alpha(0.6f));
        } else {
            g_.rrect(b, 10, lerp(kGoldHi, rgb(0xFFF6DA), h), lerp(kGoldLo, kGold, h * 0.6f));
            g_.rrect_line(b, 10, 1.5f, rgb(0xFFF8E0, 0.7f));
            g_.rrect({b.x + 6, b.y + 4, b.w - 12, b.h * 0.42f}, 8, rgb(0xFFFFFF, 0.16f + 0.1f * h));
        }
        const char* label = running ? "PLAYING" : "PLAY";
        const float size = 26;
        const float tw = text_.width(FontId::Title, size, label, 0.16f);
        const float ch = text_.cap_height(FontId::Title, size);
        const float asc = text_.line_height(FontId::Title, size);
        (void)asc;
        // Centre the capitals: the text's top sits at (cap top) - (ascent - cap).
        const float ty = b.y + (b.h - ch) / 2 - (text_.line_height(FontId::Title, size) * 0.78f - ch);
        text_.draw(FontId::Title, size, b.x + (b.w - tw) / 2, ty, label, running ? kGoldHi : rgb(0x1E1436), 0.16f);
        if (running) {
            if (button("stop", {r.x + r.w + 80, r.y + 17, 90, 32}, "Stop game", Style::Ghost)) {
                if (confirm("Stop the game?", "Unsaved progress will be lost.", "Stop game")) {
                    stopped_by_user_ = true;
                    run_.stop();
                }
            }
        }
    }

    // The status and news column on the overview.
    void draw_side_panel(SDL_FRect r) {
        float y = r.y;
        // Status card.
        {
            const SDL_FRect card{r.x, y, r.w, 150};
            panel(card);
            text_.draw(FontId::Bold, 11, card.x + 20, card.y + 18, "YOUR GAME", kGold, 0.2f);
            float ly = card.y + 44;
            auto row = [&](const char* k, const std::string& v) {
                text_.draw(FontId::Body, 13, card.x + 20, ly, k, kMuted);
                text_.draw(FontId::Bold, 13, card.x + 120, ly, text_.elide(FontId::Bold, 13, v, card.w - 140), kText);
                ly += 24;
            };
            std::string data = "Not imported";
            if (data_.present) {
                data = data_.edition.empty() || data_.edition == "unknown" ? "Imported" : data_.edition + " edition";
                if (data_.bytes) data += "  \xC2\xB7  " + format_bytes(data_.bytes);
            }
            row("Game data", data);
            row("Saved games", saves_.empty() ? "None yet" : std::to_string(saves_.size()) + (saves_.size() == 1 ? " save" : " saves"));
            row("Last played", settings_.last_played.empty() ? "Never" : settings_.last_played);
            row("Lapifors", std::string("Version ") + kVersion);
            y += card.h + 16;
        }
        // News.
        const SDL_FRect card{r.x, y, r.w, r.y + r.h - y};
        if (card.h < 120) return;
        panel(card);
        text_.draw(FontId::Bold, 11, card.x + 20, card.y + 18, "WHAT'S NEW", kGold, 0.2f);
        if (button("releases", {card.x + card.w - 112, card.y + 10, 96, 28}, "All releases", Style::Ghost)) SDL_OpenURL(kReleasesUrl);
        float ny = card.y + 48;
        g_.clip(&card);
        for (const auto& n : kNews) {
            const auto lines = text_.wrap(FontId::Body, 13, n.body, card.w - 40);
            const float need = 22 + static_cast<float>(lines.size()) * 18 + 14;
            if (ny + need > card.y + card.h - 8) break;
            text_.draw(FontId::Bold, 14, card.x + 20, ny, n.title, kText);
            const float dw = text_.width(FontId::Body, 12, n.date);
            text_.draw(FontId::Body, 12, card.x + card.w - 20 - dw, ny + 2, n.date, kDim);
            ny += 22;
            for (const auto& l : lines) {
                text_.draw(FontId::Body, 13, card.x + 20, ny, l, kMuted);
                ny += 18;
            }
            ny += 14;
        }
        g_.clip(nullptr);
    }

    void panel(SDL_FRect r) {
        g_.shadow(r, 10, 16, 0.6f);
        g_.rrect(r, 10, rgb(0x12153A, 0.82f), rgb(0x0B0D2A, 0.86f));
        g_.rrect_line(r, 10, 1, kLine);
    }

    // First run (and re-import): the drop zone and the import's progress.
    void draw_setup(SDL_FRect r, const ImportJob::View& v) {
        panel(r);
        const SDL_FRect zone = inset(r, 14);
        const float hot = ui_.ease("drop", drag_over_ ? 1.0f : 0.0f, 10);
        if (hot > 0.01f) g_.rrect(zone, 10, kGold.alpha(0.08f * hot));
        const bool idle = v.phase == ImportJob::Phase::Idle;
        g_.dashed(zone, 10, 1.5f, 9, 7, idle || hot > 0 ? time_ * 18 * (0.3f + hot) : 0, lerp(kGold.alpha(0.35f), kGoldHi, hot));
        const float cx = zone.x + zone.w / 2;
        float y = zone.y + 30;
        auto centred = [&](FontId f, float size, const std::string& s, Col c, float tracking = 0) {
            const float tw = text_.width(f, size, s, tracking);
            text_.draw(f, size, cx - tw / 2, y, s, c, tracking);
            y += text_.line_height(f, size);
        };
        auto paragraph = [&](const std::string& s, Col c) {
            for (const auto& l : text_.wrap(FontId::Body, 14, s, zone.w - 80)) centred(FontId::Body, 14, l, c);
        };

        switch (v.phase) {
            case ImportJob::Phase::Idle:
            case ImportJob::Phase::Done: {
                disc(cx, y + 30, 30, time_ * (0.6f + hot * 3));
                y += 76;
                centred(FontId::Title, 24, data_.present ? "Import the game again" : "Add your copy of the game", kText);
                y += 6;
                paragraph("Drop your Prisoner of Azkaban disc image (.cue, .bin or .iso), a copy of the disc's files, or an "
                          "installed copy here. Lapifors copies the game's data from it and leaves your files as they are.",
                          kMuted);
                y += 16;
                const float bw = 190, gap = 12;
                const float total = bw * 2 + gap + (data_.present ? 100 + gap : 0);
                float bx = cx - total / 2;
                if (button("pick-file", {bx, y, bw, 40}, "Choose disc image\xE2\x80\xA6", Style::Primary)) browse_file();
                bx += bw + gap;
                if (button("pick-dir", {bx, y, bw, 40}, "Choose folder\xE2\x80\xA6")) browse_folder();
                bx += bw + gap;
                if (data_.present && button("pick-cancel", {bx, y, 100, 40}, "Cancel", Style::Ghost)) reimport_ = false;
                y += 54;
                centred(FontId::Body, 12, "Nothing from the game comes with Lapifors: it plays from your own copy.", kDim);
                break;
            }
            case ImportJob::Phase::Probing: {
                spinner(cx, y + 30, 18, kGold);
                y += 70;
                centred(FontId::Title, 22, "Looking at your copy", kText);
                y += 6;
                centred(FontId::Body, 14, text_.elide(FontId::Body, 14, v.source_name, zone.w - 80), kMuted);
                break;
            }
            case ImportJob::Phase::Choose: {
                y += 10;
                centred(FontId::Title, 22, "Choose the language", kText);
                y += 6;
                paragraph("This is the " + v.report.edition + " edition (" + v.report.source_kind + "). It has the game in " +
                              std::to_string(v.report.languages_available.size()) + " languages.",
                          kMuted);
                y += 20;
                const float bw = 150, gap = 12;
                const float total = bw * static_cast<float>(v.report.languages_available.size()) +
                                    gap * static_cast<float>(v.report.languages_available.size() - 1);
                float bx = cx - total / 2;
                for (const auto& lang : v.report.languages_available) {
                    const char* name = lang == "en" ? "English" : lang == "nl" ? "Nederlands" : lang == "sv" ? "Svenska" : lang.c_str();
                    if (button("lang" + lang, {bx, y, bw, 44}, name, lang == "en" ? Style::Primary : Style::Secondary)) job_.start(lang);
                    bx += bw + gap;
                }
                y += 64;
                if (button("lang-cancel", {cx - 50, y, 100, 34}, "Cancel", Style::Ghost)) {
                    job_.reset();
                    if (data_.present) reimport_ = false;
                }
                break;
            }
            case ImportJob::Phase::Importing: {
                y += 14;
                centred(FontId::Title, 22, "Preparing the game", kText);
                y += 4;
                centred(FontId::Body, 14, text_.elide(FontId::Body, 14, v.step, zone.w - 80), kMuted);
                y += 28;
                const SDL_FRect bar{zone.x + 50, y, zone.w - 100, 10};
                g_.rrect(bar, 5, rgb(0x05061A, 0.8f));
                if (v.pct >= 0) {
                    const float f = ui_.ease("import-pct", static_cast<float>(v.pct) / 100.0f, 6);
                    g_.rrect({bar.x, bar.y, std::max(10.0f, bar.w * f), bar.h}, 5, kGoldHi, kGold);
                } else {
                    const float p = std::fmod(time_ * 0.6f, 1.0f);
                    const float sw = bar.w * 0.25f;
                    SDL_FRect seg{bar.x + (bar.w - sw) * p, bar.y, sw, bar.h};
                    g_.rrect(seg, 5, kGoldHi, kGold);
                }
                y += 30;
                for (const auto& l : v.lines) centred(FontId::Body, 12, text_.elide(FontId::Body, 12, l, zone.w - 80), kDim);
                break;
            }
            case ImportJob::Phase::Failed: {
                y += 10;
                g_.circle(cx, y + 18, 18, kBad.alpha(0.2f));
                g_.line({cx - 7, y + 11}, {cx + 7, y + 25}, 3, kBad);
                g_.line({cx + 7, y + 11}, {cx - 7, y + 25}, 3, kBad);
                y += 50;
                centred(FontId::Title, 22, "That didn't work", kText);
                y += 6;
                paragraph(v.error, kMuted);
                y += 18;
                if (button("retry", {cx - 100, y, 200, 40}, "Try another copy", Style::Primary)) job_.reset();
                break;
            }
        }
        if (v.phase == ImportJob::Phase::Done && !reimport_) job_.reset();
    }

    void draw_placeholder(SDL_FRect body) {
        const GameInfo& gi = info(game_);
        draw_title_block(body.x, body.y + body.h - 150, gi);
        const SDL_FRect r{body.x, body.y + body.h - 136, std::min(560.0f, body.w), 66};
        // A disabled play button and a note.
        g_.rrect({r.x, r.y, 250, 66}, 10, rgb(0x1A1D44, 0.85f));
        g_.rrect_line({r.x, r.y, 250, 66}, 10, 1, kLine);
        const float tw = text_.width(FontId::Title, 20, "COMING LATER", 0.12f);
        text_.draw(FontId::Title, 20, r.x + (250 - tw) / 2, r.y + 20, "COMING LATER", kMuted, 0.12f);
        float y = r.y + 84;
        for (const auto& l : text_.wrap(FontId::Body, 14,
                                        std::string("The first two PC games run on an older version of the Unreal engine than "
                                                    "Prisoner of Azkaban. Lapifors will add ") +
                                            gi.title + " once Prisoner of Azkaban is complete.",
                                        std::min(620.0f, body.w))) {
            text_.draw(FontId::Body, 14, body.x + 2, y, l, kMuted);
            y += 20;
        }
    }

    // ---- settings ----

    void section(float x, float& y, const char* name) {
        text_.draw(FontId::Bold, 11, x, y, name, kGold, 0.22f);
        y += 30;
    }
    // A setting's name and description on the left; the control goes at `cx`.
    float label(float x, float y, float w, const char* name, const char* desc) {
        text_.draw(FontId::Bold, 15, x, y, name, kText);
        float ly = y + 22;
        if (desc) {
            for (const auto& l : text_.wrap(FontId::Body, 13, desc, w)) {
                text_.draw(FontId::Body, 13, x, ly, l, kMuted);
                ly += 18;
            }
        }
        return ly - y;
    }

    void draw_settings(SDL_FRect body) {
        const float col_w = std::min(760.0f, body.w - (body.w > 1080 ? 360 : 0));
        const SDL_FRect card{body.x, body.y + 8, col_w, body.h - 8};
        panel(card);
        const SDL_FRect view = inset(card, 1);
        const float content_h = settings_h_;
        if (inside(view, ui_.mx, ui_.my) && !ui_.blocked)
            settings_scroll_ = std::clamp(settings_scroll_ - ui_.wheel * 50, 0.0f, std::max(0.0f, content_h - view.h));
        const float scroll = ui_.ease("settings-scroll", settings_scroll_, 18);
        g_.clip(&view);
        const float x = card.x + 32, w = card.w - 64, cx = card.x + card.w - 32;
        float y = card.y + 28 - scroll;
        const float y0 = y;
        const float desc_w = w - 300;

        section(x, y, "DISPLAY");
        label(x, y, desc_w, "Window mode", "How the game opens. \"As in game\" follows the game's own Video options.");
        segmented("display", {cx - 300, y + 2, 300, 36},
                  {{"game", "As in game"}, {"window", "Window"}, {"fullscreen", "Full screen"}}, settings_.display);
        y += 70;
        label(x, y, desc_w, "Resolution", "The size the game lays itself out at. The window scales it to fit.");
        {
            std::vector<Option> res{{"", "Game's own setting"}};
            for (const char* s : {"640x480", "800x600", "1024x768", "1280x720", "1280x960", "1600x900", "1600x1200", "1920x1080", "2560x1440"}) {
                std::string l = s;
                l.replace(l.find('x'), 1, " \xC3\x97 ");
                res.push_back({s, l});
            }
            dropdown("resolution", {cx - 300, y + 2, 300, 36}, res, &settings_.resolution);
        }
        y += 76;

        section(x, y, "GAMEPLAY");
        y += label(x, y, desc_w, "Skip any cutscene",
                   "Enter skips every cutscene, including ones the game normally makes you watch, like the train intro.");
        toggle("skip", cx - 46, y - 44, settings_.skip_cutscenes);
        y += 26;

        section(x, y, "DEVELOPER");
        y += label(x, y, desc_w, "Dev tools menu",
                   "Press F1 (or `) in the game for a menu: go to any level, teleport, skip a cutscene, god mode, noclip, game speed, frame rate.");
        toggle("devtools", cx - 46, y - 44, settings_.dev_tools);
        y += 18;
        y += label(x, y, desc_w, "Developer console", "Press Tab in the game to open its own console. No game file is changed.");
        toggle("console", cx - 46, y - 44, settings_.debug_console);
        y += 18;
        y += label(x, y, desc_w, "Show collision shapes",
                   "Draws characters as their collision cylinders: green for Harry, orange for others, blue rings for triggers.");
        toggle("collision", cx - 46, y - 44, settings_.show_collision);
        y += 18;
        label(x, y, desc_w, "Start at map", "Skip the intro and menus and start on a level.");
        {
            std::vector<Option> maps{{"", "The intro and main menu"}};
            for (const auto& m : maps_) maps.push_back({m, m});
            dropdown("map", {cx - 300, y + 2, 300, 36}, maps, &settings_.start_map);
        }
        y += 76;

        section(x, y, "LAUNCHER");
        label(x, y, desc_w, "When the game starts", "Get the launcher out of the way while you play.");
        {
            std::string v = settings_.minimize_on_play ? "min" : "keep";
            const std::string before = v;
            segmented("onplay", {cx - 300, y + 2, 300, 36}, {{"min", "Minimise"}, {"keep", "Keep open"}}, v);
            if (v != before) {
                settings_.minimize_on_play = v == "min";
                save_settings(settings_);
            }
        }
        y += 70;
        y += label(x, y, desc_w, "Lapifors", (std::string("Version ") + kVersion + ". Free and open source; it never includes game files.").c_str());
        {
            const float bx = cx - 300;
            if (button("github", {bx, y - 44, 144, 34}, "Source code")) SDL_OpenURL(kRepoUrl);
            if (button("updates", {bx + 156, y - 44, 144, 34}, "Check for updates")) SDL_OpenURL(kReleasesUrl);
        }
        y += 24;
        settings_h_ = y - y0 + 28;
        g_.clip(nullptr);
        if (content_h > view.h) {
            const float bh = view.h * view.h / content_h;
            const float by = view.y + (view.h - bh) * (scroll / (content_h - view.h));
            g_.rrect({view.x + view.w - 7, by + 4, 3, bh - 8}, 1.5f, kMuted.alpha(0.4f));
        }

        // The command line, for the curious (and for running it by hand).
        if (body.w > 1080) {
            const SDL_FRect side{card.x + card.w + 32, card.y, body.x + body.w - (card.x + card.w + 32), 210};
            panel(side);
            text_.draw(FontId::Bold, 11, side.x + 20, side.y + 18, "COMMAND", kGold, 0.2f);
            std::string cmd = "lapifors";
            for (const auto& a : run_arguments(settings_)) cmd += " " + a;
            float ly = side.y + 46;
            for (const auto& l : text_.wrap(FontId::Body, 13, cmd, side.w - 40)) {
                text_.draw(FontId::Body, 13, side.x + 20, ly, l, kText);
                ly += 19;
            }
            text_.draw(FontId::Body, 12, side.x + 20, side.y + side.h - 86, "Play runs this. Settings are saved as you change them.", kDim);
            if (button("copy-cmd", {side.x + 20, side.y + side.h - 56, 140, 36}, "Copy command")) {
                const std::string full = "\"" + path_to_utf8(executable_path()) + "\"" + cmd.substr(8);
                SDL_SetClipboardText(full.c_str());
                toast("Command copied");
            }
        }
    }

    // ---- game files ----

    void draw_files(SDL_FRect body) {
        const float col_w = std::min(760.0f, body.w);
        if (!data_.present || reimport_ || job_.busy()) {
            draw_setup({body.x, body.y + 8, std::min(620.0f, col_w), 330}, job_.view());
            return;
        }
        SDL_FRect card{body.x, body.y + 8, col_w, 290};
        panel(card);
        const float x = card.x + 28;
        float y = card.y + 22;
        text_.draw(FontId::Bold, 11, x, y, "GAME DATA", kGold, 0.22f);
        y += 30;
        auto row = [&](const char* k, const std::string& v) {
            text_.draw(FontId::Body, 14, x, y, k, kMuted);
            text_.draw(FontId::Bold, 14, x + 150, y, text_.elide(FontId::Bold, 14, v.empty() ? "\xE2\x80\x94" : v, card.w - 206), kText);
            y += 26;
        };
        std::string edition = data_.edition.empty() ? "Unknown" : data_.edition;
        if (!data_.language.empty()) {
            edition += ", ";
            edition += data_.language == "en" ? "English" : data_.language == "nl" ? "Nederlands" : data_.language == "sv" ? "Svenska" : data_.language;
        }
        row("Edition", edition);
        row("Imported from", data_.source_kind + (settings_.last_source.empty() ? "" : "  \xC2\xB7  " + path_to_utf8(path_from_utf8(settings_.last_source).filename())));
        row("Imported on", data_.imported_on);
        row("Size", data_.files ? format_bytes(data_.bytes) + "  \xC2\xB7  " + std::to_string(data_.files) + " files" : "");
        row("Location", path_to_utf8(game_dir()));
        y += 12;
        float bx = x;
        auto btn = [&](const char* id, const char* text, float w, Style s = Style::Secondary) {
            const bool c = button(id, {bx, y, w, 36}, text, s);
            bx += w + 10;
            return c;
        };
        if (btn("open-data", "Open data folder", 150)) open(game_dir());
        if (btn("verify", verify_.running() ? "Checking\xE2\x80\xA6" : "Check files", 120)) verify_.start();
        if (btn("reimport", "Import again\xE2\x80\xA6", 140)) {
            job_.reset();
            reimport_ = true;
        }
        if (btn("remove", "Remove", 100, Style::Danger)) {
            if (run_.running()) {
                toast("Close the game first");
            } else if (confirm("Remove the game data?",
                               "Lapifors will delete its copy of Prisoner of Azkaban. Your saved games and settings are kept, "
                               "and you can import the game again at any time.",
                               "Remove")) {
                std::string error;
                if (remove_game_data(error)) toast("Game data removed");
                else toast(error);
                refresh_data();
                verify_.clear();
            }
        }
        y += 52;
        // The check's progress or result.
        if (verify_.running()) {
            const SDL_FRect bar{x, y, card.w - 56, 8};
            g_.rrect(bar, 4, rgb(0x05061A, 0.8f));
            g_.rrect({bar.x, bar.y, std::max(8.0f, bar.w * verify_.progress()), bar.h}, 4, kGoldHi, kGold);
        } else if (auto r = verify_.result()) {
            if (r->ok) check(x, y - 2, 14, kGood);
            text_.draw(FontId::Bold, 14, x + (r->ok ? 24 : 0), y - 4, text_.elide(FontId::Bold, 14, r->summary, card.w - 80),
                       r->ok ? kGood : (r->problems.empty() ? kMuted : kBad));
        }

        // Saves.
        SDL_FRect saves{card.x, card.y + card.h + 20, col_w, std::max(120.0f, body.y + body.h - (card.y + card.h + 20))};
        panel(saves);
        float sy = saves.y + 22;
        text_.draw(FontId::Bold, 11, x, sy, "SAVED GAMES", kGold, 0.22f);
        if (button("open-saves", {saves.x + saves.w - 168, saves.y + 12, 148, 32}, "Open saves folder")) open(saves_dir());
        sy += 34;
        if (saves_.empty()) {
            text_.draw(FontId::Body, 14, x, sy, "No saved games yet.", kMuted);
        } else {
            g_.clip(&saves);
            for (const auto& s : saves_) {
                if (sy > saves.y + saves.h - 30) break;
                text_.draw(FontId::Bold, 14, x, sy, s.name, kText);
                text_.draw(FontId::Body, 14, x + 150, sy, s.when, kMuted);
                sy += 26;
            }
            g_.clip(nullptr);
        }
    }

    // ---- logs ----

    void load_log_file() {
        if (run_.running() || run_.generation() > 0) return;  // the live output is shown instead
        file_log_.clear();
        const fs::path p = latest_log_file();
        if (p.empty()) return;
        std::ifstream in(p);
        std::string line;
        std::deque<std::string> lines;
        while (std::getline(in, line)) {
            lines.push_back(line);
            if (lines.size() > 3000) lines.pop_front();
        }
        file_log_.assign(lines.begin(), lines.end());
        file_log_path_ = p;
    }

    void draw_logs(SDL_FRect body) {
        const SDL_FRect card{body.x, body.y + 8, body.w, body.h - 8};
        panel(card);
        const bool live = run_.generation() > 0;
        const std::vector<std::string> lines = live ? run_.lines() : file_log_;
        const fs::path path = live ? run_.log_path() : file_log_path_;
        text_.draw(FontId::Bold, 11, card.x + 24, card.y + 22, live && run_.running() ? "GAME LOG  \xC2\xB7  LIVE" : "GAME LOG", kGold, 0.22f);
        if (!path.empty())
            text_.draw(FontId::Body, 12, card.x + 24, card.y + 42, text_.elide(FontId::Body, 12, path_to_utf8(path), card.w - 400), kDim);
        float bx = card.x + card.w - 24 - 150;
        if (button("open-logs", {bx, card.y + 14, 150, 34}, "Open logs folder")) open(logs_dir());
        bx -= 130;
        if (button("copy-log", {bx, card.y + 14, 120, 34}, "Copy log")) {
            std::string all;
            for (const auto& l : lines) all += l + "\n";
            SDL_SetClipboardText(all.c_str());
            toast("Log copied");
        }
        const SDL_FRect view{card.x + 16, card.y + 66, card.w - 32, card.h - 82};
        g_.rrect(view, 6, rgb(0x04051A, 0.75f));
        if (lines.empty()) {
            text_.draw(FontId::Body, 14, view.x + 16, view.y + 16, "Nothing yet. The game's output appears here while it runs.", kMuted);
            return;
        }
        const float lh = 18;
        const float content = static_cast<float>(lines.size()) * lh + 20;
        const float max_scroll = std::max(0.0f, content - view.h);
        // Follow the end while the game runs, unless scrolled up.
        if (inside(view, ui_.mx, ui_.my)) log_scroll_ = std::clamp(log_scroll_ - ui_.wheel * 54, 0.0f, max_scroll);
        if (log_follow_ || log_scroll_ > max_scroll) log_scroll_ = max_scroll;
        if (ui_.wheel > 0 && inside(view, ui_.mx, ui_.my)) log_follow_ = false;
        if (log_scroll_ >= max_scroll - 1) log_follow_ = true;
        g_.clip(&view);
        const int first = std::max(0, static_cast<int>((log_scroll_ - 10) / lh));
        for (int i = first; i < static_cast<int>(lines.size()); ++i) {
            const float y = view.y + 10 + static_cast<float>(i) * lh - log_scroll_;
            if (y > view.y + view.h) break;
            const std::string& l = lines[static_cast<std::size_t>(i)];
            Col c = kText.alpha(0.85f);
            if (l.rfind("$ ", 0) == 0 || l.rfind("[the game", 0) == 0) c = kGold;
            else if (l.find("error") != std::string::npos || l.find("cannot") != std::string::npos) c = kBad;
            text_.draw(FontId::Body, 13, view.x + 14, y, text_.elide(FontId::Body, 13, l, view.w - 28), c);
        }
        g_.clip(nullptr);
    }

    // ---- members ----

    struct Popup {
        std::string id;
        SDL_FRect anchor;
        std::vector<Option> options;
        std::string* target;
        float scroll;
    };

    SDL_Window* win_;
    SDL_Renderer* ren_;
    Gfx g_;
    Text text_;
    bool screenshot_;
    Ui ui_;
    float W_ = 0, H_ = 0;
    float time_ = 0, last_input_ = 0, toast_until_ = 0;
    std::string toast_;

    Settings settings_;
    ImportInfo data_;
    std::vector<SaveInfo> saves_;
    std::vector<std::string> maps_;
    Game game_ = Game::Azkaban;
    Tab tab_ = Tab::Overview;

    SDL_Texture* backdrop_[3] = {nullptr, nullptr, nullptr};
    SDL_Texture* emblem_ = nullptr;
    std::unique_ptr<ArtJob> art_;
    bool art_done_ = false;
    SDL_Cursor* pointer_ = nullptr;
    SDL_Cursor* arrow_ = nullptr;

    ImportJob job_;
    ImportJob::Phase last_phase_ = ImportJob::Phase::Idle;
    bool reimport_ = false;
    VerifyJob verify_;
    GameRun run_;
    bool minimized_for_game_ = false, crashed_ = false, stopped_by_user_ = false;

    bool drag_over_ = false;
    std::vector<fs::path> dropped_;
    std::mutex dialog_m_;
    fs::path dialog_pick_;

    std::optional<Popup> popup_;
    std::optional<std::tuple<std::string, float, float>> pending_tooltip_;
    float settings_scroll_ = 0, settings_h_ = 800;
    float log_scroll_ = 0;
    bool log_follow_ = true;
    std::vector<std::string> file_log_;
    fs::path file_log_path_;
};

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors launcher [--screenshot FILE [--size WxH] [--game I|II|III]\n"
                 "                         [--tab overview|settings|files|logs] [--import SOURCE]]\n"
                 "       lapifors launcher --check-run\n"
                 "\n"
                 "Opens the launcher: set up the game from your disc or folder, choose\n"
                 "settings, and play. This is what 'lapifors' opens on its own.\n"
                 "--screenshot draws the launcher once without a window and saves it\n"
                 "(--import imports SOURCE first, as dropping it on the window would).\n"
                 "--check-run starts 'lapifors version' as Play starts the game, and checks\n"
                 "its output reaches the log.\n");
    return 2;
}

}  // namespace

int run_launcher(std::span<char*> args) {
    std::string shot, game = "III", tab = "overview", import_src;
    bool check = false;
    int w = 1280, h = 780;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const char* v = i + 1 < args.size() ? args[i + 1] : nullptr;
        if (a == "--screenshot" && v) shot = args[++i];
        else if (a == "--game" && v) game = args[++i];
        else if (a == "--tab" && v) tab = args[++i];
        else if (a == "--import" && v) import_src = args[++i];
        else if (a == "--check-run") check = true;
        else if (a == "--size" && v) {
            if (std::sscanf(args[++i], "%dx%d", &w, &h) != 2) return usage();
        } else
            return usage();
    }
    const bool headless = !shot.empty() || check;
    SDL_SetAppMetadata("Lapifors", kVersion, "io.github.lewisgormanneale.lapifors");
    SDL_Window* win = nullptr;
    SDL_Surface* target = nullptr;
    SDL_Renderer* ren = nullptr;
    if (headless) {
        // No window: draw with the software renderer into an image, so it
        // works without a display or GPU.
        target = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
        ren = target ? SDL_CreateSoftwareRenderer(target) : nullptr;
        if (!ren) {
            std::fprintf(stderr, "lapifors launcher: %s\n", SDL_GetError());
            if (target) SDL_DestroySurface(target);
            return 1;
        }
    } else {
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            std::fprintf(stderr, "lapifors launcher: cannot start video: %s\n", SDL_GetError());
            return 1;
        }
        win = SDL_CreateWindow("Lapifors", w, h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!win) {
            std::fprintf(stderr, "lapifors launcher: %s\n", SDL_GetError());
            SDL_Quit();
            return 1;
        }
        SDL_SetWindowMinimumSize(win, 960, 620);
        set_window_icon(win);
        ren = SDL_CreateRenderer(win, nullptr);
        if (!ren) {
            std::fprintf(stderr, "lapifors launcher: %s\n", SDL_GetError());
            SDL_DestroyWindow(win);
            SDL_Quit();
            return 1;
        }
        SDL_SetRenderVSync(ren, 1);
    }
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    int rc = 0;
    {
        Launcher app(win, ren, headless);
        if (check) {
            std::string report;
            const bool ok = app.check_run(report);
            std::printf("%s%s\n", report.c_str(), ok ? "check-run: ok" : "check-run: FAILED");
            rc = ok ? 0 : 1;
        } else if (headless) {
            if (!import_src.empty()) {
                std::string error;
                if (!app.import_now(path_from_utf8(import_src), error)) {
                    std::fprintf(stderr, "lapifors launcher: import failed: %s\n", error.c_str());
                    rc = 1;
                }
            }
            const Game g = game == "I" ? Game::Stone : game == "II" ? Game::Chamber : Game::Azkaban;
            const Tab t = tab == "settings" ? Tab::Settings : tab == "files" ? Tab::Files : tab == "logs" ? Tab::Logs : Tab::Overview;
            app.set_view(g, t);
            // A few frames so that eased values settle.
            for (int i = 0; i < 20; ++i) app.frame(0.1f);
            SDL_Surface* s = SDL_RenderReadPixels(ren, nullptr);
            SDL_Surface* rgba = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32) : nullptr;
            if (rgba) {
                std::vector<std::uint8_t> px(static_cast<std::size_t>(rgba->w) * static_cast<std::size_t>(rgba->h) * 4);
                for (int y = 0; y < rgba->h; ++y)
                    std::memcpy(&px[static_cast<std::size_t>(y) * static_cast<std::size_t>(rgba->w) * 4],
                                static_cast<const std::uint8_t*>(rgba->pixels) + static_cast<std::ptrdiff_t>(y) * rgba->pitch,
                                static_cast<std::size_t>(rgba->w) * 4);
                if (!write_png(path_from_utf8(shot), px, rgba->w, rgba->h)) {
                    std::fprintf(stderr, "lapifors launcher: cannot write %s\n", shot.c_str());
                    rc = 1;
                } else {
                    std::printf("launcher: saved %s (%dx%d)\n", shot.c_str(), rgba->w, rgba->h);
                }
            } else {
                std::fprintf(stderr, "lapifors launcher: cannot read pixels: %s\n", SDL_GetError());
                rc = 1;
            }
            if (rgba) SDL_DestroySurface(rgba);
            if (s) SDL_DestroySurface(s);
        } else {
            Uint64 last = SDL_GetTicksNS();
            bool running = true;
            while (running) {
                SDL_Event ev;
                // Sleep while nothing moves; wake for input.
                const bool busy = app.animating();
                if (SDL_WaitEventTimeout(&ev, busy ? 1 : 250)) {
                    do {
                        app.touched();
                        if (!app.handle(ev)) running = false;
                    } while (SDL_PollEvent(&ev));
                }
                if (SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED) {
                    app.poll();
                    last = SDL_GetTicksNS();
                    continue;
                }
                const Uint64 now = SDL_GetTicksNS();
                const float dt = std::clamp(static_cast<float>(now - last) / 1e9f, 0.0f, 0.1f);
                last = now;
                app.frame(dt);
                SDL_RenderPresent(ren);
            }
        }
    }
    SDL_DestroyRenderer(ren);
    if (target) SDL_DestroySurface(target);
    if (win) SDL_DestroyWindow(win);
    if (!headless) SDL_Quit();
    return rc;
}

}  // namespace lapifors
