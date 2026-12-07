#version 450
// Textured and tinted, with Unreal's linear distance fog. Texels under the
// alpha cut-off are dropped (half for opaque and masked surfaces, almost
// nothing for blended ones). Fragment textures are in set 2 and uniforms in
// set 3 for SDL_GPU.

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_colour;
layout(location = 2) in float v_distance;
layout(location = 0) out vec4 out_colour;

layout(set = 2, binding = 0) uniform sampler2D diffuse;

layout(set = 3, binding = 0) uniform Fog {
    vec4 fog_colour;  // rgb; w is 0 when the style fades to nothing in fog
    vec4 fog_range;   // start, end, 1 when fog is on, alpha cut-off
};

void main() {
    vec4 c = texture(diffuse, v_uv) * v_colour;
    if (c.a < fog_range.w) discard;
    vec3 rgb = c.rgb;
    if (fog_range.z > 0.5 && fog_range.y > fog_range.x) {
        float f = clamp((v_distance - fog_range.x) / (fog_range.y - fog_range.x), 0.0, 1.0);
        rgb = mix(rgb, fog_colour.rgb * fog_colour.w, f);
    }
    out_colour = vec4(rgb, fog_range.w >= 0.5 ? 1.0 : c.a);
}
