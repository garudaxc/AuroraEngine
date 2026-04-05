#pragma once

#include "Core/stdheader.h"

namespace Aurora
{

enum class AuroraTokenType
{
    EndOfFile,
    Invalid,

    Identifier,
    StringLiteral,
    NumberLiteral,

    KwShader,
    KwProperties,
    KwVertexShader,
    KwPixelShader,
    KwSubShader,
    KwGLSL,
    KwHLSL,

    KwFloat,
    KwFloat2,
    KwFloat3,
    KwFloat4,
    KwMat4,

    LBrace,
    RBrace,
    LParen,
    RParen,
    Eq,
    Comma,
    Semicolon,
};

struct AuroraToken
{
    AuroraTokenType type = AuroraTokenType::Invalid;
    String text;
    double numberValue = 0.0;
    int line = 1;
};

class AuroraShaderLexer
{
public:
    explicit AuroraShaderLexer(String source, int initialLine = 1);

    AuroraToken Next();

    /// Reposition for continued parsing of the same buffer (e.g. after skipping a raw brace block).
    void Seek(size_t pos, int line);

    int GetLine() const { return mLine; }
    size_t GetPos() const { return mPos; }

private:
    void SkipWhitespaceAndComments();
    char Peek() const;
    char PeekAhead(size_t delta) const;
    void Advance();
    AuroraToken LexString();
    AuroraToken LexNumber();
    AuroraToken LexIdentifierOrKeyword();

    String mSource;
    size_t mPos = 0;
    int mLine = 1;
};

}  // namespace Aurora
