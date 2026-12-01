export module Core.Util.Types;

import std;

namespace SoulEngine {

export using Int8  = std::int8_t;
export using Int16 = std::int16_t;
export using Int32 = std::int32_t;
export using Int64 = std::int64_t;

export using Uint8  = std::uint8_t;
export using Uint16 = std::uint16_t;
export using Uint32 = std::uint32_t;
export using Uint64 = std::uint64_t;

/// @brief A type identifier scoped to the current process.
export using TypeId = Uint64;

[[nodiscard]] auto AllocateTypeId() noexcept -> TypeId {
    static std::atomic<TypeId> Next{1};
    return Next.fetch_add(1, std::memory_order_relaxed);
}

/// @brief Returns the process-local ID assigned on the first call for T. Callable from any thread.
export template <typename T>
[[nodiscard]] auto TypeIdOf() noexcept -> TypeId {
    static const TypeId Id = AllocateTypeId();
    return Id;
}

// Binary16 is optional in C++23. The compiler macro selects the alias from the std module, with _Float16
// as the fallback on targets that provide it.
#if defined(__STDCPP_FLOAT16_T__)
export using Float16 = std::float16_t;
#elif defined(__FLT16_MANT_DIG__) && __FLT16_MANT_DIG__ == 11
export using Float16 = _Float16;
#else
#error "SoulEngine Float16 requires std::float16_t or compiler support for _Float16"
#endif

// Keep the same types as ordinary floating-point literals and existing engine APIs.
export using Float32 = float;
export using Float64 = double;

static_assert(sizeof(Float16) == 2);
static_assert(sizeof(Float32) == 4 && std::numeric_limits<Float32>::is_iec559);
static_assert(sizeof(Float64) == 8 && std::numeric_limits<Float64>::is_iec559);

/// @brief Axis-aligned rectangle represented by its minimum and maximum coordinates.
export template <typename T>
struct Rect {
    T MinX = {};
    T MinY = {};
    T MaxX = {};
    T MaxY = {};
};

export using String     = std::string;
export using StringView = std::string_view;

export using Path = std::filesystem::path;

// Format wrapper avoids ambiguous std::format when both import std; (modules) and #include-based standard
// library headers (e.g. Vulkan/GLFW/VMA) are present.
export template <typename... Args>
[[nodiscard]] auto Format(std::format_string<Args...> Fmt, Args&&... InArgs) -> String {
    return std::format(Fmt, std::forward<Args>(InArgs)...);
}

export template <typename T>
using UPtr = std::unique_ptr<T>;

export template <typename T>
using SPtr = std::shared_ptr<T>;

} // namespace SoulEngine
