target("ImGuiMetal")
    set_kind("static")
    add_packages("imgui", "imgui-metal")
    add_files("MTLImGui.mm")
    add_mxxflags("-fobjc-arc")
    add_frameworks("Metal", "QuartzCore", "AppKit")

soul_module("RHIMetal", {
    deps = {"RHI", "WindowSystem", "Shader"},
    impl = {
        deps = {"Core", "RHI", "WindowSystem", "TaskGraph", "Shader", "ImGuiMetal"},
        packages = {"glfw", "entt", "magic_enum", "spirv-cross", "imgui", "imgui-club", "imgui-metal"},
    },
    tests = {additional_deps = {"TaskGraph", "ShaderCompiler"}, additional_packages = {"metal-cpp", "slang"}, rpath_packages = {"slang"}},
})

target("RHIMetal")
    add_packages("metal-cpp", {defines = {}})

target("RHIMetal.Impl")
    -- Emit metal-cpp's implementation once in MTLRenderDevice.cpp, independent of the number of modules.
    add_packages("metal-cpp", {defines = {}})
    add_files("MTLWindow.mm")
    add_frameworks("QuartzCore", "AppKit")
