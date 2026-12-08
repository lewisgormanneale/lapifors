#pragma once

// The level's MaterialSwitches as the running game has them: surfaces that
// show through one (Glacius's fire-to-ice floors) draw its Current material.

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "scene/level_scene.h"
#include "vm/runtime.h"

namespace lapifors {

// The game's object for each of the scene's material switches (looked up
// once per level: the lookup scans a package).
inline std::vector<vm::Object*> find_material_switches(vm::Runtime& rt, const scene::Scene& s) {
    std::vector<vm::Object*> out;
    static const bool log = std::getenv("LAPIFORS_SWITCH_LOG") != nullptr;
    for (const auto& sw : s.material_switches) {
        out.push_back(rt.load_object(sw.path, nullptr));
        if (log) {
            std::string textures;
            for (int t : sw.textures) textures += " " + std::to_string(t);
            std::fprintf(stderr, "switch: %s -> %s, textures%s, %zu meshes\n", sw.path.c_str(),
                         rt.describe(vm::Value::object(out.back())).c_str(), textures.c_str(), sw.meshes.size());
        }
    }
    return out;
}

inline void update_material_switches(vm::Runtime& rt, scene::Scene& s, const std::vector<vm::Object*>& objects) {
    scene::apply_material_switches(s, [&](std::size_t i) {
        return i < objects.size() && objects[i] ? rt.prop(objects[i], "Current").as_int() : 0;
    });
}

}  // namespace lapifors
