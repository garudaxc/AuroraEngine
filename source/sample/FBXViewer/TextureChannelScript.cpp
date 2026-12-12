#include "TextureChannelScript.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace FbxViewer::ChannelScript
{
namespace
{

constexpr std::size_t ComponentCount(ValueType type)
{
    return static_cast<std::size_t>(type);
}

bool IsValueType(ValueType type)
{
    return ComponentCount(type) >= 1 && ComponentCount(type) <= 4;
}

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

bool IsNameStart(char c)
{
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool IsNameCharacter(char c) { return IsNameStart(c) || IsDigit(c); }

bool IsName(std::string_view name)
{
    return !name.empty() && IsNameStart(name.front()) && std::all_of(name.begin(), name.end(), IsNameCharacter);
}

enum class TokenKind { End, Invalid, Name, Number, Dot, Parameter, Equal, Plus, Minus, Star, Slash, Open, Close, Comma, EndStatement };

struct Token
{
    TokenKind kind = TokenKind::End;
    std::string_view text;
    std::size_t line = 1;
    std::size_t column = 1;
    float number = 0.0f;
};

class Lexer
{
public:
    explicit Lexer(std::string_view source) : source_(source) {}

    Token Next()
    {
        while (position_ < source_.size())
        {
            const char c = source_[position_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            {
                ++position_;
                if (c == '\n')
                {
                    ++line_;
                    column_ = 1;
                }
                else
                    ++column_;
            }
            else if (c == '/' && position_ + 1 < source_.size() && source_[position_ + 1] == '/')
            {
                const auto end = source_.find('\n', position_);
                const auto count = (end == std::string_view::npos ? source_.size() : end) - position_;
                position_ += count;
                column_ += count;
            }
            else
                break;
        }

        Token token{TokenKind::End, {}, line_, column_};
        if (position_ == source_.size())
            return token;

        const auto start = position_;
        const char first = source_[start];
        if (IsNameStart(first))
        {
            token.kind = TokenKind::Name;
            while (position_ < source_.size() && IsNameCharacter(source_[position_]))
                ++position_;
        }
        else if (IsDigit(first) || (first == '.' && start + 1 < source_.size() && IsDigit(source_[start + 1])))
        {
            char buffer[65]{};
            const std::size_t maxLen = (std::min)(source_.size() - start, sizeof(buffer) - 1);
            std::size_t copyLen = 0;
            while (copyLen < maxLen)
            {
                const char ch = source_[start + copyLen];
                if (ch == 'x' || ch == 'X')
                    break;
                buffer[copyLen++] = ch;
            }
            buffer[copyLen] = '\0';
            char* endPtr = nullptr;
            errno = 0;
            const float value = std::strtof(buffer, &endPtr);
            const bool ok = endPtr != buffer && errno != ERANGE && std::isfinite(value);
            token.number = ok ? value : 0.0f;
            token.kind = ok ? TokenKind::Number : TokenKind::Invalid;
            position_ += std::max<std::size_t>(1, static_cast<std::size_t>(endPtr - buffer));
        }
        else
        {
            constexpr std::string_view chars = ".$=+-*/(),;";
            constexpr TokenKind kinds[]{TokenKind::Dot, TokenKind::Parameter, TokenKind::Equal,
                TokenKind::Plus, TokenKind::Minus, TokenKind::Star, TokenKind::Slash, TokenKind::Open,
                TokenKind::Close, TokenKind::Comma, TokenKind::EndStatement};
            const auto index = chars.find(first);
            token.kind = index == std::string_view::npos ? TokenKind::Invalid : kinds[index];
            ++position_;
        }
        token.text = source_.substr(start, position_ - start);
        column_ += token.text.size();
        return token;
    }

private:
    std::string_view source_;
    std::size_t position_ = 0;
    std::size_t line_ = 1;
    std::size_t column_ = 1;
};

Value Clamp01(const Value* arguments) noexcept
{
    auto value = arguments[0];
    for (std::size_t i = 0; i < ComponentCount(value.type); ++i)
        value.components[i] = std::clamp(value.components[i], 0.0f, 1.0f);
    return value;
}

Value Rgb(const Value* arguments) noexcept
{
    return {ValueType::Vec3, {arguments[0].components[0], arguments[1].components[0], arguments[2].components[0]}};
}

Value Normalize(const Value* arguments) noexcept
{
    auto value = arguments[0];
    double squaredLength = 0.0;
    for (std::size_t i = 0; i < ComponentCount(value.type); ++i)
        squaredLength += double(value.components[i]) * value.components[i];
    if (squaredLength == 0.0 || !std::isfinite(squaredLength))
        return {value.type, {}};
    const double length = std::sqrt(squaredLength);
    for (std::size_t i = 0; i < ComponentCount(value.type); ++i)
        value.components[i] = static_cast<float>(value.components[i] / length);
    return value;
}

Value DecodeNormal(const Value* arguments, bool flipY) noexcept
{
    const auto& encoded = arguments[0].components;
    const float strength = arguments[1].components[0];
    // Match the FBXViewer normal encoding, whose neutral XY texel is byte 128.
    const auto signedXY = [](float sample) { return std::max((sample * 255.0f - 128.0f) / 127.0f, -1.0f); };
    const Value decoded{ValueType::Vec3, {signedXY(encoded[0]) * strength,
        signedXY(encoded[1]) * strength * (flipY ? -1.0f : 1.0f), encoded[2] * 2.0f - 1.0f}};
    const auto normal = Normalize(&decoded);
    return normal.components == std::array<float, 4>{} ? Value{ValueType::Vec3, {0.0f, 0.0f, 1.0f}} : normal;
}

std::vector<Function> BuiltinFunctions()
{
    const auto scalar = ValueType::Scalar;
    const auto vec3 = ValueType::Vec3;
    std::vector<Function> functions{
        {"rgb", {scalar, scalar, scalar}, vec3, Rgb},
        {"decodeNormal", {vec3, scalar}, vec3, [](const Value* args) noexcept { return DecodeNormal(args, false); }},
        {"decodeNormal", {vec3, scalar, scalar}, vec3,
            [](const Value* args) noexcept { return DecodeNormal(args, args[2].components[0] != 0.0f); }},
    };
    for (const auto type : {scalar, ValueType::Vec2, vec3, ValueType::Vec4})
        functions.push_back({"clamp01", {type}, type, Clamp01});
    for (const auto type : {ValueType::Vec2, vec3, ValueType::Vec4})
        functions.push_back({"normalize", {type}, type, Normalize});
    return functions;
}

void AddDependency(std::vector<std::size_t>& dependencies, std::size_t index)
{
    if (std::find(dependencies.begin(), dependencies.end(), index) == dependencies.end())
        dependencies.push_back(index);
}

} // namespace

class Parser
{
public:
    Parser(std::string_view source, const Bindings& bindings, Program& program)
        : lexer_(source), bindings_(bindings), program_(program), current_(lexer_.Next()) {}

    void Parse()
    {
        while (current_.kind != TokenKind::End)
        {
            if (current_.kind == TokenKind::EndStatement)
            {
                Advance();
                continue;
            }

            outputName_ = {};
            const auto name = Expect(TokenKind::Name, "expected an output name");
            outputName_ = name.text;
            const auto output = FindVariable(bindings_.outputs, name, "unknown output");
            const auto duplicate = std::find_if(program_.outputs_.begin(), program_.outputs_.end(),
                [&](const Output& item) { return item.variable.name == name.text; });
            if (duplicate != program_.outputs_.end())
                Fail(name, "output has already been assigned");
            Expect(TokenKind::Equal, "expected '=' after output name");

            program_.outputs_.push_back({bindings_.outputs[output], {}, {}});
            program_.instructions_.emplace_back();
            if (ReadSum(0) != bindings_.outputs[output].type)
                Fail(name, "expression type does not match the output type");
            if (current_.kind != TokenKind::End && current_.kind != TokenKind::EndStatement &&
                current_.line == previousLine_)
                Fail(current_, "expected a line break or ';' after the expression");
        }
    }

private:
    using Op = Program::Op;

    [[noreturn]] void Fail(const Token& where, std::string message) const
    {
        throw Diagnostic{where.line, where.column, std::string(outputName_), std::move(message)};
    }

    Token Advance()
    {
        const auto token = current_;
        previousLine_ = token.line;
        current_ = lexer_.Next();
        return token;
    }

    Token Expect(TokenKind kind, const char* message)
    {
        if (current_.kind != kind)
            Fail(current_, message);
        return Advance();
    }

    std::size_t FindVariable(const std::vector<Variable>& variables, const Token& name, const char* message) const
    {
        const auto found = std::find_if(variables.begin(), variables.end(),
            [&](const Variable& variable) { return variable.name == name.text; });
        if (found == variables.end())
            Fail(name, std::string(message) + " '" + std::string(name.text) + "'");
        return static_cast<std::size_t>(found - variables.begin());
    }

    void Emit(Program::Instruction instruction) { program_.instructions_.back().push_back(instruction); }

    ValueType ReadSum(std::size_t depth)
    {
        // Bound recursive descent through nested calls and parentheses.
        if (depth > 128)
            Fail(current_, "expression nesting is too deep");
        auto type = ReadProduct(depth);
        while (current_.kind == TokenKind::Plus || current_.kind == TokenKind::Minus)
        {
            const auto op = Advance();
            const auto right = ReadProduct(depth);
            type = EmitBinary(type, right, op, op.kind == TokenKind::Plus ? Op::Add : Op::Subtract);
        }
        return type;
    }

    ValueType ReadProduct(std::size_t depth)
    {
        auto type = ReadUnary(depth);
        while (current_.kind == TokenKind::Star || current_.kind == TokenKind::Slash)
        {
            const auto op = Advance();
            const auto right = ReadUnary(depth);
            type = EmitBinary(type, right, op, op.kind == TokenKind::Star ? Op::Multiply : Op::Divide);
        }
        return type;
    }

    ValueType EmitBinary(ValueType left, ValueType right, const Token& op, Op instruction)
    {
        const auto scalar = ValueType::Scalar;
        if (left != right && left != scalar && right != scalar)
            Fail(op, "arithmetic operands must have matching widths or include a scalar");
        const auto type = left == scalar ? right : left;
        Emit({instruction, type});
        return type;
    }

    ValueType ReadUnary(std::size_t depth)
    {
        bool negate = false;
        while (current_.kind == TokenKind::Plus || current_.kind == TokenKind::Minus)
            negate = negate != (Advance().kind == TokenKind::Minus);

        auto type = ReadPrimary(depth);
        while (current_.kind == TokenKind::Dot)
        {
            Advance();
            type = ReadSelection(type);
        }
        if (negate)
            Emit({Op::Negate, type});
        return type;
    }

    ValueType ReadPrimary(std::size_t depth)
    {
        const auto token = Advance();
        switch (token.kind)
        {
        case TokenKind::Number:
            Emit({Op::Literal, ValueType::Scalar, 0, token.number});
            return ValueType::Scalar;

        case TokenKind::Parameter:
        {
            const auto name = Expect(TokenKind::Name, "expected a parameter name after '$'");
            const auto index = FindVariable(bindings_.parameters, name, "unknown parameter");
            const auto type = bindings_.parameters[index].type;
            Emit({Op::Parameter, type, index});
            AddDependency(program_.outputs_.back().parameters, index);
            return type;
        }

        case TokenKind::Name:
            if (current_.kind == TokenKind::Open)
                return ReadCall(token, depth + 1);
            return ReadTexture(token);

        case TokenKind::Open:
        {
            const auto type = ReadSum(depth + 1);
            Expect(TokenKind::Close, "expected ')' after the expression");
            return type;
        }

        case TokenKind::Invalid:
            Fail(token, "invalid token '" + std::string(token.text) + "'");

        default:
            Fail(token, "expected a number, texture, parameter, or function call");
        }
    }

    ValueType ReadTexture(const Token& name)
    {
        const auto found = std::find(bindings_.textures.begin(), bindings_.textures.end(), name.text);
        if (found == bindings_.textures.end())
            Fail(name, "unknown texture '" + std::string(name.text) + "'");
        const auto index = static_cast<std::size_t>(found - bindings_.textures.begin());
        Emit({Op::Texture, ValueType::Vec4, index});
        AddDependency(program_.outputs_.back().textures, index);
        return ValueType::Vec4;
    }

    ValueType ReadSelection(ValueType source)
    {
        const auto selection = Expect(TokenKind::Name, "expected one to four RGBA channels after '.'");
        const auto width = selection.text.size();
        if (width > 4)
            Fail(selection, "expected one to four RGBA channels");
        Program::Instruction instruction{Op::Select, static_cast<ValueType>(width)};
        for (std::size_t i = 0; i < width; ++i)
        {
            const char c = selection.text[i];
            const char lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c;
            const auto channel = std::string_view("rgba").find(lower);
            if (channel >= ComponentCount(source))
                Fail(selection, "channel selection is out of range for this value");
            instruction.channels[i] = channel;
        }
        Emit(instruction);
        return instruction.type;
    }

    ValueType ReadCall(const Token& name, std::size_t depth)
    {
        Advance();
        std::vector<ValueType> arguments;
        if (current_.kind != TokenKind::Close)
        {
            arguments.push_back(ReadSum(depth));
            while (current_.kind == TokenKind::Comma)
            {
                Advance();
                arguments.push_back(ReadSum(depth));
            }
        }
        Expect(TokenKind::Close, "expected ')' after function arguments");

        bool known = false;
        for (std::size_t i = 0; i < program_.functions_.size(); ++i)
        {
            const auto& function = program_.functions_[i];
            if (function.name != name.text)
                continue;
            known = true;
            if (function.argumentTypes == arguments)
            {
                Emit({Op::Call, function.resultType, i});
                return function.resultType;
            }
        }
        Fail(name, std::string(known ? "no matching signature for '" : "unknown function '") + std::string(name.text) + "'");
    }

    Lexer lexer_;
    const Bindings& bindings_;
    Program& program_;
    Token current_;
    std::size_t previousLine_ = 1;
    std::string_view outputName_;
};

std::optional<Program> Program::Compile(std::string_view source, const Bindings& bindings, Diagnostic& error)
{
    const auto badSignature = [](const std::vector<Variable>& variables) {
        for (auto item = variables.begin(); item != variables.end(); ++item)
        {
            if (!IsName(item->name) || !IsValueType(item->type) || std::any_of(variables.begin(), item,
                    [&](const Variable& previous) { return previous.name == item->name; }))
                return true;
        }
        return false;
    };
    error = {};
    if (badSignature(bindings.parameters) || badSignature(bindings.outputs))
    {
        error.message = "invalid or duplicate parameter or output binding";
        return std::nullopt;
    }
    for (auto item = bindings.textures.begin(); item != bindings.textures.end(); ++item)
    {
        if (!IsName(*item) || std::find(bindings.textures.begin(), item, *item) != item)
        {
            error.message = "invalid or duplicate texture binding '" + *item + "'";
            return std::nullopt;
        }
    }

    Program program;
    program.functions_ = BuiltinFunctions();
    for (const auto& extension : bindings.extensions)
    {
        const auto duplicate = std::any_of(program.functions_.begin(), program.functions_.end(), [&](const Function& other) {
            return other.name == extension.name && other.argumentTypes == extension.argumentTypes;
        });
        if (!IsName(extension.name) || !extension.execute || !IsValueType(extension.resultType) || duplicate ||
            !std::all_of(extension.argumentTypes.begin(), extension.argumentTypes.end(), IsValueType))
        {
            error.message = "invalid or duplicate function signature for '" + extension.name + "'";
            return std::nullopt;
        }
        program.functions_.push_back(extension);
    }

    try
    {
        Parser(source, bindings, program).Parse();
        return program;
    }
    catch (Diagnostic& failure)
    {
        error = std::move(failure);
        return std::nullopt;
    }
}

bool Program::Evaluate(std::size_t output, const std::vector<Value>& textureSamples,
    const std::vector<Value>& parameters, std::vector<Value>& stack, Value& result) const
{
    if (output >= instructions_.size())
        return false;
    stack.clear();
    for (const auto& instruction : instructions_[output])
    {
        const auto& type = instruction.type;
        switch (instruction.op)
        {
        case Op::Literal:
            stack.push_back({ValueType::Scalar, {instruction.literal}});
            break;

        case Op::Texture:
        case Op::Parameter:
        {
            const auto& values = instruction.op == Op::Texture ? textureSamples : parameters;
            if (instruction.index >= values.size() || values[instruction.index].type != type)
                return false;
            stack.push_back(values[instruction.index]);
            break;
        }

        case Op::Select:
        {
            const auto source = stack.back();
            Value selected{type, {}};
            for (std::size_t i = 0; i < ComponentCount(type); ++i)
                selected.components[i] = source.components[instruction.channels[i]];
            stack.back() = selected;
            break;
        }

        case Op::Negate:
            for (std::size_t i = 0; i < ComponentCount(type); ++i)
                stack.back().components[i] = -stack.back().components[i];
            break;

        case Op::Add:
        case Op::Subtract:
        case Op::Multiply:
        case Op::Divide:
        {
            const auto right = stack.back();
            stack.pop_back();
            const auto left = stack.back();
            Value value{type, {}};
            for (std::size_t i = 0; i < ComponentCount(type); ++i)
            {
                const auto a = left.components[left.type == ValueType::Scalar ? 0 : i];
                const auto b = right.components[right.type == ValueType::Scalar ? 0 : i];
                switch (instruction.op)
                {
                case Op::Add: value.components[i] = a + b; break;
                case Op::Subtract: value.components[i] = a - b; break;
                case Op::Multiply: value.components[i] = a * b; break;
                case Op::Divide: value.components[i] = b == 0.0f ? 0.0f : a / b; break;
                default: break;
                }
            }
            stack.back() = value;
            break;
        }

        case Op::Call:
        {
            const auto& function = functions_[instruction.index];
            const auto first = stack.size() - function.argumentTypes.size();
            const auto* arguments = function.argumentTypes.empty() ? nullptr : &stack[first];
            const auto value = function.execute(arguments);
            if (value.type != type)
                return false;
            stack.resize(first);
            stack.push_back(value);
            break;
        }
        }
    }

    const auto& value = stack.back();
    if (!std::all_of(value.components.begin(), value.components.begin() + ComponentCount(value.type),
            [](float component) { return std::isfinite(component); }))
        return false;
    result = value;
    return true;
}

} // namespace FbxViewer::ChannelScript
