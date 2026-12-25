#include "PreviewRenderer.h"

#include "Math/Vector.h"
#include "Render/MeshGen/GlbExporter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>

namespace Aurora::Ingest
{
namespace
{

constexpr int kSheetSize = 512;
constexpr int kQuadSize = 256;

float SrgbByteToLinear(std::uint8_t b)
{
    const float c = static_cast<float>(b) / 255.0f;
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

std::uint8_t LinearToSrgbByte(float v)
{
    v = std::clamp(v, 0.0f, 1.0f);
    const float s = v <= 0.0031308f ? (12.92f * v) : (1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f);
    return static_cast<std::uint8_t>(std::lround(std::clamp(s, 0.0f, 1.0f) * 255.0f));
}

Vector3f ToneMapAcesLite(const Vector3f& c)
{
    auto map = [](float x) -> float {
        x = (std::max)(0.0f, x);
        return (x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f);
    };
    return Vector3f(map(c.x), map(c.y), map(c.z));
}

struct Canvas
{
    int width = kSheetSize;
    int height = kSheetSize;
    std::vector<std::uint8_t> rgba;

    Canvas(int w, int h) : width(w), height(h), rgba(static_cast<std::size_t>(w) * h * 4u, 255u) {}

    void SetPixel(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255u)
    {
        if (x < 0 || y < 0 || x >= width || y >= height)
            return;
        const std::size_t off = (static_cast<std::size_t>(y) * width + x) * 4u;
        rgba[off + 0] = r;
        rgba[off + 1] = g;
        rgba[off + 2] = b;
        rgba[off + 3] = a;
    }

    void BlendPixel(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, float alpha)
    {
        if (x < 0 || y < 0 || x >= width || y >= height)
            return;
        alpha = std::clamp(alpha, 0.0f, 1.0f);
        const std::size_t off = (static_cast<std::size_t>(y) * width + x) * 4u;
        rgba[off + 0] = static_cast<std::uint8_t>(std::lround(rgba[off + 0] * (1.0f - alpha) + r * alpha));
        rgba[off + 1] = static_cast<std::uint8_t>(std::lround(rgba[off + 1] * (1.0f - alpha) + g * alpha));
        rgba[off + 2] = static_cast<std::uint8_t>(std::lround(rgba[off + 2] * (1.0f - alpha) + b * alpha));
    }

    void FillRect(int x0, int y0, int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, float alpha = 1.0f)
    {
        for (int y = y0; y < y0 + h; ++y)
            for (int x = x0; x < x0 + w; ++x)
                BlendPixel(x, y, r, g, b, alpha);
    }

    void FillGradientBackground(int x0, int y0, int w, int h)
    {
        for (int y = 0; y < h; ++y)
        {
            const float t = static_cast<float>(y) / static_cast<float>((std::max)(1, h - 1));
            const std::uint8_t r = static_cast<std::uint8_t>(std::lround(32.0f + 16.0f * (1.0f - t)));
            const std::uint8_t g = static_cast<std::uint8_t>(std::lround(37.0f + 19.0f * (1.0f - t)));
            const std::uint8_t b = static_cast<std::uint8_t>(std::lround(46.0f + 22.0f * (1.0f - t)));
            for (int x = 0; x < w; ++x)
                SetPixel(x0 + x, y0 + y, r, g, b);
        }
    }
};

// Minimal 5x7 uppercase/digit bitmap font for quadrant labels and scale bar text.
const std::array<std::uint8_t, 7>& GlyphRows(char ch)
{
    static constexpr std::array<std::uint8_t, 7> kSpace{0,0,0,0,0,0,0};
    static constexpr std::array<std::uint8_t, 7> kDot{0,0,0,0,0,0x0C,0x0C};
    static constexpr std::array<std::uint8_t, 7> kDash{0,0,0,0x1F,0,0,0};
    static constexpr std::array<std::uint8_t, 7> kSlash{0x01,0x02,0x04,0x04,0x08,0x10,0};
    static constexpr std::array<std::uint8_t, 7> kColon{0,0x0C,0x0C,0,0x0C,0x0C,0};
    static constexpr std::array<std::uint8_t, 7> kDigits[10] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, // 0
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, // 1
        {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, // 2
        {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, // 3
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, // 4
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, // 5
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, // 6
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, // 7
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, // 8
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, // 9
    };
    static constexpr std::array<std::uint8_t, 7> kLetters[26] = {
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, // A
        {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, // B
        {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, // C
        {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, // D
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, // E
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, // F
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, // G
        {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, // H
        {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, // I
        {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, // J
        {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, // K
        {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, // L
        {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, // M
        {0x11,0x11,0x19,0x15,0x13,0x11,0x11}, // N
        {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, // O
        {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, // P
        {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, // Q
        {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, // R
        {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, // S
        {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, // T
        {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, // U
        {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, // V
        {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, // W
        {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, // X
        {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, // Y
        {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, // Z
    };
    if (ch >= 'a' && ch <= 'z')
        ch = static_cast<char>(ch - 'a' + 'A');
    if (ch >= '0' && ch <= '9')
        return kDigits[ch - '0'];
    if (ch >= 'A' && ch <= 'Z')
        return kLetters[ch - 'A'];
    if (ch == '.') return kDot;
    if (ch == '-') return kDash;
    if (ch == '/') return kSlash;
    if (ch == ':') return kColon;
    return kSpace;
}

void DrawText(Canvas& canvas, int x, int y, const std::string& text,
    std::uint8_t r, std::uint8_t g, std::uint8_t b, int scale = 1)
{
    int cx = x;
    for (char ch : text)
    {
        const auto& rows = GlyphRows(ch);
        for (int row = 0; row < 7; ++row)
        {
            const std::uint8_t bits = rows[row];
            for (int col = 0; col < 5; ++col)
            {
                if (bits & (1u << (4 - col)))
                {
                    for (int sy = 0; sy < scale; ++sy)
                        for (int sx = 0; sx < scale; ++sx)
                            canvas.SetPixel(cx + col * scale + sx, y + row * scale + sy, r, g, b);
                }
            }
        }
        cx += 6 * scale;
    }
}

void DrawBadge(Canvas& canvas, int x, int y, const std::string& text)
{
    const int boxW = static_cast<int>(text.size()) * 6 + 8;
    const int boxH = 13;
    canvas.FillRect(x, y, boxW, boxH, 12, 16, 22, 0.72f);
    DrawText(canvas, x + 4, y + 3, text, 235, 240, 248);
}

std::array<std::uint8_t, 4> SampleImageNearestWrap(const SourceImage& img, float u, float v)
{
    u = u - std::floor(u);
    v = v - std::floor(v);
    const int x = std::clamp(static_cast<int>(u * static_cast<float>(img.width)), 0, img.width - 1);
    const int y = std::clamp(static_cast<int>(v * static_cast<float>(img.height)), 0, img.height - 1);
    const std::size_t off = (static_cast<std::size_t>(y) * img.width + x) * 4u;
    return {img.rgba[off + 0], img.rgba[off + 1], img.rgba[off + 2], img.rgba[off + 3]};
}

Vector3f ShadePbrPixel(const Vector3f& worldNormal, const Vector3f& worldTangent, float tangentSign,
    const Vector3f& viewDir, float u, float v, const PreparedPreviewMaterial& mat, bool& outClipped)
{
    outClipped = false;
    Vector3f albedo(mat.baseColorFactor[0], mat.baseColorFactor[1], mat.baseColorFactor[2]);
    float alpha = mat.baseColorFactor[3];
    if (mat.albedo && mat.albedo->IsValid())
    {
        const auto px = SampleImageNearestWrap(*mat.albedo, u, v);
        albedo.x *= SrgbByteToLinear(px[0]);
        albedo.y *= SrgbByteToLinear(px[1]);
        albedo.z *= SrgbByteToLinear(px[2]);
        alpha *= static_cast<float>(px[3]) / 255.0f;
    }
    if (mat.alphaMask && alpha < mat.alphaCutoff)
    {
        outClipped = true;
        return Vector3f::ZERO;
    }

    float ao = 1.0f;
    float roughness = std::clamp(mat.roughnessFactor, 0.06f, 1.0f);
    float metallic = std::clamp(mat.metallicFactor, 0.0f, 1.0f);
    if (mat.orm && mat.orm->IsValid())
    {
        const auto px = SampleImageNearestWrap(*mat.orm, u, v);
        ao = 1.0f + ((static_cast<float>(px[0]) / 255.0f) - 1.0f) * mat.occlusionStrength;
        roughness = std::clamp((static_cast<float>(px[1]) / 255.0f) * mat.roughnessFactor, 0.06f, 1.0f);
        metallic = std::clamp((static_cast<float>(px[2]) / 255.0f) * mat.metallicFactor, 0.0f, 1.0f);
    }

    Vector3f N = worldNormal;
    if (N.LengthSQ() > 1e-8f) N.Normalize();
    else N = Vector3f::UNIT_Z;

    if (mat.normal && mat.normal->IsValid() && worldTangent.LengthSQ() > 1e-6f)
    {
        const auto px = SampleImageNearestWrap(*mat.normal, u, v);
        const float nx = ((static_cast<float>(px[0]) / 255.0f) * 2.0f - 1.0f) * mat.normalScale;
        const float ny = ((static_cast<float>(px[1]) / 255.0f) * 2.0f - 1.0f) * mat.normalScale;
        const float nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));

        Vector3f T = worldTangent - N * Vector3f::Dot(N, worldTangent);
        if (T.LengthSQ() > 1e-6f)
        {
            T.Normalize();
            const Vector3f B = Vector3f::Cross(N, T) * (tangentSign >= 0.0f ? 1.0f : -1.0f);
            N = T * nx + B * ny + N * nz;
            if (N.LengthSQ() > 1e-8f) N.Normalize();
        }
    }

    Vector3f V = viewDir;
    if (V.LengthSQ() > 1e-8f) V.Normalize();

    // Key sun light + cool sky fill + subtle rim for clear silhouette inspection.
    Vector3f L1(0.55f, -0.52f, 0.65f);
    L1.Normalize();
    Vector3f L2(-0.6f, 0.55f, 0.58f);
    L2.Normalize();

    const float ndl1 = (std::max)(0.0f, Vector3f::Dot(N, L1));
    const float ndl2 = (std::max)(0.0f, Vector3f::Dot(N, L2));
    const float ndv = (std::max)(0.001f, Vector3f::Dot(N, V));

    const Vector3f F0(
        0.04f * (1.0f - metallic) + albedo.x * metallic,
        0.04f * (1.0f - metallic) + albedo.y * metallic,
        0.04f * (1.0f - metallic) + albedo.z * metallic);
    const Vector3f kd = albedo * (1.0f - metallic);

    // Blinn-GGX approximation for crisp preview specular highlights.
    auto specTerm = [&](const Vector3f& L, float ndl) -> Vector3f {
        if (ndl <= 0.0f)
            return Vector3f::ZERO;
        Vector3f H = L + V;
        if (H.LengthSQ() < 1e-8f)
            return Vector3f::ZERO;
        H.Normalize();
        const float ndh = (std::max)(0.0f, Vector3f::Dot(N, H));
        const float vdh = (std::max)(0.0f, Vector3f::Dot(V, H));
        const float a = roughness * roughness;
        const float a2 = a * a;
        const float denom = ndh * ndh * (a2 - 1.0f) + 1.0f;
        const float D = a2 / (3.14159265f * denom * denom + 1e-5f);
        const float fPow = std::pow(1.0f - vdh, 5.0f);
        const Vector3f F(
            F0.x + (1.0f - F0.x) * fPow,
            F0.y + (1.0f - F0.y) * fPow,
            F0.z + (1.0f - F0.z) * fPow);
        return F * (D * 0.25f * ndl);
    };

    const Vector3f sunColor(2.4f, 2.25f, 2.05f);
    const Vector3f fillColor(0.55f, 0.68f, 0.85f);
    const float hemi = 0.5f + 0.5f * N.z;
    const Vector3f ambient(
        (0.14f + 0.16f * hemi) * ao,
        (0.15f + 0.19f * hemi) * ao,
        (0.16f + 0.24f * hemi) * ao);

    const Vector3f diff1(kd.x * sunColor.x * ndl1 / 3.14159f,
        kd.y * sunColor.y * ndl1 / 3.14159f, kd.z * sunColor.z * ndl1 / 3.14159f);
    const Vector3f diff2(kd.x * fillColor.x * ndl2 / 3.14159f,
        kd.y * fillColor.y * ndl2 / 3.14159f, kd.z * fillColor.z * ndl2 / 3.14159f);
    const Vector3f spec1 = specTerm(L1, ndl1);
    const Vector3f spec2 = specTerm(L2, ndl2) * 0.35f;
    const Vector3f amb(kd.x * ambient.x + F0.x * ambient.x * 0.5f,
        kd.y * ambient.y + F0.y * ambient.y * 0.5f,
        kd.z * ambient.z + F0.z * ambient.z * 0.5f);
    const float rim = std::pow(1.0f - ndv, 3.5f) * 0.12f;

    Vector3f hdr(
        amb.x + diff1.x + diff2.x + spec1.x * sunColor.x + spec2.x * fillColor.x + rim,
        amb.y + diff1.y + diff2.y + spec1.y * sunColor.y + spec2.y * fillColor.y + rim,
        amb.z + diff1.z + diff2.z + spec1.z * sunColor.z + spec2.z * fillColor.z + rim * 1.15f);
    return ToneMapAcesLite(hdr);
}

struct OrthoCamera
{
    Vector3f right;
    Vector3f up;
    Vector3f forward; // Points from object toward camera (viewDir).
    const char* label;
    bool drawScaleBar;
};

void DrawScaleBarOverlay(Canvas& canvas, int quadX, int quadY, int quadSize, float worldSpan)
{
    if (worldSpan <= 1e-4f)
        return;
    static constexpr float kSteps[] = {0.1f, 0.2f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 25.0f, 50.0f};
    const float pixelsPerMeter = static_cast<float>(quadSize) / worldSpan;

    float chosenMeters = 1.0f;
    for (float m : kSteps)
    {
        const float px = m * pixelsPerMeter;
        if (px >= 28.0f && px <= static_cast<float>(quadSize) * 0.62f)
        {
            chosenMeters = m;
            if (std::fabs(m - 1.0f) < 1e-3f)
                break; // Prefer exact 1.0M whenever legible.
        }
    }
    const int barPx = std::clamp(static_cast<int>(std::lround(chosenMeters * pixelsPerMeter)), 16, quadSize - 32);
    const int bx = quadX + 10;
    const int by = quadY + quadSize - 16;

    char label[32]{};
    if (chosenMeters >= 1.0f && std::fabs(chosenMeters - std::round(chosenMeters)) < 1e-3f)
        std::snprintf(label, sizeof(label), "%.1fM", chosenMeters);
    else
        std::snprintf(label, sizeof(label), "%.1fM", chosenMeters);

    const int textW = static_cast<int>(std::strlen(label)) * 6;
    canvas.FillRect(bx - 4, by - 12, (std::max)(barPx, textW) + 10, 22, 10, 14, 20, 0.72f);
    // Horizontal bar + end ticks
    canvas.FillRect(bx, by, barPx, 2, 245, 248, 252, 1.0f);
    canvas.FillRect(bx, by - 3, 2, 7, 245, 248, 252, 1.0f);
    canvas.FillRect(bx + barPx - 2, by - 3, 2, 7, 245, 248, 252, 1.0f);
    DrawText(canvas, bx, by - 10, label, 245, 248, 252);
}

void RasterizeMeshQuadrant(Canvas& canvas, int quadX, int quadY, int quadSize,
    const AuroraMeshData& mesh, std::size_t lodIndex,
    const std::vector<PreparedPreviewMaterial>& materials, const OrthoCamera& cam)
{
    canvas.FillGradientBackground(quadX, quadY, quadSize, quadSize);

    const auto& lod = mesh.lods[lodIndex];
    const Vector3f center = (mesh.bounds.vMin + mesh.bounds.vMax) * 0.5f;

    // Compute projected 2D ortho bounds of this camera view.
    float minU = std::numeric_limits<float>::infinity();
    float maxU = -std::numeric_limits<float>::infinity();
    float minV = std::numeric_limits<float>::infinity();
    float maxV = -std::numeric_limits<float>::infinity();

    const std::size_t vBase = lod.vertexOffset;
    const std::size_t vCount = lod.vertexCount;
    for (std::size_t i = 0; i < vCount; ++i)
    {
        const auto& vp = mesh.vertices[vBase + i].position;
        const Vector3f rel(vp[0] - center.x, vp[1] - center.y, vp[2] - center.z);
        const float u = Vector3f::Dot(rel, cam.right);
        const float v = Vector3f::Dot(rel, cam.up);
        minU = (std::min)(minU, u); maxU = (std::max)(maxU, u);
        minV = (std::min)(minV, v); maxV = (std::max)(maxV, v);
    }
    const float spanU = (std::max)(maxU - minU, 1e-4f);
    const float spanV = (std::max)(maxV - minV, 1e-4f);
    const float worldSpan = (std::max)(spanU, spanV) * 1.24f;
    const float midU = 0.5f * (minU + maxU);
    const float midV = 0.5f * (minV + maxV);
    const float scale = static_cast<float>(quadSize) / worldSpan;

    std::vector<float> zbuf(static_cast<std::size_t>(quadSize) * quadSize, -std::numeric_limits<float>::infinity());
    PreparedPreviewMaterial fallbackMat;

    auto projectVertex = [&](const GltfStaticVertex& vtx, float& sx, float& sy, float& sz) {
        const Vector3f rel(vtx.position[0] - center.x, vtx.position[1] - center.y, vtx.position[2] - center.z);
        const float u = Vector3f::Dot(rel, cam.right) - midU;
        const float v = Vector3f::Dot(rel, cam.up) - midV;
        sx = (static_cast<float>(quadSize) * 0.5f) + u * scale;
        sy = (static_cast<float>(quadSize) * 0.5f) - v * scale;
        sz = Vector3f::Dot(rel, cam.forward);
    };

    for (std::uint32_t s = 0; s < lod.subMeshCount; ++s)
    {
        const auto& sub = mesh.subMeshes[static_cast<std::size_t>(lod.firstSubMesh) + s];
        const PreparedPreviewMaterial& mat = sub.materialSlot < materials.size()
            ? materials[sub.materialSlot]
            : fallbackMat;

        const std::size_t idxBase = static_cast<std::size_t>(lod.indexOffset) + sub.firstIndex;
        for (std::size_t i = 0; i + 2 < sub.indexCount; i += 3)
        {
            const std::uint32_t i0 = mesh.indices[idxBase + i + 0];
            const std::uint32_t i1 = mesh.indices[idxBase + i + 1];
            const std::uint32_t i2 = mesh.indices[idxBase + i + 2];
            if (i0 >= vCount || i1 >= vCount || i2 >= vCount)
                continue;

            const auto& v0 = mesh.vertices[vBase + i0];
            const auto& v1 = mesh.vertices[vBase + i1];
            const auto& v2 = mesh.vertices[vBase + i2];

            float x0, y0, z0, x1, y1, z1, x2, y2, z2;
            projectVertex(v0, x0, y0, z0);
            projectVertex(v1, x1, y1, z1);
            projectVertex(v2, x2, y2, z2);

            // Screen-space signed area (Y goes down -> CCW front face has negative area or positive depending on basis).
            const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
            if (std::fabs(area) < 1e-5f)
                continue;
            const bool frontFacing = area < 0.0f;
            if (!frontFacing && !mat.doubleSided)
                continue;

            const int minX = (std::max)(0, static_cast<int>(std::floor((std::min)({x0, x1, x2}))));
            const int maxX = (std::min)(quadSize - 1, static_cast<int>(std::ceil((std::max)({x0, x1, x2}))));
            const int minY = (std::max)(0, static_cast<int>(std::floor((std::min)({y0, y1, y2}))));
            const int maxY = (std::min)(quadSize - 1, static_cast<int>(std::ceil((std::max)({y0, y1, y2}))));
            const float invArea = 1.0f / area;

            for (int py = minY; py <= maxY; ++py)
            {
                const float fy = static_cast<float>(py) + 0.5f;
                for (int px = minX; px <= maxX; ++px)
                {
                    const float fx = static_cast<float>(px) + 0.5f;
                    const float w0 = ((x1 - fx) * (y2 - fy) - (y1 - fy) * (x2 - fx)) * invArea;
                    const float w1 = ((x2 - fx) * (y0 - fy) - (y2 - fy) * (x0 - fx)) * invArea;
                    const float w2 = 1.0f - w0 - w1;
                    if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f)
                        continue;

                    const float depth = w0 * z0 + w1 * z1 + w2 * z2;
                    const std::size_t zIdx = static_cast<std::size_t>(py) * quadSize + px;
                    if (depth <= zbuf[zIdx])
                        continue;

                    Vector3f n(
                        w0 * v0.normal[0] + w1 * v1.normal[0] + w2 * v2.normal[0],
                        w0 * v0.normal[1] + w1 * v1.normal[1] + w2 * v2.normal[1],
                        w0 * v0.normal[2] + w1 * v1.normal[2] + w2 * v2.normal[2]);
                    if (!frontFacing)
                        n = -n;
                    const Vector3f t(
                        w0 * v0.tangent[0] + w1 * v1.tangent[0] + w2 * v2.tangent[0],
                        w0 * v0.tangent[1] + w1 * v1.tangent[1] + w2 * v2.tangent[1],
                        w0 * v0.tangent[2] + w1 * v1.tangent[2] + w2 * v2.tangent[2]);
                    const float tSign = v0.tangent[3] >= 0.0f ? 1.0f : -1.0f;
                    const float u = w0 * v0.uv0[0] + w1 * v1.uv0[0] + w2 * v2.uv0[0];
                    const float v = w0 * v0.uv0[1] + w1 * v1.uv0[1] + w2 * v2.uv0[1];

                    bool clipped = false;
                    const Vector3f rgb = ShadePbrPixel(n, t, tSign, cam.forward, u, v, mat, clipped);
                    if (clipped)
                        continue;
                    zbuf[zIdx] = depth;
                    canvas.SetPixel(quadX + px, quadY + py,
                        LinearToSrgbByte(rgb.x), LinearToSrgbByte(rgb.y), LinearToSrgbByte(rgb.z));
                }
            }
        }
    }

    DrawBadge(canvas, quadX + 8, quadY + 8, cam.label);
    if (cam.drawScaleBar)
        DrawScaleBarOverlay(canvas, quadX, quadY, quadSize, worldSpan);
}

bool WriteCanvasPng(const Canvas& canvas, const std::filesystem::path& outPngPath, std::string& error)
{
    std::vector<std::uint8_t> pngBytes;
    if (!MeshGen::EncodeRgba8Png(canvas.width, canvas.height, canvas.rgba.data(), pngBytes, error))
        return false;
    std::error_code ec;
    if (outPngPath.has_parent_path())
        std::filesystem::create_directories(outPngPath.parent_path(), ec);
    std::ofstream out(outPngPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = "Cannot open preview_sheet.png for writing: " + outPngPath.u8string();
        return false;
    }
    out.write(reinterpret_cast<const char*>(pngBytes.data()), static_cast<std::streamsize>(pngBytes.size()));
    out.close();
    if (!out)
    {
        error = "Failed writing preview_sheet.png: " + outPngPath.u8string();
        return false;
    }
    return true;
}

void DrawGridDividers(Canvas& canvas)
{
    canvas.FillRect(kQuadSize - 1, 0, 2, kSheetSize, 16, 20, 28, 1.0f);
    canvas.FillRect(0, kQuadSize - 1, kSheetSize, 2, 16, 20, 28, 1.0f);
}

} // namespace

bool RenderMeshPreviewSheet(const AuroraMeshData& mesh,
    const std::vector<PreparedPreviewMaterial>& materials,
    const std::filesystem::path& outPngPath,
    std::string& error)
{
    error.clear();
    if (mesh.lods.empty())
    {
        error = "Cannot render preview sheet for empty mesh.";
        return false;
    }

    // Pick a crisp yet fast LOD (<= 24k triangles if available, else LOD0) for instant offline sheet baking.
    std::size_t chosenLod = 0;
    for (std::size_t i = 0; i < mesh.lods.size(); ++i)
    {
        if (mesh.lods[i].indexCount / 3u <= 24000u)
        {
            chosenLod = i;
            break;
        }
        chosenLod = i;
    }

    Canvas canvas(kSheetSize, kSheetSize);

    // Z-up right-handed orthographic views: front (-Y), side (+X), top (+Z), iso45.
    Vector3f isoFwd(0.612372f, -0.612372f, 0.5f);
    isoFwd.Normalize();
    Vector3f isoRight = Vector3f::Cross(Vector3f::UNIT_Z, isoFwd);
    isoRight.Normalize();
    Vector3f isoUp = Vector3f::Cross(isoFwd, isoRight);
    isoUp.Normalize();

    const std::array<OrthoCamera, 4> views{{
        {Vector3f(1.0f, 0.0f, 0.0f), Vector3f(0.0f, 0.0f, 1.0f), Vector3f(0.0f, -1.0f, 0.0f), "FRONT", true},
        {Vector3f(0.0f, 1.0f, 0.0f), Vector3f(0.0f, 0.0f, 1.0f), Vector3f(1.0f, 0.0f, 0.0f),  "SIDE",  true},
        {Vector3f(1.0f, 0.0f, 0.0f), Vector3f(0.0f, 1.0f, 0.0f), Vector3f(0.0f, 0.0f, 1.0f),  "TOP",   false},
        {isoRight,                   isoUp,                       isoFwd,                     "ISO45", false},
    }};

    RasterizeMeshQuadrant(canvas, 0,         0,         kQuadSize, mesh, chosenLod, materials, views[0]);
    RasterizeMeshQuadrant(canvas, kQuadSize, 0,         kQuadSize, mesh, chosenLod, materials, views[1]);
    RasterizeMeshQuadrant(canvas, 0,         kQuadSize, kQuadSize, mesh, chosenLod, materials, views[2]);
    RasterizeMeshQuadrant(canvas, kQuadSize, kQuadSize, kQuadSize, mesh, chosenLod, materials, views[3]);

    DrawGridDividers(canvas);

    // Physical dimensions badge in bottom-right of ISO45 quadrant.
    const Vector3f dims = mesh.bounds.vMax - mesh.bounds.vMin;
    char dimBuf[64]{};
    std::snprintf(dimBuf, sizeof(dimBuf), "%.2fX%.2fX%.2fM",
        (std::max)(0.0f, dims.x), (std::max)(0.0f, dims.y), (std::max)(0.0f, dims.z));
    const std::string dimStr(dimBuf);
    DrawBadge(canvas, kSheetSize - static_cast<int>(dimStr.size()) * 6 - 16, kSheetSize - 21, dimStr);

    return WriteCanvasPng(canvas, outPngPath, error);
}

bool RenderSurfacePreviewSheet(const PreparedPreviewMaterial& material,
    const std::array<float, 2>& tileSizeM,
    const std::filesystem::path& outPngPath,
    std::string& error)
{
    error.clear();
    Canvas canvas(kSheetSize, kSheetSize);

    // Quadrant 0 (Top-Left): Shaded PBR material sphere
    canvas.FillGradientBackground(0, 0, kQuadSize, kQuadSize);
    const float cx = kQuadSize * 0.5f;
    const float cy = kQuadSize * 0.5f;
    const float rad = kQuadSize * 0.38f;
    const Vector3f viewDir(0.0f, -1.0f, 0.0f);
    for (int py = 0; py < kQuadSize; ++py)
    {
        for (int px = 0; px < kQuadSize; ++px)
        {
            const float nx = (static_cast<float>(px) + 0.5f - cx) / rad;
            const float nz = (cy - (static_cast<float>(py) + 0.5f)) / rad;
            const float r2 = nx * nx + nz * nz;
            if (r2 > 1.0f)
                continue;
            const float ny = -std::sqrt((std::max)(0.0f, 1.0f - r2));
            const Vector3f n(nx, ny, nz);
            Vector3f t(-ny, nx, 0.0f);
            if (t.LengthSQ() > 1e-6f) t.Normalize();
            else t = Vector3f::UNIT_X;
            const float u = 0.5f + std::atan2(nx, -ny) / 3.14159265f;
            const float v = 0.5f - std::asin(std::clamp(nz, -1.0f, 1.0f)) / 3.14159265f;
            bool clipped = false;
            const Vector3f rgb = ShadePbrPixel(n, t, 1.0f, viewDir, u * 1.5f, v * 1.5f, material, clipped);
            if (!clipped)
                canvas.SetPixel(px, py, LinearToSrgbByte(rgb.x), LinearToSrgbByte(rgb.y), LinearToSrgbByte(rgb.z));
        }
    }
    DrawBadge(canvas, 8, 8, "SPHERE");

    auto blitImageQuad = [&](int qx, int qy, const SourceImage* img, const char* label, bool grayscaleR) {
        canvas.FillGradientBackground(qx, qy, kQuadSize, kQuadSize);
        if (img && img->IsValid())
        {
            for (int py = 0; py < kQuadSize; ++py)
            {
                const float v = (static_cast<float>(py) + 0.5f) / static_cast<float>(kQuadSize);
                for (int px = 0; px < kQuadSize; ++px)
                {
                    const float u = (static_cast<float>(px) + 0.5f) / static_cast<float>(kQuadSize);
                    const auto s = SampleImageNearestWrap(*img, u, v);
                    if (grayscaleR)
                        canvas.SetPixel(qx + px, qy + py, s[0], s[0], s[0]);
                    else
                        canvas.SetPixel(qx + px, qy + py, s[0], s[1], s[2]);
                }
            }
        }
        DrawBadge(canvas, qx + 8, qy + 8, label);
    };

    // Quadrant 1 (Top-Right): Albedo tile
    blitImageQuad(kQuadSize, 0, material.albedo, "ALBEDO", false);
    // Quadrant 2 (Bottom-Left): Normal map
    blitImageQuad(0, kQuadSize, material.normal, "NORMAL", false);
    // Quadrant 3 (Bottom-Right): Height map if available, else ORM
    if (material.height && material.height->IsValid())
        blitImageQuad(kQuadSize, kQuadSize, material.height, "HEIGHT", true);
    else
        blitImageQuad(kQuadSize, kQuadSize, material.orm, "ORM", false);

    DrawGridDividers(canvas);

    char tileBuf[48]{};
    std::snprintf(tileBuf, sizeof(tileBuf), "TILE %.1fX%.1fM",
        (std::max)(0.1f, tileSizeM[0]), (std::max)(0.1f, tileSizeM[1]));
    const std::string tileStr(tileBuf);
    DrawBadge(canvas, kSheetSize - static_cast<int>(tileStr.size()) * 6 - 16, kSheetSize - 21, tileStr);

    return WriteCanvasPng(canvas, outPngPath, error);
}

} // namespace Aurora::Ingest
