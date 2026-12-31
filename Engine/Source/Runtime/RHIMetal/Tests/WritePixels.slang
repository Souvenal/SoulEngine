[SpecializationConstant]
const uint STEP = 1;

struct Resources {
    RWTexture2D<uint> output;
};
ParameterBlock<Resources> data;

[shader("compute")]
[numthreads(2, 1, 1)]
void writePixels(uint3 id : SV_DispatchThreadID, uniform uint seed) {
    data.output[id.xy] = seed + id.x * STEP;
}
