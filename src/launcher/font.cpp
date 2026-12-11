#include "launcher/font.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "launcher/embedded_fonts.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <stb_truetype.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace lapifors::launcher {

namespace {

// The characters baked: ASCII, Latin-1 and the punctuation the launcher uses.
constexpr int kExtra[] = {0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x2192, 0x2190, 0x00D7};

char32_t next_cp(std::string_view s, std::size_t& i) {
    const auto c = static_cast<unsigned char>(s[i++]);
    if (c < 0x80) return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    char32_t cp = c & (0x3F >> extra);
    while (extra-- > 0 && i < s.size()) cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3F);
    return cp;
}

}  // namespace

struct Text::Face {
    stbtt_fontinfo info{};
};

struct Text::Atlas {
    SDL_Texture* tex = nullptr;
    int size_px = 0;
    float scale = 0;  // font units -> pixels
    float ascent = 0, descent = 0, gap = 0, cap = 0;
    std::map<char32_t, stbtt_packedchar> glyphs;
    std::map<char32_t, int> index;  // codepoint -> glyph index, for kerning
    ~Atlas() {
        if (tex) SDL_DestroyTexture(tex);
    }
};

Text::Text(SDL_Renderer* r) : r_(r) {
    const std::pair<const unsigned char*, std::size_t> data[] = {
        {fonts::garamond, fonts::garamond_size},
        {fonts::fira_regular, fonts::fira_regular_size},
        {fonts::fira_medium, fonts::fira_medium_size},
    };
    for (const auto& [bytes, size] : data) {
        auto f = std::make_unique<Face>();
        stbtt_InitFont(&f->info, bytes, stbtt_GetFontOffsetForIndex(bytes, 0));
        faces_.push_back(std::move(f));
    }
}

Text::~Text() = default;

void Text::set_density(float d) {
    if (d != density_) atlases_.clear();
    density_ = d;
}

Text::Atlas& Text::atlas(FontId f, float size) {
    const int px = std::max(6, static_cast<int>(std::lround(size * density_)));
    const auto key = std::make_pair(static_cast<int>(f), px);
    auto it = atlases_.find(key);
    if (it != atlases_.end()) return *it->second;

    auto a = std::make_unique<Atlas>();
    a->size_px = px;
    const stbtt_fontinfo& info = faces_[static_cast<int>(f)]->info;
    a->scale = stbtt_ScaleForPixelHeight(&info, static_cast<float>(px));
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
    a->ascent = static_cast<float>(asc) * a->scale;
    a->descent = static_cast<float>(desc) * a->scale;
    a->gap = static_cast<float>(gap) * a->scale;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (stbtt_GetCodepointBox(&info, 'H', &x0, &y0, &x1, &y1)) a->cap = static_cast<float>(y1) * a->scale;
    else a->cap = a->ascent * 0.7f;

    std::vector<int> cps;
    for (int c = 32; c < 127; ++c) cps.push_back(c);
    for (int c = 160; c < 256; ++c) cps.push_back(c);
    for (int c : kExtra) cps.push_back(c);
    std::vector<stbtt_packedchar> packed(cps.size());
    const int over = px < 40 ? 2 : 1;
    std::vector<std::uint8_t> alpha;
    int dim = 256;
    for (; dim <= 4096; dim *= 2) {
        alpha.assign(static_cast<std::size_t>(dim) * static_cast<std::size_t>(dim), 0);
        stbtt_pack_context pc;
        if (!stbtt_PackBegin(&pc, alpha.data(), dim, dim, 0, 1, nullptr)) continue;
        stbtt_PackSetOversampling(&pc, static_cast<unsigned>(over), 1);
        stbtt_pack_range range{};
        range.font_size = static_cast<float>(px);
        range.array_of_unicode_codepoints = cps.data();
        range.num_chars = static_cast<int>(cps.size());
        range.chardata_for_range = packed.data();
        const int ok = stbtt_PackFontRanges(&pc, faces_[static_cast<int>(f)]->info.data, 0, &range, 1);
        stbtt_PackEnd(&pc);
        if (ok) break;
    }
    for (std::size_t i = 0; i < cps.size(); ++i) {
        a->glyphs[static_cast<char32_t>(cps[i])] = packed[i];
        a->index[static_cast<char32_t>(cps[i])] = stbtt_FindGlyphIndex(&info, cps[i]);
    }
    std::vector<std::uint8_t> rgba(alpha.size() * 4);
    for (std::size_t i = 0; i < alpha.size(); ++i) {
        rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 255;
        rgba[i * 4 + 3] = alpha[i];
    }
    a->tex = SDL_CreateTexture(r_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, dim, dim);
    if (a->tex) {
        SDL_UpdateTexture(a->tex, nullptr, rgba.data(), dim * 4);
        SDL_SetTextureBlendMode(a->tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(a->tex, SDL_SCALEMODE_LINEAR);
    }
    auto& ref = *a;
    atlases_[key] = std::move(a);
    return ref;
}

float Text::draw(FontId f, float size, float x, float y, std::string_view s, SDL_FColor color, float tracking) {
    Atlas& a = atlas(f, size);
    if (!a.tex) return 0;
    const stbtt_fontinfo& info = faces_[static_cast<int>(f)]->info;
    SDL_SetTextureColorModFloat(a.tex, color.r, color.g, color.b);
    SDL_SetTextureAlphaModFloat(a.tex, color.a);
    int tw = 0, th = 0;
    {
        float fw = 0, fh = 0;
        SDL_GetTextureSize(a.tex, &fw, &fh);
        tw = static_cast<int>(fw), th = static_cast<int>(fh);
    }
    // Pen position in pixels; drawn back in points.
    float pen = std::round(x * density_);
    const float base = std::round(y * density_ + a.ascent);
    const float track = tracking * static_cast<float>(a.size_px);
    char32_t prev = 0;
    for (std::size_t i = 0; i < s.size();) {
        char32_t cp = next_cp(s, i);
        auto g = a.glyphs.find(cp);
        if (g == a.glyphs.end()) g = a.glyphs.find('?');
        if (prev) {
            pen += static_cast<float>(stbtt_GetGlyphKernAdvance(&info, a.index[prev], a.index[cp])) * a.scale;
        }
        stbtt_aligned_quad q;
        float qx = pen, qy = base;
        stbtt_GetPackedQuad(&g->second, tw, th, 0, &qx, &qy, &q, 0);
        const SDL_FRect src{q.s0 * static_cast<float>(tw), q.t0 * static_cast<float>(th), (q.s1 - q.s0) * static_cast<float>(tw),
                            (q.t1 - q.t0) * static_cast<float>(th)};
        const SDL_FRect dst{q.x0 / density_, q.y0 / density_, (q.x1 - q.x0) / density_, (q.y1 - q.y0) / density_};
        if (cp != ' ') SDL_RenderTexture(r_, a.tex, &src, &dst);
        pen = qx + track;
        prev = cp;
    }
    return pen / density_ - x;
}

float Text::width(FontId f, float size, std::string_view s, float tracking) {
    Atlas& a = atlas(f, size);
    const stbtt_fontinfo& info = faces_[static_cast<int>(f)]->info;
    float pen = 0;
    const float track = tracking * static_cast<float>(a.size_px);
    char32_t prev = 0;
    bool any = false;
    for (std::size_t i = 0; i < s.size();) {
        const char32_t cp = next_cp(s, i);
        auto g = a.glyphs.find(cp);
        if (g == a.glyphs.end()) g = a.glyphs.find('?');
        if (prev) pen += static_cast<float>(stbtt_GetGlyphKernAdvance(&info, a.index[prev], a.index[cp])) * a.scale;
        pen += g->second.xadvance + track;
        prev = cp;
        any = true;
    }
    if (any) pen -= track;
    return pen / density_;
}

float Text::line_height(FontId f, float size) {
    Atlas& a = atlas(f, size);
    return (a.ascent - a.descent + a.gap) / density_;
}

float Text::cap_height(FontId f, float size) {
    Atlas& a = atlas(f, size);
    return a.cap / density_;
}

std::vector<std::string> Text::wrap(FontId f, float size, std::string_view s, float max_w) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= s.size()) {
        std::size_t nl = s.find('\n', start);
        std::string_view para = s.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
        std::string line;
        std::size_t i = 0;
        while (i < para.size()) {
            std::size_t sp = para.find(' ', i);
            std::string_view word = para.substr(i, sp == std::string_view::npos ? std::string_view::npos : sp - i);
            std::string trial = line.empty() ? std::string(word) : line + " " + std::string(word);
            if (!line.empty() && width(f, size, trial) > max_w) {
                lines.push_back(line);
                line = std::string(word);
            } else {
                line = trial;
            }
            if (sp == std::string_view::npos) break;
            i = sp + 1;
        }
        lines.push_back(line);
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return lines;
}

std::string Text::elide(FontId f, float size, std::string_view s, float max_w) {
    if (width(f, size, s) <= max_w) return std::string(s);
    std::string out(s);
    while (!out.empty()) {
        // Drop a whole UTF-8 character.
        do out.pop_back();
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80);
        if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0xC0) out.pop_back();
        if (width(f, size, out + "\xE2\x80\xA6") <= max_w) break;
    }
    return out + "\xE2\x80\xA6";
}

}  // namespace lapifors::launcher
