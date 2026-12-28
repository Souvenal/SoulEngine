struct FrameData
{
    float4x4 transform;
    float3   cameraPosition;
    float    exposure;
};

struct MaterialData
{
    float4 baseColor;
    float  roughness;
};

struct InstanceData
{
    float3 position;
    uint   materialIndex;
};

struct FrameResources
{
    ConstantBuffer<FrameData> frame;
};

struct MaterialResources
{
    ConstantBuffer<MaterialData> material;
};

ParameterBlock<FrameResources>    g_frame;
ParameterBlock<MaterialResources> g_material;
[[vk::binding(0, 2)]] StructuredBuffer<InstanceData> g_instances;

[shader("vertex")]
float4 VertexMain(uint vertexId : SV_VertexID, uniform float vertexScale) : SV_Position
{
    return mul(float4(g_instances[vertexId].position * vertexScale, 1), g_frame.frame.transform);
}

[shader("fragment")]
float4 FragmentMain(uniform float fragmentScale) : SV_Target
{
    return g_material.material.baseColor * g_frame.frame.exposure * fragmentScale;
}
