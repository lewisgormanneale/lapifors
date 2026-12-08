// Generated from ui.frag by tools/build_shaders.py. Do not edit.
cbuffer Style : register(b0, space3)
{
    float4 _31_style : packoffset(c0);
};

Texture2D<float4> image : register(t0, space2);
SamplerState _image_sampler : register(s0, space2);

static float2 v_uv;
static float4 v_colour;
static float4 out_colour;

struct SPIRV_Cross_Input
{
    float2 v_uv : TEXCOORD0;
    float4 v_colour : TEXCOORD1;
};

struct SPIRV_Cross_Output
{
    float4 out_colour : SV_Target0;
};

void frag_main()
{
    float4 c = image.Sample(_image_sampler, v_uv) * v_colour;
    if (c.w < _31_style.x)
    {
        discard;
    }
    out_colour = c;
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    v_uv = stage_input.v_uv;
    v_colour = stage_input.v_colour;
    frag_main();
    SPIRV_Cross_Output stage_output;
    stage_output.out_colour = out_colour;
    return stage_output;
}
