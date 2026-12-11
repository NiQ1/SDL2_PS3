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

float4 YUVToRGB(PixelInput input, float3 offset, float3 Rcoeff, float3 Gcoeff, float3 Bcoeff)
{
    float3 yuv;
    float4 rgba;

    yuv.x = tex2D(TextureY, input.tex).r;
    yuv.y = tex2D(TextureU, input.tex).r;
    yuv.z = tex2D(TextureV, input.tex).r;
    yuv += offset;

    rgba.r = dot(yuv, Rcoeff);
    rgba.g = dot(yuv, Gcoeff);
    rgba.b = dot(yuv, Bcoeff);
    rgba.a = 1.0f;
    return rgba * input.color;
}

float4 PS_YUV_JPEG(PixelInput input) : COLOR
{
    return YUVToRGB(input, float3(0.0, -0.501960814, -0.501960814),
                    float3(1.0000, 0.0000, 1.4020),
                    float3(1.0000, -0.3441, -0.7141),
                    float3(1.0000, 1.7720, 0.0000));
}

float4 PS_YUV_BT601(PixelInput input) : COLOR
{
    return YUVToRGB(input, float3(-0.0627451017, -0.501960814, -0.501960814),
                    float3(1.1644, 0.0000, 1.5960),
                    float3(1.1644, -0.3918, -0.8130),
                    float3(1.1644, 2.0172, 0.0000));
}

float4 PS_YUV_BT709(PixelInput input) : COLOR
{
    return YUVToRGB(input, float3(-0.0627451017, -0.501960814, -0.501960814),
                    float3(1.1644, 0.0000, 1.7927),
                    float3(1.1644, -0.2132, -0.5329),
                    float3(1.1644, 2.1124, 0.0000));
}
