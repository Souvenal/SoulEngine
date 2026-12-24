soul_module("RHIMetal", {
    deps = {"RHI"},
    impl = {
        deps = {"Core", "RHI", "WindowSystem"},
        packages = {"metal-cpp", "glfw", "entt"},
    },
    tests = {additional_packages = {"metal-cpp"}},
})

target("RHIMetal.Impl")
    add_files("MetalWindow.mm")
    add_frameworks("QuartzCore", "AppKit")
