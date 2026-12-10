#include "unreal/package_set.h"

#include "unreal/fire_texture.h"
#include "unreal/texture.h"

#include <algorithm>

#include "platform/paths.h"
#include "platform/text.h"

namespace lapifors::unreal {

namespace fs = std::filesystem;

PackageSet::PackageSet(fs::path root) : root_(std::move(root)) {}

const Package* PackageSet::open(const fs::path& path, std::string& error) {
    const std::string key = to_lower(path_to_utf8(path.stem()));
    if (auto it = cache_.find(key); it != cache_.end() && it->second) return it->second.get();
    auto pkg = Package::open(path, error);
    if (!pkg) return nullptr;
    return (cache_[key] = std::make_unique<Package>(std::move(*pkg))).get();
}

const Package* PackageSet::get(const std::string& name) {
    const std::string key = to_lower(name);
    if (auto it = cache_.find(key); it != cache_.end()) return it->second.get();
    if (!indexed_) {
        indexed_ = true;
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(root_, ec); it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (ec) break;
            // Only package files: System also holds HGame.int, Core.ini and the like.
            static const char* kPackageExts[] = {".u", ".unr", ".utx", ".usx", ".ukx", ".uax", ".umx", ".uvx", ".upx"};
            const std::string ext = to_lower(path_to_utf8(it->path().extension()));
            if (!it->is_regular_file(ec) ||
                std::find(std::begin(kPackageExts), std::end(kPackageExts), ext) == std::end(kPackageExts))
                continue;
            index_.emplace(to_lower(path_to_utf8(it->path().stem())), it->path());
        }
    }
    std::unique_ptr<Package> pkg;
    if (auto it = index_.find(key); it != index_.end()) {
        std::string error;
        if (auto p = Package::open(it->second, error)) pkg = std::make_unique<Package>(std::move(*p));
    }
    return (cache_[key] = std::move(pkg)).get();
}

std::string PackageSet::class_of(const Package& pkg, ObjectRef ref) {
    if (ref > 0 && static_cast<std::size_t>(ref) <= pkg.exports().size())
        return pkg.export_class(pkg.exports()[static_cast<std::size_t>(ref - 1)]);
    if (ref < 0 && static_cast<std::size_t>(-ref) <= pkg.imports().size())
        return pkg.name(pkg.imports()[static_cast<std::size_t>(-ref - 1)].class_name);
    return {};
}

ObjectHandle PackageSet::resolve(const Package& pkg, ObjectRef ref) {
    if (ref > 0) {
        if (static_cast<std::size_t>(ref) > pkg.exports().size()) return {};
        return {&pkg, ref};
    }
    if (ref == 0 || static_cast<std::size_t>(-ref) > pkg.imports().size()) return {};
    // Scripts follow the same imports over and over: each is looked up once.
    const auto key = std::make_pair(&pkg, ref);
    if (auto it = resolved_.find(key); it != resolved_.end()) return it->second;
    return resolved_[key] = find_import(pkg, ref);
}

ObjectHandle PackageSet::find_import(const Package& pkg, ObjectRef ref) {
    // Package.Group.Name: the first part names the package that holds it.
    const std::string path = pkg.object_path(ref);
    const auto dot = path.find('.');
    if (dot == std::string::npos) return {};
    const Package* other = get(path.substr(0, dot));
    if (!other) return {};
    const std::string inner = path.substr(dot + 1);
    const std::string cls = class_of(pkg, ref);
    for (std::size_t i = 0; i < other->exports().size(); ++i) {
        const auto r = static_cast<ObjectRef>(i + 1);
        if (iequals(other->export_class(other->exports()[i]), cls) && iequals(other->object_path(r), inner))
            return {other, r};
    }
    const ObjectRef r = other->find_export(path.substr(path.rfind('.') + 1), cls);
    return r ? ObjectHandle{other, r} : ObjectHandle{};
}

fs::path data_root_for(const fs::path& package_path) {
    return fs::absolute(package_path).parent_path().parent_path();
}

namespace {

// Fire textures are shared by every package set (the level's geometry and the
// game's scripts open their own), so each runs once and ticks once.
std::map<std::string, std::shared_ptr<FireTexture>>& fire_registry() {
    static std::map<std::string, std::shared_ptr<FireTexture>> r;
    return r;
}

}  // namespace

std::shared_ptr<FireTexture> PackageSet::fire_texture(ObjectHandle h) {
    if (!h) return nullptr;
    const std::string key = to_lower(h.pkg->name_of_package() + "." + h.pkg->object_path(h.ref));
    auto& registry = fire_registry();
    if (auto it = registry.find(key); it != registry.end()) return it->second;
    std::shared_ptr<FireTexture> fire;
    std::string error;
    if (auto tex = read_texture(*h.pkg, h.ref, error); tex && tex->fire && tex->width > 0 && tex->height > 0 &&
                                                       (tex->width & (tex->width - 1)) == 0 &&
                                                       (tex->height & (tex->height - 1)) == 0) {
        std::vector<std::uint8_t> palette;
        if (ObjectHandle pal = resolve(*h.pkg, tex->palette)) {
            if (auto p = read_palette(*pal.pkg, pal.ref, error)) palette = std::move(*p);
        }
        if (palette.size() == 256 * 4) {
            fire = std::make_shared<FireTexture>(*tex, std::move(palette));
            fire->tick(0);  // UTexture::Prime on first use
        }
    }
    registry.emplace(key, fire);
    return fire;
}

void PackageSet::tick_fire_textures(float dt) {
    for (auto& [key, fire] : fire_registry())
        if (fire) fire->tick(dt);
}

}  // namespace lapifors::unreal
