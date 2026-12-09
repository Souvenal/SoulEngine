/// @file   Yaml.cppm
/// @brief  libyaml-backed YAML document reader: validated-subset parsing into an owned node tree,
///         plus descriptor-based field assignment shared by YAML-driven record loading.

module;

#include <hlsl++.h>

export module Core.Util.Yaml;

export import Core.Util.Types;
export import Core.Util.Reflection;
export import Core.Util.Error;
import std;

namespace SoulEngine {

/// @brief One node of a parsed YAML document tree.
///
/// Query the node kind with IsScalar(), IsSequence(), or IsMap() before reading its value.
export class YamlNode {
    friend class YamlParser;

  public:
    using Mapping  = std::vector<std::pair<String, UPtr<YamlNode>>>;
    using Sequence = std::vector<UPtr<YamlNode>>;

    [[nodiscard]] auto IsNull() const -> bool;

    [[nodiscard]] auto IsScalar() const -> bool;

    [[nodiscard]] auto IsSequence() const -> bool;

    [[nodiscard]] auto IsMap() const -> bool;

    [[nodiscard]] auto Scalar() const -> String;

    /// @brief 1-based source location of this node within the originating document,
    /// formatted as "line L, column C" for diagnostics.
    [[nodiscard]] auto Location() const -> String;

    /// @brief Decode the node as T. Scalar types require a scalar node; hlslpp vector
    /// types require a sequence of exactly that many numbers. Returns nullopt on mismatch.
    template <typename T>
    [[nodiscard]] auto As() const -> std::optional<T> {
        if constexpr (std::same_as<T, hlslpp::float3> || std::same_as<T, hlslpp::float4>) {
            constexpr std::size_t ComponentCount = std::same_as<T, hlslpp::float3> ? 3 : 4;
            const auto*           SequenceValue  = std::get_if<Sequence>(&m_Value);
            if (!SequenceValue || SequenceValue->size() != ComponentCount)
                return std::nullopt;
            float Components[ComponentCount] = {};
            for (std::size_t Index = 0; Index < ComponentCount; ++Index) {
                const auto Component = (*SequenceValue)[Index]->As<float>();
                if (!Component)
                    return std::nullopt;
                Components[Index] = *Component;
            }
            if constexpr (std::same_as<T, hlslpp::float3>)
                return hlslpp::float3(Components[0], Components[1], Components[2]);
            else
                return hlslpp::float4(Components[0], Components[1], Components[2], Components[3]);
        } else {
            const auto* ScalarValue = std::get_if<String>(&m_Value);
            if (!ScalarValue)
                return std::nullopt;

            if constexpr (std::same_as<T, String>) {
                return *ScalarValue;
            } else if constexpr (std::same_as<T, float>) {
                const StringView Text   = *ScalarValue;
                float            Result = {};
                const auto       Start  = Text.starts_with('+') ? Text.data() + 1 : Text.data();
                const auto       EndPtr = Text.data() + Text.size();
                const auto [End, Error] = std::from_chars(Start, EndPtr, Result, std::chars_format::general);
                if (Error != std::errc{} || End != EndPtr || !std::isfinite(Result))
                    return std::nullopt;
                return Result;
            } else if constexpr (std::same_as<T, bool>) {
                const StringView Text = *ScalarValue;
                if (Text == "true" || Text == "True" || Text == "TRUE")
                    return true;
                if (Text == "false" || Text == "False" || Text == "FALSE")
                    return false;
                return std::nullopt;
            } else {
                static_assert(!sizeof(T), "unsupported YamlNode value type");
            }
        }
    }

    [[nodiscard]] auto Size() const -> std::size_t;

    [[nodiscard]] auto size() const -> std::size_t;

    /// @brief Look up a mapping entry by key. Returns nullopt for non-mappings and missing keys.
    [[nodiscard]] auto operator[](StringView Key) const -> std::optional<std::reference_wrapper<const YamlNode>>;

    /// @brief Child nodes of a mapping (values only) or sequence, in document order.
    [[nodiscard]] auto Values() const -> std::vector<std::reference_wrapper<const YamlNode>>;

    /// @brief Key/value pairs of a mapping in document order; empty for non-mappings.
    [[nodiscard]] auto Items() const -> const Mapping&;

  private:
    explicit YamlNode(String Value);
    explicit YamlNode(Mapping Value);
    explicit YamlNode(Sequence Value);

    Uint32                                  m_Line   = 0;
    Uint32                                  m_Column = 0;
    std::variant<String, Mapping, Sequence> m_Value;
};

/// @brief An owned, validated YAML document tree loaded from a file.
///
/// Parsing accepts a single-document subset: no anchors, aliases, explicit tags, or directives, and duplicate
/// mapping keys are rejected with line/column information.
export class YamlDocument {
  public:
    /// @brief Read a YAML file and decode it into an owned node tree.
    [[nodiscard]] static auto Create(const Path& FilePath) -> std::expected<YamlDocument, ErrorMessage>;

    YamlDocument()                                       = default;
    YamlDocument(const YamlDocument&)                    = delete;
    auto operator=(const YamlDocument&) -> YamlDocument& = delete;

    YamlDocument(YamlDocument&& Other) noexcept;

    auto operator=(YamlDocument&& Other) noexcept -> YamlDocument&;

    [[nodiscard]] auto Root() const -> const YamlNode&;

  private:
    UPtr<YamlNode> m_Root = {};
};

/// @brief Decode a YAML node as the descriptor's field type and assign it through the descriptor.
///
/// The YAML side is untyped; the target type comes from the descriptor. Fails when the node does not
/// decode as that type or the descriptor rejects the value.
export [[nodiscard]] auto AssignYamlField(const FieldDescriptor& Field, void* Object, const YamlNode& Value)
    -> std::expected<void, ErrorMessage>;

} // namespace SoulEngine
