soul_module("RHIMetal", {
    deps = {"RHI"},
    impl = {
        deps = {"Core", "RHI", "WindowSystem", "TaskGraph", "Shader"},
        packages = {"metal-cpp", "glfw", "entt", "magic_enum", "spirv-cross"},
    },
    tests = {additional_deps = {"TaskGraph", "ShaderCompiler"}, additional_packages = {"metal-cpp", "slang"}, rpath_packages = {"slang"}},
})

target("RHIMetal.Impl")
    add_files("MetalWindow.mm")
    add_frameworks("QuartzCore", "AppKit")
