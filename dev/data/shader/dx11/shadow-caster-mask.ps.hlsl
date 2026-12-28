#include "routed-opacity.hlsli"
#include "shadow-caster-mask.hlsli"

void Main(MaskCasterOutput input)
{
    // Raw UV and the red coverage channel are shared with the hair color pass.
    if (ShadowCoverageRed > 0.5)
        clip(BaseTexture.Sample(BaseSampler, input.opacityUv).r * BaseColorFactor.a - AlphaCutoff);
    else
        ClipRoutedOpacity(input.opacityUv);
}
