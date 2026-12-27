#include "Scene/AudioSource.h"
namespace Aurora
{
const TypeDesc& AudioSource::StaticTypeDesc()
{
    static const TypeDesc desc =
        TypeBuilder<AudioSource>("AudioSource", "Cue attached to a scene node or motion anchor")
            .Field("enabled", &AudioSource::enabled_)
            .Summary()
            .Default(true)
            .Field("cue", &AudioSource::cue)
            .Summary()
            .Default(std::string())
            .Field("anchor", &AudioSource::anchor)
            .Default(std::string())
            .Field("auto_start", &AudioSource::autoStart)
            .Default(true)
            .Field("loop", &AudioSource::loop)
            .Default(false)
            .Field("gain", &AudioSource::gain)
            .Range(0, 4)
            .Default(1.f)
            .Field("pitch", &AudioSource::pitch)
            .Range(.125, 4)
            .Default(1.f)
            .Build();
    return desc;
}
} // namespace Aurora
