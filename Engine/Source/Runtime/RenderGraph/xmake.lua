soul_module("RenderGraph", {
    deps = {"Core", "RHI", "ShaderCompiler", "TaskGraph"},
    packages = {"magic_enum", "entt"},
    impl = {
        deps     = {"Core", "RHI", "ShaderCompiler", "TaskGraph"},
        packages = {"magic_enum", "entt"},
    },
    tests = {additional_deps = {"RHI", "RHIVulkan", "TaskGraph"}},
})
