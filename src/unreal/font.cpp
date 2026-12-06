#include "unreal/font.h"

#include "unreal/object_reader.h"
#include "unreal/properties.h"

namespace lapifors::unreal {

using detail::ParseError;
using detail::Reader;

const FontCharacter* Font::find(char32_t c) const {
    std::size_t index = c;
    if (remapped) {
        if (c > 0xFFFF) return nullptr;
        auto it = remap.find(static_cast<std::uint16_t>(c));
        if (it == remap.end()) return nullptr;
        index = it->second;
    }
    return index < characters.size() ? &characters[index] : nullptr;
}

std::optional<Font> read_font(const Package& pkg, ObjectRef ref, std::string& error) {
    if (ref <= 0 || static_cast<std::size_t>(ref) > pkg.exports().size()) {
        error = "not an export of this package";
        return std::nullopt;
    }
    const auto& e = pkg.exports()[static_cast<std::size_t>(ref - 1)];
    if (pkg.export_class(e) != "Font") {
        error = "object is a " + pkg.export_class(e) + ", not a Font";
        return std::nullopt;
    }
    std::vector<std::uint8_t> bytes;
    if (!pkg.read_export_data(e, bytes)) {
        error = "cannot read object data";
        return std::nullopt;
    }
    auto start = skip_object_header(e, bytes);
    if (!start) {
        error = "bad object header";
        return std::nullopt;
    }
    auto props = read_properties(pkg, bytes, *start, error);
    if (!props) return std::nullopt;
    try {
        Reader r(pkg, bytes, props->end());
        Font f;
        const std::int32_t count = r.index();
        if (count < 0 || count > 65536) throw ParseError("bad character count");
        f.characters.resize(static_cast<std::size_t>(count));
        for (auto& c : f.characters) {
            c.u = r.i32();
            c.v = r.i32();
            c.width = r.i32();
            c.height = r.i32();
            c.texture = r.u8();
        }
        const std::int32_t textures = r.index();
        if (textures < 0 || textures > 256) throw ParseError("bad texture count");
        for (std::int32_t i = 0; i < textures; ++i) f.textures.push_back(r.object());
        f.kerning = r.i32();
        const std::int32_t remaps = r.index();
        if (remaps < 0 || remaps > 65536) throw ParseError("bad remap count");
        for (std::int32_t i = 0; i < remaps; ++i) {
            const std::uint16_t from = r.u16();
            f.remap[from] = r.u16();
        }
        f.remapped = r.i32() != 0;
        return f;
    } catch (const ParseError& ex) {
        error = ex.what();
        return std::nullopt;
    }
}

}  // namespace lapifors::unreal
