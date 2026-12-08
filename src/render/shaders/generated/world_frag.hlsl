// Generated from world.frag by tools/build_shaders.py. Do not edit.
cbuffer Fog : register(b0, space3)
{
    float4 _31_fog_colour : packoffset(c0);
    float4 _31_fog_range : packoffset(c1);
};

Texture2D<float4> diffuse : register(t0, space2);
SamplerState _diffuse_sampler : register(s0, space2);

static float2 v_uv;
static float4 v_colour;
static float v_distance;
static float4 out_colour;

struct SPIRV_Cross_Input
{
    float2 v_uv : TEXCOORD0;
    float4 v_colour : TEXCOORD1;
    float v_distance : TEXCOORD2;
};

struct SPIRV_Cross_Output
{
    float4 out_colour : SV_Target0;
};

void frag_main()
{
    float4 c = diffuse.Sample(_diffuse_sampler, v_uv) * v_colour;
    if (c.w < _31_fog_range.w)
    {
        discard;
    }
    float3 rgb = c.xyz;
    bool _51 = _31_fog_range.z > 0.5f;
    bool _61;
    if (_51)
    {
        _61 = _31_fog_range.y > _31_fog_range.x;
    }
    else
    {
        _61 = _51;
    }
    if (_61)
    {
        float f = clamp((v_distance - _31_fog_range.x) / (_31_fog_range.y - _31_fog_range.x), 0.0f, 1.0f);
        rgb = lerp(rgb, _31_fog_colour.xyz * _31_fog_colour.w, f.xxx);
    }
    float _98;
    if (_31_fog_range.w >= 0.5f)
    {
        _98 = 1.0f;
    }
    else
    {
        _98 = c.w;
    }
    out_colour = float4(rgb, _98);
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    v_uv = stage_input.v_uv;
    v_colour = stage_input.v_colour;
    v_distance = stage_input.v_distance;
    frag_main();
    SPIRV_Cross_Output stage_output;
    stage_output.out_colour = out_colour;
    return stage_output;
}
