soul_module("RHI", {
    deps     = {"Core", "Shader", "WindowSystem", "TaskGraph"},
    packages = {"magic_enum", "imgui", "imgui-club", "hlslpp"},
    impl = {
        deps     = {"Core", "Shader", "WindowSystem"},
        packages = {"magic_enum", "imgui", "imgui-club", "hlslpp"},
    },
    tests = {
        additional_deps = {"WindowSystem"},
    },
})
