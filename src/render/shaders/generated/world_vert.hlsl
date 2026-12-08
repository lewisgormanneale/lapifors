// Generated from world.vert by tools/build_shaders.py. Do not edit.
cbuffer Frame : register(b0, space1)
{
    row_major float4x4 _13_view_projection : packoffset(c0);
    row_major float4x4 _13_model : packoffset(c4);
    float4 _13_eye : packoffset(c8);
};


static float4 gl_Position;
static float3 in_position;
static float2 v_uv;
static float2 in_uv;
static float4 v_colour;
static float4 in_colour;
static float v_distance;

struct SPIRV_Cross_Input
{
    float3 in_position : TEXCOORD0;
    float2 in_uv : TEXCOORD1;
    float4 in_colour : TEXCOORD2;
};

struct SPIRV_Cross_Output
{
    float2 v_uv : TEXCOORD0;
    float4 v_colour : TEXCOORD1;
    float v_distance : TEXCOORD2;
    float4 gl_Position : SV_Position;
};

void vert_main()
{
    float4 world = mul(float4(in_position, 1.0f), _13_model);
    gl_Position = mul(world, _13_view_projection);
    v_uv = in_uv;
    v_colour = in_colour;
    v_distance = distance(world.xyz, _13_eye.xyz);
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
    stage_output.v_distance = v_distance;
    return stage_output;
}
