module WindowSystem;

import Core;
import std;

namespace SoulEngine {

[[nodiscard]] auto CreateWindowSystem() -> std::expected<UPtr<IWindowSystem>, ErrorMessage> {
    return GlfwWindowSystem::Create().transform(
        [](UPtr<GlfwWindowSystem> Window) { return UPtr<IWindowSystem>{std::move(Window)}; });
}

} // namespace SoulEngine
