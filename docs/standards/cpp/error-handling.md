# Error Handling

Read this document when a function can fail, when forwarding an `ErrorMessage`, or when deciding whether a condition is an error or warning.

## Rules

- SoulEngine uses no exceptions. A fallible function returns `std::expected<T, ErrorMessage>`; a fallible void operation returns `std::expected<void, ErrorMessage>`.
- An error prevents normal continuation through that operation. The callee returns `ErrorMessage`; the terminal caller formats it with `.ToString()` and enters crash-handling flow.
- A warning allows continuation. Log it in the callee with `LogWarning`; do not create an `std::expected` solely to report a warning.
- A leaf failure returns `std::unexpected(ErrorMessage(...))`. A forwarding layer adds context with `.Append()`.
- Human-readable errors and logs stringify enums with `magic_enum::enum_name()`, not numeric casts.

## Composing results

- Use `and_then` when success feeds another fallible step. Give names to shared steps such as publishing a newly created resource.
- Use `transform` to construct a return value from a successful result. When the step only transfers a successfully created object into its destination, use a void-returning `transform`.
- Use `transform_error` to add context to an existing error. Attach step-specific context before chaining the next operation.
- Write an explicit trailing return type for `and_then` lambdas. Let the compiler deduce the return type of `transform` and `transform_error` lambdas.
- Give observable effects, such as recording commands or submitting work, named steps.
- Use `or_else` for fallbacks or for cleanup scoped to a chain that then propagates the original error. Place it where its scope matches the resources acquired. Use an explicit branch when cleanup or recovery depends on distinct intermediate states.
- Keep early returns when a chain would add lambda wrappers around straightforward branches, obscure the lifetimes of intermediate resources, or hide validation and state transitions.

## Examples

```cpp
return VulkanTextureManager::Create(*m_ResourceContext, m_StagingBelt)
    .transform([this](VulkanTextureManager&& Manager) { m_TextureManager = std::move(Manager); })
    .transform_error([](const ErrorMessage& Error) { return Error.Append("VulkanTextureManager creation failed"); });
```

`ErrorMessage` and `.Append()` take `String`. Use `Format()` for dynamic text.

```cpp
return std::unexpected(ErrorMessage("TOML parse error at line 42"));
return std::unexpected(ErrorMessage(Format("Failed to load '{}'", FilePath)));
return std::unexpected(Result.error().Append("Failed to load config file"));
return std::unexpected(Result.error().Append(Format("Failed to load '{}'", FilePath)));
LogError("{}", Result.error().ToString());
```

A tool or review rule reports its rule ID and a suggested rewrite. Unsafe automatic exception migration reports `RULE-NO-EXCEPTIONS` with a manual patch.
