#include <gtest/gtest.h>
#include <optional>
#include <vector>

// The reader layer on purpose: a test may include it (the seam gate scopes src/ only)
// to check the engine's seam against Aether's own evaluation.
#include "aether/format/SceneAnimator.hpp"
#include "harmonia/scene/SceneBase.hpp"

namespace {

class EvaluationScene final : public harmonia::scene::SceneBase {
  public:
    using SceneBase::addInstance;
    using SceneBase::attachAnimation;

    [[nodiscard]] std::uint32_t addSphereMesh(const harmonia::DeviceContext&,
                                              const harmonia::core::CommandPool&,
                                              float,
                                              std::string_view) override {
        return 0U;
    }

  protected:
    [[nodiscard]] VkResult buildSceneBuffers(const harmonia::DeviceContext&,
                                             const harmonia::core::CommandPool&) override {
        return VK_SUCCESS;
    }

    [[nodiscard]] std::unique_ptr<harmonia::scene::Geometry> createTriangleMesh(const harmonia::DeviceContext&,
                                                                                const harmonia::core::CommandPool&,
                                                                                harmonia::scene::MeshData&&,
                                                                                const harmonia::scene::MeshOpacity&,
                                                                                std::string_view) override {
        return nullptr;
    }

    [[nodiscard]] VkResult finishBuild(const harmonia::DeviceContext&, const harmonia::core::CommandPool&) override {
        return VK_SUCCESS;
    }
};

/// The animated scene of the receipts: one node bound as the camera, one translation track
/// on it ((0, 0, 0) at 0 s, (1, 2, 3) at 1 s) and the flat instance list the parser emits for
/// it (instance 1 belongs to the meshed node).
aether::SceneDesc animatedCameraScene() {
    aether::SceneDesc source;
    source.animationFps = 30.0;
    aether::NodeDesc cameraNode;
    cameraNode.id = "Camera";
    cameraNode.meshName = "mesh";
    source.nodes.push_back(cameraNode);
    source.camera.nodeId = "Camera";
    aether::AnimationTrack track;
    track.nodeIndex = 0;
    track.parameter = aether::AnimationTrack::Parameter::Translation;
    track.times = {0.0F, 1.0F};
    track.values = {0.0F, 0.0F, 0.0F, 1.0F, 2.0F, 3.0F};
    source.animations.push_back(track);
    aether::InstanceDesc flat;
    flat.meshName = "mesh";
    source.instances.push_back(flat);
    source.instances.push_back(flat); // the parser's initial node resolution also emits this slot
    return source;
}

/// Attaches @p source to @p scene the way the loader attaches an animated scene.
void attach(EvaluationScene& scene, aether::SceneDesc&& source) {
    EXPECT_EQ(scene.addInstance(0U, harmonia::scene::Transform{}, 0U), 0U);
    scene.attachAnimation(std::move(source), {1U}); // instance 0 is authored; the meshed node emits instance 1
}

/// Receipt: @p pose is the camera of @p evaluated and of a fresh evaluation of the immutable
/// @p source at @p seconds - two results that share no storage with the scene under test.
void expectPoseOf(const std::optional<aether::CameraPose>& pose,
                  const aether::SceneDesc& evaluated,
                  const aether::SceneDesc& source,
                  float seconds) {
    ASSERT_TRUE(pose.has_value());
    const aether::CameraPose fromEvaluated = aether::SceneAnimator::cameraPoseFromEvaluated(evaluated).value();
    const aether::CameraPose fresh = aether::SceneAnimator::evaluateCamera(source, seconds).value();
    EXPECT_EQ(pose->position, fromEvaluated.position);
    EXPECT_EQ(pose->rotation, fromEvaluated.rotation);
    EXPECT_EQ(pose->position, fresh.position);
    EXPECT_EQ(pose->rotation, fresh.rotation);
}

TEST(SceneAnimationEvaluation, ReusesOneEvaluatedSceneForInstancesAndCamera) {
    EvaluationScene scene;
    attach(scene, animatedCameraScene());
    const aether::SceneDesc* attached = scene.attachedScene();
    ASSERT_NE(attached, nullptr);
    EXPECT_EQ(scene.evaluatedScene(), attached) << "before the first evaluation the authored scene is the fallback";

    scene.setAnimationTime(1.0F);
    const aether::SceneDesc* evaluated = scene.evaluatedScene();
    ASSERT_NE(evaluated, attached);
    const sm::float4x4 matrix = scene.instances()[0].transform.matrix();
    EXPECT_FLOAT_EQ(matrix[0][3], 1.0F);
    EXPECT_FLOAT_EQ(matrix[1][3], 2.0F);
    EXPECT_FLOAT_EQ(matrix[2][3], 3.0F);
    EXPECT_FLOAT_EQ(attached->nodes[0].translation.x, 0.0F) << "the immutable source is not stamped";
    const aether::CameraPose expected = aether::SceneAnimator::evaluateCamera(*attached, 1.0F).value();
    const aether::CameraPose actual = aether::SceneAnimator::cameraPoseFromEvaluated(*evaluated).value();
    EXPECT_EQ(actual.position, expected.position);
    EXPECT_EQ(actual.rotation, expected.rotation);

    scene.setAnimationTime(0.5F);
    EXPECT_EQ(scene.evaluatedScene(), evaluated) << "the evaluated SceneDesc storage is reused";
    const sm::float4x4 midpoint = scene.instances()[0].transform.matrix();
    EXPECT_FLOAT_EQ(midpoint[0][3], 0.5F);
    EXPECT_FLOAT_EQ(midpoint[1][3], 1.0F);
    EXPECT_FLOAT_EQ(midpoint[2][3], 1.5F);
}

TEST(SceneAnimationEvaluation, EvaluatedCameraPoseIsThePoseOfTheMostRecentEvaluation) {
    aether::SceneDesc source = animatedCameraScene();
    // The parser leaves the node worlds resolved; a hand-built scene resolves them here.
    source.nodeWorlds.assign(source.nodes.size(), aether::Mat4{1.0F});
    EvaluationScene scene;
    attach(scene, std::move(source));
    const aether::SceneDesc* attached = scene.attachedScene();
    ASSERT_NE(attached, nullptr);

    const auto authored = scene.evaluatedCameraPose();
    ASSERT_TRUE(authored.has_value()) << "before the first evaluation the authored scene is the evaluated scene";
    expectPoseOf(authored, *attached, *attached, 0.0F);
    EXPECT_FLOAT_EQ(authored->position.x, 0.0F);

    scene.setAnimationTime(1.0F);
    const aether::SceneDesc* atOne = scene.evaluatedScene();
    ASSERT_NE(atOne, nullptr);
    const auto poseAtOne = scene.evaluatedCameraPose();
    expectPoseOf(poseAtOne, *atOne, *attached, 1.0F);
    EXPECT_FLOAT_EQ(poseAtOne->position.x, 1.0F);
    EXPECT_FLOAT_EQ(poseAtOne->position.y, 2.0F);
    EXPECT_FLOAT_EQ(poseAtOne->position.z, 3.0F);

    scene.setAnimationTime(0.5F);
    const aether::SceneDesc* atHalf = scene.evaluatedScene();
    ASSERT_NE(atHalf, nullptr);
    const auto poseAtHalf = scene.evaluatedCameraPose();
    expectPoseOf(poseAtHalf, *atHalf, *attached, 0.5F);
    EXPECT_FLOAT_EQ(poseAtHalf->position.x, 0.5F);
    EXPECT_FLOAT_EQ(poseAtHalf->position.y, 1.0F);
    EXPECT_FLOAT_EQ(poseAtHalf->position.z, 1.5F);
    EXPECT_EQ(atHalf, atOne) << "the pose is read from the reused storage; nothing is evaluated for it";
}

TEST(SceneAnimationEvaluation, EvaluatedCameraPoseIsTheStaticPlacementBeforeAnyEvaluation) {
    aether::SceneDesc source = animatedCameraScene();
    source.camera.nodeId.reset();
    source.camera.translation = aether::Vec3{4.0F, 5.0F, 6.0F};
    source.camera.rotation = aether::Quat{0.0F, 0.0F, 0.0F, 1.0F};
    const aether::CameraPose placement{*source.camera.translation, *source.camera.rotation};
    EvaluationScene scene;
    attach(scene, std::move(source));
    const aether::SceneDesc* attached = scene.attachedScene();
    ASSERT_NE(attached, nullptr);

    const auto pose = scene.evaluatedCameraPose();
    ASSERT_TRUE(pose.has_value());
    EXPECT_EQ(pose->position, placement.position);
    EXPECT_EQ(pose->rotation, placement.rotation);
    EXPECT_EQ(scene.evaluatedScene(), attached) << "a static placement reads the authored scene";

    scene.setAnimationTime(1.0F); // the node moves; the static placement does not
    const auto after = scene.evaluatedCameraPose();
    ASSERT_TRUE(after.has_value());
    EXPECT_EQ(after->position, placement.position);
    EXPECT_EQ(after->rotation, placement.rotation);
}

TEST(SceneAnimationEvaluation, EvaluatedCameraPoseIsEmptyWithoutAnAttachedSource) {
    EvaluationScene scene;
    EXPECT_EQ(scene.evaluatedScene(), nullptr);
    EXPECT_FALSE(scene.evaluatedCameraPose().has_value());
}

} // namespace
