target("VertexInputDirect")
    set_kind("binary")
    set_default(false)
    add_files("main.cpp")
    add_deps("Core", "Core.Impl", "WindowSystem", "WindowSystem.Impl", "RHI", "RHI.Impl",
             "RHIVulkan", "RHIVulkan.Impl", "ShaderCompiler", "ShaderCompiler.Impl", "TaskGraph", "TaskGraph.Impl")
    add_packages("imgui", "slang")
    soul_add_package_rpath({"slang"})
    set_rundir("$(projectdir)/Applications/VertexInputDirect")
