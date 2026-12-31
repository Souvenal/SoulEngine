struct Item {
    Texture2D<float4>.Handle image;
    uint mask;
};

StructuredBuffer<Item> items;
RWStructuredBuffer<float4> outputColors;

[shader("compute")]
[numthreads(1, 1, 1)]
void computeMain(uint3 id : SV_DispatchThreadID) {
    Item item = items[id.x];
    if ((item.mask & 1u) != 0u)
        outputColors[id.x] = nonuniform(item.image).Load(int3(0, 0, 0));
}
