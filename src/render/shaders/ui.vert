#version 450
// The 2D layer (HUD, menus, movies): positions in pixels from the top left.
// Resource sets follow SDL_GPU's SPIR-V rules: vertex uniforms in set 1.

layout(location = 0) in vec2 in_position;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_colour;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_colour;

layout(set = 1, binding = 0) uniform Screen {
    vec4 screen;  // width, height, unused, unused
};

void main() {
    gl_Position = vec4(in_position.x / screen.x * 2.0 - 1.0, 1.0 - in_position.y / screen.y * 2.0, 0.0, 1.0);
    v_uv = in_uv;
    v_colour = in_colour;
}
