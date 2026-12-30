#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Aurora
{
// Per-view HDR finish, applied before display FXAA. Focus ranges are positive
// camera-axis distances in scene units. Equal endpoints disable a range.
struct ImageSettings
{
    float renderScale = 1.0f;
    float contrast = 0.0f, saturation = 0.0f; // percent change, contrast pivots at 18% grey
    std::array<float, 3> lift{}; // Display-linear black point after the filmic curve.
    std::array<float, 3> gain{1, 1, 1}; // Scene-linear RGB gain before the filmic curve.
    float vignette = 0.0f, vignetteSmoothness = 0.2f;
    float nearBlurStart = 0.0f, nearBlurEnd = 0.0f; // fully blurred to sharp
    float farBlurStart = 0.0f, farBlurEnd = 0.0f;   // sharp to fully blurred
    float blurRadius = 0.0f; // output pixels
    bool aces = true; // existing filmic fit; disable to inspect exposed values before mapping
    bool sampleDepth = false; // retain readable depth even for an in-focus shot

    ImageSettings Sanitized() const
    {
        ImageSettings out = *this;
        auto safe = [](float v, float lo, float hi, float neutral = 0.0f) {
            return std::isfinite(v) ? std::clamp(v, lo, hi) : neutral;
        };
        out.renderScale = safe(renderScale, 1.0f, 2.0f, 1.0f);
        out.contrast = safe(contrast, -100.0f, 100.0f);
        out.saturation = safe(saturation, -100.0f, 100.0f);
        for (auto& v : out.lift) v = safe(v, 0.0f, 0.5f);
        for (auto& v : out.gain) v = safe(v, 0.0f, 8.0f, 1.0f);
        out.vignette = safe(vignette, 0.0f, 1.0f);
        out.vignetteSmoothness = safe(vignetteSmoothness, 0.01f, 1.0f, 0.2f);
        out.blurRadius = safe(blurRadius, 0.0f, 16.0f);
        auto validate = [](float& a, float& b) {
            if (!std::isfinite(a) || !std::isfinite(b) || a < 0.0f || b <= a)
                a = b = 0.0f;
        };
        validate(out.nearBlurStart, out.nearBlurEnd);
        validate(out.farBlurStart, out.farBlurEnd);
        if (!out.nearBlurEnd && !out.farBlurEnd) out.blurRadius = 0.0f;
        return out;
    }

    bool ColorBalance() const
    {
        return lift != std::array<float, 3>{} || gain != std::array<float, 3>{1, 1, 1};
    }
    bool Grade() const { return ColorBalance() || !aces || contrast != 0 || saturation != 0 || vignette > 0; }
    bool Resolve() const { return renderScale > 1 || blurRadius > 0; }
    bool NeedsDepth() const { return sampleDepth || Resolve(); }
    unsigned Scaled(unsigned size) const
    {
        if (!(renderScale > 1)) return size;
        const auto limit = (std::numeric_limits<unsigned>::max)();
        const double scaled = std::round(double(size) * renderScale);
        return scaled < limit ? static_cast<unsigned>(scaled) : limit;
    }
};
} // namespace Aurora
