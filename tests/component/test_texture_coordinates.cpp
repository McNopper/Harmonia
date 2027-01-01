// The per-map texture coordinates of the shipped shader function (gpu_types.slang:
// textureCoordinates — the box, sphere and tube projections and the UV transform of the Aether
// `<map>_projection` and `<map>_uv_*` keys) against the independent Python oracle
// (tools/texture_coordinates_oracle.py: Cycles' Blender-space formulas of build c90c5498ec8d checked for
// the Blender → Aether axis conversion and the V flip, plus the probes of a Blender CPU render; the
// cases live in fixtures/texture_coordinates_oracle.inc).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <slang-math/slang-math.hpp>
#include <string>
#include <string_view>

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
    bool tieSeen = false;
    bool degenerateSeen = false;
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
        tieSeen = tieSeen || std::string_view(c.name).find("tie") != std::string_view::npos;
        degenerateSeen = degenerateSeen || std::string_view(c.name).find("center") != std::string_view::npos ||
                         std::string_view(c.name).find("-axis") != std::string_view::npos;
    }
    EXPECT_EQ(projectionSeen, (std::array<bool, 4>{true, true, true, true}));
    EXPECT_TRUE(scaleSeen);
    EXPECT_TRUE(rotationSeen);
    EXPECT_TRUE(translationSeen);
    EXPECT_TRUE(combinedSeen) << "a projection followed by a UV transform";
    EXPECT_TRUE(withoutObjectSpaceSeen) << "a site without object-space data";
    EXPECT_TRUE(tieSeen) << "Cycles' desperate mode: a tie between the components of the normal falls back to X";
    EXPECT_TRUE(degenerateSeen) << "the sphere center and the tube axis, where Cycles returns (0, 0)";
    EXPECT_EQ(kTextureCoordinatesCaseCount, std::size(kTextureCoordinatesCases));
}

/// The Blender render probes: at each object-space point of the unit cube the shipped shader function
/// must land on the texel Blender 5.4.0 Alpha (c90c5498ec8d, Cycles) rendered under that projection
/// (tests/fixtures/texture_coordinates_oracle.inc, provenance there): column = floor(4 u), row =
/// floor(4 v), the row counted from the first row of the image file. Every probe sits at the center
/// of a cell, an eighth of a cell from its edges, so the 32-bit evaluation has ample margin.
TEST_F(ShaderDispatchFixture, TextureCoordinates_LandOnTheTexelBlenderRendered) {
    for (const BlenderRenderProbe& probe : kBlenderRenderProbes) {
        SCOPED_TRACE(probe.name);
        CasePush push{};
        push.scaleRotation = sm::float4{1.0F, 1.0F, 1.0F, 0.0F};
        push.translationProjection = sm::float4{0.0F, 0.0F, static_cast<float>(probe.projection), 0.0F};
        push.objectPosition =
            sm::float4{probe.objectPosition[0], probe.objectPosition[1], probe.objectPosition[2], 0.0F};
        push.objectNormal = sm::float4{probe.objectNormal[0], probe.objectNormal[1], probe.objectNormal[2], 0.0F};
        const auto bytes = std::as_bytes(std::span<const CasePush>(&push, 1U));
        const auto values = runShader("texture_coordinates_test.spv", 1U, bytes);
        ASSERT_EQ(values.size(), 1U) << "the shader did not write its result";
        ASSERT_EQ(values[0].z, 1.0F) << "non-finite coordinates " << values[0].x << ", " << values[0].y;
        const int column = static_cast<int>(std::floor(values[0].x * 4.0F));
        const int row = static_cast<int>(std::floor(values[0].y * 4.0F));
        EXPECT_EQ((std::array<int, 2>{column, row}), (std::array<int, 2>{probe.texel[0], probe.texel[1]}))
            << "the engine samples (u, v) = (" << values[0].x << ", " << values[0].y
            << "), Blender rendered cell k = " << probe.k;
        EXPECT_EQ(probe.k, probe.texel[0] + 4 * (3 - probe.texel[1])) << "the record of the probe is inconsistent";
    }
}

/// The render probes cover every projection on every face the Blender render looked at (the tube has
/// no top face: that face lies on a tile seam, see tools/texture_coordinates_oracle.py).
TEST(TextureCoordinatesOracle, TheRenderProbesCoverEveryProjectionAndFace) {
    std::array<std::array<bool, 3>, 3> seen{}; // [projection - 1][face: top, front, right by the normal]
    for (const BlenderRenderProbe& probe : kBlenderRenderProbes) {
        const auto y = probe.objectNormal[1];
        const auto z = probe.objectNormal[2];
        const std::size_t face = y > 0.5F ? 0U : z > 0.5F ? 1U : 2U;
        ASSERT_GE(probe.projection, 1U);
        ASSERT_LE(probe.projection, 3U);
        seen[probe.projection - 1U][face] = true;
    }
    EXPECT_EQ(seen[0], (std::array<bool, 3>{true, true, true})) << "box";
    EXPECT_EQ(seen[1], (std::array<bool, 3>{true, true, true})) << "sphere";
    EXPECT_EQ(seen[2], (std::array<bool, 3>{false, true, true})) << "tube";
    EXPECT_EQ(kBlenderRenderProbeCount, std::size(kBlenderRenderProbes));
}
