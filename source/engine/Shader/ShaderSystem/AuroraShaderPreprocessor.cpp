#include "Shader/ShaderSystem/AuroraShaderPreprocessor.h"
#include "Resource/FileSystem.h"

#include <cstring>
#include <set>
#include <sstream>

namespace Aurora
{

namespace
{

String Trim(const String& s)
{
    size_t a = 0;
    size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
    {
        ++a;
    }
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
    {
        --b;
    }
    return s.substr(a, b - a);
}

bool StartsWith(const String& s, const char* prefix)
{
    const size_t n = std::strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

struct IfFrame
{
    bool active;
    bool taken_if;
    bool in_else = false;
};

bool ChainOk(const vector<IfFrame>& frames)
{
    if (frames.empty())
    {
        return true;
    }
    for (const IfFrame& f : frames)
    {
        if (!f.active)
        {
            return false;
        }
        const bool in_branch = f.in_else ? (!f.taken_if) : f.taken_if;
        if (!in_branch)
        {
            return false;
        }
    }
    return true;
}

bool Emitting(const vector<IfFrame>& frames)
{
    if (frames.empty())
    {
        return true;
    }
    return ChainOk(frames);
}

String ExtractIncludePath(const String& line, AuroraShaderError& err, const String& path)
{
    const String t = Trim(line);
    size_t i = t.find('"');
    if (i == String::npos)
    {
        i = t.find('<');
        if (i == String::npos)
        {
            err = AuroraShaderFail("#include expects \"file\" or <file>", path, 0);
            return {};
        }
        const size_t j = t.find('>', i + 1);
        if (j == String::npos)
        {
            err = AuroraShaderFail("Unclosed < in #include", path, 0);
            return {};
        }
        return t.substr(i + 1, j - i - 1);
    }
    const size_t j = t.find('"', i + 1);
    if (j == String::npos)
    {
        err = AuroraShaderFail("Unclosed \" in #include", path, 0);
        return {};
    }
    return t.substr(i + 1, j - i - 1);
}

bool MacroDefined(const map<String, String>& macros, const String& name)
{
    return macros.find(name) != macros.end();
}

bool ParseIfDefinedExpr(const String& expr, const map<String, String>& macros)
{
    String e = Trim(expr);
    if (StartsWith(e, "defined"))
    {
        size_t lp = e.find('(');
        size_t rp = e.rfind(')');
        if (lp == String::npos || rp == String::npos || rp <= lp)
        {
            return false;
        }
        String inside = Trim(e.substr(lp + 1, rp - lp - 1));
        return MacroDefined(macros, inside);
    }
    if (e == "0")
    {
        return false;
    }
    if (e == "1")
    {
        return true;
    }
    return !e.empty() && MacroDefined(macros, e);
}

bool TryReadIncludeFile(const String& relPath,
                        const AuroraPreprocessorOptions& opts,
                        String& outContent,
                        String& outResolvedFullPath,
                        String& outDirForNestedIncludes,
                        AuroraShaderError& err)
{
    outContent.clear();
    outResolvedFullPath.clear();
    outDirForNestedIncludes = opts.mainFileDirectory;

    if (GFileSys == nullptr)
    {
        err = AuroraShaderFail("GFileSys is null; cannot resolve #include", relPath, 0);
        return false;
    }

    const String try1 = FileSystem::CombinePath(opts.mainFileDirectory, relPath);
    if (GFileSys->FileExist(try1))
    {
        FilePtr f(GFileSys->OpenFile(try1, false));
        if (f)
        {
            outContent = f->ReadAsString();
            outResolvedFullPath = try1;
            size_t slash = try1.find_last_of("/\\");
            outDirForNestedIncludes = (slash == String::npos) ? opts.mainFileDirectory : try1.substr(0, slash);
            return true;
        }
    }

    for (const String& root : opts.includeRoots)
    {
        const String p = FileSystem::CombinePath(root, relPath);
        if (!GFileSys->FileExist(p))
        {
            continue;
        }
        FilePtr f(GFileSys->OpenFile(p, false));
        if (f)
        {
            outContent = f->ReadAsString();
            outResolvedFullPath = p;
            size_t slash = p.find_last_of("/\\");
            outDirForNestedIncludes = (slash == String::npos) ? root : p.substr(0, slash);
            return true;
        }
    }

    err = AuroraShaderFail(String("Cannot open #include \"") + relPath + "\"", relPath, 0);
    return false;
}

String PreprocessRecursive(const String& source,
                           const String& virtualPath,
                           const AuroraPreprocessorOptions& opts,
                           map<String, String>& macros,
                           set<String>& includeStack,
                           AuroraShaderError& err);

String ProcessLines(const String& source,
                    const String& virtualPath,
                    const AuroraPreprocessorOptions& opts,
                    map<String, String>& macros,
                    set<String>& includeStack,
                    AuroraShaderError& err)
{
    vector<IfFrame> frames;
    StringStream out;
    int lineNo = 0;

    std::istringstream iss(source);
    String line;
    while (std::getline(iss, line))
    {
        ++lineNo;
        const String trimmed = Trim(line);
        if (trimmed.empty())
        {
            if (Emitting(frames))
            {
                out << "\n";
            }
            continue;
        }

        if (trimmed[0] == '#')
        {
            if (StartsWith(trimmed, "#include"))
            {
                const String incPath = ExtractIncludePath(trimmed, err, virtualPath);
                if (!err.ok)
                {
                    return {};
                }
                String body;
                String resolvedFull;
                String nestedDir;
                if (!TryReadIncludeFile(incPath, opts, body, resolvedFull, nestedDir, err))
                {
                    return {};
                }

                if (includeStack.count(resolvedFull))
                {
                    err = AuroraShaderFail(String("Circular #include: ") + incPath, virtualPath, lineNo);
                    return {};
                }

                AuroraPreprocessorOptions nested = opts;
                nested.mainFileDirectory = nestedDir;

                includeStack.insert(resolvedFull);
                const String sub = ProcessLines(body, incPath, nested, macros, includeStack, err);
                includeStack.erase(resolvedFull);
                if (!err.ok)
                {
                    return {};
                }
                out << sub;
                continue;
            }

            if (StartsWith(trimmed, "#ifdef"))
            {
                String name = Trim(trimmed.substr(7));
                const bool cond = MacroDefined(macros, name);
                IfFrame f;
                f.active = frames.empty() || ChainOk(frames);
                f.taken_if = cond;
                f.in_else = false;
                frames.push_back(f);
                continue;
            }

            if (StartsWith(trimmed, "#ifndef"))
            {
                String name = Trim(trimmed.substr(8));
                const bool cond = !MacroDefined(macros, name);
                IfFrame f;
                f.active = frames.empty() || ChainOk(frames);
                f.taken_if = cond;
                f.in_else = false;
                frames.push_back(f);
                continue;
            }

            if (StartsWith(trimmed, "#if"))
            {
                String expr = Trim(trimmed.substr(3));
                const bool cond = ParseIfDefinedExpr(expr, macros);
                IfFrame f;
                f.active = frames.empty() || ChainOk(frames);
                f.taken_if = cond;
                f.in_else = false;
                frames.push_back(f);
                continue;
            }

            if (StartsWith(trimmed, "#else"))
            {
                if (frames.empty())
                {
                    err = AuroraShaderFail("#else without #if", virtualPath, lineNo);
                    return {};
                }
                frames.back().in_else = true;
                continue;
            }

            if (StartsWith(trimmed, "#endif"))
            {
                if (frames.empty())
                {
                    err = AuroraShaderFail("#endif without #if", virtualPath, lineNo);
                    return {};
                }
                frames.pop_back();
                continue;
            }

            if (StartsWith(trimmed, "#define"))
            {
                String rest = Trim(trimmed.substr(7));
                const size_t sp = rest.find_first_of(" \t");
                String name;
                String value;
                if (sp == String::npos)
                {
                    name = rest;
                }
                else
                {
                    name = rest.substr(0, sp);
                    value = Trim(rest.substr(sp));
                }
                if (!name.empty())
                {
                    macros[name] = value;
                }
                continue;
            }

            if (StartsWith(trimmed, "#undef"))
            {
                String name = Trim(trimmed.substr(6));
                macros.erase(name);
                continue;
            }

            /// Unknown directive: pass through if emitting (GLSL #version etc. should still work)
            if (Emitting(frames))
            {
                out << line << "\n";
            }
            continue;
        }

        if (Emitting(frames))
        {
            out << line << "\n";
        }
    }

    if (!frames.empty())
    {
        err = AuroraShaderFail("Unclosed #if/#ifdef", virtualPath, lineNo);
        return {};
    }

    return out.str();
}

}  // namespace

String AuroraPreprocessShaderSource(const String& source, const AuroraPreprocessorOptions& opts, AuroraShaderError& err)
{
    err = AuroraShaderOk();
    map<String, String> macros;
    for (const auto& d : opts.defines)
    {
        macros[d.first] = d.second;
    }
    set<String> includeStack;
    return ProcessLines(source, String{}, opts, macros, includeStack, err);
}

}  // namespace Aurora
