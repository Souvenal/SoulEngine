#if defined(USE_TEXTURE) && USE_TEXTURE
[[vk::binding(0, 0)]] Texture2D<float4> g_texture;
#endif

[shader("vertex")]
float4 VertexMain(uint id : SV_VertexID) : SV_Position
{
    return float4(float(id), 0, 0, 1);
}

[shader("fragment")]
float4 FragmentMain() : SV_Target
{
#if defined(USE_TEXTURE) && USE_TEXTURE
    return g_texture.Load(int3(0, 0, 0));
#else
    return float4(1, 0, 0, 1);
#endif
}
