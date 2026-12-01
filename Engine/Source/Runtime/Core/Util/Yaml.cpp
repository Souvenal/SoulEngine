module;

#include <hlsl++.h>
#include <yaml.h>

module Core.Util.Yaml;

import Core.Util.IO;
import std;

namespace SoulEngine {

class YamlParser {
  public:
    /// @brief Parse a single native document while the input bytes remain alive.
    [[nodiscard]] static auto Parse(const String& Source) -> std::expected<yaml_document_t, ErrorMessage> {
        const auto Bytes =
            std::span<const unsigned char>(reinterpret_cast<const unsigned char*>(Source.data()), Source.size());
        return Create(Bytes).and_then(&YamlParser::LoadToDocument);
    }

    [[nodiscard]] static auto Create(std::span<const unsigned char> Source) -> std::expected<YamlParser, ErrorMessage> {
        YamlParser Result = {};
        if (!yaml_parser_initialize(&Result.m_Parser))
            return std::unexpected(ErrorMessage("Failed to initialize YAML parser"));
        Result.m_Initialized = true;
        Result.m_Source      = Source;
        return Result;
    }

    /// @brief Load the native document after validating the input event stream.
    [[nodiscard]] auto LoadToDocument() -> std::expected<yaml_document_t, ErrorMessage> {
        return Validate().and_then(
            [this]() -> std::expected<yaml_document_t, ErrorMessage> { return LoadValidatedDocument(); });
    }

    /// @brief Decode a native node and its children into an owned YAML node.
    [[nodiscard]] static auto DecodeNode(yaml_document_t* Document, int Id)
        -> std::expected<UPtr<YamlNode>, ErrorMessage> {
        const auto* Node = Document && Id != 0 ? yaml_document_get_node(Document, Id) : nullptr;
        if (!Node)
            return std::unexpected(ErrorMessage("YAML node does not exist"));

        // Attach the 1-based source location so diagnostics can point into the document.
        const auto WithLocation = [&Node](UPtr<YamlNode> Result) -> UPtr<YamlNode> {
            Result->m_Line   = static_cast<Uint32>(Node->start_mark.line + 1);
            Result->m_Column = static_cast<Uint32>(Node->start_mark.column + 1);
            return Result;
        };

        if (Node->type == YAML_SCALAR_NODE) {
            return WithLocation(std::make_unique<YamlNode>(
                YamlNode{String(reinterpret_cast<const char*>(Node->data.scalar.value), Node->data.scalar.length)}));
        }

        if (Node->type == YAML_SEQUENCE_NODE) {
            YamlNode::Sequence Result = {};
            Result.reserve(static_cast<std::size_t>(Node->data.sequence.items.top - Node->data.sequence.items.start));
            for (auto* Item = Node->data.sequence.items.start; Item != Node->data.sequence.items.top; ++Item) {
                auto Child = DecodeNode(Document, *Item);
                if (!Child)
                    return std::unexpected(Child.error());
                Result.emplace_back(std::move(Child.value()));
            }
            return WithLocation(std::make_unique<YamlNode>(YamlNode{std::move(Result)}));
        }

        if (Node->type == YAML_MAPPING_NODE) {
            YamlNode::Mapping Result = {};
            Result.reserve(static_cast<std::size_t>(Node->data.mapping.pairs.top - Node->data.mapping.pairs.start));
            std::unordered_set<String> Keys = {};
            for (auto* Pair = Node->data.mapping.pairs.start; Pair != Node->data.mapping.pairs.top; ++Pair) {
                auto Key = DecodeNode(Document, Pair->key);
                if (!Key)
                    return std::unexpected(Key.error());
                if (!(*Key)->IsScalar())
                    return std::unexpected(ErrorMessage("YAML mapping keys must be scalar values"));

                auto KeyString = (*Key)->Scalar();
                if (!Keys.insert(KeyString).second) {
                    const auto* KeyNode = yaml_document_get_node(Document, Pair->key);
                    return std::unexpected(
                        ErrorMessage(Format("YAML mapping contains a duplicate key '{}' at line {}, column {}",
                                            KeyString,
                                            KeyNode->start_mark.line + 1,
                                            KeyNode->start_mark.column + 1)));
                }

                auto Value = DecodeNode(Document, Pair->value);
                if (!Value)
                    return std::unexpected(Value.error());
                Result.emplace_back(std::move(KeyString), std::move(Value.value()));
            }
            return WithLocation(std::make_unique<YamlNode>(YamlNode{std::move(Result)}));
        }

        return std::unexpected(ErrorMessage("YAML node has an unsupported type"));
    }

    ~YamlParser() {
        if (m_Initialized)
            yaml_parser_delete(&m_Parser);
    }

    YamlParser(const YamlParser&)                    = delete;
    auto operator=(const YamlParser&) -> YamlParser& = delete;

    YamlParser(YamlParser&& Other) noexcept
        : m_Parser(std::exchange(Other.m_Parser, {})),
          m_Source(std::exchange(Other.m_Source, {})),
          m_Initialized(std::exchange(Other.m_Initialized, false)) {}

    auto operator=(YamlParser&& Other) noexcept -> YamlParser& {
        if (this == &Other)
            return *this;
        std::swap(m_Parser, Other.m_Parser);
        std::swap(m_Source, Other.m_Source);
        std::swap(m_Initialized, Other.m_Initialized);
        return *this;
    }

  private:
    YamlParser() = default;

    /// @brief Reset the parser and load the document from the validated input.
    [[nodiscard]] auto LoadValidatedDocument() -> std::expected<yaml_document_t, ErrorMessage> {
        // The validation pass consumed the input stream and libyaml does not support rewinding or re-setting
        // the input on a used parser, so reset it first.
        yaml_parser_delete(&m_Parser);
        if (!yaml_parser_initialize(&m_Parser)) {
            m_Initialized = false;
            return std::unexpected(ErrorMessage("Failed to re-initialize YAML parser"));
        }

        yaml_parser_set_input_string(&m_Parser, m_Source.data(), m_Source.size());
        yaml_document_t Document = {};
        if (!yaml_parser_load(&m_Parser, &Document))
            return std::unexpected(ErrorMessage("Failed to load YAML document"));
        return Document;
    }

    [[nodiscard]] auto Validate() -> std::expected<void, ErrorMessage> {
        yaml_parser_set_input_string(&m_Parser, m_Source.data(), m_Source.size());

        std::size_t  DocumentCount = 0;
        yaml_event_t Event         = {};
        while (true) {
            if (!yaml_parser_parse(&m_Parser, &Event)) {
                const auto Problem =
                    m_Parser.problem ? StringView(m_Parser.problem) : StringView("unknown YAML parser error");
                const auto Context = m_Parser.context ? StringView(m_Parser.context) : StringView();
                if (Context.empty()) {
                    return std::unexpected(ErrorMessage(Format("{} at line {}, column {}",
                                                               Problem,
                                                               m_Parser.problem_mark.line + 1,
                                                               m_Parser.problem_mark.column + 1)));
                }
                return std::unexpected(ErrorMessage(Format("{}: {} at line {}, column {}",
                                                           Context,
                                                           Problem,
                                                           m_Parser.problem_mark.line + 1,
                                                           m_Parser.problem_mark.column + 1)));
            }

            const auto EventType          = Event.type;
            bool       InvalidFeature     = false;
            String     InvalidFeatureName = {};
            switch (EventType) {
            case YAML_DOCUMENT_START_EVENT:
                ++DocumentCount;
                if (Event.data.document_start.version_directive || Event.data.document_start.tag_directives.start) {
                    InvalidFeature     = true;
                    InvalidFeatureName = "YAML directives";
                }
                break;
            case YAML_ALIAS_EVENT:
                InvalidFeature     = true;
                InvalidFeatureName = "aliases";
                break;
            case YAML_SCALAR_EVENT:
                if (Event.data.scalar.anchor || Event.data.scalar.tag) {
                    InvalidFeature     = true;
                    InvalidFeatureName = Event.data.scalar.anchor ? "anchors" : "explicit tags";
                }
                break;
            case YAML_SEQUENCE_START_EVENT:
                if (Event.data.sequence_start.anchor || Event.data.sequence_start.tag) {
                    InvalidFeature     = true;
                    InvalidFeatureName = Event.data.sequence_start.anchor ? "anchors" : "explicit tags";
                }
                break;
            case YAML_MAPPING_START_EVENT:
                if (Event.data.mapping_start.anchor || Event.data.mapping_start.tag) {
                    InvalidFeature     = true;
                    InvalidFeatureName = Event.data.mapping_start.anchor ? "anchors" : "explicit tags";
                }
                break;
            default:
                break;
            }

            yaml_event_delete(&Event);
            if (InvalidFeature)
                return std::unexpected(ErrorMessage(Format("{} are not supported", InvalidFeatureName)));
            if (EventType == YAML_STREAM_END_EVENT)
                break;
        }
        if (DocumentCount != 1)
            return std::unexpected(
                ErrorMessage(Format("must contain exactly one YAML document; found {}", DocumentCount)));
        return {};
    }

    std::span<const unsigned char> m_Source      = {};
    yaml_parser_t                  m_Parser      = {};
    bool                           m_Initialized = false;
};

[[nodiscard]] auto YamlNode::IsNull() const -> bool {
    if (!IsScalar())
        return false;
    const auto Value = Scalar();
    return Value.empty() || Value == "~" || Value == "null" || Value == "Null" || Value == "NULL";
}

[[nodiscard]] auto YamlNode::IsScalar() const -> bool {
    return std::holds_alternative<String>(m_Value);
}

[[nodiscard]] auto YamlNode::IsSequence() const -> bool {
    return std::holds_alternative<Sequence>(m_Value);
}

[[nodiscard]] auto YamlNode::IsMap() const -> bool {
    return std::holds_alternative<Mapping>(m_Value);
}

[[nodiscard]] auto YamlNode::Scalar() const -> String {
    const auto* Value = std::get_if<String>(&m_Value);
    if (!Value)
        return {};
    return *Value;
}

[[nodiscard]] auto YamlNode::Location() const -> String {
    return Format("line {}, column {}", m_Line, m_Column);
}

[[nodiscard]] auto YamlNode::Size() const -> std::size_t {
    if (const auto* SequenceValue = std::get_if<Sequence>(&m_Value))
        return SequenceValue->size();
    if (const auto* MappingValue = std::get_if<Mapping>(&m_Value))
        return MappingValue->size();
    return 0;
}

[[nodiscard]] auto YamlNode::size() const -> std::size_t {
    return Size();
}

[[nodiscard]] auto YamlNode::operator[](StringView Key) const -> std::optional<std::reference_wrapper<const YamlNode>> {
    if (!IsMap())
        return std::nullopt;

    for (const auto& [EntryKey, EntryValue] : std::get<Mapping>(m_Value)) {
        if (EntryKey == Key)
            return std::optional<std::reference_wrapper<const YamlNode>>{*EntryValue};
    }
    return std::nullopt;
}

[[nodiscard]] auto YamlNode::Values() const -> std::vector<std::reference_wrapper<const YamlNode>> {
    std::vector<std::reference_wrapper<const YamlNode>> Result = {};
    if (const auto* MappingValue = std::get_if<Mapping>(&m_Value)) {
        Result.reserve(MappingValue->size());
        for (const auto& [Key, Value] : *MappingValue)
            Result.emplace_back(*Value);
        return Result;
    }
    if (const auto* SequenceValue = std::get_if<Sequence>(&m_Value)) {
        Result.reserve(SequenceValue->size());
        for (const auto& Value : *SequenceValue)
            Result.emplace_back(*Value);
    }
    return Result;
}

[[nodiscard]] auto YamlNode::Items() const -> const Mapping& {
    const auto* MappingValue = std::get_if<Mapping>(&m_Value);
    if (!MappingValue) {
        static const Mapping EmptyMapping = {};
        return EmptyMapping;
    }
    return *MappingValue;
}

YamlNode::YamlNode(String Value) : m_Value(std::move(Value)) {}

YamlNode::YamlNode(Mapping Value) : m_Value(std::move(Value)) {}

YamlNode::YamlNode(Sequence Value) : m_Value(std::move(Value)) {}

[[nodiscard]] auto YamlDocument::Create(const Path& FilePath) -> std::expected<YamlDocument, ErrorMessage> {
    const auto AddReadContext = [&FilePath](const ErrorMessage& Error) -> ErrorMessage {
        return Error.Append(Format("Error when reading '{}'", FilePath.string()));
    };
    const auto DecodeRoot = [&AddReadContext](yaml_document_t&& Native) -> std::expected<UPtr<YamlNode>, ErrorMessage> {
        // libyaml releases the document contents while the struct itself stays in the expected.
        const std::unique_ptr<yaml_document_t, decltype(&yaml_document_delete)> Contents(&Native, yaml_document_delete);
        const auto* Root = yaml_document_get_root_node(Contents.get());
        if (!Root)
            return std::unexpected(ErrorMessage("YAML document is empty"));
        const auto RootId = static_cast<int>(Root - Contents->nodes.start) + 1;
        return YamlParser::DecodeNode(Contents.get(), RootId).transform_error(AddReadContext);
    };
    return ReadFile(FilePath)
        .and_then(&YamlParser::Parse)
        .transform_error(AddReadContext)
        .and_then(DecodeRoot)
        .transform([](UPtr<YamlNode> Root) -> YamlDocument {
            YamlDocument Document = {};
            Document.m_Root       = std::move(Root);
            return Document;
        });
}

YamlDocument::YamlDocument(YamlDocument&& Other) noexcept : m_Root(std::exchange(Other.m_Root, {})) {}

auto YamlDocument::operator=(YamlDocument&& Other) noexcept -> YamlDocument& {
    if (this == &Other)
        return *this;
    std::swap(m_Root, Other.m_Root);
    return *this;
}

[[nodiscard]] auto YamlDocument::Root() const -> const YamlNode& {
    return *m_Root;
}

[[nodiscard]] auto AssignYamlField(const FieldDescriptor& Field, void* Object, const YamlNode& Value)
    -> std::expected<void, ErrorMessage> {
    std::optional<FieldValue> Converted   = {};
    String                    Expectation = {};
    switch (Field.Type) {
    case FieldType::Float32:
        Expectation = "must be a scalar number";
        if (const auto V = Value.As<float>())
            Converted = FieldValue{*V};
        break;
    case FieldType::Bool:
        Expectation = "must be a scalar boolean";
        if (const auto V = Value.As<bool>())
            Converted = FieldValue{*V};
        break;
    case FieldType::String:
        Expectation = "must be a scalar string";
        if (const auto V = Value.As<String>())
            Converted = FieldValue{*V};
        break;
    case FieldType::Path:
        Expectation = "must be a scalar string";
        if (const auto V = Value.As<String>())
            Converted = FieldValue{Path{*V}};
        break;
    case FieldType::Float3:
        Expectation = "must be a sequence of exactly three numbers";
        if (const auto V = Value.As<hlslpp::float3>())
            Converted = FieldValue{*V};
        break;
    case FieldType::Float4:
        Expectation = "must be a sequence of exactly four numbers";
        if (const auto V = Value.As<hlslpp::float4>())
            Converted = FieldValue{*V};
        break;
    }
    if (!Converted)
        return std::unexpected(ErrorMessage(Expectation));
    if (!Field.Set(Object, *Converted))
        return std::unexpected(ErrorMessage("could not assign value through the field descriptor"));
    return {};
}

} // namespace SoulEngine
