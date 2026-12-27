#pragma once
#include "Scene/SceneComponent.h"

namespace Aurora
{
// Author data is portable even when the optional device/mixer is disabled.
class AudioSource final : public SceneComponent
{
public:
    std::string cue, anchor;
    bool autoStart = true, loop = false;
    float gain = 1, pitch = 1;
    static const TypeDesc& StaticTypeDesc();
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    std::unique_ptr<SceneComponent> Clone() const override { return std::make_unique<AudioSource>(*this); }
};
} // namespace Aurora
