#pragma once

// Drawable geometry for an actor's skeletal mesh, in the mesh's reference
// pose, with its materials resolved. The engine places it at the actor each
// frame; this only reads the package (no GPU, no game state).

#include <optional>
#include <string>
#include <vector>

#include "render/types.h"
#include "scene/level_scene.h"
#include "unreal/package_set.h"

namespace lapifors::scene {

struct ActorMesh {
    // One mesh per material, textures indexed into `textures`.
    std::vector<SceneMesh> meshes;
    std::vector<SceneTexture> textures;
    // Mesh space to actor space: the mesh's own scale, origin and rotation.
    render::Mat4 local;
};

std::optional<ActorMesh> build_actor_mesh(unreal::PackageSet& set, unreal::ObjectHandle mesh, std::string& error);

}  // namespace lapifors::scene
