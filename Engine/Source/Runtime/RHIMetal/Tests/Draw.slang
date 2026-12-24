[shader("vertex")]
float4 drawVertex(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2 - 1, 0.5, 1);
}

struct Pixel {
    float4 color : SV_Target0;
    uint entity : SV_Target1;
};

[shader("fragment")]
Pixel drawPixel() {
    Pixel result;
    result.color = float4(0, 1, 0, 1);
    result.entity = 237;
    return result;
}
