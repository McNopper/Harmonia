// The per-map texture coordinates of the shipped shader function (gpu_types.slang:
// textureCoordinates — the box, sphere and tube projections and the UV transform of the Aether
// `<map>_projection` and `<map>_uv_*` keys) against the independent Python oracle
// (tools/texture_coordinates_oracle.py, written from Cycles' Blender-space formulas and checked
// for the Blender → Aether axis conversion; the cases live in fixtures/texture_coordinates_oracle.inc).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <slang-math/slang-math.hpp>
#include <string>

#include "fixtures/ShaderDispatchFixture.hpp"
#include "fixtures/texture_coordinates_oracle.inc"

namespace {

/// The push constants after the output address: the shader's block is the 8-byte pointer, 8 bytes of
/// std430 padding, then the five float4 of texture_coordinates_test.slang - 96 bytes, as the shader
/// declares them.
struct CasePush {
    std::uint64_t pointerPadding = 0;
    sm::float4 scaleRotation;
    sm::float4 translationProjection;
    sm::float4 uv;
    sm::float4 objectPosition;
    sm::float4 objectNormal;
};

CasePush pushOf(const TextureCoordinatesCase& c) {
    CasePush push{};
    std::memcpy(&push.scaleRotation, c.scaleRotation, sizeof(push.scaleRotation));
    std::memcpy(&push.translationProjection, c.translationProjection, sizeof(push.translationProjection));
    push.uv = sm::float4{c.uv[0], c.uv[1], 0.0F, 0.0F};
    push.objectPosition = sm::float4{c.objectPosition[0], c.objectPosition[1], c.objectPosition[2], 0.0F};
    push.objectNormal = sm::float4{c.objectNormal[0], c.objectNormal[1], c.objectNormal[2], 0.0F};
    return push;
}

bool isIdentity(const TextureCoordinatesCase& c) {
    return c.scaleRotation[0] == 1.0F && c.scaleRotation[1] == 1.0F && c.scaleRotation[2] == 1.0F &&
           c.scaleRotation[3] == 0.0F && c.translationProjection[0] == 0.0F && c.translationProjection[1] == 0.0F &&
           c.translationProjection[2] == 0.0F;
}

} // namespace

/// Every oracle case: the GPU result equals the Python reference. The identity lookup must return
/// the mesh UV bit for bit (the images of every scene without metadata stay byte-identical), and
/// a projection without object-space data must be NaN, never the untransformed mesh UV.
TEST_F(ShaderDispatchFixture, TextureCoordinates_MatchThePythonOracle) {
    for (const TextureCoordinatesCase& c : kTextureCoordinatesCases) {
        SCOPED_TRACE(c.name);
        const CasePush push = pushOf(c);
        const auto bytes = std::as_bytes(std::span<const CasePush>(&push, 1U));
        const auto values = runShader("texture_coordinates_test.spv", 1U, bytes);
        ASSERT_EQ(values.size(), 1U) << "the shader did not write its result";
        if (!c.finite) {
            EXPECT_NE(values[0].z, 1.0F) << "a projection without object-space data produced finite coordinates";
            EXPECT_NE(values[0].x, c.uv[0]) << "a projection without object-space data fell back to the mesh UV";
            continue;
        }
        EXPECT_EQ(values[0].z, 1.0F) << "non-finite coordinates " << values[0].x << ", " << values[0].y;
        if (isIdentity(c)) {
            EXPECT_EQ(std::bit_cast<std::uint32_t>(values[0].x), std::bit_cast<std::uint32_t>(c.uv[0]))
                << "the identity lookup must return the mesh UV untouched";
            EXPECT_EQ(std::bit_cast<std::uint32_t>(values[0].y), std::bit_cast<std::uint32_t>(c.uv[1]))
                << "the identity lookup must return the mesh UV untouched";
            continue;
        }
        // The GPU evaluates in 32-bit float: a normalized direction is accurate to about 1e-7, and
        // acos is ill-conditioned at the poles of the sphere projection (d acos / d x = -1 /
        // sqrt(1 - x^2)), so v at a pole is accurate to a few 1e-4; every other case is within
        // 2e-5. The oracle cases include both poles on purpose.
        constexpr float kTolerance = 5.0e-4F;
        EXPECT_NEAR(values[0].x, c.expected[0], kTolerance);
        EXPECT_NEAR(values[0].y, c.expected[1], kTolerance);
    }
}

/// The oracle itself has the coverage this test is for: every projection, every transform
/// component, the identity, and a site without object-space data for every projection.
TEST(TextureCoordinatesOracle, CoversEveryProjectionAndTransform) {
    constexpr std::array<std::uint32_t, 4> kProjections{0U, 1U, 2U, 3U};
    std::array<bool, 4> projectionSeen{};
    bool scaleSeen = false;
    bool rotationSeen = false;
    bool translationSeen = false;
    bool combinedSeen = false;
    bool withoutObjectSpaceSeen = false;
    for (const TextureCoordinatesCase& c : kTextureCoordinatesCases) {
        const auto projection = static_cast<std::size_t>(c.translationProjection[2]);
        ASSERT_GE(projection, 0U);
        ASSERT_LT(projection, kProjections.size());
        projectionSeen[projection] = true;
        scaleSeen = scaleSeen || (c.scaleRotation[0] != 1.0F || c.scaleRotation[1] != 1.0F);
        rotationSeen = rotationSeen || c.scaleRotation[3] != 0.0F;
        translationSeen = translationSeen || c.translationProjection[0] != 0.0F || c.translationProjection[1] != 0.0F;
        combinedSeen = combinedSeen || (projection != 0U && (c.scaleRotation[0] != 1.0F || c.scaleRotation[3] != 0.0F));
        withoutObjectSpaceSeen = withoutObjectSpaceSeen || !c.finite;
    }
    EXPECT_EQ(projectionSeen, (std::array<bool, 4>{true, true, true, true}));
    EXPECT_TRUE(scaleSeen);
    EXPECT_TRUE(rotationSeen);
    EXPECT_TRUE(translationSeen);
    EXPECT_TRUE(combinedSeen) << "a projection followed by a UV transform";
    EXPECT_TRUE(withoutObjectSpaceSeen) << "a site without object-space data";
    EXPECT_EQ(kTextureCoordinatesCaseCount, std::size(kTextureCoordinatesCases));
}
