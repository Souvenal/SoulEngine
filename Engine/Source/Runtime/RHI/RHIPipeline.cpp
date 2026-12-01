module RHI.Pipeline;

import Core;

import RHI.Ref;

import std;

namespace SoulEngine {

namespace {

/// @brief Replaces the view for an existing path and array index, or appends the resource.
template <typename TView>
auto SetResource(std::vector<RHIShaderBindings::Resource<TView>>& Resources,
                 StringView                                       ParameterPath,
                 TView                                            View,
                 Uint32                                           ArrayIndex) -> void {
    const auto Existing = std::ranges::find_if(Resources, [=](const auto& Resource) {
        return Resource.ParameterPath == ParameterPath && Resource.ArrayIndex == ArrayIndex;
    });
    if (Existing != Resources.end()) {
        Existing->View = std::move(View);
        return;
    }
    Resources.push_back({.ParameterPath = String(ParameterPath), .View = std::move(View), .ArrayIndex = ArrayIndex});
}

} // namespace

auto RHIShaderBindings::SetBuffer(StringView ParameterPath, RHIBufferView View, Uint32 ArrayIndex) -> void {
    SetResource(m_Buffers, ParameterPath, std::move(View), ArrayIndex);
}

auto RHIShaderBindings::SetTexture(StringView ParameterPath, RHITextureView View, Uint32 ArrayIndex) -> void {
    SetResource(m_Textures, ParameterPath, std::move(View), ArrayIndex);
}

auto RHIShaderBindings::SetSampler(StringView ParameterPath, RHISamplerView View, Uint32 ArrayIndex) -> void {
    SetResource(m_Samplers, ParameterPath, std::move(View), ArrayIndex);
}

auto RHIShaderBindings::SetTlas(StringView ParameterPath, RHITlasView View, Uint32 ArrayIndex) -> void {
    SetResource(m_Tlas, ParameterPath, std::move(View), ArrayIndex);
}

} // namespace SoulEngine
