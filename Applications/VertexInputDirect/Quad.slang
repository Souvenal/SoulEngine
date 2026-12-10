[shader("vertex")]
float4 vertMain(float2 position : POSITION) : SV_Position
{
    return float4(position, 0.0, 1.0);
}

[shader("fragment")]
float4 fragMain() : SV_TARGET
{
    return float4(0.0, 1.0, 0.0, 1.0);
}
