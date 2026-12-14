// Native P010 chroma is already subsampled and quantized. Preserve every code.
Texture2D<float2> uv : register(t0);

float2 main_ps(float4 pos : SV_Position) : SV_Target
{
    return uv.Load(int3(int2(pos.xy), 0));
}
