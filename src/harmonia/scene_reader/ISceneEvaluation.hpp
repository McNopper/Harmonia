#ifndef HARMONIA_SCENE_READER_ISCENEEVALUATION_HPP
#define HARMONIA_SCENE_READER_ISCENEEVALUATION_HPP

#include <optional>
#include <vector>

#include "aether/types/AnimationPose.hpp"
#include "aether/types/Math.hpp"
#include "aether/types/SceneDesc.hpp"

namespace harmonia::scene_reader {

/// The evaluation port of the scene description interface (seam 1): a description and a time
/// to the state of that instant, as `aether::types`.
///
/// `SceneBase` evaluates an attached source through this port - `setAnimationTime`,
/// `evaluateSkins`, `evaluateMorphWeights`, `evaluatedCameraPose` and the dual-quaternion
/// staging - and never calls the format library itself. Every method mirrors one evaluation
/// function of the description's reader layer exactly (the same parameters in the same order,
/// the same result type), so an implementation forwards 1:1:
///
///   evaluate                    `aether::SceneAnimator::evaluate` (both forms)
///   evaluateSkins               `aether::SceneAnimator::evaluateSkins` (the reusable-output form)
///   evaluateMorphWeights        `aether::SceneAnimator::evaluateMorphWeights` (the reusable-output form)
///   cameraPoseFromEvaluated     `aether::SceneAnimator::cameraPoseFromEvaluated`
///   skinDualQuaternions         `aether::skinDualQuaternions`
///
/// The implementation of the port (`AetherSceneReader`) is the only Harmonia code that includes
/// the reader layer; this header includes the plain-data layer only.
class ISceneEvaluation {
  public:
    virtual ~ISceneEvaluation() = default;

    /// Evaluate @p scene at @p timeSeconds and return the resolved copy
    /// (`aether::SceneAnimator::evaluate(scene, timeSeconds)`); the input is never modified.
    [[nodiscard]] virtual aether::SceneDesc evaluate(const aether::SceneDesc& scene, float timeSeconds) const = 0;

    /// The same evaluation written into the reusable @p out
    /// (`aether::SceneAnimator::evaluate(scene, timeSeconds, out)`).
    virtual void evaluate(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const = 0;

    /// The skin poses of @p scene at @p timeSeconds, the evaluation written into the reusable @p out
    /// (`aether::SceneAnimator::evaluateSkins(scene, timeSeconds, out)`).
    [[nodiscard]] virtual std::vector<aether::SkinPose>
    evaluateSkins(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const = 0;

    /// The morph weights of @p scene at @p timeSeconds, parallel to `scene.morphs`, the evaluation
    /// written into the reusable @p out
    /// (`aether::SceneAnimator::evaluateMorphWeights(scene, timeSeconds, out)`).
    [[nodiscard]] virtual std::vector<float>
    evaluateMorphWeights(const aether::SceneDesc& scene, float timeSeconds, aether::SceneDesc& out) const = 0;

    /// The camera pose of an already evaluated @p stamped: the extraction `evaluate` performs for
    /// the camera and nothing else (`aether::SceneAnimator::cameraPoseFromEvaluated`).
    [[nodiscard]] virtual std::optional<aether::CameraPose>
    cameraPoseFromEvaluated(const aether::SceneDesc& stamped) const = 0;

    /// The per-joint dual quaternions of skin matrices, 8 floats per joint
    /// (`aether::skinDualQuaternions`); std::nullopt on a degenerate matrix.
    [[nodiscard]] virtual std::optional<std::vector<float>>
    skinDualQuaternions(const std::vector<aether::Mat4>& skinMatrices) const = 0;
};

} // namespace harmonia::scene_reader

#endif // HARMONIA_SCENE_READER_ISCENEEVALUATION_HPP
