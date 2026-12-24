soul_module("RHIMetal", {
    deps = {"RHI"},
    impl = {
        deps = {"Core", "RHI", "WindowSystem"},
        packages = {"metal-cpp"},
    },
    tests = {additional_packages = {"metal-cpp"}},
})
