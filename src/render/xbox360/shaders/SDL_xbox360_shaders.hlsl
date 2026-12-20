// Shaders for the Xbox 360 render driver.
//
// The Xbox 360 GPU has no fixed function pipeline, so every draw goes through
// these. Rebuild SDL_shaders_xbox360_compiled.h with build_shaders.bat after
// changing this file.

// Vertices are in render target pixel coordinates; c0-c3 hold the
// orthographic projection for the current viewport.
row_major float4x4 Projection : register(c0);

sampler2D TextureY : register(s0);
sampler2D TextureU : register(s1);
sampler2D TextureV : register(s2);

struct VertexInput
{
    float3 pos : POSITION;
    float4 color : COLOR0;
    float2 tex : TEXCOORD0;
};

struct VertexOutput
{
    float4 pos : POSITION;
    float4 color : COLOR0;
    float2 tex : TEXCOORD0;
};

struct PixelInput
{
    float4 color : COLOR0;
    float2 tex : TEXCOORD0;
};

VertexOutput VS_Main(VertexInput input)
{
    VertexOutput output;
    output.pos = mul(float4(input.pos, 1.0f), Projection);
    output.color = input.color;
    output.tex = input.tex;
    return output;
}

float4 PS_Solid(PixelInput input) : COLOR
{
    return input.color;
}

float4 PS_Texture(PixelInput input) : COLOR
{
    return tex2D(TextureY, input.tex) * input.color;
}

// YUV textures: c0 is added to Y, U and V, and c1-c3 turn the result into
// red, green and blue (SDL's JPEG, BT.601 or BT.709 conversion). Each plane's
// texture format puts the values the shader reads in red (and green).
float4 YUVOffset : register(c0);
float4 YUVRed : register(c1);
float4 YUVGreen : register(c2);
float4 YUVBlue : register(c3);

float4 YUVToRGB(float3 yuv, float4 color)
{
    float4 rgba;

    yuv += YUVOffset.xyz;
    rgba.r = dot(yuv, YUVRed.xyz);
    rgba.g = dot(yuv, YUVGreen.xyz);
    rgba.b = dot(yuv, YUVBlue.xyz);
    rgba.a = 1.0f;
    return rgba * color;
}

// Y, U and V planes (YV12, IYUV)
float4 PS_YUV_Planar(PixelInput input) : COLOR
{
    float3 yuv;

    yuv.x = tex2D(TextureY, input.tex).r;
    yuv.y = tex2D(TextureU, input.tex).r;
    yuv.z = tex2D(TextureV, input.tex).r;
    return YUVToRGB(yuv, input.color);
}

// A Y plane and a plane of U and V pairs (NV12, NV21)
float4 PS_YUV_NV(PixelInput input) : COLOR
{
    float3 yuv;

    yuv.x = tex2D(TextureY, input.tex).r;
    yuv.yz = tex2D(TextureU, input.tex).rg;
    return YUVToRGB(yuv, input.color);
}

// Y, U and V packed in one texture (YUY2, UYVY)
float4 PS_YUV_Packed(PixelInput input) : COLOR
{
    return YUVToRGB(tex2D(TextureY, input.tex).rgb, input.color);
}
