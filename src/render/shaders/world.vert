#version 450
// World geometry: position, texture coordinates and a vertex colour (tint).
// Resource sets follow SDL_GPU's SPIR-V rules: vertex uniforms in set 1.

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_colour;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_colour;

layout(set = 1, binding = 0) uniform Frame {
    mat4 view_projection;
    mat4 model;
};

void main() {
    gl_Position = view_projection * (model * vec4(in_position, 1.0));
    v_uv = in_uv;
    v_colour = in_colour;
}
