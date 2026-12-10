#include "routed-opacity.hlsli"
#include "shadow-caster-mask.hlsli"

void Main(MaskCasterOutput input)
{
    ClipRoutedOpacity(input.opacityUv);
}
