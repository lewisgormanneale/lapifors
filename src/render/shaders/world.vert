#version 450
// World geometry: position, texture coordinates and a vertex colour (tint).
// Resource sets follow SDL_GPU's SPIR-V rules: vertex uniforms in set 1.

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_colour;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_colour;
layout(location = 2) out float v_distance;

layout(set = 1, binding = 0) uniform Frame {
    mat4 view_projection;
    mat4 model;
    vec4 eye;  // camera position, for distance fog
};

void main() {
    vec4 world = model * vec4(in_position, 1.0);
    gl_Position = view_projection * world;
    v_uv = in_uv;
    v_colour = in_colour;
    v_distance = distance(world.xyz, eye.xyz);
}
