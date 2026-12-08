// Generated from ui.vert by tools/build_shaders.py. Do not edit.
cbuffer Screen : register(b0, space1)
{
    float4 _25_screen : packoffset(c0);
};


static float4 gl_Position;
static float2 in_position;
static float2 v_uv;
static float2 in_uv;
static float4 v_colour;
static float4 in_colour;

struct SPIRV_Cross_Input
{
    float2 in_position : TEXCOORD0;
    float2 in_uv : TEXCOORD1;
    float4 in_colour : TEXCOORD2;
};

struct SPIRV_Cross_Output
{
    float2 v_uv : TEXCOORD0;
    float4 v_colour : TEXCOORD1;
    float4 gl_Position : SV_Position;
};

void vert_main()
{
    gl_Position = float4(((in_position.x / _25_screen.x) * 2.0f) - 1.0f, 1.0f - ((in_position.y / _25_screen.y) * 2.0f), 0.0f, 1.0f);
    v_uv = in_uv;
    v_colour = in_colour;
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    in_position = stage_input.in_position;
    in_uv = stage_input.in_uv;
    in_colour = stage_input.in_colour;
    vert_main();
    SPIRV_Cross_Output stage_output;
    stage_output.gl_Position = gl_Position;
    stage_output.v_uv = v_uv;
    stage_output.v_colour = v_colour;
    return stage_output;
}
