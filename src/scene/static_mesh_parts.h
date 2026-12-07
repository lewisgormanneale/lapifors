#pragma once

// A static mesh as drawable parts (one per section, each with its material),
// for meshes placed at run time: particles of mesh emitters.

#include <optional>
#include <string>
#include <vector>

#include "render/types.h"
#include "unreal/package_set.h"

namespace lapifors::scene {

struct StaticMeshPart {
    std::vector<render::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    unreal::ObjectHandle material;
};

std::optional<std::vector<StaticMeshPart>> build_static_mesh_parts(unreal::PackageSet& set, unreal::ObjectHandle mesh,
                                                                   std::string& error);

}  // namespace lapifors::scene
