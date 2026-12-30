#pragma once

#include "FbxScene.h"
#include "FbxPreviewView.h"
#include "FbxTextureRouting.h"

#include "Core/stdheader.h"
#include "Render/RHI/Renderer.h"
#include "Render/Characters/SkinningRender.h"

#include <future>
#include <memory>
#include <unordered_map>

namespace FbxViewer
{

enum class MaterialMap { BaseColor, Normal, Metallic, Roughness };

struct PreviewVertex
{
    Vertex geometry;
    Uv uv0;
    Uv checkerUv;
    VertexColor color;
    std::array<float, 4> tangent;
};

struct PreviewSourceImage
{
    std::shared_ptr<const TextureImage> image;
    std::uint64_t revision;
};

struct PreviewRoutedDraw
{
    std::array<std::shared_ptr<Aurora::Texture>, PbrInputCount> images;
    std::shared_ptr<Aurora::Texture> orm;
    float cutoff = 0.0f;
    std::string diagnostic;
    std::string sources;
};

struct PreviewBoneBounds
{
    std::size_t boneIndex = 0;
    Aurora::AABB local;
};

struct PreviewPose
{
    std::vector<Aurora::Matrix4f> worldBones;
    std::vector<Aurora::Matrix4f> gpuBones;
    std::vector<Aurora::Matrix4f> joints;
};

struct PreviewBone
{
    std::size_t node;
    std::optional<std::size_t> parent; // Nearest bone ancestor, as a scene node index.
};

struct PreviewModel
{
    std::filesystem::path path;
    Scene scene;
    std::unique_ptr<Aurora::CGPUGeometryBuffer> staticGeometry;
    std::unique_ptr<Aurora::SkinnedGeometry> skinnedGeometry;
    std::vector<std::unique_ptr<Aurora::Texture>> textures;
    std::vector<std::unique_ptr<Aurora::Texture>> dataTextures;
    std::vector<PreviewSourceImage> sourceImages;
    std::vector<PreviewRoutedDraw> routedDraws;
    std::optional<std::size_t> checkerNode;
    std::size_t checkerSet = 0;
    std::unordered_map<std::uint32_t, std::size_t> nodeIndices;
    std::vector<std::vector<std::size_t>> children;
    std::vector<std::size_t> roots;
    std::vector<PreviewBone> skeleton;
    std::vector<Aurora::Matrix4f> displayedBoneTransforms; // Indexed by scene node, populated for bones.
    std::array<double, 3> center{};
    double radius = 0.0;
    Aurora::AABB displayBounds;
    Aurora::AABB staticDisplayBounds;
    std::vector<std::size_t> nodeBoneOffsets;
    std::vector<PreviewBoneBounds> boneBounds;
    PreviewPose pose;
    std::uint64_t poseRevision = 0;
    std::uint64_t skinnedRevision = 0;

    Aurora::CGPUGeometryBuffer* Geometry() const
    {
        return skinnedGeometry ? skinnedGeometry->GeometryBuffer() : staticGeometry.get();
    }
    bool NeedsSkinning() const
    {
        return skinnedGeometry && skinnedGeometry->SkinnedVertexCount() > 0 &&
            !pose.gpuBones.empty() && skinnedRevision != poseRevision;
    }
    std::array<float, 3> DisplayPosition(const Vertex& vertex) const;
    Vertex DisplayCorner(std::size_t corner) const;
    Direction DisplayDirection(std::size_t node, std::size_t corner, const Direction& direction) const;
    const UvSet* CheckerUv(std::size_t node) const;
    const Material* MaterialFor(const DrawRange& range) const;
    Aurora::Texture* DataTexture(const TextureReference& reference, const DrawRange& range) const;
};

class PreviewSession
{
public:
    explicit PreviewSession(bool routeTextures = true);
    bool OpenModel(const std::filesystem::path& path, std::string& error);
    bool ReplaceModel(const std::filesystem::path& path, Scene scene, std::string& error);
    bool SetMaterialTexture(std::size_t node, std::size_t slot, MaterialMap map,
                            const std::filesystem::path& path, std::string& error);
    bool SetCheckerUv(std::optional<std::size_t> node, std::size_t set, std::string& error);
    bool LoadRoutePreset(const std::filesystem::path& path, std::string& error);
    void SelectRoutePreset(std::size_t index);
    void UpdateTextureRoutes();
    bool RoutingInProgress() const
    {
        return routeTextures_ && model_ &&
            (routeRequest_ != routeRevision_ || (routeJob_.valid() && routeJobRevision_ == routeRevision_));
    }
    const std::string& RouteError() const { return routeError_; }
    std::size_t SelectedRoutePreset() const { return routePreset_; }
    std::size_t RoutePresetCount() const { return routePresets_.size() + 1; }
    const char* RoutePresetName(std::size_t index) const;
    const TextureRoutePreset* ActiveRoutePreset() const;
    std::vector<ChannelScript::Value> RouteValues(RouteSlot slot) const;
    void SetRouteValues(RouteSlot slot, std::vector<ChannelScript::Value> values);
    void ResetRouteValues(RouteSlot slot);
    void Clear();
    void UpdateAnimation(double seconds);
    void SelectAnimation(std::size_t index);
    void SeekAnimation(double seconds);
    void TogglePlayback();
    void RestartAnimation();
    void SetAnimationLoop(bool loop);
    const FbxClipCatalog& Animations() const { return catalog_; }
    std::optional<std::size_t> SelectedAnimation() const { return selectedAnimation_; }
    const std::string& AnimationError() const { return animationError_; }
    bool ScanningAnimations() const { return scanRequested_ || (scan_.valid() && scanModel_ == modelVersion_); }
    bool LoadingAnimation() const { return bakeRequested_ || (bake_.valid() && bakeSelection_ == selectionVersion_); }
    bool AnimationReady() const { return readySelection_ == selectionVersion_ && player_.Clip(); }
    bool AnimationPlaying() const { return playing_; }
    bool AnimationLoop() const { return loop_; }
    double AnimationTime() const { return AnimationReady() ? player_.Time() : 0.0; }
    double AnimationDuration() const { return AnimationReady() ? player_.Clip()->Duration() : 0.0; }

    const PreviewModel* Model() const { return model_.get(); }
    Aurora::SkinnedGeometry* MutableSkinnedGeometry() { return model_ ? model_->skinnedGeometry.get() : nullptr; }
    void MarkSkinned();
    Aurora::CVertexFactory& VertexFactory() { return vertexFactory_; }

    void AlignView(PreviewAxis axis);
    PreviewOrbit orbit;
    Aurora::Quaternionf modelRotation = Aurora::Quaternionf::IDENTITY;
    std::optional<std::uint32_t> selectedNode;

private:
    struct BakedClip
    {
        std::shared_ptr<const Aurora::Animation::AnimationClip> clip;
        std::string error;
    };
    void ResetAnimation();
    void PollAnimationJobs();
    bool ApplyPose(const Aurora::Animation::AnimationPlayer& player);
    Aurora::Animation::PlaybackMode PlaybackMode() const;
    TextureRouteRequest MakeRouteRequest(const PreviewModel& model) const;
    bool UploadRoutes(TextureRouteResult result, std::vector<PreviewRoutedDraw>& draws, std::string& error);
    bool ApplyRouteResult(TextureRouteResult result, std::string& error);

    struct GpuRouteTexture
    {
        std::size_t bytes = 0;
        std::shared_ptr<Aurora::Texture> texture;
        std::uint64_t lastUse = 0;
    };
    bool routeTextures_;
    std::shared_ptr<TextureRouteCache> cpuRouteCache_ = std::make_shared<TextureRouteCache>();
    std::unordered_map<std::string, GpuRouteTexture> gpuRouteCache_;
    std::uint64_t routeDevice_ = 0, gpuRouteAge_ = 0, sourceRevision_ = 0;
    std::size_t gpuRouteBytes_ = 0;
    std::vector<std::pair<std::filesystem::path, std::shared_ptr<const TextureRoutePreset>>> routePresets_;
    std::map<std::filesystem::path, std::map<std::size_t, RouteParameters>> routeOverrides_;
    std::size_t routePreset_ = 0;
    std::uint64_t routeRevision_ = 0, routeRequest_ = 0, routeJobRevision_ = 0;
    std::string routeError_;
    std::future<TextureRouteResult> routeJob_;

    Aurora::CVertexFactory vertexFactory_;
    std::unique_ptr<PreviewModel> model_;
    std::size_t importedMaterialCount_ = 0;
    std::size_t importedTextureCount_ = 0;
    FbxClipCatalog catalog_;
    std::optional<std::size_t> selectedAnimation_;
    std::string animationError_;
    Aurora::Animation::AnimationPlayer player_;
    std::vector<Aurora::Matrix4f> palette_;
    std::uint64_t modelVersion_ = 0;
    std::uint64_t selectionVersion_ = 0;
    std::uint64_t readySelection_ = 0;
    std::uint64_t scanModel_ = 0;
    std::uint64_t bakeSelection_ = 0;
    bool scanRequested_ = false;
    bool bakeRequested_ = false;
    bool playing_ = false;
    bool loop_ = true;
    std::shared_ptr<std::atomic_bool> scanCancelled_;
    std::future<FbxClipCatalog> scan_;
    std::future<BakedClip> bake_;
};

} // namespace FbxViewer
