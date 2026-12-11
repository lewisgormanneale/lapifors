#include "launcher/updater.h"

#include <lapifors/version.h>

#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <optional>

#include <SDL3/SDL.h>

#include "platform/paths.h"
#include "platform/text.h"

namespace lapifors::launcher {

namespace fs = std::filesystem;

namespace {

constexpr const char* kLatestApi = "https://api.github.com/repos/lewisgormanneale/lapifors/releases/latest";

// ---- a small JSON reader, enough for the releases API ----

struct Json {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind = Kind::Null;
    std::string str;
    std::vector<Json> items;
    std::map<std::string, Json> fields;

    const Json* get(const std::string& k) const {
        auto it = fields.find(k);
        return it == fields.end() ? nullptr : &it->second;
    }
    std::string text(const std::string& k) const {
        const Json* j = get(k);
        return j && j->kind == Kind::String ? j->str : std::string();
    }
};

class Reader {
public:
    explicit Reader(std::string_view s) : s_(s) {}
    std::optional<Json> parse() {
        Json j;
        if (!value(j, 0)) return std::nullopt;
        return j;
    }

private:
    void ws() {
        while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
    }
    bool lit(std::string_view w) {
        if (s_.substr(i_, w.size()) != w) return false;
        i_ += w.size();
        return true;
    }
    bool string(std::string& out) {
        if (i_ >= s_.size() || s_[i_] != '"') return false;
        ++i_;
        while (i_ < s_.size() && s_[i_] != '"') {
            char c = s_[i_++];
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i_ >= s_.size()) return false;
            c = s_[i_++];
            switch (c) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (i_ + 4 > s_.size()) return false;
                    unsigned cp = static_cast<unsigned>(std::stoul(std::string(s_.substr(i_, 4)), nullptr, 16));
                    i_ += 4;
                    // Pairs of surrogates are not joined; the fields read here are ASCII.
                    if (cp < 0x80) out += static_cast<char>(cp);
                    else if (cp < 0x800) out += static_cast<char>(0xC0 | (cp >> 6)), out += static_cast<char>(0x80 | (cp & 0x3F));
                    else
                        out += static_cast<char>(0xE0 | (cp >> 12)), out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)),
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                    break;
                }
                default: out += c;
            }
        }
        if (i_ >= s_.size()) return false;
        ++i_;
        return true;
    }
    bool value(Json& j, int depth) {
        if (depth > 64) return false;
        ws();
        if (i_ >= s_.size()) return false;
        const char c = s_[i_];
        if (c == '{') {
            ++i_;
            j.kind = Json::Kind::Object;
            ws();
            if (i_ < s_.size() && s_[i_] == '}') return ++i_, true;
            for (;;) {
                ws();
                std::string k;
                if (!string(k)) return false;
                ws();
                if (i_ >= s_.size() || s_[i_] != ':') return false;
                ++i_;
                Json v;
                if (!value(v, depth + 1)) return false;
                j.fields[k] = std::move(v);
                ws();
                if (i_ < s_.size() && s_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (i_ < s_.size() && s_[i_] == '}') return ++i_, true;
                return false;
            }
        }
        if (c == '[') {
            ++i_;
            j.kind = Json::Kind::Array;
            ws();
            if (i_ < s_.size() && s_[i_] == ']') return ++i_, true;
            for (;;) {
                Json v;
                if (!value(v, depth + 1)) return false;
                j.items.push_back(std::move(v));
                ws();
                if (i_ < s_.size() && s_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (i_ < s_.size() && s_[i_] == ']') return ++i_, true;
                return false;
            }
        }
        if (c == '"') {
            j.kind = Json::Kind::String;
            return string(j.str);
        }
        if (lit("true") || lit("false")) return j.kind = Json::Kind::Bool, true;
        if (lit("null")) return true;
        // A number: kept as text.
        const std::size_t start = i_;
        while (i_ < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[i_])) || std::strchr("+-.eE", s_[i_]))) ++i_;
        if (i_ == start) return false;
        j.kind = Json::Kind::Number;
        j.str = std::string(s_.substr(start, i_ - start));
        return true;
    }

    std::string_view s_;
    std::size_t i_ = 0;
};

// ---- SHA-256 ----

class Sha256 {
public:
    void update(const unsigned char* p, std::size_t n) {
        bits_ += static_cast<std::uint64_t>(n) * 8;
        while (n > 0) {
            const std::size_t take = std::min(n, 64 - fill_);
            std::memcpy(buf_ + fill_, p, take);
            fill_ += take, p += take, n -= take;
            if (fill_ == 64) block(buf_), fill_ = 0;
        }
    }
    std::string hex() {
        const std::uint64_t bits = bits_;
        const unsigned char one = 0x80, zero = 0;
        update(&one, 1);
        while (fill_ != 56) update(&zero, 1);
        unsigned char len[8];
        for (int i = 0; i < 8; ++i) len[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
        update(len, 8);
        static const char* digits = "0123456789abcdef";
        std::string out;
        for (std::uint32_t v : h_)
            for (int i = 28; i >= 0; i -= 4) out += digits[(v >> i) & 15];
        return out;
    }

private:
    static std::uint32_t ror(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const unsigned char* p) {
        static const std::uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (static_cast<std::uint32_t>(p[4 * i]) << 24) | (static_cast<std::uint32_t>(p[4 * i + 1]) << 16) |
                   (static_cast<std::uint32_t>(p[4 * i + 2]) << 8) | p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const std::uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
        }
        h_[0] += a, h_[1] += b, h_[2] += c, h_[3] += d, h_[4] += e, h_[5] += f, h_[6] += g, h_[7] += h;
    }

    std::uint32_t h_[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    unsigned char buf_[64]{};
    std::size_t fill_ = 0;
    std::uint64_t bits_ = 0;
};

// ---- child processes ----

// Runs a program (found on PATH) and collects its output.
bool run_capture(const std::vector<std::string>& args, std::string& out, int& code) {
    std::vector<const char*> cargs;
    for (const auto& a : args) cargs.push_back(a.c_str());
    cargs.push_back(nullptr);
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, cargs.data());
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
#ifdef _WIN32
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
#endif
    SDL_Process* proc = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!proc) {
        out = SDL_GetError();
        code = -1;
        return false;
    }
    std::size_t size = 0;
    code = -1;
    void* data = SDL_ReadProcess(proc, &size, &code);
    out.assign(data ? static_cast<const char*>(data) : "", data ? size : 0);
    SDL_free(data);
    SDL_DestroyProcess(proc);
    return code == 0;
}

std::string last_line(const std::string& s) {
    std::string t = s;
    while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
    const auto nl = t.find_last_of('\n');
    return nl == std::string::npos ? t : t.substr(nl + 1);
}

std::string latest_url() {
    const char* env = SDL_getenv("LAPIFORS_UPDATE_URL");
    return env && *env ? env : kLatestApi;
}

fs::path updates_dir() { return user_data_dir() / "updates"; }

bool built_from_source(const fs::path& exe) {
    std::error_code ec;
    fs::path p = exe.parent_path();
    for (int i = 0; i < 4 && !p.empty(); ++i, p = p.parent_path())
        if (fs::exists(p / "CMakeCache.txt", ec)) return true;
    return false;
}

// Moves `target` out of the way so a new file can take its place, even while
// it runs (Windows allows renaming a running program, not replacing it).
bool set_aside(const fs::path& target, const fs::path& old_root, const fs::path& rel, std::string& error) {
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(target, ec))) return true;
    const fs::path to = old_root / rel;
    fs::create_directories(to.parent_path(), ec);
    fs::rename(target, to, ec);
    if (!ec) return true;
    // Another disk: rename beside it instead.
    fs::path beside = target;
    beside += ".old";
    fs::remove(beside, ec);
    for (int i = 1; fs::exists(fs::symlink_status(beside, ec)); ++i) {
        beside = target;
        beside += ".old" + std::to_string(i);
    }
    fs::rename(target, beside, ec);
    if (ec) error = "could not move " + path_to_utf8(target) + ": " + ec.message();
    return !ec;
}

}  // namespace

std::vector<int> parse_version(std::string_view v) {
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.remove_prefix(1);
    std::vector<int> out;
    int cur = 0;
    bool any = false;
    for (char c : v) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            cur = cur * 10 + (c - '0');
            any = true;
        } else if (c == '.') {
            out.push_back(cur);
            cur = 0;
        } else {
            break;  // "-rc1" and the like
        }
    }
    if (any || !out.empty()) out.push_back(cur);
    while (out.size() < 3) out.push_back(0);
    return out;
}

bool newer_version(std::string_view a, std::string_view b) { return parse_version(a) > parse_version(b); }

std::string sha256_hex(std::string_view data) {
    Sha256 h;
    h.update(reinterpret_cast<const unsigned char*>(data.data()), data.size());
    return h.hex();
}

std::string sha256_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    Sha256 h;
    std::array<char, 1 << 16> buf{};
    while (in) {
        in.read(buf.data(), buf.size());
        h.update(reinterpret_cast<const unsigned char*>(buf.data()), static_cast<std::size_t>(in.gcount()));
    }
    return h.hex();
}

const char* asset_suffix() {
#if defined(_WIN32)
    return "windows-x64.zip";
#elif defined(__APPLE__) && defined(__aarch64__)
    return "macos-arm64.tar.gz";
#elif defined(__APPLE__)
    return "macos-x64.tar.gz";
#elif defined(__aarch64__)
    return "linux-arm64.tar.gz";
#else
    return "linux-x64.tar.gz";
#endif
}

fs::path install_root() {
    const fs::path exe = executable_path();
    if (exe.empty() || built_from_source(exe)) return {};
#if defined(_WIN32)
    return exe.parent_path();
#elif defined(__APPLE__)
    // .../Lapifors.app/Contents/MacOS/lapifors
    const fs::path app = exe.parent_path().parent_path().parent_path();
    if (app.extension() == ".app") return app;
    return exe.parent_path().parent_path();
#else
    if (exe.parent_path().filename() == "bin") return exe.parent_path().parent_path();
    return {};
#endif
}

void clean_after_update() {
    std::error_code ec;
    fs::remove_all(updates_dir() / "old", ec);
    fs::remove_all(updates_dir() / "unpack", ec);
    const fs::path root = install_root();
    if (root.empty()) return;
    std::vector<fs::path> old;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string ext = path_to_utf8(it->path().extension());
        if (ext.rfind(".old", 0) == 0) old.push_back(it->path());
    }
    for (const auto& p : old) fs::remove_all(p, ec);
}

Updater::~Updater() { join(); }

void Updater::wait() { join(); }

void Updater::join() {
    if (worker_.joinable()) worker_.join();
}

void Updater::set(State s, std::string message) {
    std::lock_guard lock(m_);
    v_.state = s;
    v_.message = std::move(message);
}

Updater::View Updater::view() {
    std::lock_guard lock(m_);
    return v_;
}

bool Updater::busy() {
    const State s = view().state;
    return s == State::Checking || s == State::Downloading;
}

void Updater::check() {
    if (busy()) return;
    join();
    set(State::Checking);
    worker_ = std::thread([this] {
        std::string out;
        int code = 0;
        if (!run_capture({"curl", "-fsSL", "--max-time", "30", "-H", "Accept: application/vnd.github+json", "-H",
                          "User-Agent: lapifors-launcher", latest_url()},
                         out, code)) {
            set(State::Failed, code == 22 || out.find("404") != std::string::npos ? "No releases yet"
                                                                                    : "Could not reach GitHub");
            return;
        }
        const auto json = Reader(out).parse();
        if (!json || json->kind != Json::Kind::Object) {
            set(State::Failed, "GitHub's answer could not be read");
            return;
        }
        const std::string tag = json->text("tag_name");
        std::string url, digest, sums, name;
        if (const Json* assets = json->get("assets")) {
            for (const auto& a : assets->items) {
                const std::string n = a.text("name");
                if (n.size() >= std::strlen(asset_suffix()) &&
                    n.compare(n.size() - std::strlen(asset_suffix()), std::string::npos, asset_suffix()) == 0) {
                    url = a.text("browser_download_url");
                    digest = a.text("digest");
                    name = n;
                }
                if (n == "SHA256SUMS.txt") sums = a.text("browser_download_url");
            }
        }
        std::lock_guard lock(m_);
        v_.latest = tag;
        v_.page = json->text("html_url");
        asset_url_ = url, asset_digest_ = digest, sums_url_ = sums, asset_name_ = name;
        v_.can_install = !url.empty() && (!digest.empty() || !sums.empty()) && !install_root().empty();
        v_.state = newer_version(tag, kVersion) ? State::Available : State::UpToDate;
        v_.message.clear();
    });
}

void Updater::install() {
    {
        std::lock_guard lock(m_);
        if (v_.state != State::Available || !v_.can_install) return;
    }
    join();
    set(State::Downloading);
    worker_ = std::thread([this] {
        std::string url, digest, sums, name;
        {
            std::lock_guard lock(m_);
            url = asset_url_, digest = asset_digest_, sums = sums_url_, name = asset_name_;
        }
        std::error_code ec;
        const fs::path dir = updates_dir();
        fs::remove_all(dir / "unpack", ec);
        fs::create_directories(dir / "unpack", ec);
        const fs::path archive = dir / name;
        std::string out;
        int code = 0;
        if (!run_capture({"curl", "-fsSL", "--max-time", "1800", "-o", path_to_utf8(archive), url}, out, code)) {
            set(State::Failed, "Download failed: " + last_line(out));
            return;
        }
        // The expected SHA-256: GitHub's digest for the asset, or the release's SHA256SUMS.txt.
        std::string want;
        if (digest.rfind("sha256:", 0) == 0) want = digest.substr(7);
        if (want.empty() && !sums.empty()) {
            if (run_capture({"curl", "-fsSL", "--max-time", "60", sums}, out, code)) {
                std::size_t pos = 0;
                while (pos < out.size()) {
                    auto nl = out.find('\n', pos);
                    if (nl == std::string::npos) nl = out.size();
                    const std::string line = out.substr(pos, nl - pos);
                    if (line.size() > 66 && line.find(name) != std::string::npos) want = line.substr(0, 64);
                    pos = nl + 1;
                }
            }
        }
        const std::string got = sha256_file(archive);
        if (want.empty() || got != want) {
            fs::remove(archive, ec);
            set(State::Failed, want.empty() ? "The release has no checksum for this download" : "The download was damaged");
            return;
        }
        if (!run_capture({"tar", "-xf", path_to_utf8(archive), "-C", path_to_utf8(dir / "unpack")}, out, code)) {
            set(State::Failed, "Could not unpack the update: " + last_line(out));
            return;
        }
        fs::remove(archive, ec);
        // The archive holds one folder, lapifors-<version>-<platform>.
        fs::path top;
        for (const auto& e : fs::directory_iterator(dir / "unpack", ec))
            if (e.is_directory()) top = e.path();
        const fs::path root = install_root();
        fs::path from = top;
#if defined(__APPLE__)
        if (root.extension() == ".app") from = top / "Lapifors.app";
#endif
        const fs::path rel_exe = fs::relative(executable_path(), root, ec);
        if (top.empty() || root.empty() || !fs::exists(from / rel_exe, ec)) {
            set(State::Failed, "The update does not look like Lapifors for this computer");
            return;
        }
        // Put each new file in place, moving the old one aside first.
        const fs::path old_root = dir / "old";
        std::string error;
        for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            // Lexically: relative() would follow a symlink and name its target.
            const fs::path rel = it->path().lexically_relative(from);
            const fs::path target = root / rel;
            const auto st = it->symlink_status(ec);
            if (fs::is_directory(st)) {
                fs::create_directories(target, ec);
                continue;
            }
            if (!set_aside(target, old_root, rel, error)) break;
            if (fs::is_symlink(st)) {
                fs::create_symlink(fs::read_symlink(it->path(), ec), target, ec);
            } else {
                fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
            }
            if (ec) {
                error = "could not write " + path_to_utf8(target) + ": " + ec.message();
                break;
            }
        }
        if (!error.empty()) {
            set(State::Failed, "Update stopped part way (" + error + "). Download it from the release page.");
            return;
        }
        fs::remove_all(dir / "unpack", ec);
        set(State::Ready);
    });
}

bool Updater::restart() {
    if (view().state != State::Ready) return false;
    const std::string exe = path_to_utf8(executable_path());
    const char* args[] = {exe.c_str(), nullptr};
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args);
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    SDL_Process* p = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!p) return false;
    SDL_DestroyProcess(p);  // it keeps running
    return true;
}

}  // namespace lapifors::launcher
