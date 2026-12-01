module Shader;

import Core;
import std;

namespace SoulEngine {

auto ShaderBindingSet::FindBinding(StringView ParameterPath) const
    -> std::optional<std::reference_wrapper<const ShaderBinding>> {
    const auto Found = std::ranges::find(Bindings, ParameterPath, &ShaderBinding::ParameterPath);
    if (Found == Bindings.end())
        return std::nullopt;
    return std::cref(*Found);
}

auto ShaderReflection::FindBinding(StringView ParameterPath) const
    -> std::optional<std::pair<Uint32, const ShaderBinding&>> {
    for (const auto& Set : BindingSets)
        if (const auto Binding = Set.FindBinding(ParameterPath))
            return std::pair<Uint32, const ShaderBinding&>{Set.SetIndex, Binding->get()};
    return std::nullopt;
}

auto ShaderReflection::FindPushConstant(StringView ParameterPath) const
    -> std::optional<std::reference_wrapper<const ShaderPushConstant>> {
    const auto Found = std::ranges::find(PushConstants, ParameterPath, &ShaderPushConstant::ParameterPath);
    if (Found == PushConstants.end())
        return std::nullopt;
    return std::cref(*Found);
}

auto ShaderReflection::FindSpecializationConstant(StringView ParameterPath) const
    -> std::optional<std::reference_wrapper<const ShaderSpecializationConstant>> {
    const auto Found =
        std::ranges::find(SpecializationConstants, ParameterPath, &ShaderSpecializationConstant::ParameterPath);
    if (Found == SpecializationConstants.end())
        return std::nullopt;
    return std::cref(*Found);
}

} // namespace SoulEngine
