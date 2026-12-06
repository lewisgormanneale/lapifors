#version 450
// Textured, tinted, with alpha test for masked surfaces, and Unreal's linear
// distance fog. Fragment textures are in set 2 and uniforms in set 3 for SDL_GPU.

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_colour;
layout(location = 2) in float v_distance;
layout(location = 0) out vec4 out_colour;

layout(set = 2, binding = 0) uniform sampler2D diffuse;

layout(set = 3, binding = 0) uniform Fog {
    vec4 fog_colour;
    vec4 fog_range;  // start, end, 1 when fog is on
};

void main() {
    vec4 c = texture(diffuse, v_uv) * v_colour;
    if (c.a < 0.5) discard;
    vec3 rgb = c.rgb;
    if (fog_range.z > 0.5 && fog_range.y > fog_range.x) {
        float f = clamp((v_distance - fog_range.x) / (fog_range.y - fog_range.x), 0.0, 1.0);
        rgb = mix(rgb, fog_colour.rgb, f);
    }
    out_colour = vec4(rgb, 1.0);
}
