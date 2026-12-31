struct Light
{
    float4 color;
    float  intensity;
};

struct FrameData
{
    float4 header;
    Light  lights[3];
    Light  grid[2][3];
    uint   samples[4];
};

StructuredBuffer<FrameData> g_frames;
RWStructuredBuffer<float>  g_output;

[shader("compute")]
[numthreads(1, 1, 1)]
void computeMain(uint3 threadId : SV_DispatchThreadID)
{
    let frame = g_frames[threadId.x];
    g_output[threadId.x] = frame.lights[1].intensity + frame.grid[1][2].intensity + float(frame.samples[3]);
}
