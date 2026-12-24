soul_module("RHIMetal", {
    deps = {"RHI"},
    impl = {
        deps = {"Core", "RHI", "WindowSystem", "TaskGraph"},
        packages = {"metal-cpp", "glfw", "entt", "magic_enum"},
    },
    tests = {additional_deps = {"TaskGraph"}, additional_packages = {"metal-cpp"}},
})

target("RHIMetal.Impl")
    add_files("MetalWindow.mm")
    add_frameworks("QuartzCore", "AppKit")
