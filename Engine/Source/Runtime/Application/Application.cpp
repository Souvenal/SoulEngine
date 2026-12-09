module;

module Application.Interface;

import Core;
import Scene;
import std;

namespace SoulEngine {

// Application::Create — static factory

UPtr<Application> g_CurrentApplication = nullptr;

[[nodiscard]] auto Application::Create(StringView Name) -> std::expected<UPtr<Application>, ErrorMessage> {
    const auto CreateCandidate = [Name]() -> std::expected<UPtr<Application>, ErrorMessage> {
        auto App = ApplicationFactory::Get().Create(Name);
        if (!App) {
            String Supported;
            auto   Names = ApplicationFactory::Get().Keys();
            for (std::size_t i = 0; i < Names.size(); ++i) {
                if (i > 0)
                    Supported += ", ";
                Supported += Names[i];
            }
            return std::unexpected(ErrorMessage(Format("Unknown application: '{}'. Available: {}", Name, Supported)));
        }
        App->m_Name          = String(Name);
        App->m_RootDirectory = (EnginePaths::Get().ApplicationsRootDirPath() / Name).lexically_normal();
        return App;
    };
    const auto LoadDefaultScene = [](UPtr<Application> App) -> std::expected<UPtr<Application>, ErrorMessage> {
        const auto ScenePath = App->m_RootDirectory / "Scene.yaml";
        auto       Loaded    = Scene::LoadFromFile(ScenePath).transform_error(
            [](const ErrorMessage& Error) { return Error.Append("Default Scene document load failed"); });
        if (!Loaded)
            return std::unexpected(std::move(Loaded.error()));
        App->m_Scene = std::move(Loaded->first);
        for (const auto& Warning : Loaded->second.Warnings)
            LogWarning("Default Scene warning at '{}': {}", Warning.Location, Warning.Message);
        return App;
    };
    return CreateCandidate().and_then(LoadDefaultScene);
}

/// @brief Open an application immediately, preserving the current application
/// when the requested application cannot be created or loaded.
[[nodiscard]] auto OpenApplication(StringView Name) -> std::expected<void, ErrorMessage> {
    return Application::Create(Name)
        .transform([](UPtr<Application>&& NewApplication) { g_CurrentApplication = std::move(NewApplication); })
        .transform_error([](const ErrorMessage& Error) { return Error.Append("Application creation failed"); });
}

/// @brief Return the currently active application, or null before startup and
/// after shutdown.
[[nodiscard]] auto GetCurrentApplication() -> Application* {
    return g_CurrentApplication.get();
}

/// @brief Destroy the current application.
auto CloseApplication() -> void {
    g_CurrentApplication.reset();
}

} // namespace SoulEngine
