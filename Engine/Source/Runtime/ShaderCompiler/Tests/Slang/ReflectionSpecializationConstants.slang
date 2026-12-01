// Fixture: specialization-constant reflection.  Backend attributes and
// file-scope resources are allowed here (fixture scope); do not copy this
// style into runtime shaders.

[SpecializationConstant]
[vk::constant_id(0)]
const bool kIsInputEnvironmentMap = true;

[SpecializationConstant]
[vk::constant_id(1)]
const int kSeedValue = 7;

[SpecializationConstant]
[vk::constant_id(2)]
const float kScale = 2.0;

[SpecializationConstant]
[vk::constant_id(3)]
const int8_t kInt8 = int8_t(1);

[SpecializationConstant]
[vk::constant_id(4)]
const uint8_t kUint8 = uint8_t(1);

[SpecializationConstant]
[vk::constant_id(5)]
const int16_t kInt16 = int16_t(1);

[SpecializationConstant]
[vk::constant_id(6)]
const uint16_t kUint16 = uint16_t(1);

[SpecializationConstant]
[vk::constant_id(7)]
const uint kUint32 = uint(1);

[SpecializationConstant]
[vk::constant_id(8)]
const int64_t kInt64 = int64_t(1);

[SpecializationConstant]
[vk::constant_id(9)]
const uint64_t kUint64 = uint64_t(1);

[SpecializationConstant]
[vk::constant_id(10)]
const half kFloat16 = half(1);

[SpecializationConstant]
[vk::constant_id(11)]
const double kFloat64 = double(1);

RWStructuredBuffer<float> g_output;

[shader("compute")]
[numthreads(1, 1, 1)]
void computeMain(uint3 dispatchThreadID : SV_DispatchThreadID) {
    float Value = kScale;
    if (kIsInputEnvironmentMap) {
        Value += 1.0f;
    }
    Value += float(kInt8) + float(kUint8) + float(kInt16) + float(kUint16) + float(kUint32);
    Value += float(kInt64) + float(kUint64) + float(kFloat16) + float(kFloat64);
    g_output[dispatchThreadID.x] = Value + float(kSeedValue);
}
