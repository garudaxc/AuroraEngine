#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace FbxViewer::ChannelScript
{

enum class ValueType { Scalar = 1, Vec2, Vec3, Vec4 };

struct Value
{
    ValueType type = ValueType::Scalar;
    std::array<float, 4> components{};
};

struct Variable
{
    std::string name;
    ValueType type;
};

struct Function
{
    using Implementation = Value (*)(const Value* arguments) noexcept;

    std::string name;
    std::vector<ValueType> argumentTypes;
    ValueType resultType;
    Implementation execute;
};

struct Bindings
{
    std::vector<std::string> textures;
    std::vector<Variable> parameters;
    std::vector<Variable> outputs;
    std::vector<Function> extensions;
};

struct Diagnostic
{
    std::size_t line = 1;
    std::size_t column = 1;
    std::string output;
    std::string message;
};

struct Output
{
    Variable variable;
    std::vector<std::size_t> textures;
    std::vector<std::size_t> parameters;
};

class Program
{
public:
    static std::optional<Program> Compile(std::string_view script, const Bindings& bindings, Diagnostic& error);

    // Results are listed in script order. Dependencies index the caller's binding lists.
    const std::vector<Output>& Outputs() const { return outputs_; }

    // Texture samples are RGBA values supplied by the caller in the requested color space.
    // Reuse the caller-owned stack between pixels to avoid allocations in the evaluation loop.
    bool Evaluate(std::size_t output, const std::vector<Value>& textureSamples,
        const std::vector<Value>& parameters, std::vector<Value>& stack, Value& result) const;

private:
    friend class Parser;

    enum class Op { Literal, Texture, Parameter, Select, Negate, Add, Subtract, Multiply, Divide, Call };

    struct Instruction
    {
        Op op;
        ValueType type = ValueType::Scalar;
        std::size_t index = 0;
        float literal = 0.0f;
        std::array<std::size_t, 4> channels{};
    };

    std::vector<Output> outputs_;
    std::vector<std::vector<Instruction>> instructions_;
    std::vector<Function> functions_;
};

} // namespace FbxViewer::ChannelScript
