#pragma once

// Opens packages by name from a game data folder, on demand, and follows a
// reference to an object in another package (an import) to the export it names.

#include <filesystem>
#include <map>
#include <memory>
#include <string>

#include "unreal/package.h"

namespace lapifors::unreal {

class FireTexture;

// An object in a specific package. `ref` is always an export (positive) when set.
struct ObjectHandle {
    const Package* pkg = nullptr;
    ObjectRef ref = 0;
    explicit operator bool() const { return pkg && ref > 0; }
    bool operator<(const ObjectHandle& o) const { return pkg != o.pkg ? pkg < o.pkg : ref < o.ref; }
};

class PackageSet {
public:
    // `root` is searched (recursively) for packages by file name.
    explicit PackageSet(std::filesystem::path root);
    PackageSet(const PackageSet&) = delete;
    PackageSet& operator=(const PackageSet&) = delete;

    // Opens `path` and keeps it, so references into it resolve to the same Package.
    const Package* open(const std::filesystem::path& path, std::string& error);
    // A package by name (no extension), or nullptr if there is none.
    const Package* get(const std::string& name);

    // The export that `ref` in `pkg` refers to, following an import into
    // another package. Empty if `ref` is 0 or cannot be found.
    ObjectHandle resolve(const Package& pkg, ObjectRef ref);

    // Class name of the object `ref` in `pkg` (works for imports too).
    static std::string class_of(const Package& pkg, ObjectRef ref);

    // The running fire texture for a FireTexture object, made on first use
    // (they draw themselves; see fire_texture.h). Null if it cannot be read.
    std::shared_ptr<FireTexture> fire_texture(ObjectHandle h);
    // Moves every fire texture in use (in any package set) on by one engine
    // tick of `dt` seconds.
    static void tick_fire_textures(float dt);

private:
    ObjectHandle find_import(const Package& pkg, ObjectRef ref);
    std::filesystem::path root_;
    std::map<std::string, std::filesystem::path> index_;  // lower-case stem -> path
    bool indexed_ = false;
    std::map<std::string, std::unique_ptr<Package>> cache_;
    // Imports already followed (packages stay open, so these stay valid).
    std::map<std::pair<const Package*, ObjectRef>, ObjectHandle> resolved_;
};

// The data folder a package belongs to: <data>/<folder>/<Package.ext>.
std::filesystem::path data_root_for(const std::filesystem::path& package_path);

}  // namespace lapifors::unreal
