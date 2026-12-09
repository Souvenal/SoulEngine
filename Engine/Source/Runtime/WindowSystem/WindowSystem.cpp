module WindowSystem;

import Core;
import WindowSystem.Glfw;
import std;

namespace SoulEngine {

[[nodiscard]] auto CreateWindowSystem() -> std::expected<UPtr<IWindowSystem>, ErrorMessage> {
    return GlfwWindowSystem::Create();
}

} // namespace SoulEngine
