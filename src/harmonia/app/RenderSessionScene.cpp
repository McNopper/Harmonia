// RenderSessionScene.cpp - the scene load of a render session: its two
// guards (the host commit and the device-memory budget), the stage
// configuration the scene applies, the IBL probe and the client's scene
// hooks. Methods of harmonia::app::RenderSession split out of
// RenderSession.cpp (TU split, no behavior change).
#include <cstdint>
#include <filesystem>
#include <format>
#include <string_view>

#include "harmonia/app/RenderSession.hpp"
#include "harmonia/core/Env.hpp"
#include "harmonia/core/HostMemoryBudget.hpp"
#include "harmonia/core/Logger.hpp"
#include "harmonia/core/OneShot.hpp"
#include "harmonia/utils/ColorSpace.hpp"
#include "harmonia/vulkan_init/Context.hpp"

namespace harmonia::app {

// ── The guards of a scene load ──────────────────────────────────────────────

void RenderSession::warnForeignPressure(std::string_view when) {
    const auto pressure = core::queryForeignPressure(deviceContext());
    if (pressure.has_value() && m_foreignPressure.observe(pressure->level)) {
        core::logForeignPressure(*pressure, when);
    }
}

bool RenderSession::enforceBudgetGuard(std::string_view phase) {
    if (core::budgetGuardScope() != core::BudgetGuardScope::Always) {
        return true;
    }
    const core::BudgetCheck check = core::checkDeviceBudget(deviceContext(), core::budgetGuardPolicy());
    if (check.verdict != core::BudgetVerdict::Refuse) {
        return true;
    }
    core::logBudgetRefusal(phase, check, core::budgetGuardPolicy());
    static_cast<void>(core::waitDeviceQuiescent(deviceContext().device));
    stopRun();
    return false;
}

bool RenderSession::enforceHostBudget() {
    const core::HostCommit commit = core::queryHostCommit();
    const core::HostBudgetPolicy& policy = core::hostBudgetPolicy();
    const double availableMiB = static_cast<double>(commit.availableBytes) / core::env_bounds::kBytesPerMiBF;
    const double limitMiB = static_cast<double>(commit.limitBytes) / core::env_bounds::kBytesPerMiBF;
    const double budgetMiB = static_cast<double>(policy.budgetBytes) / core::env_bounds::kBytesPerMiBF;
    const double floorMiB = static_cast<double>(policy.floorBytes) / core::env_bounds::kBytesPerMiBF;
    switch (core::evaluateHostBudget(commit, policy)) {
    case core::HostBudgetVerdict::Ok:
        return true;
    case core::HostBudgetVerdict::Warn:
        // The `memory pressure:` prefix marks a machine advisory (like the device-memory
        // one), so a gate can tell it from a warning about the render itself.
        core::Logger::warn("memory pressure: host commit before the scene load - {:.0f} MiB available of {:.0f} MiB, "
                           "under the {:.0f} MiB a large scene load expects (floor {:.0f} MiB); the load continues, "
                           "set HARMONIA_FAIL_OVER_HOST_BUDGET=1 to refuse it",
                           availableMiB,
                           limitMiB,
                           budgetMiB,
                           floorMiB);
        return true;
    case core::HostBudgetVerdict::Refuse:
        core::Logger::error(
            "Host commit before the scene load: {:.0f} MiB available of {:.0f} MiB, {} - refusing the "
            "scene load before an allocation can fail (HARMONIA_HOST_BUDGET_MIB, "
            "HARMONIA_HOST_COMMIT_FLOOR_MIB)",
            availableMiB,
            limitMiB,
            core::hostCommitUnderFloor(commit, policy)
                ? std::format("under the floor of {:.0f} MiB", floorMiB)
                : std::format("under the budget of {:.0f} MiB (HARMONIA_FAIL_OVER_HOST_BUDGET=1)", budgetMiB));
        stopRun();
        return false;
    }
    return true;
}

// ── The stage configuration and the load ────────────────────────────────────

/// Applies the scene's stage toggles on top of the CLI defaults and enforces
/// the two-tier output contract. Returns false (with a precise diagnostic) on
/// a contract violation — @ref RenderSession::loadScene aborts the scene load.
bool RenderSession::applySceneStageConfig(const scene::SceneLoader::SceneConfig& sceneConfig) {
    m_config->stages = m_defaultStages;
    // Two-tier output contract: a capture's EXR is always the raw estimator
    // result. By default its PNG is raw too, so reference/parity captures cannot
    // silently acquire the fixed-radius A-SVGF presentation filter. The owner-
    // requested --denoise-capture mode opts the offline PNG and a separate
    // <stem>_denoised.exr into the same denoised linear source used by the window;
    // the capture still exports the primary EXR from m_hdrImage. --no-postfx
    // always selects the raw path.
    const bool rawOnlyOutput = m_config->noPostfx || (!m_config->outputFile.empty() && !m_config->denoiseCapture);
    if (rawOnlyOutput) {
        m_config->stages.denoiser = false;
    }
    // --no-postfx forces off every post-processing stage: the window shows the
    // raw estimator result. The glare is one, so it is turned off as well.
    if (m_config->noPostfx) {
        m_config->glare = 0.0F;
    }
    if (sceneConfig.accumulationStageEnabled.has_value()) {
        m_config->stages.accumulation = *sceneConfig.accumulationStageEnabled;
    }
    if (sceneConfig.denoiserStageEnabled.has_value()) {
        m_config->stages.denoiser = *sceneConfig.denoiserStageEnabled;
    }
    if (sceneConfig.tonemapperStageEnabled.has_value()) {
        m_config->stages.tonemapper = *sceneConfig.tonemapperStageEnabled;
    }

    // H-05 seam guard: an explicitly enabled scene denoiser may not silently
    // change a raw-only capture/window. --denoise-capture is the deliberate
    // exception because its EXR is still exported from the unfiltered HDR image.
    if (rawOnlyOutput && m_config->stages.denoiser) {
        core::Logger::error(
            "Scene config enables the denoiser stage while {} is active — the raw-output contract "
            "requires the unfiltered scene-referred estimator result. Remove 'enable_denoiser_stage' "
            "(or '[render] stages.denoiser'), or use --denoise-capture for denoised presentation outputs "
            "with a separate raw primary EXR.",
            !m_config->outputFile.empty() ? "--output" : "--no-postfx");
        return false;
    }
    return true;
}

// ── Scene load ───────────────────────────────────────────────────────────────

bool RenderSession::loadScene(const std::filesystem::path& resolved) {
    progress("scene_load_begin");

    if (core::waitDeviceQuiescent(m_context->deviceContext().device) != VK_SUCCESS) {
        stopRun();
        return false;
    }
    m_iblProbe.reset();
    m_client->onSceneUnload();

    // Aether scene data flows into the renderer through one interface only:
    // the renderer's scene::ISceneBuilder — identical for Harmonia, Hyperion, Theia.
    // Material textures need mip levels 1..N only when material LOD is active (interactive
    // default). Estimator-pure `--output` captures disable material LOD and every material
    // texture consumer samples explicit LOD 0, so captures upload level 0 only by default
    // (mip 0 is bit-identical; ~25% texture VRAM saved). Override via HARMONIA_TEXTURE_MIP_CHAIN.
    bool materialMipChain = m_config->outputFile.empty();
    if (const auto mipEnv = core::getEnvString("HARMONIA_TEXTURE_MIP_CHAIN"); mipEnv.has_value()) {
        if (*mipEnv == "0" || *mipEnv == "off") {
            materialMipChain = false;
        } else if (*mipEnv == "1" || *mipEnv == "on") {
            materialMipChain = true;
        }
    }

    // The two guards of a scene load. The host-commit guard refuses a load the machine
    // cannot commit (HARMONIA_FAIL_OVER_HOST_BUDGET=1, or under the floor) and warns
    // below the expected budget; the device-memory budget guard runs here only with
    // HARMONIA_BUDGET_GUARD_SCOPE=always. Both stop the run with exit code 1 on a refusal.
    if (!enforceHostBudget() || !enforceBudgetGuard("at the scene load")) {
        return false;
    }

    scene::SceneLoader loader;
    const auto sceneConfig = loader.load(resolved,
                                         m_config->assetsDir,
                                         m_client->sceneBuilder(),
                                         m_context->deviceContext(),
                                         m_commandPool,
                                         materialMipChain);
    if (!sceneConfig) {
        core::Logger::error("Scene load failed: {}", resolved.string());
        return false;
    }
    progress("scene_geometry_loaded");

    m_workingColorSpace = sceneConfig->workingColorSpace;
    m_tonemapper = sceneConfig->tonemapper.value_or(0U);
    if (!applySceneStageConfig(*sceneConfig)) {
        return false;
    }
    core::Logger::info("Stage config: accumulation={}, denoiser={}, tonemapper={}",
                       m_config->stages.accumulation,
                       m_config->stages.denoiser,
                       m_config->stages.tonemapper);
    core::Logger::info(
        "Denoiser config: strength={:.3f}, iterations={}, history={}, history_blend={:.3f}, gradient={}, "
        "gradient_alpha={:.3f}",
        m_config->denoiser.strength,
        m_config->denoiser.iterations,
        m_config->denoiser.useHistory,
        m_config->denoiser.historyBlend,
        m_config->denoiser.useGradient,
        m_config->denoiser.gradientAlpha);
    if (sceneConfig->postTonemapRenderer) {
        if (*sceneConfig->postTonemapRenderer == "green_screen") {
            m_config->displayOverlay = true;
        } else {
            core::Logger::warn("Unsupported post-tonemap renderer '{}' — ignoring", *sceneConfig->postTonemapRenderer);
        }
    }
    core::Logger::info("Working color space: {}", utils::ColorSpace::interopId(m_workingColorSpace));

    // IBL environment map (shared descriptor wiring lives here; renderers
    // consume the probe via iblProbe()).
    if (sceneConfig->envMapFile) {
        // Resolved by the loader: the scene's directory, then the assets directory.
        const std::filesystem::path envPath = *sceneConfig->envMapFile;
        auto probe =
            scene::IblProbe::loadFromEXR(m_context->deviceContext(), m_commandPool, envPath, m_workingColorSpace);
        if (!probe) {
            if (probe.error() == VK_ERROR_FORMAT_NOT_SUPPORTED) {
                // H-05 seam guard: an encoding-rejected environment map must not
                // silently degrade to the procedural sky — the rendered image
                // would differ massively from the authored intent (and from any
                // parity reference). Fail the scene load instead.
                core::Logger::error("IBL probe rejected for '{}' (non-linear or non-EXR input) — scene load aborted",
                                    envPath.string());
                return false;
            }
            core::Logger::warn("IBL probe load failed for '{}' — using procedural sky", envPath.string());
        } else {
            m_iblProbe = std::move(*probe);
            if (const VkResult result = m_descriptors.updateEnvMap(
                    m_context->deviceContext(), m_iblProbe->imageView(), m_iblProbe->sampler());
                result != VK_SUCCESS) {
                core::Logger::warn("IBL descriptor update failed: VkResult {}", static_cast<int>(result));
            } else {
                core::Logger::info("IBL probe loaded: '{}'", envPath.filename().string());
            }
            if (m_iblProbe->cdfWidth() > 0) {
                if (const VkResult result = m_descriptors.updateEnvImportance(m_context->deviceContext(),
                                                                              m_iblProbe->marginalCdfBuffer(),
                                                                              m_iblProbe->conditionalCdfBuffer());
                    result != VK_SUCCESS) {
                    core::Logger::warn("IBL importance descriptor update failed: VkResult {}",
                                       static_cast<int>(result));
                } else {
                    core::Logger::info("IBL importance CDF descriptors updated ({}×{})",
                                       m_iblProbe->cdfWidth(),
                                       m_iblProbe->cdfHeight());
                }
            }
        }
    }

    if (!m_client->onSceneLoaded(*sceneConfig)) {
        core::Logger::error("Renderer scene setup failed: {}", resolved.string());
        return false;
    }
    progress("renderer_scene_ready");
    // The scene's resources are on the device now: judge the budget against them and
    // report what other processes hold before the first frame.
    if (!enforceBudgetGuard("after the scene load")) {
        return false;
    }
    warnForeignPressure("after the scene load");

    if (!createDenoisedImage()) {
        stopRun();
        return false;
    }
    ++m_sceneEpoch;
    if (!rebuildStagePipeline()) {
        stopRun();
        return false;
    }

    return true;
}
} // namespace harmonia::app
