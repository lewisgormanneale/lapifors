#version 450
// Textured and tinted; texels under the alpha cut-off are dropped for masked
// styles. Fragment textures are in set 2 and uniforms in set 3 for SDL_GPU.

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_colour;
layout(location = 0) out vec4 out_colour;

layout(set = 2, binding = 0) uniform sampler2D image;
layout(set = 3, binding = 0) uniform Style {
    vec4 style;  // x: alpha cut-off (0 for none)
};

void main() {
    vec4 c = texture(image, v_uv) * v_colour;
    if (c.a < style.x) discard;
    out_colour = c;
}
