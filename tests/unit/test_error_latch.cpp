// Unit tests — the first-error latch (core/ErrorLatch.hpp) that both renderers use to
// fail a frame through captureDiagnosticError() after a deform, TLAS-update or
// render failure. Pure CPU.

#include <gtest/gtest.h>
#include <string_view>

#include "harmonia/core/ErrorLatch.hpp"

TEST(ErrorLatch, StartsEmptyAndSuccessLatchesNothing) {
    harmonia::core::ErrorLatch latch;
    EXPECT_EQ(latch.firstError(), VK_SUCCESS);
    EXPECT_EQ(latch.firstOperation(), std::string_view{});
    EXPECT_FALSE(latch.latch("vertex_deform", VK_SUCCESS));
    EXPECT_EQ(latch.firstError(), VK_SUCCESS);
    EXPECT_EQ(latch.firstOperation(), std::string_view{});
}

TEST(ErrorLatch, KeepsTheFirstErrorAndItsOperation) {
    harmonia::core::ErrorLatch latch;
    EXPECT_TRUE(latch.latch("vertex_deform", VK_ERROR_OUT_OF_DEVICE_MEMORY));
    EXPECT_EQ(latch.firstError(), VK_ERROR_OUT_OF_DEVICE_MEMORY);
    EXPECT_EQ(latch.firstOperation(), "vertex_deform");
    // A later failure of the same frame cannot overwrite the initiating operation.
    EXPECT_FALSE(latch.latch("tlas_update", VK_ERROR_UNKNOWN));
    EXPECT_EQ(latch.firstError(), VK_ERROR_OUT_OF_DEVICE_MEMORY);
    EXPECT_EQ(latch.firstOperation(), "vertex_deform");
    // The latch holds the view: the owner keeps the literal.
    constexpr std::string_view operation = "path_tracer_render";
    harmonia::core::ErrorLatch other;
    EXPECT_TRUE(other.latch(operation, VK_ERROR_DEVICE_LOST));
    EXPECT_EQ(other.firstOperation(), operation);
}

TEST(ErrorLatch, ClearForgetsTheError) {
    harmonia::core::ErrorLatch latch;
    EXPECT_TRUE(latch.latch("tlas_update", VK_ERROR_OUT_OF_HOST_MEMORY));
    latch.clear();
    EXPECT_EQ(latch.firstError(), VK_SUCCESS);
    EXPECT_EQ(latch.firstOperation(), std::string_view{});
    EXPECT_TRUE(latch.latch("vertex_deform", VK_ERROR_UNKNOWN));
    EXPECT_EQ(latch.firstOperation(), "vertex_deform");
}
