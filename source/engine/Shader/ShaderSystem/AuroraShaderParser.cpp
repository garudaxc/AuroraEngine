#include "Shader/ShaderSystem/AuroraShaderParser.h"
#include "Shader/ShaderSystem/AuroraShaderLexer.h"

namespace Aurora
{

namespace
{

/// `openBraceIndex` = index of `{` in `src`. Writes body text between outer braces (excluding the braces).
bool ExtractBalancedBraceBody(const String& src, size_t openBraceIndex, String& outBody, size_t& outIndexAfterClose,
                              const String& path, int startLine, AuroraShaderError& err)
{
    outBody.clear();
    if (openBraceIndex >= src.size() || src[openBraceIndex] != '{')
    {
        err = AuroraShaderFail("Internal: extract brace expected '{'", path, startLine);
        return false;
    }

    enum class ScanState
    {
        Code,
        LineComment,
        BlockComment,
        StringDQ,
        StringSQ,
    };

    size_t pos = openBraceIndex + 1;
    int depth = 1;
    int line = startLine;
    ScanState st = ScanState::Code;

    const size_t n = src.size();
    const char* p = src.c_str();

    while (pos < n && depth > 0)
    {
        const char c = p[pos];

        if (c == '\n')
        {
            ++line;
        }

        switch (st)
        {
        case ScanState::Code:
            if (c == '/' && pos + 1 < n && p[pos + 1] == '/')
            {
                outBody.push_back(c);
                outBody.push_back(p[pos + 1]);
                st = ScanState::LineComment;
                pos += 2;
                continue;
            }
            if (c == '/' && pos + 1 < n && p[pos + 1] == '*')
            {
                outBody.push_back(c);
                outBody.push_back(p[pos + 1]);
                st = ScanState::BlockComment;
                pos += 2;
                continue;
            }
            if (c == '"')
            {
                outBody.push_back(c);
                st = ScanState::StringDQ;
                ++pos;
                continue;
            }
            if (c == '\'')
            {
                outBody.push_back(c);
                st = ScanState::StringSQ;
                ++pos;
                continue;
            }
            if (c == '{')
            {
                ++depth;
                outBody.push_back(c);
                ++pos;
                continue;
            }
            if (c == '}')
            {
                --depth;
                if (depth == 0)
                {
                    outIndexAfterClose = pos + 1;
                    return true;
                }
                outBody.push_back(c);
                ++pos;
                continue;
            }
            outBody.push_back(c);
            ++pos;
            continue;

        case ScanState::LineComment:
            outBody.push_back(c);
            if (c == '\n')
            {
                st = ScanState::Code;
            }
            ++pos;
            continue;

        case ScanState::BlockComment:
            outBody.push_back(c);
            if (c == '*' && pos + 1 < n && p[pos + 1] == '/')
            {
                outBody.push_back(p[pos + 1]);
                st = ScanState::Code;
                pos += 2;
                continue;
            }
            ++pos;
            continue;

        case ScanState::StringDQ:
            outBody.push_back(c);
            if (c == '\\' && pos + 1 < n)
            {
                outBody.push_back(p[pos + 1]);
                pos += 2;
                continue;
            }
            if (c == '"')
            {
                st = ScanState::Code;
            }
            ++pos;
            continue;

        case ScanState::StringSQ:
            outBody.push_back(c);
            if (c == '\\' && pos + 1 < n)
            {
                outBody.push_back(p[pos + 1]);
                pos += 2;
                continue;
            }
            if (c == '\'')
            {
                st = ScanState::Code;
            }
            ++pos;
            continue;
        }
    }

    err = AuroraShaderFail("Unclosed '{' in shader block", path, line);
    return false;
}

static int LineAtIndex(const String& s, size_t idx)
{
    int line = 1;
    for (size_t i = 0; i < idx && i < s.size(); ++i)
    {
        if (s[i] == '\n')
        {
            ++line;
        }
    }
    return line;
}

AuroraPropertyType TokenToPropType(AuroraTokenType t)
{
    switch (t)
    {
    case AuroraTokenType::KwFloat:
        return AuroraPropertyType::Float;
    case AuroraTokenType::KwFloat2:
        return AuroraPropertyType::Float2;
    case AuroraTokenType::KwFloat3:
        return AuroraPropertyType::Float3;
    case AuroraTokenType::KwFloat4:
        return AuroraPropertyType::Float4;
    case AuroraTokenType::KwMat4:
        return AuroraPropertyType::Matrix4x4;
    default:
        return AuroraPropertyType::Float;
    }
}

int ComponentsForType(AuroraPropertyType pt)
{
    switch (pt)
    {
    case AuroraPropertyType::Float:
        return 1;
    case AuroraPropertyType::Float2:
        return 2;
    case AuroraPropertyType::Float3:
        return 3;
    case AuroraPropertyType::Float4:
        return 4;
    case AuroraPropertyType::Matrix4x4:
        return 16;
    }
    return 1;
}

AuroraShaderError ParsePropertyList(AuroraShaderLexer& lex, const String& path, vector<AuroraShaderProperty>& outProps)
{
    for (;;)
    {
        AuroraToken t = lex.Next();
        if (t.type == AuroraTokenType::RBrace)
        {
            break;
        }

        if (t.type != AuroraTokenType::KwFloat && t.type != AuroraTokenType::KwFloat2 && t.type != AuroraTokenType::KwFloat3
            && t.type != AuroraTokenType::KwFloat4 && t.type != AuroraTokenType::KwMat4)
        {
            return AuroraShaderFail("Expected property type (float/float2/.../mat4)", path, t.line);
        }

        AuroraPropertyType pt = TokenToPropType(t.type);
        const int needComps = ComponentsForType(pt);

        t = lex.Next();
        if (t.type != AuroraTokenType::Identifier)
        {
            return AuroraShaderFail("Expected property name", path, t.line);
        }

        AuroraShaderProperty prop;
        prop.type = pt;
        prop.name = t.text;
        prop.defaultComponentCount = needComps;

        t = lex.Next();
        if (t.type != AuroraTokenType::Eq)
        {
            return AuroraShaderFail("Expected '=' in property", path, t.line);
        }

        t = lex.Next();
        int filled = 0;

        if (t.type == AuroraTokenType::LParen)
        {
            for (int i = 0; i < needComps; ++i)
            {
                t = lex.Next();
                if (t.type != AuroraTokenType::NumberLiteral)
                {
                    return AuroraShaderFail("Expected number in property default tuple", path, t.line);
                }
                prop.defaultValue[filled++] = static_cast<float>(t.numberValue);
                if (i + 1 < needComps)
                {
                    t = lex.Next();
                    if (t.type != AuroraTokenType::Comma)
                    {
                        return AuroraShaderFail("Expected ',' in property default tuple", path, t.line);
                    }
                }
            }
            t = lex.Next();
            if (t.type != AuroraTokenType::RParen)
            {
                return AuroraShaderFail("Expected ')' after property default tuple", path, t.line);
            }
        }
        else if (t.type == AuroraTokenType::NumberLiteral)
        {
            prop.defaultValue[0] = static_cast<float>(t.numberValue);
            filled = 1;
            if (needComps > 1)
            {
                return AuroraShaderFail("Property type needs tuple default ( ... )", path, t.line);
            }
        }
        else
        {
            return AuroraShaderFail("Invalid property default", path, t.line);
        }

        t = lex.Next();
        if (t.type != AuroraTokenType::Semicolon)
        {
            return AuroraShaderFail("Expected ';' after property", path, t.line);
        }

        outProps.push_back(std::move(prop));
    }

    return AuroraShaderOk();
}

}  // namespace

AuroraShaderError AuroraParseShaderAsset(const String& source, const String& pathForErrors, AuroraShaderDocument& outDoc)
{
    outDoc = AuroraShaderDocument{};

    AuroraShaderLexer lex(source);

    AuroraToken t = lex.Next();
    if (t.type != AuroraTokenType::KwShader)
    {
        return AuroraShaderFail("Expected 'Shader' at root", pathForErrors, t.line);
    }

    t = lex.Next();
    if (t.type != AuroraTokenType::StringLiteral)
    {
        return AuroraShaderFail("Expected shader name string", pathForErrors, t.line);
    }
    outDoc.shaderName = t.text;

    t = lex.Next();
    if (t.type != AuroraTokenType::LBrace)
    {
        return AuroraShaderFail("Expected '{' after Shader name", pathForErrors, t.line);
    }

    for (;;)
    {
        t = lex.Next();
        if (t.type == AuroraTokenType::EndOfFile)
        {
            return AuroraShaderFail("Unexpected end of file inside Shader", pathForErrors, t.line);
        }
        if (t.type == AuroraTokenType::RBrace)
        {
            break;
        }

        if (t.type == AuroraTokenType::KwSubShader)
        {
            return AuroraShaderFail("SubShader is not supported in phase 1", pathForErrors, t.line);
        }

        if (t.type == AuroraTokenType::KwProperties)
        {
            t = lex.Next();
            if (t.type != AuroraTokenType::LBrace)
            {
                return AuroraShaderFail("Expected '{' after Properties", pathForErrors, t.line);
            }
            AuroraShaderError pe = ParsePropertyList(lex, pathForErrors, outDoc.properties);
            if (!pe.ok)
            {
                return pe;
            }
            continue;
        }

        if (t.type == AuroraTokenType::KwVertexShader || t.type == AuroraTokenType::KwPixelShader)
        {
            const bool isVertex = (t.type == AuroraTokenType::KwVertexShader);

            t = lex.Next();
            AuroraShaderApi api = AuroraShaderApi::GLSL;
            if (t.type == AuroraTokenType::KwGLSL)
            {
                api = AuroraShaderApi::GLSL;
            }
            else if (t.type == AuroraTokenType::KwHLSL)
            {
                api = AuroraShaderApi::HLSL;
            }
            else
            {
                return AuroraShaderFail("Expected GLSL or HLSL after VertexShader/PixelShader", pathForErrors, t.line);
            }

            t = lex.Next();
            if (t.type != AuroraTokenType::LBrace)
            {
                return AuroraShaderFail("Expected '{' before shader stage body", pathForErrors, t.line);
            }

            const size_t openBraceIndex = lex.GetPos() - 1;
            const int braceLine = t.line;

            String body;
            size_t afterClose = 0;
            AuroraShaderError be;
            if (!ExtractBalancedBraceBody(source, openBraceIndex, body, afterClose, pathForErrors, braceLine, be))
            {
                return be;
            }

            lex.Seek(afterClose, LineAtIndex(source, afterClose));

            AuroraShaderStageSource stage;
            stage.api = api;
            stage.source = std::move(body);

            if (isVertex)
            {
                outDoc.vertex = std::move(stage);
                outDoc.hasVertex = true;
            }
            else
            {
                outDoc.pixel = std::move(stage);
                outDoc.hasPixel = true;
            }
            continue;
        }

        return AuroraShaderFail(String("Unexpected token in Shader body: ") + t.text, pathForErrors, t.line);
    }

    return AuroraShaderOk();
}

}  // namespace Aurora
