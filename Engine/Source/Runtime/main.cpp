// Required while EngineLoop's ownership chain reaches Scene's exposed entt::registry. Constructing EngineLoop
// can instantiate that lifetime chain in this translation unit.
#include <entt/entt.hpp>

import Core;
import Launch;
import std;

auto main(int argc, char* argv[]) -> int {
    using namespace SoulEngine;

    std::span CmdLineArgs{argv, static_cast<std::size_t>(argc)};

    EngineLoop GEngineLoop;

    StringView Stage = "PreInit";
    const auto Init  = [&]() -> std::expected<void, ErrorMessage> {
        Stage = "Init";
        return GEngineLoop.Init();
    };
    const auto Startup = GEngineLoop.PreInit(CmdLineArgs).and_then(Init);
    if (!Startup) {
        LogError("{}", Startup.error().ToString());
        LogInfo("Engine exited after `{}`", Stage);
        return 1;
    }

    GEngineLoop.Run();
    LogInfo("Engine exited after `Run`");
    return 0;
}
