[shader("vertex")]
float4 VertexMain(uint vertexId : SV_VertexID, uniform float4 push) : SV_Position
{
    return push + float4(float(vertexId), 0, 0, 1);
}

[shader("fragment")]
float4 FragmentDuplicateName(uniform float4 push) : SV_Target
{
    return push;
}

[shader("fragment")]
float4 FragmentUniqueName(uniform float4 color) : SV_Target
{
    return color;
}
