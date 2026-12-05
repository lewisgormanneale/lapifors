#version 450
// Textured, tinted, with alpha test for masked surfaces. Fragment textures are
// in set 2 for SDL_GPU.

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_colour;
layout(location = 0) out vec4 out_colour;

layout(set = 2, binding = 0) uniform sampler2D diffuse;

void main() {
    vec4 c = texture(diffuse, v_uv) * v_colour;
    if (c.a < 0.5) discard;
    out_colour = vec4(c.rgb, 1.0);
}
