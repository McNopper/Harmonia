// Unit tests — the output contract of the pipeline-creation feedback labels
// (pipeline creation feedback is core since Vulkan 1.3). Pure CPU: the labels
// are what the per-creation "created in … ms" diagnostics line prints.

#include <gtest/gtest.h>

#include "harmonia/core/PipelineBinaryCache.hpp"

TEST(CreationFeedbackLabel, NoFlagsIsNoFeedback) {
    EXPECT_EQ(harmonia::core::creationFeedbackLabel(0), "no-feedback");
}

TEST(CreationFeedbackLabel, ValidIsValid) {
    EXPECT_EQ(harmonia::core::creationFeedbackLabel(VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT), "valid");
}

TEST(CreationFeedbackLabel, ApplicationPipelineCacheHitIsNamed) {
    EXPECT_EQ(harmonia::core::creationFeedbackLabel(VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT |
                                                    VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT),
              "valid|app-cache-hit");
}

TEST(CreationFeedbackLabel, BasePipelineAccelerationIsNamed) {
    EXPECT_EQ(harmonia::core::creationFeedbackLabel(VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT |
                                                    VK_PIPELINE_CREATION_FEEDBACK_BASE_PIPELINE_ACCELERATION_BIT),
              "valid|base-acceleration");
}

TEST(CreationFeedbackLabel, EveryFlagTogetherJoinsWithPipes) {
    EXPECT_EQ(harmonia::core::creationFeedbackLabel(VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT |
                                                    VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT |
                                                    VK_PIPELINE_CREATION_FEEDBACK_BASE_PIPELINE_ACCELERATION_BIT),
              "valid|app-cache-hit|base-acceleration");
}

TEST(CreationFeedbackLabel, UnknownBitsAloneAreNoFeedback) {
    // Only the three named bits carry a label; an unlabelled value cannot
    // appear together with VALID (the driver sets VALID whenever it reports).
    EXPECT_EQ(harmonia::core::creationFeedbackLabel(0x10000U), "no-feedback");
}
