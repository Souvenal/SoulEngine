target("MetalCpp")
    set_kind("static")

    add_packages("metal-cpp", {defines = {}})
    add_files("MetalCpp.cpp")
    add_frameworks("Metal", "QuartzCore", "Foundation")

target("ImGuiMetal")
    set_kind("static")
    add_packages("imgui", "imgui-metal")
    add_files("MTLImGui.mm")
    add_mxxflags("-fobjc-arc")
    add_frameworks("Metal", "QuartzCore", "AppKit")

soul_module("RHIMetal", {
    deps = {"RHI", "WindowSystem", "Shader", "MetalCpp"},
    packages = {"metal-cpp"},
    impl = {
        deps = {"Core", "RHI", "WindowSystem", "TaskGraph", "Shader", "ImGuiMetal", "MetalCpp"},
        packages = {"glfw", "entt", "magic_enum", "spirv-cross", "imgui", "imgui-club", "imgui-metal", "metal-cpp"},
    },
    tests = {additional_deps = {"TaskGraph", "ShaderCompiler"}, additional_packages = {"metal-cpp", "slang"}, rpath_packages = {"slang"}},
})

target("RHIMetal.Impl")
    add_deps("MetalCpp")
    add_files("MTLWindow.mm")
    add_frameworks("QuartzCore", "AppKit")
