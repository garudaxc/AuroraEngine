#include "Shader/ShaderSystem/AuroraShaderLexer.h"

#include <cctype>
#include <cstring>

namespace Aurora
{

namespace
{
bool IsIdentStart(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool IsIdentCont(char c)
{
    return IsIdentStart(c) || (c >= '0' && c <= '9');
}
}  // namespace

AuroraShaderLexer::AuroraShaderLexer(String source, int initialLine)
    : mSource(std::move(source)),
      mLine(initialLine)
{
}

void AuroraShaderLexer::Seek(size_t pos, int line)
{
    mPos = (pos > mSource.size()) ? mSource.size() : pos;
    mLine = line;
}

char AuroraShaderLexer::Peek() const
{
    if (mPos >= mSource.size())
    {
        return '\0';
    }
    return mSource[mPos];
}

char AuroraShaderLexer::PeekAhead(size_t delta) const
{
    const size_t i = mPos + delta;
    if (i >= mSource.size())
    {
        return '\0';
    }
    return mSource[i];
}

void AuroraShaderLexer::Advance()
{
    if (mPos < mSource.size() && mSource[mPos] == '\n')
    {
        ++mLine;
    }
    if (mPos < mSource.size())
    {
        ++mPos;
    }
}

void AuroraShaderLexer::SkipWhitespaceAndComments()
{
    while (mPos < mSource.size())
    {
        const char c = mSource[mPos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
        {
            Advance();
            continue;
        }
        if (c == '/' && mPos + 1 < mSource.size() && mSource[mPos + 1] == '/')
        {
            mPos += 2;
            while (mPos < mSource.size() && mSource[mPos] != '\n')
            {
                Advance();
            }
            continue;
        }
        if (c == '/' && mPos + 1 < mSource.size() && mSource[mPos + 1] == '*')
        {
            mPos += 2;
            while (mPos < mSource.size())
            {
                if (mSource[mPos] == '*' && mPos + 1 < mSource.size() && mSource[mPos + 1] == '/')
                {
                    mPos += 2;
                    break;
                }
                Advance();
            }
            continue;
        }
        break;
    }
}

AuroraToken AuroraShaderLexer::LexString()
{
    AuroraToken tok;
    tok.line = mLine;
    Advance();  // skip "
    String out;
    while (mPos < mSource.size() && mSource[mPos] != '"')
    {
        if (mSource[mPos] == '\\' && mPos + 1 < mSource.size())
        {
            Advance();
            const char esc = mSource[mPos];
            Advance();
            if (esc == 'n')
            {
                out.push_back('\n');
            }
            else if (esc == 't')
            {
                out.push_back('\t');
            }
            else if (esc == '\\' || esc == '"')
            {
                out.push_back(esc);
            }
            else
            {
                out.push_back(esc);
            }
            continue;
        }
        out.push_back(mSource[mPos]);
        Advance();
    }
    if (mPos < mSource.size() && mSource[mPos] == '"')
    {
        Advance();
    }
    tok.type = AuroraTokenType::StringLiteral;
    tok.text = std::move(out);
    return tok;
}

AuroraToken AuroraShaderLexer::LexNumber()
{
    AuroraToken tok;
    tok.line = mLine;
    size_t start = mPos;
    if (Peek() == '-' || Peek() == '+')
    {
        Advance();
    }
    while (mPos < mSource.size() && std::isdigit(static_cast<unsigned char>(Peek())))
    {
        Advance();
    }
    if (Peek() == '.')
    {
        Advance();
        while (mPos < mSource.size() && std::isdigit(static_cast<unsigned char>(Peek())))
        {
            Advance();
        }
    }
    tok.text = mSource.substr(start, mPos - start);
    tok.type = AuroraTokenType::NumberLiteral;
    tok.numberValue = std::strtod(tok.text.c_str(), nullptr);
    return tok;
}

AuroraToken AuroraShaderLexer::LexIdentifierOrKeyword()
{
    AuroraToken tok;
    tok.line = mLine;
    const size_t start = mPos;
    while (mPos < mSource.size() && IsIdentCont(mSource[mPos]))
    {
        Advance();
    }
    tok.text = mSource.substr(start, mPos - start);

    if (tok.text == "Shader")
    {
        tok.type = AuroraTokenType::KwShader;
    }
    else if (tok.text == "Properties")
    {
        tok.type = AuroraTokenType::KwProperties;
    }
    else if (tok.text == "VertexShader")
    {
        tok.type = AuroraTokenType::KwVertexShader;
    }
    else if (tok.text == "PixelShader")
    {
        tok.type = AuroraTokenType::KwPixelShader;
    }
    else if (tok.text == "SubShader")
    {
        tok.type = AuroraTokenType::KwSubShader;
    }
    else if (tok.text == "GLSL")
    {
        tok.type = AuroraTokenType::KwGLSL;
    }
    else if (tok.text == "HLSL")
    {
        tok.type = AuroraTokenType::KwHLSL;
    }
    else if (tok.text == "float")
    {
        tok.type = AuroraTokenType::KwFloat;
    }
    else if (tok.text == "float2")
    {
        tok.type = AuroraTokenType::KwFloat2;
    }
    else if (tok.text == "float3")
    {
        tok.type = AuroraTokenType::KwFloat3;
    }
    else if (tok.text == "float4")
    {
        tok.type = AuroraTokenType::KwFloat4;
    }
    else if (tok.text == "mat4")
    {
        tok.type = AuroraTokenType::KwMat4;
    }
    else
    {
        tok.type = AuroraTokenType::Identifier;
    }
    return tok;
}

AuroraToken AuroraShaderLexer::Next()
{
    SkipWhitespaceAndComments();
    if (mPos >= mSource.size())
    {
        AuroraToken t;
        t.type = AuroraTokenType::EndOfFile;
        t.line = mLine;
        return t;
    }

    const char c = Peek();
    if (c == '"')
    {
        return LexString();
    }
    if (c == '-' || c == '+')
    {
        if (mPos + 1 < mSource.size() && std::isdigit(static_cast<unsigned char>(mSource[mPos + 1])))
        {
            return LexNumber();
        }
    }
    if (std::isdigit(static_cast<unsigned char>(c)))
    {
        return LexNumber();
    }
    if (IsIdentStart(c))
    {
        return LexIdentifierOrKeyword();
    }

    AuroraToken tok;
    tok.line = mLine;
    switch (c)
    {
    case '{':
        tok.type = AuroraTokenType::LBrace;
        Advance();
        return tok;
    case '}':
        tok.type = AuroraTokenType::RBrace;
        Advance();
        return tok;
    case '(':
        tok.type = AuroraTokenType::LParen;
        Advance();
        return tok;
    case ')':
        tok.type = AuroraTokenType::RParen;
        Advance();
        return tok;
    case '=':
        tok.type = AuroraTokenType::Eq;
        Advance();
        return tok;
    case ',':
        tok.type = AuroraTokenType::Comma;
        Advance();
        return tok;
    case ';':
        tok.type = AuroraTokenType::Semicolon;
        Advance();
        return tok;
    default:
        tok.type = AuroraTokenType::Invalid;
        tok.text = String(1, c);
        Advance();
        return tok;
    }
}

}  // namespace Aurora
