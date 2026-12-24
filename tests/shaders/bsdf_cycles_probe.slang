// bsdf_cycles_probe.slang - the parity campaign's 9c fixed-direction BSDF probe
// (PARITY_SPECULAR_CLOSURE_AND_NOISE_CEILING_20261203.md "What remains (the only unverified
// factor)"): evaluate the SHIPPED evalBSDF at the adjacent-surface material configurations
// and grazing directions of the `nook -> adjacent -> window -> env` path, so the values can
// be compared against the parity target's OpenPBR BSDF (Blender 5.4 ShaderNodeBsdfOpenPBR,
// measured deterministically by tools/../bsdf_gonio_probe.py: a delta sun + 1x1 orthographic
// camera gives f exactly, zero variance).
//
// Row layout (one thread per row, float4 = (f.r, f.g, f.b, 0)):
//   row = material * 32 + pair,  pair = ti * 8 + to * 2 + dphiBit
//   ti, to in {5, 40, 75, 87} degrees from the normal;  dphiBit 0 = 180 deg (the standard
//   reflection plane), 1 = 0 deg (backscatter side). N=+z, T=+x, B=+y; coat frame = base frame.
// Materials: 0 pure diffuse control (base 0.8 -> f = 0.8/pi exactly),
//   1 walls-like (base 0.8 + dielectric specular roughness 0.45),
//   2 towels-like (1 + fuzz 0.275 / color (0.422,0.205,0.046) / fuzz roughness 0.2),
//   3 coat-like (1 + coat 1.0 / roughness 0.1 / coat ior 1.7),
//   4 THIN-WALL DIFFUSE (0 + geometry_thin_walled, no transmission) - the lampShade_1002
//     class that dominates the parity nook box (2026-12-18 AOV localization),
//   5 THIN-WALL TRANSMISSION (4 + transmission weight 1 / white tint / ior 1.5),
//   6/7 = materials 4/5 evaluated BACKLIT (wi in the LOWER hemisphere): the thin-film
//     transmission half of evalBSDF - the nook's actual regime (env through the shade).
// Texture slots are all kNoTexture: the probe measures the SHADING MODEL at scalar values,
// which is what the cross-renderer `f_adjacent` question asks (the maps only select values).
// A change to bsdf.slang changes these numbers; this file never touches the estimator.

import common;
import math;
import bsdf;
import gpu_types;
import rng;

struct ProbePush { float4* outputs; };
[[vk::push_constant]] ProbePush pc;

float probeAngleDeg(uint idx) {
    return idx == 0u ? 5.0f : (idx == 1u ? 40.0f : (idx == 2u ? 75.0f : 87.0f));
}

GpuMaterial probeMaterial(uint m) {
    GpuMaterial mat = {};
    // 6/7 are the backlit rows of 4/5; 8/9 are the constant-jar config (9 backlit).
    const uint base = (m == 6u || m == 7u) ? (m - 2u) : (m == 9u) ? 8u : m;
    const float3 baseColor = float3(0.8, 0.8, 0.8);
    const float specWeight = (base == 0u) ? 0.0f : 1.0f;
    mat.baseColorWeight = float4(baseColor, 1.0f);
    mat.baseMetalnessDiffRough = float4(0.0f, 0.0f, 0.0f, 0.0f); // metalness 0, diffuse roughness 0
    mat.specularColorWeight = float4(1.0f, 1.0f, 1.0f, specWeight);
    mat.specularRoughAnisoIor = float4(0.45f, 0.0f, 1.5f, 0.0f);
    mat.transmissionColorWeight = float4(1.0f, 1.0f, 1.0f, 0.0f);
    mat.transmissionParams = float4(0.0f, 0.0f, 0.0f, 0.0f);
    mat.transmissionScatter = float4(0.0f, 0.0f, 0.0f, 0.0f);
    mat.subsurfaceColorWeight = float4(1.0f, 1.0f, 1.0f, 0.0f);
    mat.subsurfaceRadiusScale = float4(0.0f, 0.0f, 0.0f, 0.0f);
    mat.thinFilmParams = float4(0.0f, 0.0f, 0.0f, 0.0f);
    mat.coatColorWeight = float4(1.0f, 1.0f, 1.0f, (base == 3u) ? 1.0f : 0.0f);
    mat.coatRoughAnisoIorDark = float4((base == 3u) ? 0.1f : 0.0f, 0.0f, 1.7f, 0.0f);
    if (base == 2u) {
        mat.fuzzColorWeight = float4(0.422f, 0.20505f, 0.046f, 0.275f);
        mat.fuzzRoughPad = float4(0.2f, 0.0f, 0.0f, 0.0f);
    } else {
        mat.fuzzColorWeight = float4(1.0f, 1.0f, 1.0f, 0.0f);
        mat.fuzzRoughPad = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    mat.emissionColorLum = float4(0.0f, 0.0f, 0.0f, 0.0f);
    // w = thin_walled: materials 4/5 (and their backlit rows 6/7) are the thin-film class.
    const bool thin = (base == 4u) || (base == 5u);
    mat.opacityFlagsPad = float4(1.0f, 0.0f, 0.0f, thin ? 1.0f : 0.0f);
    if (base == 5u) {
        mat.transmissionColorWeight = float4(1.0f, 1.0f, 1.0f, 1.0f);
    }
    if (base == 8u) {
        // makeExactCoatedRoughThinWall (bsdf_measure_test.slang:155-177) - the constant-jar
        // config whose energy gate (CoatedRoughThinWallDirectionalEnergyStaysConserving)
        // measures 1.06 vs the Cycles quad-furnace oracle 0.93 (2026-12-18).
        mat.baseColorWeight = float4(0.8f, 0.8f, 0.8f, 1.0f);
        mat.specularColorWeight = float4(1.0f, 1.0f, 1.0f, 0.5f);
        mat.specularRoughAnisoIor = float4(0.3f, 0.0f, 1.0010000467300415f, 0.0f);
        mat.transmissionColorWeight = float4(0.9723213911056519f, 1.0f, 0.949999988079071f, 0.9800000190734863f);
        mat.transmissionParams = float4(1.0000000474974514e-5f, 0.3f, 0.0f, 20.0f);
        mat.transmissionScatter = float4(1.0f, 0.9999899864196777f, 0.9999899864196777f, 0.0f);
        mat.subsurfaceColorWeight = float4(0.5080849528312683f, 0.831602931022644f, 0.9740633964538574f, 0.0f);
        mat.subsurfaceRadiusScale = float4(1.0f, 0.5f, 0.25f, 1.0000000474974514e-5f);
        mat.coatColorWeight = float4(1.0f, 1.0f, 1.0f, 1.0f);
        mat.coatRoughAnisoIorDark = float4(0.1f, 0.0f, 1.4700000286102295f, 1.0f);
        mat.fuzzRoughPad = float4(0.5f, 0.0f, 0.0f, 0.0f);
        mat.thinFilmParams = float4(500.0f, 1.4f, 0.0f, 0.0f);
        mat.opacityFlagsPad = float4(1.0f, 0.0f, 0.0f, 1.0f);
    }
    mat.textureIndices = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    mat.textureIndices2 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    mat.textureIndices3 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    mat.textureIndices4 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    mat.textureIndices5 = uint4(kNoTexture, kNoTexture, kNoTexture, kNoTexture);
    return mat;
}

// Eval-based directional albedo (equal-area quadrature over both hemispheres; the same
// construction as bsdf_measure_test.slang's sphericalDirectionalAlbedo). Rows 320-324 give
// the jar config's EVAL integral at the energy gate's angles - separating "the eval
// over-counts" from "the sampler over-counts" against the Cycles quad-furnace oracle.
float3 probeDirectionalAlbedo(GpuMaterial probe, float3 wo) {
    const float3 n = float3(0, 0, 1), tg = float3(1, 0, 0), b = float3(0, 1, 0);
    float3 sum = 0.0.xxx;
    for (uint iz = 0u; iz < 512u; ++iz) {
        const float z = (float(iz) + 0.5) / 512.0;
        const float r = sqrt(max(1.0 - z * z, 0.0));
        float3 rowSum = 0.0.xxx;
        for (uint ip = 0u; ip < 512u; ++ip) {
            const float phi = 2.0 * 3.14159265358979 * (float(ip) + 0.5) / 512.0;
            const float3 upper = float3(r * cos(phi), r * sin(phi), z);
            const float3 wiU = toWorld(upper, tg, b, n);
            const float3 wiL = toWorld(float3(upper.x, upper.y, -upper.z), tg, b, n);
            rowSum += (evalBSDF(probe, wo, wiU, n, tg, b, n, tg, b, false, false)
                     + evalBSDF(probe, wo, wiL, n, tg, b, n, tg, b, false, false)) * z;
        }
        sum += rowSum;
    }
    return sum * (2.0 * 3.14159265358979 / (512.0 * 512.0));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint row = id.x;
    if (row >= 455u) {
        return;
    }
    if (row >= 450u) {
        // The coat reflectance estimate hidden inside openpbrCoatDirectionalTransmittance,
        // recomputed identically for readout (AOV_NOOK_LOCALIZATION section 16).
        // float4 = (reflected, single, compensation, coatWeight)
        GpuMaterial jarR = probeMaterial(8u);
        const float angleR = radians(row == 450u ? 0.0 : row == 451u ? 30.0 : row == 452u ? 60.0
                              : row == 453u ? 75.0 : 85.0);
        const float muR = cos(angleR);
        const float coatRoughR = jarR.coatRoughAnisoIorDark.x;
        const float coatEtaR = openpbrClosureIor(jarR.coatRoughAnisoIorDark.z);
        float raX, raY;
        computeAlpha(coatRoughR, jarR.coatRoughAnisoIorDark.y, raX, raY);
        const float coatDirAlphaR = coatRoughR <= 0.0 ? 0.0 : sqrt(max(raX * raY, 1.0e-8));
        float dR, sSR, spR, mR, tR, cR, fR, dtR;
        bool mmR, gmR;
        computeLobeWeights(jarR, dR, sSR, spR, mR, tR, cR, fR, dtR, mmR, gmR);
        // The reflectance comes from the PRODUCTION function (zero drift); the fit pieces
        // are read out alongside for diagnostics.
        const float baseTransR = openpbrCoatDirectionalTransmittance(coatEtaR, 1.0, coatDirAlphaR, muR);
        const float reflectedR = 1.0 - baseTransR;
        const float coatF0R = iorToF0(coatEtaR).x;
        const float2 abR = mx_ggx_dir_albedo_ab(muR, coatDirAlphaR);
        const float singleR = saturate(coatF0R * abR.x + abR.y);
        pc.outputs[row] = float4(reflectedR, singleR, baseTransR, cR);
        return;
    }
    if (row >= 440u) {
        // Base-attenuation factor diagnostic (AOV_NOOK_LOCALIZATION section 16): the three
        // factors of baseLayerScale for the jar config at the energy gate's angles, computed
        // with the exact evalBSDF derivations (coat frame = base frame, exiting = false).
        // float4 = (product, darkening.x, colorAtten.x, baseTransmittance)
        GpuMaterial jarF = probeMaterial(8u);
        const float angleF = radians(row == 440u ? 0.0 : row == 441u ? 30.0 : row == 442u ? 60.0
                              : row == 443u ? 75.0 : 85.0);
        const float muF = cos(angleF);
        const float coatRoughF = jarF.coatRoughAnisoIorDark.x;
        const float coatEtaF = openpbrClosureIor(jarF.coatRoughAnisoIorDark.z);
        const float3 coatColorF = saturate3(jarF.coatColorWeight.xyz);
        float caX, caY;
        computeAlpha(coatRoughF, jarF.coatRoughAnisoIorDark.y, caX, caY);
        const float coatDirAlphaF = coatRoughF <= 0.0 ? 0.0 : sqrt(max(caX * caY, 1.0e-8));
        float dF, sSF, spF, mF, tF, cF, fF, dtF;
        bool mmF, gmF;
        computeLobeWeights(jarF, dF, sSF, spF, mF, tF, cF, fF, dtF, mmF, gmF);
        const OpenPbrCoatDarkening darkF = openpbrCoatDarkening(jarF, coatEtaF, muF);
        const float3 colorAttenF = openpbrCoatColorAttenuation(coatColorF, cF, coatEtaF, muF, muF);
        const float baseTransF = openpbrCoatDirectionalTransmittance(coatEtaF, cF, coatDirAlphaF, muF);
        pc.outputs[row] = float4(darkF.value.x * colorAttenF.x * baseTransF, darkF.value.x, colorAttenF.x, baseTransF);
        return;
    }
    if (row >= 435u) {
        pc.outputs[row] = float4(0.0f, 0.0f, 0.0f, 0.0f); // reserved gap rows: explicit zeros
        return;                                          // (the finiteness table check spans all kRows)
    }
    if (row >= 430u) {
        // The coat-only slice (the jar's coat, black base, no transmission): the coat lobe's
        // own directional integral at the energy gate's angles. The V-shaped coat delta
        // (Harmonia +0.017/-0.022/-0.057 vs Cycles ~0 at 60/75/85) must be split between
        // the lobe and the base attenuation - this isolates the lobe.
        GpuMaterial coatOnly = probeMaterial(8u);
        coatOnly.baseColorWeight = float4(0.0f, 0.0f, 0.0f, 1.0f);
        coatOnly.specularColorWeight = float4(1.0f, 1.0f, 1.0f, 0.0f);
        coatOnly.transmissionColorWeight = float4(1.0f, 1.0f, 1.0f, 0.0f);
        const float angleC = radians(row == 430u ? 0.0 : row == 431u ? 30.0 : row == 432u ? 60.0
                              : row == 433u ? 75.0 : 85.0);
        const float3 woC2 = float3(sin(angleC), 0.0f, cos(angleC));
        float3 meanC = 0.0.xxx;
        for (uint attempt = 0u; attempt < 4096u; ++attempt) {
            RngState rngC = makeRngState(5501u + row * 7919u, attempt);
            const BSDFSample sC = sampleBSDF(coatOnly, woC2,
                float3(0, 0, 1), float3(1, 0, 0), float3(0, 1, 0),
                float3(0, 0, 1), float3(1, 0, 0), float3(0, 1, 0), false, rngC);
            meanC += sC.weight;
        }
        pc.outputs[row] = float4(meanC / 4096.0f, 0.0f);
        return;
    }
    if (row >= 420u) {
        // The pure thin-transmission config (m7) sampled-energy estimator at the energy
        // gate's angles: the same f*|cos|/pdf accumulation the energy test uses, on a
        // SINGLE-lobe material. Comparing against the Cycles quad furnace for the same
        // config isolates the sampler bias from every composition effect.
        const GpuMaterial pure = probeMaterial(7u);
        const float angle = radians(row == 420u ? 0.0 : row == 421u ? 30.0 : row == 422u ? 60.0
                             : row == 423u ? 75.0 : 85.0);
        const float3 woQ = float3(sin(angle), 0.0f, cos(angle));
        float3 mean = 0.0.xxx;
        for (uint attempt = 0u; attempt < 4096u; ++attempt) {
            RngState rngS = makeRngState(7717u + row * 7919u, attempt);
            const BSDFSample s = sampleBSDF(pure, woQ,
                float3(0, 0, 1), float3(1, 0, 0), float3(0, 1, 0),
                float3(0, 0, 1), float3(1, 0, 0), float3(0, 1, 0), false, rngS);
            mean += s.weight;
        }
        pc.outputs[row] = float4(mean / 4096.0f, 0.0f);
        return;
    }
    if (row >= 325u && row < 400u) {
        pc.outputs[row] = float4(0.0f, 0.0f, 0.0f, 0.0f); // reserved gap rows
        return;
    }
    if (row >= 400u) {
        // Azimuth probe: the jar config at dphi=90 over the full ti/to grid (16 rows).
        // The main grid only covers dphi 0/180; the directional albedo integrates the full
        // azimuth circle, so an azimuthal lobe-width mismatch hides from the main grid.
        const uint k = row - 400u;
        const uint ti = k / 4u;
        const uint to = k % 4u;
        const float tiR = radians(probeAngleDeg(ti));
        const float toR = radians(probeAngleDeg(to));
        const float3 wi = float3(sin(tiR), 0.0f, cos(tiR));
        const float3 wo = float3(sin(toR) * 0.0f, sin(toR), cos(toR)); // dphi = 90 deg
        const float3 n = float3(0.0f, 0.0f, 1.0f);
        const float3 tg = float3(1.0f, 0.0f, 0.0f);
        const float3 bb = float3(0.0f, 1.0f, 0.0f);
        const float3 f = evalBSDF(probeMaterial(8u), wo, wi, n, tg, bb, n, tg, bb, false, false);
        pc.outputs[row] = float4(f, 0.0f);
        return;
    }
    if (row >= 320u) {
        // The jar config's eval-based directional albedo at the energy gate's angles.
        const GpuMaterial jar = probeMaterial(8u);
        const float angle = radians(row == 320u ? 0.0 : row == 321u ? 30.0 : row == 322u ? 60.0
                             : row == 323u ? 75.0 : 85.0);
        pc.outputs[row] = float4(probeDirectionalAlbedo(jar, float3(sin(angle), 0.0, cos(angle))), 0.0f);
        return;
    }
    const uint m = row / 32u;
    const uint pair = row % 32u;
    const uint ti = pair / 8u;
    const uint to = (pair / 2u) % 4u;
    const uint dphiBit = pair % 2u;

    const float tiR = radians(probeAngleDeg(ti));
    const float toR = radians(probeAngleDeg(to));
    const float dphi = (dphiBit == 0u) ? 3.14159265358979f : 0.0f;

    // Rows 6/7 flip wi into the LOWER hemisphere: the thin-film transmission side (the
    // nook's backlit regime). Opaque materials are never probed backlit.
    const bool backlit = (m == 6u || m == 7u || m == 9u);
    const float wiZ = backlit ? -cos(tiR) : cos(tiR);
    const float3 wi = float3(sin(tiR), 0.0f, wiZ);
    const float3 wo = float3(sin(toR) * cos(dphi), sin(toR) * sin(dphi), cos(toR));
    const float3 N = float3(0.0f, 0.0f, 1.0f);
    const float3 T = float3(1.0f, 0.0f, 0.0f);
    const float3 B = float3(0.0f, 1.0f, 0.0f);

    const GpuMaterial mat = probeMaterial(m);
    const float3 f = evalBSDF(mat, wo, wi, N, T, B, N, T, B, false, false);
    pc.outputs[row] = float4(f, 0.0f);
}
