// Required while EngineLoop's ownership chain reaches Scene's exposed entt::registry. Constructing EngineLoop
// can instantiate that lifetime chain in this translation unit.
#include <entt/entt.hpp>

import Core;
import Launch;
import std;

auto main(int argc, char* argv[]) -> int {
    using namespace SoulEngine;

    std::span CmdLineArgs{argv, static_cast<std::size_t>(argc)};

    StringView Stage    = "PreInit";
    int        ExitCode = 0;
    {
        EngineLoop GEngineLoop;
        const auto Init = [&GEngineLoop, &Stage]() -> std::expected<void, ErrorMessage> {
            Stage = "Init";
            return GEngineLoop.Init();
        };
        if (const auto Startup = GEngineLoop.PreInit(CmdLineArgs).and_then(Init); !Startup) {
            LogError("{}", Startup.error().ToString());
            ExitCode = 1;
        } else {
            Stage = "Run";
            GEngineLoop.Run();
        }
    }

    LogInfo("Engine exited after `{}`", Stage);
    return ExitCode;
}
