/// @file   SlangCompiler/SlangBackend.cpp
/// @brief  Slang compiler backend implementation.

module;

#include <fstream>
#include <slang.h>
#include <slang-com-ptr.h>

module Slang.Backend;

import magic_enum;
import Slang.Types;
import Slang.Utils;
import Slang.Reflection;
import std;
import Core;
import ShaderCompiler;
import Shader;

namespace SoulEngine {

[[nodiscard]] auto CollectShaderDefines(std::span<const ShaderEntry* const> Entries)
    -> std::expected<std::vector<slang::PreprocessorMacroDesc>, ErrorMessage> {
    std::vector<slang::PreprocessorMacroDesc> Defines;
    for (const auto* Entry : Entries) {
        for (const auto& [Name, Value] : Entry->Defines) {
            const auto Existing = std::ranges::find(
                Defines, StringView{Name}, [](const auto& Define) -> StringView { return Define.name; });
            if (Existing == Defines.end()) {
                Defines.push_back({.name = Name.c_str(), .value = Value.c_str()});
                continue;
            }
            if (StringView{Existing->value} != Value)
                return std::unexpected(
                    ErrorMessage(Format("Shader define '{}' has conflicting values in the linked program", Name)));
        }
    }
    return Defines;
}

[[nodiscard]] auto CreateSession(slang::IGlobalSession*                      GlobalSession,
                                 std::span<const slang::CompilerOptionEntry> CompilerOptions,
                                 std::span<const Path>                       IncludeDirs,
                                 std::span<const ShaderEntry* const>         Entries,
                                 bool                                        bEnableRayTracing,
                                 ShaderTarget Target) -> std::expected<Slang::ComPtr<slang::ISession>, ErrorMessage> {
    auto Defines = CollectShaderDefines(Entries);
    if (!Defines)
        return std::unexpected(std::move(Defines.error()));

    // Session concept: https://docs.shader-slang.org/en/latest/compilation-api.html#about-sessions My
    // understanding: a session holds caches and states for modules.
    slang::TargetDesc                       TargetDesc{};
    std::vector<slang::CompilerOptionEntry> TargetOptions;
    switch (Target) {
    case ShaderTarget::SPIRV:
        TargetOptions.push_back({.name = slang::CompilerOptionName::EmitSpirvDirectly, .value = {.intValue0 = 1}});
        TargetOptions.push_back(
            {.name = slang::CompilerOptionName::VulkanUseEntryPointName, .value = {.intValue0 = 1}});
        TargetDesc.format  = SLANG_SPIRV;
        TargetDesc.profile = GlobalSession->findProfile("spirv_1_6");
        break;
    case ShaderTarget::DXIL:
        TargetDesc.format = SLANG_DXIL;
        break;
    case ShaderTarget::MetalLib:
        TargetDesc.format = SLANG_METAL_LIB;
        break;
    default:
        return std::unexpected(ErrorMessage("Unsupported shader compilation target"));
    }

    if (bEnableRayTracing) {
        const auto RayTracingCapability = GlobalSession->findCapability("spvRayTracingKHR");
        if (RayTracingCapability == SLANG_CAPABILITY_UNKNOWN)
            return std::unexpected(ErrorMessage("Slang does not expose the spvRayTracingKHR capability"));
        const auto PhysicalStorageCapability = GlobalSession->findCapability("SPV_EXT_physical_storage_buffer");
        if (PhysicalStorageCapability == SLANG_CAPABILITY_UNKNOWN)
            return std::unexpected(
                ErrorMessage("Slang does not expose the SPV_EXT_physical_storage_buffer capability"));

        TargetOptions.push_back({
            .name  = slang::CompilerOptionName::Capability,
            .value = {.intValue0 = RayTracingCapability},
        });
        TargetOptions.push_back({
            .name  = slang::CompilerOptionName::Capability,
            .value = {.intValue0 = PhysicalStorageCapability},
        });
    }
    TargetDesc.compilerOptionEntries    = TargetOptions.data();
    TargetDesc.compilerOptionEntryCount = static_cast<Uint32>(TargetOptions.size());

    slang::SessionDesc SessionDesc{
        .targets                  = &TargetDesc,
        .targetCount              = 1,
        .defaultMatrixLayoutMode  = SLANG_MATRIX_LAYOUT_ROW_MAJOR,
        .preprocessorMacros       = Defines->data(),
        .preprocessorMacroCount   = static_cast<SlangInt>(Defines->size()),
        .compilerOptionEntries    = CompilerOptions.data(),
        .compilerOptionEntryCount = static_cast<uint32_t>(CompilerOptions.size()),
    };

    // Convert IncludeDirs to C-strings for Slang search paths. Strings must be stored separately —
    // Dir.string() returns a temporary that would dangle if we only kept the c_str().
    std::vector<String>      SearchPathStrings;
    std::vector<const char*> SearchPathCStrs;
    SearchPathStrings.reserve(IncludeDirs.size());
    SearchPathCStrs.reserve(IncludeDirs.size());
    for (const auto& Dir : IncludeDirs)
        SearchPathStrings.push_back(Dir.string());
    for (const auto& S : SearchPathStrings)
        SearchPathCStrs.push_back(S.c_str());
    if (!SearchPathCStrs.empty()) {
        SessionDesc.searchPaths     = SearchPathCStrs.data();
        SessionDesc.searchPathCount = static_cast<SlangInt32>(SearchPathCStrs.size());
    }

    Slang::ComPtr<slang::ISession> Session;
    if (auto Rc = GlobalSession->createSession(SessionDesc, Session.writeRef()); SLANG_FAILED(Rc)) {
        return std::unexpected(ErrorMessage(Format("Failed to create Slang session (error code: {})", Rc)));
    }
    return Session;
}

/// @brief Load source bytes through the session while keeping their storage alive.
[[nodiscard]] auto LoadModuleFromText(slang::ISession*             Session,
                                      const ShaderEntry&           Entry,
                                      std::vector<String>&         SourceStorage,
                                      Slang::ComPtr<slang::IBlob>& DiagBlob,
                                      String&& SourceContent) -> std::expected<slang::IModule*, ErrorMessage> {
    SourceStorage.push_back(std::move(SourceContent));
    const auto ModuleName = Entry.SourcePath.stem().string();

    // ISession has two loading paths:
    //
    //   loadModule(moduleName)
    //     — Scours the session's search paths for a file named <moduleName>.slang.
    //     — If the module was already loaded (by any path), returns the cached
    //       result from the session.
    //
    //   loadModuleFromSourceString(moduleName, path, source, ...)
    //     — Loads shader source directly from memory.
    //     — moduleName gives this blob of source an identifier.  Other modules
    //       can refer to it by this name via import "moduleName".
    //     — path is a backup key for the session's module cache.  It matters
    //       when a shader uses path-based imports like import "../foo.slang";
    //       nullptr caches by moduleName only.
    // Future optimisation
    //
    //
    // Currently a fresh ISession is created per pipeline compile (see the TODO at the top of this file). The
    // session's module cache is therefore empty every time, so loadModuleFromSourceString is the only viable
    // path.
    //
    // Once the ISession is reused across compiles (move createSession into Init()), the flow changes:
    //   1. Compile path calls loadModule(ModuleName) first.
    //   2. If found -> cached result returned instantly (no recompile).
    //   3. If not found -> fall back to loadModuleFromSourceString, which
    //      populates the cache for subsequent calls.
    //
    // This avoids re-parsing and re-compiling unchanged modules and is the primary benefit of session reuse.
    auto* Module = Session->loadModuleFromSourceString(
        ModuleName.c_str(), Entry.SourcePath.string().c_str(), SourceStorage.back().c_str(), DiagBlob.writeRef());
    if (!Module) {
        return std::unexpected(
            ErrorMessage(Format("Failed to load module '{}': {}", Entry.SourcePath.string(), DiagView(DiagBlob))));
    }
    return Module;
}

[[nodiscard]] auto LoadModuleFromSource(slang::ISession*             Session,
                                        const ShaderEntry&           Entry,
                                        std::vector<String>&         SourceStorage,
                                        Slang::ComPtr<slang::IBlob>& DiagBlob)
    -> std::expected<slang::IModule*, ErrorMessage> {
    const auto Load = [&](String&& SourceContent) -> std::expected<slang::IModule*, ErrorMessage> {
        return LoadModuleFromText(Session, Entry, SourceStorage, DiagBlob, std::move(SourceContent));
    };
    return ReadFile(Entry.SourcePath).and_then(Load);
}

[[nodiscard]] auto FindEntryPoint(slang::IModule* Module, const ShaderEntry& Entry)
    -> std::expected<Slang::ComPtr<slang::IEntryPoint>, ErrorMessage> {
    Slang::ComPtr<slang::IEntryPoint> EntryPoint;
    if (auto Rc = Module->findEntryPointByName(Entry.EntryPoint.c_str(), EntryPoint.writeRef());
        SLANG_FAILED(Rc) || !EntryPoint) {
        return std::unexpected(
            ErrorMessage(Format("Entry point '{}' not found in '{}'", Entry.EntryPoint, Entry.SourcePath.string())));
    }
    return EntryPoint;
}

// Slang's "component" is a compiler/linker unit. Modules and entry points are both `IComponentType` values. A
// graphics shader program is represented by composing the module(s) plus all pipeline entry points into one
// component, then linking it so code generation and reflection see the final pipeline interface instead of
// isolated stages.
[[nodiscard]] auto ComposeAndLink(slang::ISession*                  Session,
                                  std::span<slang::IComponentType*> Components,
                                  Slang::ComPtr<slang::IBlob>&      DiagBlob)
    -> std::expected<Slang::ComPtr<slang::IComponentType>, ErrorMessage> {
    // Compose into a unified GPU program.
    Slang::ComPtr<slang::IComponentType> Composite;
    if (auto Rc = Session->createCompositeComponentType(
            Components.data(), static_cast<SlangInt>(Components.size()), Composite.writeRef(), DiagBlob.writeRef());
        SLANG_FAILED(Rc) || !Composite) {
        return std::unexpected(ErrorMessage(Format("Failed to compose shader program: {}", DiagView(DiagBlob))));
    }

    // Ensure that there are no missing dependencies in the composed program.
    Slang::ComPtr<slang::IComponentType> Linked;
    if (auto Rc = Composite->link(Linked.writeRef(), DiagBlob.writeRef()); SLANG_FAILED(Rc) || !Linked) {
        return std::unexpected(ErrorMessage(Format("Failed to link shader program: {}", DiagView(DiagBlob))));
    }
    return Linked;
}

[[nodiscard]] auto GetTargetCode(slang::IComponentType*       Linked,
                                 ShaderTarget                 Target,
                                 Slang::ComPtr<slang::IBlob>& DiagBlob) -> std::expected<ShaderCode, ErrorMessage> {
    Slang::ComPtr<slang::IBlob> CodeBlob;
    if (auto Rc = Linked->getTargetCode(0, CodeBlob.writeRef(), DiagBlob.writeRef()); SLANG_FAILED(Rc) || !CodeBlob) {
        return std::unexpected(ErrorMessage(Format("Failed to generate target code: {}", DiagView(DiagBlob))));
    }

    if (!CodeBlob->getBufferSize())
        return std::unexpected(ErrorMessage("Slang generated empty shader code"));
    if (Target == ShaderTarget::SPIRV && CodeBlob->getBufferSize() % sizeof(Uint32))
        return std::unexpected(ErrorMessage("Invalid SPIR-V byte count"));
    const auto* Begin = static_cast<const std::byte*>(CodeBlob->getBufferPointer());
    return ShaderCode{.Target = Target, .Data = std::vector<std::byte>(Begin, Begin + CodeBlob->getBufferSize())};
}

/// @brief Retain the linked program for reflection and generate its target code.
[[nodiscard]] auto LinkProgramAndGetCode(slang::ISession*                  Session,
                                         ShaderTarget                      Target,
                                         std::span<slang::IComponentType*> Components,
                                         Slang::ComPtr<slang::IBlob>&      DiagBlob)
    -> std::expected<std::pair<Slang::ComPtr<slang::IComponentType>, ShaderCode>, ErrorMessage> {
    const auto GenerateCode = [&DiagBlob, Target](Slang::ComPtr<slang::IComponentType>&& Linked)
        -> std::expected<std::pair<Slang::ComPtr<slang::IComponentType>, ShaderCode>, ErrorMessage> {
        return GetTargetCode(Linked.get(), Target, DiagBlob).transform([&Linked](ShaderCode&& Code) {
            return std::pair{std::move(Linked), std::move(Code)};
        });
    };
    return ComposeAndLink(Session, Components, DiagBlob).and_then(GenerateCode);
}

[[nodiscard]] auto SlangBackend::CompileGraphics(const GraphicsCompileDesc& Desc)
    -> std::expected<ShaderGraphicsProgram, ErrorMessage> {
    if (!m_bInitialized)
        if (auto R = Init(); !R)
            return std::unexpected(std::move(R.error()));

    if (Desc.Vertex.EntryPoint.empty() || Desc.Fragment.EntryPoint.empty()) {
        return std::unexpected(
            ErrorMessage("Graphics shader compile requires non-empty vertex and fragment entry points"));
    }

    const std::array ShaderEntries{&Desc.Vertex, &Desc.Fragment};
    auto             Session =
        CreateSession(m_GlobalSession.get(), m_CompilerOptions, Desc.IncludeDirs, ShaderEntries, false, Desc.Target);
    if (!Session)
        return std::unexpected(std::move(Session.error()));

    Slang::ComPtr<slang::IBlob> DiagBlob;
    std::vector<String>         SourceStorage;
    SourceStorage.reserve(2);

    auto VertexModule = LoadModuleFromSource(Session->get(), Desc.Vertex, SourceStorage, DiagBlob);
    if (!VertexModule)
        return std::unexpected(VertexModule.error().Append(Format(
            "Graphics pipeline vertex shader '{}'/'{}'", Desc.Vertex.SourcePath.string(), Desc.Vertex.EntryPoint)));

    slang::IModule* FragmentModule = *VertexModule;
    if (Desc.Fragment.SourcePath.lexically_normal() != Desc.Vertex.SourcePath.lexically_normal()) {
        auto LoadedFragmentModule = LoadModuleFromSource(Session->get(), Desc.Fragment, SourceStorage, DiagBlob);
        if (!LoadedFragmentModule)
            return std::unexpected(
                LoadedFragmentModule.error().Append(Format("Graphics pipeline fragment shader '{}'/'{}'",
                                                           Desc.Fragment.SourcePath.string(),
                                                           Desc.Fragment.EntryPoint)));
        FragmentModule = *LoadedFragmentModule;
    }

    auto VertexEntryPoint = FindEntryPoint(*VertexModule, Desc.Vertex);
    if (!VertexEntryPoint)
        return std::unexpected(std::move(VertexEntryPoint.error()));

    auto FragmentEntryPoint = FindEntryPoint(FragmentModule, Desc.Fragment);
    if (!FragmentEntryPoint)
        return std::unexpected(std::move(FragmentEntryPoint.error()));

    std::vector<slang::IComponentType*> Components;
    Components.reserve(4);
    Components.push_back(*VertexModule);
    if (FragmentModule != *VertexModule)
        Components.push_back(FragmentModule);
    Components.push_back(VertexEntryPoint->get());
    Components.push_back(FragmentEntryPoint->get());

    auto Program = LinkProgramAndGetCode(Session->get(), Desc.Target, Components, DiagBlob);
    if (!Program)
        return std::unexpected(std::move(Program.error()));

    auto& [Linked, Code] = *Program;
    auto* Layout         = Linked->getLayout(0);
    if (!Layout)
        return std::unexpected(ErrorMessage("Compiled graphics shader is missing linked reflection layout"));

    auto* VertexInfo = Layout->findEntryPointByName(Desc.Vertex.EntryPoint.c_str());
    if (!VertexInfo)
        return std::unexpected(ErrorMessage(
            Format("Linked graphics reflection is missing vertex entry point '{}'", Desc.Vertex.EntryPoint)));

    auto* FragmentInfo = Layout->findEntryPointByName(Desc.Fragment.EntryPoint.c_str());
    if (!FragmentInfo)
        return std::unexpected(ErrorMessage(
            Format("Linked graphics reflection is missing fragment entry point '{}'", Desc.Fragment.EntryPoint)));

    String VertexEntryPointName = String(VertexInfo->getName());
    if (ToShaderStage(VertexInfo->getStage()) != ShaderStage::Vertex) {
        return std::unexpected(ErrorMessage(Format("Entry point '{}' is not a vertex shader", VertexEntryPointName)));
    }

    String FragmentEntryPointName = String(FragmentInfo->getName());
    if (ToShaderStage(FragmentInfo->getStage()) != ShaderStage::Fragment) {
        return std::unexpected(
            ErrorMessage(Format("Entry point '{}' is not a fragment shader", FragmentEntryPointName)));
    }

    if (Desc.Target == ShaderTarget::MetalLib)
        return ShaderGraphicsProgram{.Code                   = std::move(Code),
                                     .VertexEntryPointName   = std::move(VertexEntryPointName),
                                     .FragmentEntryPointName = std::move(FragmentEntryPointName)};

    auto PipelineReflection = BuildGraphicsShaderReflection(Layout, VertexInfo, FragmentInfo);
    if (!PipelineReflection)
        return std::unexpected(PipelineReflection.error().Append("Failed to build graphics pipeline reflection"));

    return ShaderGraphicsProgram{
        .Code                   = std::move(Code),
        .VertexEntryPointName   = std::move(VertexEntryPointName),
        .FragmentEntryPointName = std::move(FragmentEntryPointName),
        .Reflection             = std::move(*PipelineReflection),
    };
}

[[nodiscard]] auto SlangBackend::CompileCompute(const ComputeCompileDesc& Desc)
    -> std::expected<ShaderComputeProgram, ErrorMessage> {
    if (!m_bInitialized)
        if (auto R = Init(); !R)
            return std::unexpected(std::move(R.error()));

    if (Desc.Compute.EntryPoint.empty())
        return std::unexpected(ErrorMessage("Compute shader compile requires a non-empty entry point"));

    const std::array ShaderEntries{&Desc.Compute};
    auto             Session =
        CreateSession(m_GlobalSession.get(), m_CompilerOptions, Desc.IncludeDirs, ShaderEntries, false, Desc.Target);
    if (!Session)
        return std::unexpected(std::move(Session.error()));

    Slang::ComPtr<slang::IBlob> DiagBlob;
    std::vector<String>         SourceStorage;

    auto Module = LoadModuleFromSource(Session->get(), Desc.Compute, SourceStorage, DiagBlob);
    if (!Module)
        return std::unexpected(Module.error().Append(
            Format("Compute shader '{}'/'{}'", Desc.Compute.SourcePath.string(), Desc.Compute.EntryPoint)));

    auto EntryPoint = FindEntryPoint(*Module, Desc.Compute);
    if (!EntryPoint)
        return std::unexpected(std::move(EntryPoint.error()));

    std::vector<slang::IComponentType*> Components;
    Components.push_back(*Module);
    Components.push_back(EntryPoint->get());

    auto Program = LinkProgramAndGetCode(Session->get(), Desc.Target, Components, DiagBlob);
    if (!Program)
        return std::unexpected(std::move(Program.error()));

    auto& [Linked, Code] = *Program;
    auto* Layout         = Linked->getLayout(0);
    if (!Layout)
        return std::unexpected(ErrorMessage("Compiled compute shader is missing linked reflection layout"));

    auto* EntryInfo = Layout->findEntryPointByName(Desc.Compute.EntryPoint.c_str());
    if (!EntryInfo)
        return std::unexpected(
            ErrorMessage(Format("Linked compute reflection is missing entry point '{}'", Desc.Compute.EntryPoint)));

    if (ToShaderStage(EntryInfo->getStage()) != ShaderStage::Compute)
        return std::unexpected(ErrorMessage(Format("Entry point '{}' is not a compute shader", EntryInfo->getName())));

    if (Desc.Target == ShaderTarget::MetalLib)
        return ShaderComputeProgram{.Code = std::move(Code), .ComputeEntryPointName = String(EntryInfo->getName())};

    return BuildComputeShaderReflection(Layout, EntryInfo)
        .transform_error(
            [](const ErrorMessage& Error) { return Error.Append("Failed to build compute pipeline reflection"); })
        .transform([&](ShaderReflection&& PipelineReflection) {
            return ShaderComputeProgram{
                .Code                  = std::move(Code),
                .ComputeEntryPointName = String(EntryInfo->getName()),
                .Reflection            = std::move(PipelineReflection),
            };
        });
}

[[nodiscard]] auto SlangBackend::CompileRayTracing(const RayTracingCompileDesc& Desc)
    -> std::expected<ShaderRayTracingProgram, ErrorMessage> {
    if (!m_bInitialized)
        if (auto R = Init(); !R)
            return std::unexpected(std::move(R.error()));

    if (Desc.RayGeneration.EntryPoint.empty())
        return std::unexpected(ErrorMessage("Ray-tracing shader compile requires a ray-generation entry point"));
    if (Desc.MissEntries.empty())
        return std::unexpected(ErrorMessage("Ray-tracing shader compile requires at least one miss entry point"));
    if (Desc.HitGroups.empty())
        return std::unexpected(ErrorMessage("Ray-tracing shader compile requires at least one hit group"));

    for (Uint32 GroupIndex = 0; GroupIndex < Desc.HitGroups.size(); ++GroupIndex) {
        const auto& Group = Desc.HitGroups[GroupIndex];
        if (!Group.ClosestHit.has_value() || Group.ClosestHit->EntryPoint.empty()) {
            return std::unexpected(
                ErrorMessage(Format("Ray-tracing hit group {} requires a closest-hit entry point", GroupIndex)));
        }
        if (Group.Type == ShaderRayTracingHitGroupType::Triangles && Group.Intersection.has_value()) {
            return std::unexpected(ErrorMessage(
                Format("Triangle ray-tracing hit group {} must not declare an intersection entry point", GroupIndex)));
        }
        if (Group.Type == ShaderRayTracingHitGroupType::Procedural && !Group.Intersection.has_value()) {
            return std::unexpected(ErrorMessage(
                Format("Procedural ray-tracing hit group {} requires an intersection entry point", GroupIndex)));
        }
    }

    std::vector<const ShaderEntry*> ShaderEntries{&Desc.RayGeneration};
    for (const auto& Entry : Desc.MissEntries)
        ShaderEntries.push_back(&Entry);
    for (const auto& Group : Desc.HitGroups) {
        ShaderEntries.push_back(&*Group.ClosestHit);
        if (Group.AnyHit)
            ShaderEntries.push_back(&*Group.AnyHit);
        if (Group.Intersection)
            ShaderEntries.push_back(&*Group.Intersection);
    }
    for (const auto& Entry : Desc.CallableEntries)
        ShaderEntries.push_back(&Entry);

    auto Session = CreateSession(
        m_GlobalSession.get(), m_CompilerOptions, Desc.IncludeDirs, ShaderEntries, true, ShaderTarget::SPIRV);
    if (!Session)
        return std::unexpected(std::move(Session.error()));

    struct LoadedModule {
        Path            SourcePath = {};
        slang::IModule* Module     = nullptr;
    };
    struct LoadedEntry {
        const ShaderEntry*                Request       = nullptr;
        ShaderStage                       ExpectedStage = ShaderStage::Unknown;
        StringView                        StageName     = {};
        Slang::ComPtr<slang::IEntryPoint> EntryPoint    = {};
    };
    struct LoadedHitGroup {
        ShaderRayTracingHitGroupType Type         = ShaderRayTracingHitGroupType::Unknown;
        std::optional<Uint32>        ClosestHit   = std::nullopt;
        std::optional<Uint32>        AnyHit       = std::nullopt;
        std::optional<Uint32>        Intersection = std::nullopt;
    };

    Slang::ComPtr<slang::IBlob> DiagBlob;
    std::vector<String>         SourceStorage = {};
    std::vector<LoadedModule>   Modules       = {};
    std::vector<LoadedEntry>    Entries       = {};

    auto LoadEntry = [&](const ShaderEntry& Entry,
                         ShaderStage        ExpectedStage,
                         StringView         StageName) -> std::expected<Uint32, ErrorMessage> {
        const Path      NormalizedPath = Entry.SourcePath.lexically_normal();
        slang::IModule* Module         = nullptr;
        for (const auto& Loaded : Modules) {
            if (Loaded.SourcePath == NormalizedPath) {
                Module = Loaded.Module;
                break;
            }
        }
        if (!Module) {
            auto LoadedModuleResult = LoadModuleFromSource(Session->get(), Entry, SourceStorage, DiagBlob);
            if (!LoadedModuleResult)
                return std::unexpected(LoadedModuleResult.error().Append(
                    Format("Ray-tracing {} shader '{}'/'{}'", StageName, Entry.SourcePath.string(), Entry.EntryPoint)));
            Module = *LoadedModuleResult;
            Modules.emplace_back(LoadedModule{.SourcePath = NormalizedPath, .Module = Module});
        }

        auto EntryPoint = FindEntryPoint(Module, Entry);
        if (!EntryPoint)
            return std::unexpected(std::move(EntryPoint.error()));

        Entries.emplace_back(LoadedEntry{
            .Request       = &Entry,
            .ExpectedStage = ExpectedStage,
            .StageName     = StageName,
            .EntryPoint    = std::move(*EntryPoint),
        });
        return static_cast<Uint32>(Entries.size() - 1);
    };

    auto RayGeneration = LoadEntry(Desc.RayGeneration, ShaderStage::RayGeneration, "Ray-generation");
    if (!RayGeneration)
        return std::unexpected(std::move(RayGeneration.error()));

    std::vector<Uint32> MissEntries = {};
    MissEntries.reserve(Desc.MissEntries.size());
    for (const auto& Entry : Desc.MissEntries) {
        auto Miss = LoadEntry(Entry, ShaderStage::Miss, "Miss");
        if (!Miss)
            return std::unexpected(std::move(Miss.error()));
        MissEntries.push_back(*Miss);
    }

    std::vector<LoadedHitGroup> HitGroups = {};
    HitGroups.reserve(Desc.HitGroups.size());
    for (const auto& Group : Desc.HitGroups) {
        LoadedHitGroup LoadedGroup{.Type = Group.Type};
        auto           ClosestHit = LoadEntry(*Group.ClosestHit, ShaderStage::ClosestHit, "Closest-hit");
        if (!ClosestHit)
            return std::unexpected(std::move(ClosestHit.error()));
        LoadedGroup.ClosestHit = *ClosestHit;

        if (Group.AnyHit.has_value()) {
            auto AnyHit = LoadEntry(*Group.AnyHit, ShaderStage::AnyHit, "Any-hit");
            if (!AnyHit)
                return std::unexpected(std::move(AnyHit.error()));
            LoadedGroup.AnyHit = *AnyHit;
        }
        if (Group.Intersection.has_value()) {
            auto Intersection = LoadEntry(*Group.Intersection, ShaderStage::Intersection, "Intersection");
            if (!Intersection)
                return std::unexpected(std::move(Intersection.error()));
            LoadedGroup.Intersection = *Intersection;
        }
        HitGroups.emplace_back(std::move(LoadedGroup));
    }

    std::vector<Uint32> CallableEntries = {};
    CallableEntries.reserve(Desc.CallableEntries.size());
    for (const auto& Entry : Desc.CallableEntries) {
        auto Callable = LoadEntry(Entry, ShaderStage::Callable, "Callable");
        if (!Callable)
            return std::unexpected(std::move(Callable.error()));
        CallableEntries.push_back(*Callable);
    }

    std::vector<slang::IComponentType*> Components = {};
    Components.reserve(Modules.size() + Entries.size());
    for (const auto& Module : Modules)
        Components.push_back(Module.Module);
    for (const auto& Entry : Entries)
        Components.push_back(Entry.EntryPoint.get());

    auto Program = LinkProgramAndGetCode(Session->get(), ShaderTarget::SPIRV, Components, DiagBlob);
    if (!Program)
        return std::unexpected(std::move(Program.error()));

    auto& [Linked, Code] = *Program;
    auto* Layout         = Linked->getLayout(0);
    if (!Layout)
        return std::unexpected(ErrorMessage("Compiled ray-tracing shader is missing linked reflection layout"));

    std::vector<slang::EntryPointReflection*> EntryPointInfos(Entries.size(), nullptr);
    auto ResolveEntry = [&](Uint32 EntryIndex) -> std::expected<String, ErrorMessage> {
        const auto& Entry     = Entries[EntryIndex];
        auto*       EntryInfo = Layout->findEntryPointByName(Entry.Request->EntryPoint.c_str());
        if (!EntryInfo) {
            return std::unexpected(ErrorMessage(Format("Linked ray-tracing reflection is missing {} entry point '{}'",
                                                       Entry.StageName,
                                                       Entry.Request->EntryPoint)));
        }
        if (ToShaderStage(EntryInfo->getStage()) != Entry.ExpectedStage) {
            return std::unexpected(
                ErrorMessage(Format("Entry point '{}' is not a {} shader", EntryInfo->getName(), Entry.StageName)));
        }
        EntryPointInfos[EntryIndex] = EntryInfo;
        return String(EntryInfo->getName());
    };

    auto RayGenerationName = ResolveEntry(*RayGeneration);
    if (!RayGenerationName)
        return std::unexpected(std::move(RayGenerationName.error()));

    std::vector<String> MissNames = {};
    MissNames.reserve(MissEntries.size());
    for (const auto EntryIndex : MissEntries) {
        auto Name = ResolveEntry(EntryIndex);
        if (!Name)
            return std::unexpected(std::move(Name.error()));
        MissNames.emplace_back(std::move(*Name));
    }

    std::vector<ShaderRayTracingHitGroup> ProgramHitGroups = {};
    ProgramHitGroups.reserve(HitGroups.size());
    for (const auto& Group : HitGroups) {
        ShaderRayTracingHitGroup ProgramGroup{.Type = Group.Type};
        auto                     ClosestName = ResolveEntry(*Group.ClosestHit);
        if (!ClosestName)
            return std::unexpected(std::move(ClosestName.error()));
        ProgramGroup.ClosestHitEntryPointName = std::move(*ClosestName);
        if (Group.AnyHit.has_value()) {
            auto AnyName = ResolveEntry(*Group.AnyHit);
            if (!AnyName)
                return std::unexpected(std::move(AnyName.error()));
            ProgramGroup.AnyHitEntryPointName = std::move(*AnyName);
        }
        if (Group.Intersection.has_value()) {
            auto IntersectionName = ResolveEntry(*Group.Intersection);
            if (!IntersectionName)
                return std::unexpected(std::move(IntersectionName.error()));
            ProgramGroup.IntersectionEntryPointName = std::move(*IntersectionName);
        }
        ProgramHitGroups.emplace_back(std::move(ProgramGroup));
    }

    std::vector<String> CallableNames = {};
    CallableNames.reserve(CallableEntries.size());
    for (const auto EntryIndex : CallableEntries) {
        auto Name = ResolveEntry(EntryIndex);
        if (!Name)
            return std::unexpected(std::move(Name.error()));
        CallableNames.emplace_back(std::move(*Name));
    }

    return BuildRayTracingShaderReflection(Layout, EntryPointInfos)
        .transform_error(
            [](const ErrorMessage& Error) { return Error.Append("Failed to build ray-tracing pipeline reflection"); })
        .transform([&](ShaderReflection&& PipelineReflection) {
            return ShaderRayTracingProgram{
                .Code                        = std::move(Code),
                .RayGenerationEntryPointName = std::move(*RayGenerationName),
                .MissEntryPointNames         = std::move(MissNames),
                .HitGroups                   = std::move(ProgramHitGroups),
                .CallableEntryPointNames     = std::move(CallableNames),
                .Reflection                  = std::move(PipelineReflection),
            };
        });
}

[[nodiscard]] auto SlangBackend::Init() -> std::expected<void, ErrorMessage> {
    if (auto Rc = slang::createGlobalSession(m_GlobalSession.writeRef()); SLANG_FAILED(Rc)) {
        return std::unexpected(ErrorMessage(Format("Failed to create Slang global session (error code: {})", Rc)));
    }
    m_CompilerOptions = ResolveCompilerOptions();
    m_bInitialized    = true;
    return {};
}

} // namespace SoulEngine
