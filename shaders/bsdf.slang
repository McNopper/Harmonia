// Shared OpenPBR 1.1.2 BSDF layer assembly — evalBSDF / pdfBSDF / sampleBSDF.
// Imported 1:1 by both renderers (Hyperion path tracer and Theia GI stage); the
// layer primitives live in bsdf_shared.slang. Bulk subsurface is a delta medium-entry
// sampled here and walked by the renderer's volumetric loop — it deliberately has NO
// local eval/pdf term (that would double-count the walk's radiance).
//
// Interface sidedness (C7): the renderers pre-flip the shading/geometric frames to face
// wo, which erases which side of the dielectric interface the ray is on — the PBRT-style
// side selection `cosTheta_o > 0 ? eta : 1/eta` then always took the ENTRY branch, so
// interior exits refracted with the air→glass ratio (wrong bend, no TIR, wrong Fresnel).
// Callers now pass `exiting` (= the ray struck the geometric backside, i.e. it is inside
// the dielectric); the relative IOR is inverted up front and every downstream use
// (Fresnel branch, Snell ratio, the BTDF's etap and 1/etap² radiance factor) becomes
// side-correct, including genuine total internal reflection on exit. Reflection lobes
// are unaffected: iorToF0 is invariant under eta → 1/eta.
import common;
import math;
__exported import bsdf_shared;

// Ordinary EXTERNAL solid dielectric reflection is singular by the same alpha rule as the
// reference's microfacet sampler (Cycles f93/fd544 bsdf_microfacet.h:899-902,1025-1033).
// Keep domains needing a different discrete Fresnel model on their existing continuous path.
// In particular, a fractional solid-exiting material owns TIR through its continuous reflection
// lobe; making that lobe delta requires re-deriving the transmission failure/Fresnel split first.
bool isDeltaDielectricReflection(GpuMaterial mat, bool solidExiting, float effectiveRoughness, float metalWeight) {
    if (solidExiting || metalWeight > 0.0 ||
        mat.specularColorWeight.w <= 0.0 || mat.thinFilmParams.z > 0.0 || mat.transmissionParams.z > 0.0) {
        return false;
    }
    if (mat.opacityFlagsPad.w > 0.5) {
        // Thin-walled base reflection is singular by Cycles' raw alpha = sqr(roughness) rule:
        // bsdf_thin_glass_reflection_setup stores raw alpha and bsdf_microfacet_eval_flag clears
        // SR_BSDF_HAS_EVAL for alpha_is_almost_specular (bsdf_microfacet.h:903-906,1520-1535), while
        // bsdf_microfacet_sample takes the m_singular mirror branch (H = N, LABEL_SINGULAR). A thin
        // alpha floor of 1e-8 cannot be sampled continuously in float32 at grazing angles: VNDF draws
        // collapse to m ~ N within 1e-7 rad (above alpha) and reconstructed h = normalize(wo+wi) loses
        // half-vector/pdf support consistency (measured reflectionPdf=0, diffuse-only pdf, weight 4e5).
        const float thinAlpha = openpbrThinGlassAlpha(mat.specularRoughAnisoIor.x);
        return alphaIsAlmostSpecular(thinAlpha, thinAlpha);
    }
    // openpbr_anisotropic_roughness skips an almost-specular pair and otherwise applies its
    // anisotropic floor to keep it continuous (bsdf_microfacet.h:1658-1672), so the isotropic
    // product decides either way. The caller supplies the actual exterior lobe roughness.
    const float alpha = sqr(saturate(effectiveRoughness));
    return alphaIsAlmostSpecular(alpha, alpha);
}

/// Thin-glass alpha pair (OPENPBR_PARITY_PLAN.md Phase A1). Reflection keeps the raw
/// isotropic sqr(roughness) alpha (Cycles f93 svm/closure.h:624 hands it to
/// `bsdf_thin_glass_setup`, kernel/closure/bsdf_microfacet.h:1530); the TRANSMISSION lobe
/// carries the Kulla-Conty sharpening remap (`openpbrThinGlassTransmissionAlpha`). Eta is the
/// thin-glass closure ior (`openpbrThinGlassIor`). Both alphas come from the shared helpers that
/// `isDeltaTransmission` classifies, so the lobe can never disagree with its own singularity rule.
/// A thin sheet has no interior: the caller's `solidExiting` never applies (it is false whenever
/// this branch is taken), so the closure ior is not inverted.
void openpbrThinGlassAlphas(GpuMaterial mat, float baseRough,
                            out float alphaX, out float alphaY,
                            out float transmissionAlphaX, out float transmissionAlphaY)
{
    const float thinAlpha = openpbrThinGlassAlpha(baseRough);
    alphaX = thinAlpha;
    alphaY = thinAlpha;
    transmissionAlphaX = openpbrThinGlassTransmissionAlpha(thinAlpha, openpbrThinGlassIor(mat));
    transmissionAlphaY = transmissionAlphaX;
}

// AOV light-pass component masks (Cycles `light_passes.h` `bsdf_eval_accum` closure classes):
// mask 1 = diffuse class (CLOSURE_IS_BSDF_DIFFUSE spans DIFFUSE_ID..TRANSLUCENT_ID, which also
// includes SHEEN_ID, plus thin subsurface's diffuse lobes and thin diffuse transmission);
// mask 2 = glossy class (dielectric/metal/coat microfacet reflection); mask 4 = transmission
// refraction BTDF. Default mask -1 has all bits set: every lobe evaluates in the original
// order, so default evalBSDF is bit-identical.
static const int kAovMaskDiffuse = 1;
static const int kAovMaskGlossy = 2;
static const int kAovMaskTrans = 4;

float3 evalBSDF(GpuMaterial mat, float3 wo, float3 wi, float3 N, float3 T, float3 B, float3 cN, float3 cT, float3 cB, bool exiting = false, bool importance = false, int passComponentMask = -1, float3 meshNormal = 0.0.xxx, float3 geoNormal = 0.0.xxx)
{
    float3 Ns;
    float3 Ts;
    float3 Bs;
    orientFrame(wo, N, T, B, Ns, Ts, Bs);
    float3 woL = toLocal(wo, Ts, Bs, Ns);
    float3 wiL = toLocal(wi, Ts, Bs, Ns);
    if (woL.z == 0.0 || wiL.z == 0.0) {
        return 0.0.xxx;
    }
    float3 cNs, cTs, cBs;
    orientFrame(wo, cN, cT, cB, cNs, cTs, cBs);
    const OpenpbrBumpFrames bf = makeOpenpbrBumpFrames(wo, Ns, Ts, Bs, cNs, cTs, cBs, meshNormal, geoNormal);

    float3 baseColor = saturate3(mat.baseColorWeight.xyz);
    float3 specColor = saturate3(mat.specularColorWeight.xyz);
    // C5/MaterialX: the BTDF tint at depth==0 is the RAW transmission_color — the spec's
    // VDF gating means transmission_scatter has NO effect when there is no interior volume
    // (the old effectiveTransColor scatter re-tint was a pre-walk heuristic, now removed).
    float3 transColor = saturate3(mat.transmissionColorWeight.xyz);
    float3 subsurfaceColor = saturate3(mat.subsurfaceColorWeight.xyz);
    float3 coatColor = saturate3(mat.coatColorWeight.xyz);
    float3 fuzzColor = saturate3(mat.fuzzColorWeight.xyz);

    float baseRough = mat.specularRoughAnisoIor.x;
    float baseAniso = mat.specularRoughAnisoIor.y;
    float coatRough = mat.coatRoughAnisoIorDark.x;
    float coatAniso = mat.coatRoughAnisoIorDark.y;
    float coatEta = openpbrClosureIor(mat.coatRoughAnisoIorDark.z);
    const bool thinWalledMat = mat.opacityFlagsPad.w > 0.5;
    const bool solidExiting = exiting && !thinWalledMat;
    // G3: the base sees the dielectric F0/eta modulated by specular_weight (scaled_F0 =
    // specular_weight·F0, re-derived to a modulated eta), and — when coated — the IOR ratio
    // through the coat medium (specular_ior/coat_ior, TIR-safe). Uncoated + specular_weight=1
    // → eta = specular_ior unchanged. (Metal takes specular_weight as its lobe weight instead.)
    const float reflectionEtaS = openpbrModulatedEta(openpbrClosureIor(mat.specularRoughAnisoIor.z), max(mat.specularColorWeight.w, 0.0), coatEta,
        solidExiting ? 0.0 : saturate(mat.coatColorWeight.w));
    float eta = reflectionEtaS;
    // C7 thin-wall exception: geometry_thin_walled collapses the film to a single surface —
    // there is NO bulk interior (a hollow shell's inside is air), so every crossing is a full
    // air→film→air transmission: side-independent, never TIR-capable. Inverting eta on the
    // mesh back side would wrongly enable TIR at the back film and trap rays inside the shell.
    if (solidExiting) {
        eta = 1.0 / eta; // C7: interior side — exit branch (Fresnel/etap side-correct, TIR-capable)
    }
    // Refraction and reflection share the reference's closure IOR (`specular.ior`):
    // openpbrClosureEta (fd544 svm/closure.h:630/637 vs :674). Only the side-correction below
    // inverts it on a solid's exit; a thin wall never inverts.
    float transmissionEtaS = openpbrClosureEta(mat);
    float transmissionEta = (exiting && !thinWalledMat) ? (1.0 / transmissionEtaS) : transmissionEtaS;
    float3 dispersedReflectionEta = 0.0.xxx;
    if (!thinWalledMat && mat.transmissionParams.z > 0.0) {
        for (uint ch = 0u; ch < 3u; ++ch) {
            const float etaS = openpbrDispersionEtaS(reflectionEtaS, mat, ch);
            dispersedReflectionEta[ch] = solidExiting ? (1.0 / etaS) : etaS;
        }
    }
    float diffuseRough = saturate(mat.baseMetalnessDiffRough.y);

    float effSpecRough = openpbrEffectiveSpecularRoughness(baseRough, coatRough, saturate(mat.coatColorWeight.w));
    float alphaX;
    float alphaY;
    float transmissionAlphaX;
    float transmissionAlphaY;
    if (mat.opacityFlagsPad.w > 0.5) {
        // Cycles f93 thin-glass (closure.h:389): reflection and transmission both use
        // alpha = sqr(roughness) RAW/isotropic, bypassing coat roughening and Harmonia's
        // computeAlpha 0.001 floor (both inflated these thin alphas versus Cycles).
        // A1 applied 2026-12-18: the Kulla-Conty transmission-alpha remap (see the helper).
        openpbrThinGlassAlphas(mat, baseRough, alphaX, alphaY,
                               transmissionAlphaX, transmissionAlphaY);
    } else {
        computeAlpha(solidExiting ? baseRough : effSpecRough, baseAniso, alphaX, alphaY);
        computeAlpha(effSpecRough, baseAniso, transmissionAlphaX, transmissionAlphaY);
    }
    float coatAlphaX;
    float coatAlphaY;
    computeAlpha(coatRough, coatAniso, coatAlphaX, coatAlphaY);
    const float coatDirectionalAlpha = coatRough <= 0.0
        ? 0.0
        : sqrt(max(coatAlphaX * coatAlphaY, 1.0e-8));

    float diffuseWeight;
    float subsurfaceWeight;
    float specularWeight;
    float metalWeight;
    float transmissionWeight;
    float coatWeight;
    float fuzzWeight;
    float diffuseTransWeight;
    bool mirrorMode;
    bool glassMode;
    computeLobeWeights(mat, diffuseWeight, subsurfaceWeight, specularWeight, metalWeight, transmissionWeight, coatWeight, fuzzWeight, diffuseTransWeight, mirrorMode, glassMode);
    const float coatLobeWeight = solidExiting ? 0.0 : coatWeight;
    const float surfaceTransWeight = openpbrSurfaceTransmissionWeight(mat, transmissionWeight, subsurfaceWeight, exiting);
    const bool deltaDielectricReflection = isDeltaDielectricReflection(mat, solidExiting, effSpecRough, metalWeight);

    if (mirrorMode) return 0.0.xxx; // the sampler's entire mirror event is discrete

    // Official OpenPBR 1.1.2 albedo scaling (spec lines 187-194) attenuates the base by
    // 1-Ecoat(wo). The official graph connects geometry_coat_normal to coat_bsdf, so the
    // same coat frame owns this directional integral. The analytic approximation uses the
    // same averaged alpha as the actual anisotropic coat evaluation and its compensation.
    // A solid interior hit does not cross the exterior coat; a thin-wall backface still does.
    // (cNs/cTs/cBs were oriented above for the shared microfacet bump frames.)
    const float3 woC = toLocal(wo, cTs, cBs, cNs);
    const float3 wiC = toLocal(wi, cTs, cBs, cNs);
    float3 woMF = woL, wiMF = wiL, woCV = woC, wiCV = wiC;
    float mDiff = 1.0, mBaseMF = 1.0, mCoatMF = 1.0;
    if (bf.active) {
        woMF = toLocal(wo, bf.tNb, bf.bNb, bf.nNb);
        wiMF = toLocal(wi, bf.tNb, bf.bNb, bf.nNb);
        woCV = toLocal(wo, bf.tCb, bf.bCb, bf.nCb);
        wiCV = toLocal(wi, bf.tCb, bf.bCb, bf.nCb);
        mDiff = bumpShadowTerm(bf.Nm, Ns, wi, true);
        mBaseMF = bumpShadowTerm(bf.Nm, bf.nNb, wi, false);
        mCoatMF = bumpShadowTerm(bf.Nm, bf.nCb, wi, false);
    }
    const OpenPbrCoatDarkening coatDarkening = openpbrCoatDarkening(mat, coatEta, woC.z);
    const float coatBaseTransmittance = (!exiting || thinWalledMat)
        ? openpbrCoatDirectionalTransmittance(coatEta, coatWeight, coatDirectionalAlpha, woC.z)
        : 1.0;
    // Fuzz is topmost and attenuates both the base substrate and coat reflection below it.
    const float fuzzAtten = 1.0 - mx_zeltner_sheen_dir_albedo(woL.z, saturate(mat.fuzzRoughPad.x)) * fuzzWeight;
    const float3 baseLayerScale = coatDarkening.value
                                * openpbrCoatColorAttenuation(coatColor, coatWeight, coatEta, woC.z, wiC.z)
                                * fuzzAtten * coatBaseTransmittance;
    // Spec lines 1421-1433: a solid-exiting dielectric reflection owns only its internal
    // Fresnel response. Coat/fuzz darkening belongs to transmission, not that reflection.
    const float3 reflectionLayerScale = solidExiting ? 1.0.xxx : baseLayerScale;
    float3 transmissionLayerScale = baseLayerScale;
    if (solidExiting) {
        // Adobe's inside branch tints transmission with passage(-odotn); use the raw
        // transmitted side, never the face-forwarded exterior incoming passage.
        transmissionLayerScale = coatDarkening.value * fuzzAtten
                               * openpbrCoatPassageColorMultiplier(coatColor, coatWeight, coatEta, -wiC.z);
    }

    float3 result = 0.0.xxx;
    if (wiL.z > 0.0 && woL.z > 0.0) {
        float3 dielectricF0 = iorToF0(eta);
        float3 glossyF82 = specColor;
        float specF0 = luminance(dielectricF0 * specColor);
        float specAlphaAvg = safeSqrt(alphaX * alphaY);
        // OpenPBR 1.1.2's glossy-diffuse reference reduction applies the
        // view-side directional transmittance of the dielectric specular layer:
        // f_spec + (1-E_spec(wo))*f_diffuse. This satisfies the stipulated
        // normal-albedo constraint without an unnormalized reciprocal product.
        // Importance paths evaluate the adjoint with wo/wi exchanged, hence the
        // opposite one-sided factor here. Both paths share the same analytic E.
        const float specularTransWo = saturate(1.0 - fresnelGgxDirAlbedo(woL.z, specF0, specAlphaAvg));
        const float specularTransWi = saturate(1.0 - fresnelGgxDirAlbedo(wiL.z, specF0, specAlphaAvg));
        float3 diffuseUnderSpec = float3(importance ? specularTransWi : specularTransWo).xxx;
        if (solidExiting) {
            // OpenPBR reference (openpbr_bsdf.h:371, 582, 823) opaque part "reflects from opaque part
            // as if hit from the outside": opaque diffuse is attenuated by the complement of the
            // opaque dielectric reflection (eta_opaque = reflectionEtaS, non-TIR interior IOR ratio),
            // NOT by the non-TIR Schlick F0 fit sitting above a separate TIR reflection lobe.
            const float3 opaqueE = specColor * openpbrDielectricDirectionalAlbedo(
                reflectionEtaS, 1.0.xxx, specAlphaAvg, importance ? wiL.z : woL.z);
            diffuseUnderSpec = saturate3(1.0.xxx - opaqueE);
        }

        if (diffuseWeight > 0.0 && (passComponentMask & kAovMaskDiffuse) != 0) {
            result += (reflectionLayerScale * diffuseUnderSpec * diffuseWeight * evalDiffuse(baseColor, diffuseRough, woL, wiL)) * mDiff;
        }
        if (subsurfaceWeight > 0.0 && (mat.opacityFlagsPad.w > 0.5 || mat.subsurfaceRadiusScale.w <= 0.0) &&
            (passComponentMask & kAovMaskDiffuse) != 0) {
            // Thin-walled subsurface only: a local diffuse reflection approximation (the sheet
            // has no interior volume to walk). OpenPBR 1.1.2 (#258/#321): the color is
            // subsurface_color applied EXACTLY ONCE (the pre-1.1.2 MaterialX graph squared it
            // via an external branch multiplier - never repeat that), and subsurface_radius /
            // subsurface_radius_scale are IGNORED in this mode (the MFP is infinitesimal), so
            // no radius modulation may tint the sheet. Roughness is base_diffuse_roughness
            // directly, both lobes (spec thin-walled section). BULK (non-thin-walled)
            // subsurface is handled by the volumetric random walk on the BSDF-sample side - its
            // entry is a delta refractive event, so like the transmission lobe it has NO local
            // BRDF value here and contributes nothing to eval/NEE (evaluating the old
            // tinted-diffuse term for it would double-count and bias direct lighting against
            // the sampled walk). Cycles parity (kernel/integrator/subsurface.h
            // subsurface_shader_data_setup): ALL light for bulk SSS is collected at the walk's
            // EXIT point, a white-diffuse vertex that both renderers shade through
            // integrateSurface with whiteDiffuseExitMaterial (Hyperion shadeBulkSssExit, Theia
            // runMediumWalk), never at the entry vertex.
            result += (reflectionLayerScale * diffuseUnderSpec * subsurfaceWeight * evalDiffuse(subsurfaceColor, diffuseRough, woL, wiL)) * mDiff;
        }
        // MaterialX mixes the dielectric and conductor CLOSURES. Evaluate them separately:
        // base_weight lives only in metalWeight; using one internally metalness-blended eval
        // multiplied by (specularWeight + metalWeight) would leak base_weight into the dielectric.
        if (specularWeight > 0.0 && !deltaDielectricReflection && (passComponentMask & kAovMaskGlossy) != 0) {
            if (solidExiting) {
                // Normative OpenPBR reference reflection coefficient on solid exit
                // (openpbr_reflection_transmission_coefficient.h:79-86, openpbr_bsdf.h:364-372, 576-583):
                //   R = (trans + sss) * F(eta_trans)   [untinted, internal TIR-capable eta]
                // + opaque_dielectric * F(eta_opaque)  [specular_color tint, non-inverted exterior eta]
                // Using one TIR lobe of weight 1.0 for both shares while diffuse reflected on top
                // created >1 interior energy under TIR (measured qRefl = 1.65 at 50 deg). The two
                // terms sum to specularWeight (= dielectricBase outside glassMode), so pdfBSDF's
                // shared reflection shape and sampleBSDF's lobe-2 PMF stay exact.
                const float wTransRefl = transmissionWeight + subsurfaceWeight;
                const float wOpaqueRefl = specularWeight - wTransRefl;
                const float tfThick = mat.thinFilmParams.x;
                const float tfIor = max(mat.thinFilmParams.y, 1.0);
                const float tfWeight = mat.thinFilmParams.z;
                if (wTransRefl > 0.0) {
                    result += (reflectionLayerScale * wTransRefl * evalReflectionMicrofacetThinFilm(
                        eta, 1.0.xxx, baseColor, 1.0.xxx, 0.0, woMF, wiMF, alphaX, alphaY, tfThick, tfIor, tfWeight,
                        0.0, 1.0.xxx, 1.0, false, dispersedReflectionEta)) * mBaseMF;
                }
                if (wOpaqueRefl > 0.0 && any(specColor > 0.0.xxx)) {
                    // specular_color scale multiplies the untinted dielectric lobe from outside
                    // (openpbr_reflection_transmission_coefficient.h:85-86,119 — reflectance_dielectric
                    // is independent of specular_color): at specColor=0 the opaque term is identically
                    // zero and no separate Airy film survives. F82=1 keeps specColor out of Ftf too.
                    result += (reflectionLayerScale * (wOpaqueRefl * specColor) * evalReflectionMicrofacetThinFilm(
                        reflectionEtaS, 1.0.xxx, baseColor, 1.0.xxx, 0.0, woMF, wiMF, alphaX, alphaY, tfThick, tfIor, tfWeight,
                        0.0, 1.0.xxx, 1.0, false, 0.0.xxx)) * mBaseMF;
                }
            } else {
                result += (reflectionLayerScale * specularWeight * evalReflectionMicrofacetThinFilm(eta, specColor, baseColor, glossyF82, 0.0, woMF, wiMF, alphaX, alphaY, mat.thinFilmParams.x, max(mat.thinFilmParams.y, 1.0), mat.thinFilmParams.z,
                    thinWalledMat ? saturate(mat.transmissionColorWeight.w) : 0.0,
                    transColor, transmissionEtaS, thinWalledMat, dispersedReflectionEta)) * mBaseMF;
            }
        }
        if (metalWeight > 0.0 && (passComponentMask & kAovMaskGlossy) != 0) {
            result += (reflectionLayerScale * metalWeight * evalReflectionMicrofacetThinFilm(eta, specColor, baseColor, glossyF82, 1.0, woMF, wiMF, alphaX, alphaY, mat.thinFilmParams.x, max(mat.thinFilmParams.y, 1.0), mat.thinFilmParams.z)) * mBaseMF;
        }
        if (fuzzWeight > 0.0 && (passComponentMask & kAovMaskDiffuse) != 0) {
            float3 fuzzValue = fuzzWeight * evalSheen(fuzzColor, saturate(mat.fuzzRoughPad.x), woL, wiL);
            if (solidExiting) {
                // Spec line 1429: fuzz reflection viewed from inside is tinted by coat absorption.
                fuzzValue *= openpbrCoatPassageColorMultiplier(coatColor, coatWeight, coatEta, woC.z);
            }
            result += fuzzValue * mDiff;
        }
    }

    // Coat reflection lobe — evaluated in its own frame so geometry_coat_normal /
    // geometry_coat_tangent can orient the clear-coat independently of the base.
    if (coatLobeWeight > 0.0 && woL.z > 0.0 && wiL.z > 0.0 && (passComponentMask & kAovMaskGlossy) != 0) {
        if (woCV.z > 0.0 && wiCV.z > 0.0) {
            // coat_color is absorption through the coat (applied in baseLayerScale), not a
            // tint of the coat interface's own dielectric Fresnel reflection.
            result += (fuzzAtten * coatLobeWeight * evalReflectionMicrofacetDielectric(
                coatEta, 1.0.xxx, woCV, wiCV, coatAlphaX, coatAlphaY)) * mCoatMF;
        }
    }

    if (surfaceTransWeight > 0.0 && !isDeltaTransmission(mat) && (passComponentMask & kAovMaskTrans) != 0) {
        if (thinWalledMat) {
            // OpenPBR thin-wall dielectric: transmission is undeflected but rough. Adobe's
            // flipped-lobe construction is an orthogonal reflection query with its transmitted
            // direction mirrored across the sheet. The two-interface coefficient is view-dependent.
            const float3 wiReflected = float3(wiMF.x, wiMF.y, -wiMF.z);
            // The exact two-interface ladder requires complementary coefficients
            // from the SAME eta as thin-wall reflection. Use the exact absorbing
            // R/T ladder for rough sheets as well as smooth ones (Cycles f93
            // bsdf_microfacet.h:1452-1515); the absolute refraction eta remains
            // in tint below, but using it for the ladder would make R+T exceed one.
            // A3: the absorption path uses the modulated coat-relative eta (Cycles'
            // thin-glass closure ior). A2: the specular_color tint is inside the ladder.
            const float3 absorption = openpbrThinWallTransmissionTint(transColor, woMF.z, eta);
            float3 absorbingR;
            float3 absorbingT;
            openpbrSmoothThinWallCoefficients(
                eta, woMF.z, absorption, saturate3(mat.specularColorWeight.xyz), absorbingR, absorbingT);
            const float3 coefficient = absorbingT;
            // The coefficient is constant over the flipped lobe. Use the same single-scattering
            // GGX lobe as Adobe's ConstantReflectionCoefficient: Fresnel-keyed compensation can
            // push a near-unit window transmittance above one and violate the directional-albedo
            // bound. The rough thin-wall approximation conserves or loses energy, never creates it.
            // A1: Cycles scales the thin-glass transmission lobe by energy_scale = 1/E(mu,alpha_t)
            // (bsdf_microfacet.h:633-690 with Fss = 1 -> energy_scale = 1 + (1-E)/E = 1/E; mu is
            // the view side). E is the white-furnace GGX directional albedo at the REMAPPED alpha
            // (== Cycles' ggx_E LUT; mx_ggx_dir_albedo matches it).
            const float thinEnergyScale =
                1.0 / max(mx_ggx_dir_albedo_limit_corrected(saturate(woMF.z), transmissionAlphaX), 1.0e-3);
            result += (transmissionLayerScale * transmissionWeight * thinEnergyScale *
                evalReflectionMicrofacetWithFresnel(
                    coefficient, coefficient, woMF, wiReflected, transmissionAlphaX, transmissionAlphaY, false)) * mBaseMF;
        } else {
            // A2: Use the OpenPBR-correct specular microfacet BTDF (GGX VNDF), including its
            // refraction Jacobian and radiance/importance transport factor. Dispersion evaluates
            // every RGB channel with its own IOR, matching the uniform hero-channel PMF below.
            const float dispScale = max(mat.transmissionParams.z, 0.0);
            if (dispScale > 0.0) {
                float3 dispersed = 0.0.xxx;
                for (uint ch = 0u; ch < 3u; ++ch) {
                    const float etaS = openpbrDispersionEtaS(transmissionEtaS, mat, ch);
                    const float etaC = exiting ? (1.0 / etaS) : etaS;
                    const float fresnelEtaC = dispersedReflectionEta[ch] > 0.0 ? dispersedReflectionEta[ch] : etaC;
                    const float3 channelValue = evalTransmissionMicrofacet(
                        transColor, mat.transmissionParams.x, etaC, fresnelEtaC,
                        transmissionAlphaX, transmissionAlphaY, woMF, wiMF, importance);
                    dispersed[ch] = channelValue[ch];
                }
                result += (transmissionLayerScale * surfaceTransWeight * dispersed) * mBaseMF;
            } else {
                result += (transmissionLayerScale * surfaceTransWeight * evalTransmissionMicrofacet(transColor, mat.transmissionParams.x, transmissionEta, transmissionEta, transmissionAlphaX, transmissionAlphaY, woMF, wiMF, importance,
                    mat.thinFilmParams.x, max(mat.thinFilmParams.y, 1.0), mat.thinFilmParams.z, specColor)) * mBaseMF;
            }
        }
    }

    // Thin-walled diffuse transmission (subsurface sheet): Lambertian-ish lobe into the
    // back hemisphere, tinted by subsurface_color. Cycles models it as ROUGH_TRANSLUCENT,
    // which is inside CLOSURE_IS_BSDF_DIFFUSE for bump_shadowing.
    if (diffuseTransWeight > 0.0 && woL.z > 0.0 && wiL.z < 0.0 && (passComponentMask & kAovMaskDiffuse) != 0) {
        float3 wiR = float3(wiL.x, wiL.y, -wiL.z);
        result += (transmissionLayerScale * diffuseTransWeight * evalDiffuse(subsurfaceColor, diffuseRough, woL, wiR)) * mDiff;
    }

    return max(result, 0.0.xxx);
}

/// Cycles `pass_diffuse_weight` / `pass_glossy_weight` ratios (`light_passes.h:117-135`,
/// `bsdf_eval_pass_diffuse_weight` = eval.diffuse / eval.sum, `bsdf_eval_pass_glossy_weight` =
/// eval.glossy / eval.sum): per-channel RGB fractions of the BSDF eval at `wi` belonging to the
/// diffuse and glossy classes. Transmission weight is the remainder `1 - wD - wG`. Safe divide
/// gives 0 on zero-eval channels (matching Cycles `safe_divide`). Uses masked `evalBSDF` itself,
/// never a separate lobe mirror. Pure function: zero RNG, never used by the estimator.
void evalBSDFPassWeights(GpuMaterial mat, float3 wo, float3 wi, float3 N, float3 T, float3 B,
                         float3 cN, float3 cT, float3 cB, bool exiting,
                         out float3 wD, out float3 wG,
                         float3 meshNormal = 0.0.xxx, float3 geoNormal = 0.0.xxx)
{
    const float3 fD = evalBSDF(mat, wo, wi, N, T, B, cN, cT, cB, exiting, false, kAovMaskDiffuse, meshNormal, geoNormal);
    const float3 fG = evalBSDF(mat, wo, wi, N, T, B, cN, cT, cB, exiting, false, kAovMaskGlossy, meshNormal, geoNormal);
    const float3 fT = evalBSDF(mat, wo, wi, N, T, B, cN, cT, cB, exiting, false, kAovMaskTrans, meshNormal, geoNormal);
    const float3 sum = fD + fG + fT;
    wD = float3(sum.x > 0.0 ? fD.x / sum.x : 0.0,
                sum.y > 0.0 ? fD.y / sum.y : 0.0,
                sum.z > 0.0 ? fD.z / sum.z : 0.0);
    wG = float3(sum.x > 0.0 ? fG.x / sum.x : 0.0,
                sum.y > 0.0 ? fG.y / sum.y : 0.0,
                sum.z > 0.0 ? fG.z / sum.z : 0.0);
}

float pdfBSDF(GpuMaterial mat, float3 wo, float3 wi, float3 N, float3 T, float3 B, float3 cN, float3 cT, float3 cB, bool exiting = false, float3 meshNormal = 0.0.xxx, float3 geoNormal = 0.0.xxx)
{
    float3 Ns;
    float3 Ts;
    float3 Bs;
    orientFrame(wo, N, T, B, Ns, Ts, Bs);
    float3 woL = toLocal(wo, Ts, Bs, Ns);
    float3 wiL = toLocal(wi, Ts, Bs, Ns);
    if (woL.z == 0.0 || wiL.z == 0.0) {
        return 0.0;
    }
    float3 cNs, cTs, cBs;
    orientFrame(wo, cN, cT, cB, cNs, cTs, cBs);
    const OpenpbrBumpFrames bf = makeOpenpbrBumpFrames(wo, Ns, Ts, Bs, cNs, cTs, cBs, meshNormal, geoNormal);

    float diffuseWeight;
    float subsurfaceWeight;
    float specularWeight;
    float metalWeight;
    float transmissionWeight;
    float coatWeight;
    float fuzzWeight;
    float diffuseTransWeight;
    bool mirrorMode;
    bool glassMode;
    computeLobeWeights(mat, diffuseWeight, subsurfaceWeight, specularWeight, metalWeight, transmissionWeight, coatWeight, fuzzWeight, diffuseTransWeight, mirrorMode, glassMode);
    const float surfaceTransWeight = openpbrSurfaceTransmissionWeight(mat, transmissionWeight, subsurfaceWeight, exiting);
    const bool solidExiting = exiting && mat.opacityFlagsPad.w <= 0.5;
    const float coatLobeWeight = solidExiting ? 0.0 : coatWeight;

    if (mirrorMode) {
        return 0.0; // continuous density only; sampleBSDF carries delta event mass
    }

    float baseRough = mat.specularRoughAnisoIor.x;
    float baseAniso = mat.specularRoughAnisoIor.y;
    float coatRough = mat.coatRoughAnisoIorDark.x;
    float coatAniso = mat.coatRoughAnisoIorDark.y;
    float effSpecRough = openpbrEffectiveSpecularRoughness(baseRough, coatRough, saturate(mat.coatColorWeight.w));
    float alphaX;
    float alphaY;
    float transmissionAlphaX;
    float transmissionAlphaY;
    if (mat.opacityFlagsPad.w > 0.5) {
        // Cycles f93 thin-glass (closure.h:389): reflection and transmission both use
        // alpha = sqr(roughness) RAW/isotropic, bypassing coat roughening and Harmonia's
        // computeAlpha 0.001 floor (both inflated these thin alphas versus Cycles).
        // A1 applied 2026-12-18: the Kulla-Conty transmission-alpha remap (see the helper).
        openpbrThinGlassAlphas(mat, baseRough, alphaX, alphaY,
                               transmissionAlphaX, transmissionAlphaY);
    } else {
        computeAlpha(solidExiting ? baseRough : effSpecRough, baseAniso, alphaX, alphaY);
        computeAlpha(effSpecRough, baseAniso, transmissionAlphaX, transmissionAlphaY);
    }
    float coatAlphaX;
    float coatAlphaY;
    computeAlpha(coatRough, coatAniso, coatAlphaX, coatAlphaY);

    const bool deltaDielectricReflection = isDeltaDielectricReflection(mat, solidExiting, effSpecRough, metalWeight);
    float sum = diffuseWeight + subsurfaceWeight + specularWeight + metalWeight + transmissionWeight + coatLobeWeight + fuzzWeight + diffuseTransWeight;
    if (sum <= 0.0) {
        return 0.0;
    }

    // pdfBSDF stays the EXACT continuous sampler proposal mixture density. Microfacet lobes
    // sample in their valid microfacet frame (bf.nNb / bf.nCb, both == Ns/cNs when bf.active is
    // false), so their pdf terms use woMF/wiMF and woCF/wiCF; diffuse/sheen lobes sample in Ns.
    // When bf.active is false the conditions and addition order below are bit-identical to the
    // single wiL.z branch above.
    const float3 woC = toLocal(wo, cTs, cBs, cNs);
    const float3 wiC = toLocal(wi, cTs, cBs, cNs);
    float3 woMF = woL, wiMF = wiL, woCV = woC, wiCV = wiC;
    if (bf.active) {
        woMF = toLocal(wo, bf.tNb, bf.bNb, bf.nNb);
        wiMF = toLocal(wi, bf.tNb, bf.bNb, bf.nNb);
        woCV = toLocal(wo, bf.tCb, bf.bCb, bf.nCb);
        wiCV = toLocal(wi, bf.tCb, bf.bCb, bf.nCb);
    }
    float pdf = 0.0;
    if (wiL.z > 0.0) {
        float cosinePdf = wiL.z * kInvPi;
        // Bulk (non-thin-walled) subsurface is a delta medium-entry on the sample side, so it
        // contributes NO continuous cosine pdf here (mirrors the transmission lobe); only
        // thin-walled subsurface keeps its diffuse cosine pdf.
        float ssCosineWeight = (mat.opacityFlagsPad.w > 0.5 || mat.subsurfaceRadiusScale.w <= 0.0) ? subsurfaceWeight : 0.0;
        pdf += (diffuseWeight + ssCosineWeight) * cosinePdf;
        // Fuzz uses its own LTC sheen pdf (matches the sampleSheenLtc sampler).
        pdf += fuzzWeight * sheenLtcPdf(woL, wiL, saturate(mat.fuzzRoughPad.x));
    }
    if (wiMF.z > 0.0) {
        pdf += ((deltaDielectricReflection ? 0.0 : specularWeight) + metalWeight) * reflectionPdf(woMF, wiMF, alphaX, alphaY);
    }
    if (wiMF.z < 0.0) {
        if (surfaceTransWeight > 0.0 && !isDeltaTransmission(mat)) {
            if (mat.opacityFlagsPad.w > 0.5) {
                // Mirroring across the sheet is orthogonal: its solid-angle Jacobian is one.
                const float3 wiReflected = float3(wiMF.x, wiMF.y, -wiMF.z);
                pdf += surfaceTransWeight * reflectionPdf(woMF, wiReflected, transmissionAlphaX, transmissionAlphaY);
            } else {
                // A3: OpenPBR/PBRT-v4 transmission PDF (generalized half-vector + refraction Jacobian).
                // The closure's modulated IOR (openpbrClosureEta); side-corrected at transmissionEta.
                float transmissionEtaS = openpbrClosureEta(mat);
                float transmissionEta = exiting ? (1.0 / transmissionEtaS) : transmissionEtaS;
                if (mat.transmissionParams.z > 0.0) {
                    float dispersedPdf = 0.0;
                    for (uint ch = 0u; ch < 3u; ++ch) {
                        const float etaS = openpbrDispersionEtaS(transmissionEtaS, mat, ch);
                        const float etaC = exiting ? (1.0 / etaS) : etaS;
                        dispersedPdf += transmissionPdf(etaC, transmissionAlphaX, transmissionAlphaY, woMF, wiMF) / 3.0;
                    }
                    pdf += surfaceTransWeight * dispersedPdf;
                } else {
                    pdf += surfaceTransWeight * transmissionPdf(transmissionEta, transmissionAlphaX, transmissionAlphaY, woMF, wiMF);
                }
            }
        }
    }
    if (wiL.z < 0.0) {
        // Thin-walled diffuse transmission
        pdf += diffuseTransWeight * abs(wiL.z) * kInvPi;
    }

    // Coat reflection pdf in the (possibly independent) coat frame.
    if (coatLobeWeight > 0.0 && woL.z > 0.0 && wiL.z > 0.0) {
        if (woCV.z > 0.0 && wiCV.z > 0.0) {
            pdf += coatLobeWeight * reflectionPdf(woCV, wiCV, coatAlphaX, coatAlphaY);
        }
    }

    return pdf / sum;
}

/// Shared continuous-sample resolution for the ordinary path and the rough thin-wall
/// early return. Keeping eval/PDF/cosine weighting here prevents their MIS contracts drifting.
BSDFSample resolveContinuousSample(GpuMaterial mat, float3 wo, BSDFSample sample,
    float3 N, float3 T, float3 B, float3 cN, float3 cT, float3 cB, bool exiting, bool importance,
    float3 meshNormal = 0.0.xxx, float3 geoNormal = 0.0.xxx)
{
    sample.pdf = pdfBSDF(mat, wo, sample.direction, N, T, B, cN, cT, cB, exiting, meshNormal, geoNormal);
    if (!isfinite(sample.pdf) || sample.pdf <= 0.0) {
        sample.weight = 0.0.xxx;
        sample.pdf = 0.0;
        return sample;
    }
    float3 Ns, Ts, Bs;
    orientFrame(wo, N, T, B, Ns, Ts, Bs);
    const float3 f = evalBSDF(mat, wo, sample.direction, N, T, B, cN, cT, cB, exiting, importance, -1, meshNormal, geoNormal);
    const float cosTheta = abs(dot(sample.direction, Ns));
    sample.weight = f * (cosTheta / sample.pdf);
    sample.weight = all(isfinite(sample.weight)) ? max(sample.weight, 0.0.xxx) : 0.0.xxx;
    return sample;
}

/// Delta base events bypass resolveContinuousSample/evalBSDF, so apply the outgoing
/// absorption passage explicitly after their direction is known. The incoming passage
/// is already present in baseLayerScale; continuous events get both passages from eval.
float3 applyCoatOutgoingAbsorption(float3 weight, GpuMaterial mat, float3 direction, float3 coatNormal)
{
    return weight * openpbrCoatPassageColorMultiplier(
        saturate3(mat.coatColorWeight.xyz), saturate(mat.coatColorWeight.w),
        openpbrClosureIor(mat.coatRoughAnisoIorDark.z), dot(direction, coatNormal));
}

/// Delta-event absorption with explicit solid-interior ownership. Internal reflection has
/// no coat tint. Interior transmission derives the coat-refracted cosine once from the raw
/// outgoing direction, matching Adobe's inside branch without an exterior incoming passage.
float3 applyCoatDeltaAbsorption(float3 weight, GpuMaterial mat, float3 direction, float3 coatNormal,
    bool solidExiting, bool transmission)
{
    if (solidExiting) {
        if (!transmission) {
            return weight;
        }
        return weight * openpbrCoatPassageColorMultiplier(
            saturate3(mat.coatColorWeight.xyz), saturate(mat.coatColorWeight.w),
            openpbrClosureIor(mat.coatRoughAnisoIorDark.z), -dot(direction, coatNormal));
    }
    return applyCoatOutgoingAbsorption(weight, mat, direction, coatNormal);
}

BSDFSample sampleBSDF(GpuMaterial mat, float3 wo, float3 N, float3 T, float3 B, float3 cN, float3 cT, float3 cB, bool exiting, inout RngState seed, bool importance = false, float3 meshNormal = 0.0.xxx, float3 geoNormal = 0.0.xxx)
{
    float3 Ns;
    float3 Ts;
    float3 Bs;
    orientFrame(wo, N, T, B, Ns, Ts, Bs);
    float3 woL = toLocal(wo, Ts, Bs, Ns);

    BSDFSample sample;
    sample.direction = Ns;
    sample.weight = 0.0.xxx;
    sample.pdf = 0.0;
    sample.isDelta = false;
    // Gap B: default = today's material proxy (BSDFSample.lobeAlpha). The lobe
    // actually selected below overwrites it, and delta interfaces zero it, so any
    // path that reaches an early return without touching it keeps prior behaviour.
    sample.lobeAlpha = saturate(mat.specularRoughAnisoIor.x);
    sample.lobeType = 0u;
    // The field describes state AFTER the sampled transmission. Volume branches assign !exiting:
    // a front-face crossing enters the interior, while a backface transmission leaves it (C7).
    sample.entersMedium = false;
    sample.mediumSigmaT = 0.0.xxx;
    sample.mediumAlbedo = 0.0.xxx;
    sample.mediumG = 0.0;
    sample.mediumEta = 1.0;
    sample.mediumBulkSss = false;

    if (abs(woL.z) <= kBsdfGrazingCosine) {
        return sample;
    }

    float diffuseWeight;
    float subsurfaceWeight;
    float specularWeight;
    float metalWeight;
    float transmissionWeight;
    float coatWeight;
    float fuzzWeight;
    float diffuseTransWeight;
    bool mirrorMode;
    bool glassMode;
    computeLobeWeights(mat, diffuseWeight, subsurfaceWeight, specularWeight, metalWeight, transmissionWeight, coatWeight, fuzzWeight, diffuseTransWeight, mirrorMode, glassMode);
    const bool thinWalledMat = mat.opacityFlagsPad.w > 0.5;
    const bool solidExiting = exiting && !thinWalledMat;
    const float coatLobeWeight = solidExiting ? 0.0 : coatWeight;

    // Entering events share evalBSDF's baseLayerScale. A solid exit separates unaffected
    // reflection from coat/fuzz-dimmed transmission; the latter gets its raw passage below.
    const float3 baseColor = saturate3(mat.baseColorWeight.xyz);
    const float3 subsurfaceColor = saturate3(mat.subsurfaceColorWeight.xyz);
    const float3 coatColor = saturate3(mat.coatColorWeight.xyz);
    const float coatEta = openpbrClosureIor(mat.coatRoughAnisoIorDark.z);
    const float fuzzAtten = 1.0 - mx_zeltner_sheen_dir_albedo(woL.z, saturate(mat.fuzzRoughPad.x)) * fuzzWeight;

    // Reflection and refraction both use the reference's closure `specular.ior` (openpbrClosureEta;
    // fd544 svm/closure.h:630/637 for the solid transmission, :674 for the reflection). Side-corrected
    // for this hit on the solid side only; thin walls never invert eta.
    float reflectionEtaS = openpbrModulatedEta(openpbrClosureIor(mat.specularRoughAnisoIor.z), max(mat.specularColorWeight.w, 0.0), coatEta,
        solidExiting ? 0.0 : coatWeight);
    float eta = (exiting && mat.opacityFlagsPad.w <= 0.5) ? (1.0 / reflectionEtaS) : reflectionEtaS;
    float transmissionEtaS = openpbrClosureEta(mat);
    float transmissionEta = (exiting && mat.opacityFlagsPad.w <= 0.5) ? (1.0 / transmissionEtaS) : transmissionEtaS;
    float baseRough = mat.specularRoughAnisoIor.x;
    float baseAniso = mat.specularRoughAnisoIor.y;
    float coatRough = mat.coatRoughAnisoIorDark.x;
    float coatAniso = mat.coatRoughAnisoIorDark.y;
    float effSpecRough = openpbrEffectiveSpecularRoughness(baseRough, coatRough, saturate(mat.coatColorWeight.w));
    float alphaX;
    float alphaY;
    float transmissionAlphaX;
    float transmissionAlphaY;
    if (mat.opacityFlagsPad.w > 0.5) {
        // Cycles f93 thin-glass (closure.h:389): reflection and transmission both use
        // alpha = sqr(roughness) RAW/isotropic, bypassing coat roughening and Harmonia's
        // computeAlpha 0.001 floor (both inflated these thin alphas versus Cycles).
        // A1 applied 2026-12-18: the Kulla-Conty transmission-alpha remap (see the helper).
        openpbrThinGlassAlphas(mat, baseRough, alphaX, alphaY,
                               transmissionAlphaX, transmissionAlphaY);
    } else {
        computeAlpha(solidExiting ? baseRough : effSpecRough, baseAniso, alphaX, alphaY);
        computeAlpha(effSpecRough, baseAniso, transmissionAlphaX, transmissionAlphaY);
    }
    float coatAlphaX;
    float coatAlphaY;
    computeAlpha(coatRough, coatAniso, coatAlphaX, coatAlphaY);
    const float coatDirectionalAlpha = coatRough <= 0.0
        ? 0.0
        : sqrt(max(coatAlphaX * coatAlphaY, 1.0e-8));
    const bool deltaDielectricReflection = isDeltaDielectricReflection(mat, solidExiting, effSpecRough, metalWeight);
    float3 cNs, cTs, cBs;
    orientFrame(wo, cN, cT, cB, cNs, cTs, cBs);
    const float3 woC = toLocal(wo, cTs, cBs, cNs);
    const OpenpbrBumpFrames bf = makeOpenpbrBumpFrames(wo, Ns, Ts, Bs, cNs, cTs, cBs, meshNormal, geoNormal);
    const float3 woMF = bf.active ? toLocal(wo, bf.tNb, bf.bNb, bf.nNb) : woL;
    const float3 woCF = bf.active ? toLocal(wo, bf.tCb, bf.bCb, bf.nCb) : woC;
    const OpenPbrCoatDarkening coatDarkening = openpbrCoatDarkening(mat, coatEta, woC.z);
    const float coatBaseTransmittance = (!exiting || mat.opacityFlagsPad.w > 0.5)
        ? openpbrCoatDirectionalTransmittance(coatEta, coatWeight, coatDirectionalAlpha, woC.z)
        : 1.0;
    const float3 baseLayerScale = coatDarkening.value
                                * openpbrCoatPassageColorMultiplier(coatColor, coatWeight, coatEta, woC.z)
                                * fuzzAtten * coatBaseTransmittance;
    const float3 reflectionLayerScale = solidExiting ? 1.0.xxx : baseLayerScale;
    const float3 transmissionLayerScale = solidExiting
        ? coatDarkening.value * fuzzAtten
        : baseLayerScale;

    if (mirrorMode) {
        float3 wiMirror = reflect(-woL, float3(0.0, 0.0, 1.0));
        sample.direction = toWorld(wiMirror, Ts, Bs, Ns);
        sample.weight = saturate3(mat.baseColorWeight.xyz + mat.specularColorWeight.xyz);
        sample.pdf = 1.0;
        sample.isDelta = true;
        sample.lobeAlpha = 0.0;
        sample.lobeType = 1u;
        return sample;
    }

    float total = diffuseWeight + subsurfaceWeight + specularWeight + metalWeight + transmissionWeight + coatLobeWeight + fuzzWeight + diffuseTransWeight;
    if (total <= 0.0) {
        float3 wi = sampleCosineHemisphere(randFloat2(seed));
        sample.direction = toWorld(wi, Ts, Bs, Ns);
        sample.weight = 0.0.xxx;
        sample.pdf = wi.z * kInvPi;
        return sample;
    }

    float xi = randFloat(seed) * total;
    float accum = diffuseWeight;
    uint lobe = 0u;
    if (xi >= accum) { accum += subsurfaceWeight; lobe = 1u; }
    if (xi >= accum) { accum += specularWeight + metalWeight; lobe = 2u; }
    if (xi >= accum) { accum += transmissionWeight; lobe = 3u; }
    if (xi >= accum) { accum += coatLobeWeight; lobe = 4u; }
    if (xi >= accum) { accum += fuzzWeight; lobe = 5u; }
    if (xi >= accum) { lobe = 6u; }

    // Gap B: alpha of the SELECTED lobe (Foundations 7.6). Linear roughness, so the
    // units match the existing kAlphaMin = 0.2 gate exactly - no threshold change.
    if (lobe == 2u || lobe == 3u) {
        sample.lobeAlpha = saturate(lobe == 3u || !solidExiting ? effSpecRough : baseRough);
    } else if (lobe == 4u) {
        sample.lobeAlpha = saturate(coatRough);    // coat GGX, its own roughness
    } else {
        sample.lobeAlpha = 1.0;                    // diffuse, subsurface, sheen, diffuse-trans
    }
    // AOV lobe identity of the selected lobe (matches the depth-0 grouping at
    // path_integrator.slang: 0 = diffuse+sss, 1 = glossy (metal/coat/fuzz/reflection),
    // 2 = transmission (+diffuse-trans)). Reflection events inside the lobe-3 dielectric
    // branch override this to 1 before returning.
    // Bulk-SSS interior hit from inside a solid: refraction out is owned by the microfacet BTDF
    // lobe (surfaceTransWeight = transmissionWeight + subsurfaceWeight in eval/pdf), so sample lobe 1
    // from that same continuous transmission lobe (or its delta Snell branch when isDeltaTransmission)
    // instead of emitting an unpaired SSS-entry delta ray outward with no eval/pdf counterpart.
    const bool bulkSssExitTransmission = (lobe == 1u) && exiting &&
                                         (mat.opacityFlagsPad.w <= 0.5) && (mat.subsurfaceRadiusScale.w > 0.0);
    if (bulkSssExitTransmission) {
        sample.lobeType = 2u;
        sample.lobeAlpha = saturate(effSpecRough);
    } else if (lobe == 0u || lobe == 1u) {
        sample.lobeType = 0u;
    } else if (lobe == 2u || lobe == 4u || lobe == 5u) {
        sample.lobeType = 1u;
    } else {
        sample.lobeType = 2u;
    }

    float3 wiLocal = 0.0.xxx;
    float3 tOut = Ts, bOut = Bs, nOut = Ns;
    bool haveCoatDir = false;
    if (lobe == 0u) {
        wiLocal = sampleCosineHemisphere(randFloat2(seed));
    } else if (lobe == 5u) {
        // Fuzz/sheen: importance-sample its LTC distribution (sampleSheenLtc), not the cosine
        // hemisphere — cosine-sampling a non-cosine lobe left high variance that under-converged
        // grazing sheen into dark patches at finite spp.
        wiLocal = sampleSheenLtc(woL, saturate(mat.fuzzRoughPad.x), randFloat2(seed));
    } else if (lobe == 1u && !bulkSssExitTransmission) {
        bool thinWalledSSS = mat.opacityFlagsPad.w > 0.5;
        // Zero MFP approaches the observed-color opaque diffuse slab. Keep eval, PDF,
        // and sampling in the same continuous limit instead of entering a dense walk.
        bool zeroRadiusSSS = !thinWalledSSS && mat.subsurfaceRadiusScale.w <= 0.0;
        if (thinWalledSSS || zeroRadiusSSS) {
            // Thin sheet: no interior volume to walk through — keep the existing tinted
            // diffuse-reflection approximation (matches evalBSDF's thin-walled SSS lobe).
            wiLocal = sampleCosineHemisphere(randFloat2(seed));
        } else {
            // Step 3: bulk subsurface. Enter through the SAME dielectric interface as the
            // specular/transmission lobes (Fresnel-gated refraction) and hand off to the
            // renderer's volumetric random walk via BSDFSample.entersMedium. The entry
            // interface is treated as smooth (delta), matching the existing smooth-dielectric
            // transmission convention; a rough-entry variant is a possible future refinement.
            // OpenPBR 1.1.2 assigns (1-T)S to the SSS substrate lobe. Since
            // selection already uses pSSS=subsurfaceWeight/total, the conditional
            // entry carries total, not total/subsurfaceWeight: pSSS*total retains
            // the authored mixture allocation instead of cancelling it.
            const float sssEntryScale = total;
            float Fss = fresnelDielectric(abs(woL.z), eta);
            // The separate dielectric reflection lobe above the substrate already owns
            // external Fresnel reflection. SSS is the transmitted substrate event, so its
            // conditional value carries (1-F); reflecting here as well would double-count F.
            float etaRatioSS = 1.0 / transmissionEta;
            float3 mSS = float3(0.0, 0.0, woL.z > 0.0 ? 1.0 : -1.0);
            float3 wiEnter = refract(-woL, mSS, etaRatioSS);
            if (all(abs(wiEnter) < 1.0e-6.xxx)) {
                // Failed refraction is not another SSS reflection event; the continuous
                // dielectric reflection lobe owns it. Reject as Adobe/PBRT do for rough TIR.
                sample.weight = 0.0.xxx;
                sample.pdf = 0.0;
                sample.isDelta = false;
                return sample;
            }
            sample.direction = normalize(toWorld(wiEnter, Ts, Bs, Ns));
            sample.weight = applyCoatDeltaAbsorption(
                (solidExiting ? transmissionLayerScale : baseLayerScale)
                    * (sssEntryScale * (1.0 - Fss) * transmissionTransportScale(transmissionEta, importance)),
                mat, sample.direction, cNs, solidExiting, true);
            sample.pdf = 1.0;
            sample.isDelta = true;
            sample.lobeAlpha = 0.0;
            sample.entersMedium = !exiting;
            float radius = max(mat.subsurfaceRadiusScale.w, 1.0e-4);
            sample.mediumSigmaT = sssExtinction(radius, saturate3(mat.subsurfaceRadiusScale.xyz));
            float gss = clamp(mat.opacityFlagsPad.z, -0.95, 0.95);
            sample.mediumAlbedo = sssSingleScatterAlbedo(mat.subsurfaceColorWeight.xyz, gss);
            sample.mediumG = gss;
            sample.mediumEta = transmissionEtaS; // walk boundary handler expects the medium's IOR (>1)
            sample.mediumBulkSss = true;          // the exit of THIS walk is the white-diffuse vertex
            return sample;
        }
    } else if (lobe == 6u) {
        // Thin-walled diffuse transmission into the back hemisphere.
        float3 wh = sampleCosineHemisphere(randFloat2(seed));
        wiLocal = float3(wh.x, wh.y, -wh.z);
    } else if (lobe == 4u) {
        // Coat reflection sampled in its own (possibly independent) valid microfacet frame.
        if (woCF.z <= 0.0) {
            return sample;
        }
        float3 m = sampleGGX_VNDF(woCF, coatAlphaX, coatAlphaY, randFloat2(seed));
        float3 wiC = reflect(-woCF, m);
        if (wiC.z <= 0.0) {
            return sample;
        }
        sample.direction = normalize(toWorld(wiC, bf.tCb, bf.bCb, bf.nCb));
        haveCoatDir = true;
    } else if (lobe == 2u) {
        if (deltaDielectricReflection) {
            wiLocal = reflect(-woMF, float3(0.0, 0.0, 1.0));
            sample.direction = normalize(toWorld(wiLocal, bf.tNb, bf.bNb, bf.nNb));
            const float F = fresnelDielectric(abs(woMF.z), eta);
            float3 value;
            if (thinWalledMat && saturate(mat.transmissionColorWeight.w) > 0.0) {
                // Smooth limit of thin-walled Fcomp in evalReflectionMicrofacetThinFilm (smoothAbsorbingLadder=true,
                // comp=1 at alpha->0): lerp(F*specColor, windowF_ladder, t). Weight matches specularWeight share
                // via PMF specularWeight/total exactly as the ordinary branch below.
                const float3 tCol = saturate3(mat.transmissionColorWeight.xyz);
                const float3 absorption = openpbrThinWallTransmissionTint(tCol, woMF.z, eta);
                float3 windowF = 0.0.xxx, absorbingT = 0.0.xxx;
                openpbrSmoothThinWallCoefficients(eta, woMF.z, absorption,
                    saturate3(mat.specularColorWeight.xyz), windowF, absorbingT);
                const float3 reflCoeff = lerp(F.xxx * saturate3(mat.specularColorWeight.xyz), windowF, saturate(mat.transmissionColorWeight.w));
                value = reflectionLayerScale * (total * reflCoeff);
            } else {
                value = reflectionLayerScale * (total * F * saturate3(mat.specularColorWeight.xyz));
            }
            // The lobe selection PMF is specularWeight/total. A discrete Fresnel
            // event therefore carries total*reflCoeff, with no continuous microfacet density.
            sample.weight = applyCoatDeltaAbsorption(value, mat, sample.direction, cNs, solidExiting, false);
            sample.pdf = 1.0;
            sample.isDelta = true;
            sample.lobeAlpha = 0.0;
            return sample;
        }
        float3 m = sampleGGX_VNDF(woMF, alphaX, alphaY, randFloat2(seed));
        wiLocal = reflect(-woMF, m);
        if (wiLocal.z <= 0.0) {
            return sample;
        }
        tOut = bf.tNb; bOut = bf.bNb; nOut = bf.nNb;
    } else {
        bool thinWalled = mat.opacityFlagsPad.w > 0.5;
        // Delta branches bypass pdfBSDF. The selection probability is transmissionWeight/total,
        // so (transmissionWeight*fT)/(transmissionWeight/total) = total*fT. Using total/T here
        // would divide by the transmission weight twice on fractional materials.
        float deltaScale = total;
        // The transmission closure's Fresnel uses the SAME IOR as its refraction (one glass_ior
        // closure index, fd544 svm/closure.h:630/637 -> bsdf->ior; reciprocity across the
        // interface). On solid exit `eta` is the reflection's index and may differ (its coat is
        // dropped); thin walls overwrite F below with their own R+T ladder.
        float F = fresnelDielectric(abs(woMF.z), transmissionEta);
        if (thinWalled) {
            F = openpbrThinWallReflectance(eta, woMF.z);
        }
        // Smooth solid thin-film dielectric: glassMode splits reflection/transmission on ONE scalar
        // probability, so pair F_tf RGB reflectance with matching R/pR and T/(1-pR) conditional weights
        // (same pattern as smoothThin below; scalar probability = Cycles average(coeff.reflectance)).
        const bool solidThinFilmDelta = !thinWalled && mat.thinFilmParams.z > 0.0 && mat.thinFilmParams.x > 0.0;
        const float3 solidTfFresnel = solidThinFilmDelta
            ? openpbrDielectricThinFilmFresnelRGB(transmissionEta, abs(woMF.z), saturate3(mat.specularColorWeight.xyz),
                mat.thinFilmParams.x, max(mat.thinFilmParams.y, 1.0), mat.thinFilmParams.z)
            : F.xxx;
        const float solidTfProbR = saturate((solidTfFresnel.x + solidTfFresnel.y + solidTfFresnel.z) * (1.0 / 3.0));
        const bool smoothThin = thinWalled && isDeltaTransmission(mat);
        float3 smoothR = 0.0.xxx;
        float3 smoothT = 0.0.xxx;
        if (smoothThin) {
            const float3 absorption = openpbrThinWallTransmissionTint(
                mat.transmissionColorWeight.xyz, woMF.z, eta);
            openpbrSmoothThinWallCoefficients(
                eta, woMF.z, absorption, saturate3(mat.specularColorWeight.xyz), smoothR, smoothT);
            if (glassMode) {
                // Full glass has no separate specular lobe. Any categorical PDF is
                // valid when each RGB conditional divides by its actual probability.
                F = saturate(luminance(smoothR));
            }
        }
        if (glassMode && (randFloat(seed) < (solidThinFilmDelta ? solidTfProbR : F))) {
            // Smooth colored sheets carry R/pR instead of assuming clear R+T=1.
            // Entry into this branch proves pR>0, so divide by the exact probability.
            const float3 conditionalR = smoothThin
                ? (smoothR / F)
                : (solidThinFilmDelta ? (solidTfFresnel / max(solidTfProbR, 1.0e-6)) : 1.0.xxx);
            float3 wiReflect = reflect(-woMF, float3(0.0, 0.0, 1.0));
            sample.direction = toWorld(wiReflect, bf.tNb, bf.bNb, bf.nNb);
            sample.weight = applyCoatDeltaAbsorption(
                (solidExiting ? reflectionLayerScale : baseLayerScale) * (conditionalR * deltaScale),
                mat, sample.direction, cNs, solidExiting, false);
            sample.pdf = 1.0;
            sample.isDelta = true;
            sample.lobeAlpha = 0.0;
            sample.lobeType = 1u; // dielectric reflection branch (AOV glossy, not transmission)
            return sample;
        }

        if (thinWalled) {
            if (!isDeltaTransmission(mat)) {
                // Rough thin-wall transmission: Adobe's flipped GGX lobe. Reflection sampling
                // followed by an orthogonal mirror across the sheet keeps the direction
                // distribution and solid-angle PDF matched to the eval query above.
                const float3 m = sampleGGX_VNDF(woMF, transmissionAlphaX, transmissionAlphaY, randFloat2(seed));
                const float3 wiReflected = reflect(-woMF, m);
                if (wiReflected.z <= 0.0) {
                    return sample;
                }
                const float3 wiThin = float3(wiReflected.x, wiReflected.y, -wiReflected.z);
                sample.direction = normalize(toWorld(wiThin, bf.tNb, bf.bNb, bf.nNb));
                if (!all(isfinite(sample.direction))) {
                    return sample;
                }
                return resolveContinuousSample(mat, wo, sample, N, T, B, cN, cT, cB, exiting, importance, meshNormal, geoNormal);
            }

            // Smooth thin sheet: exact absorbing RGB coefficients were computed
            // above. Full glass carries T/(1-pR); fractional materials carry T
            // directly because the separate specular lobe owns reflection.
            const float3 wiThin = -woL;
            sample.direction = normalize(toWorld(wiThin, Ts, Bs, Ns));
            const float3 thinTransmission = glassMode
                ? smoothT / (1.0 - F) // reaching this branch proves 1-pR>0
                : smoothT;
            sample.weight = applyCoatDeltaAbsorption(
                (solidExiting ? transmissionLayerScale : baseLayerScale) * (thinTransmission * deltaScale),
                mat, sample.direction, cNs, solidExiting, true);
            sample.pdf = 1.0;
            sample.isDelta = true;
            sample.lobeAlpha = 0.0;
            return sample;
        }

        float dispScale = max(mat.transmissionParams.z, 0.0);
        if (dispScale > 0.0) {
            // Uniform RGB hero-channel selection. The direction is continuous even
            // when roughness is zero: eval/pdf average the same three channel laws,
            // and the generic resolver below returns f*cos/pdf instead of a delta.
            const uint ch = min(uint(randFloat(seed) * 3.0), 2u);
            const float etaC = openpbrDispersionEtaS(transmissionEtaS, mat, ch);
            const float etaCEff = exiting ? (1.0 / etaC) : etaC;
            const float etaRatioC = 1.0 / etaCEff;
            // Solid rough refraction uses unbounded Heitz VNDF (Cycles microfacet_ggx_sample_vndf)
            // paired with unbounded transmissionPdf — bounded VNDF's cap truncates refracted directions.
            float3 m = sampleGGX_VNDF_Unbounded(woMF, transmissionAlphaX, transmissionAlphaY, randFloat2(seed));
            wiLocal = refract(-woMF, m, etaRatioC);
            if (all(abs(wiLocal) < 1.0e-6.xxx)) {
                // Failed refraction remains a rejected continuous event; the separate
                // dielectric reflection lobe owns TIR.
                sample.weight = 0.0.xxx;
                sample.pdf = 0.0;
                sample.isDelta = false;
                return sample;
            }
            if (mat.transmissionParams.x > 1.0e-4) {
                float3 volSigmaT;
                float3 volAlbedo;
                transmissionVolumeCoeffs(mat.transmissionColorWeight.xyz, mat.transmissionScatter.xyz,
                                         mat.transmissionParams.x, volSigmaT, volAlbedo);
                sample.entersMedium = !exiting;
                sample.mediumSigmaT = volSigmaT;
                sample.mediumAlbedo = volAlbedo;
                sample.mediumG = clamp(mat.transmissionScatter.w, -0.95, 0.95);
                sample.mediumEta = etaC;
            } else {
                float3 sssSigmaT, sssAlbedo;
                float sssG;
                if (openpbrBulkSssEntryMedium(mat, exiting, sssSigmaT, sssAlbedo, sssG)) {
                    sample.entersMedium = true;
                    sample.mediumSigmaT = sssSigmaT;
                    sample.mediumAlbedo = sssAlbedo;
                    sample.mediumG = sssG;
                    sample.mediumEta = etaC;
                    sample.mediumBulkSss = true;
                }
            }
            sample.direction = normalize(toWorld(wiLocal, bf.tNb, bf.bNb, bf.nNb));
            if (!all(isfinite(sample.direction))) {
                sample.weight = 0.0.xxx;
                return sample;
            }
            return resolveContinuousSample(mat, wo, sample, N, T, B, cN, cT, cB, exiting, importance, meshNormal, geoNormal);
        } else

        // Smooth dielectric: perfect specular refraction is a delta BTDF. Use the
        // same effective base/coat roughness as eval/PDF; a rough coat must not
        // leave a raw-smooth base on this delta branch. computeAlpha floors roughness
        // floors roughness to alpha>=0.001, so routing roughness~0 glass through the
        // microfacet path spreads a sharp refraction into visible frost. Per OpenPBR/PBRT,
        // handle effectively-smooth roughness as an exact Snell-refraction delta lobe.
        if (isDeltaTransmission(mat)) {
            float etaRatioD = 1.0 / transmissionEta; // frames face wo; TIR-capable on exit
            float3 mD = float3(0.0, 0.0, woMF.z > 0.0 ? 1.0 : -1.0);
            float3 wiRefract = refract(-woMF, mD, etaRatioD);
            if (all(abs(wiRefract) < 1.0e-6.xxx)) {
                if (!glassMode) {
                    // Fractional materials already have a separate continuous dielectric
                    // reflection lobe. Reject failed transmission exactly as the rough branch
                    // does: returning reflection here would double-own TIR and mislabel a
                    // direction with continuous reflection density as a discrete event.
                    sample.weight = 0.0.xxx;
                    sample.pdf = 0.0;
                    sample.isDelta = false;
                    return sample;
                }
                // Full glass already selected reflection through its Fresnel split, whose
                // probability is one under TIR. Retain a delta fallback for numerical limits.
                // A TIR ray never crosses the interface, so no transmission tint applies.
                wiRefract = reflect(-woMF, mD);
                sample.direction = normalize(toWorld(wiRefract, bf.tNb, bf.bNb, bf.nNb));
                sample.weight = applyCoatDeltaAbsorption(
                    (solidExiting ? reflectionLayerScale : baseLayerScale) * deltaScale.xxx,
                    mat, sample.direction, cNs, solidExiting, false);
                sample.pdf = 1.0;
                sample.isDelta = true;
                sample.lobeAlpha = 0.0;
                sample.lobeType = 1u; // TIR reflection is a reflection event, not transmission
                return sample;
            }
            float smoothTransmission = glassMode ? 1.0 : (1.0 - F);
            float smoothTransport = transmissionTransportScale(transmissionEta, importance);
            // Non-tf branch preserves the exact original scalar product association bit-for-bit.
            const float3 transmissionFactorRGB = solidThinFilmDelta
                ? (glassMode
                    ? ((1.0.xxx - solidTfFresnel) / max(1.0 - solidTfProbR, 1.0e-6) * smoothTransport * deltaScale)
                    : ((1.0.xxx - solidTfFresnel) * smoothTransport * deltaScale))
                : float3(smoothTransmission * smoothTransport * deltaScale);
            sample.direction = normalize(toWorld(wiRefract, bf.tNb, bf.bNb, bf.nNb));
            sample.pdf = 1.0;
            sample.isDelta = true;
            sample.lobeAlpha = 0.0;
            // C5/G6: transmission_depth > 0 → the interior is a REAL medium per the spec
            // `dielectric_volume` VDF (σ_t = -ln(transmission_color)/depth,
            // σ_s = transmission_scatter/depth). The interface BTDF is untinted (white);
            // the walk's hero-wavelength estimator applies per-channel Beer-Lambert over the
            // ACTUAL path length — pure absorption (scatter=0 → albedo=0) runs as analog
            // absorption, still exactly unbiased. With depth == 0 there is no interior
            // volume: the BTDF is tinted by transmission_color per crossing (MaterialX
            // dielectric_bsdf tint). The old exp(-depth·(1-color))·color per-entry factor
            // double-counted the tint and ignored the traveled distance.
            if (mat.transmissionParams.x > 1.0e-4) {
                float3 volSigmaT;
                float3 volAlbedo;
                transmissionVolumeCoeffs(mat.transmissionColorWeight.xyz, mat.transmissionScatter.xyz,
                                         mat.transmissionParams.x, volSigmaT, volAlbedo);
                sample.weight = applyCoatDeltaAbsorption(
                    (solidExiting ? transmissionLayerScale : baseLayerScale) * transmissionFactorRGB,
                    mat, sample.direction, cNs, solidExiting, true);
                sample.entersMedium = !exiting;
                sample.mediumSigmaT = volSigmaT;
                sample.mediumAlbedo = volAlbedo;
                sample.mediumG = clamp(mat.transmissionScatter.w, -0.95, 0.95);
                sample.mediumEta = transmissionEtaS; // walk boundary handler expects the medium's IOR (>1)
                return sample;
            }
            {
                float3 sssSigmaT, sssAlbedo;
                float sssG;
                if (openpbrBulkSssEntryMedium(mat, exiting, sssSigmaT, sssAlbedo, sssG)) {
                    sample.entersMedium = true;
                    sample.mediumSigmaT = sssSigmaT;
                    sample.mediumAlbedo = sssAlbedo;
                    sample.mediumG = sssG;
                    sample.mediumEta = transmissionEtaS;
                    sample.mediumBulkSss = true;
                }
            }
            sample.weight = applyCoatDeltaAbsorption(
                (solidExiting ? transmissionLayerScale : baseLayerScale)
                    * saturate3(mat.transmissionColorWeight.xyz) * transmissionFactorRGB,
                mat, sample.direction, cNs, solidExiting, true);
            return sample;
        }

        float etaRatio = 1.0 / transmissionEta; // frames face wo; TIR-capable on exit
        // Solid rough refraction uses unbounded Heitz VNDF paired with unbounded transmissionPdf
        // (bounded half-vector cap would drop 0.1-3% of refracted lobe energy and mis-weight NEE MIS).
        float3 m = sampleGGX_VNDF_Unbounded(woMF, transmissionAlphaX, transmissionAlphaY, randFloat2(seed));
        wiLocal = refract(-woMF, m, etaRatio);
        tOut = bf.tNb; bOut = bf.bNb; nOut = bf.nNb;
        if (all(abs(wiLocal) < 1.0e-6.xxx)) {
            // Reject failed rough refraction. The ordinary continuous reflection lobe owns
            // TIR; reflecting here would require its transmission-branch PDF in the MIS
            // mixture and must never be mislabeled as a delta event (Adobe Eclair/PBRT).
            sample.weight = 0.0.xxx;
            sample.pdf = 0.0;
            sample.isDelta = false;
            return sample;
        }
        if (mat.transmissionParams.x > 1.0e-4) {
            // C5: a rough refraction crossing into a depth>0 interior enters the same
            // `dielectric_volume` VDF medium as the smooth path; the microfacet BTDF used for
            // the generic weight below is untinted there (evalTransmissionMicrofacet, white at
            // depth>0), so the color comes exclusively from the walk's Beer-Lambert transport.
            // (Interior boundary exits then use the walk's smooth Fresnel/TIR convention.)
            float3 volSigmaT;
            float3 volAlbedo;
            transmissionVolumeCoeffs(mat.transmissionColorWeight.xyz, mat.transmissionScatter.xyz,
                                     mat.transmissionParams.x, volSigmaT, volAlbedo);
            sample.entersMedium = !exiting;
            sample.mediumSigmaT = volSigmaT;
            sample.mediumAlbedo = volAlbedo;
            sample.mediumG = clamp(mat.transmissionScatter.w, -0.95, 0.95);
            sample.mediumEta = transmissionEtaS; // walk boundary handler expects the medium's IOR (>1)
        } else {
            float3 sssSigmaT, sssAlbedo;
            float sssG;
            if (openpbrBulkSssEntryMedium(mat, exiting, sssSigmaT, sssAlbedo, sssG)) {
                sample.entersMedium = true;
                sample.mediumSigmaT = sssSigmaT;
                sample.mediumAlbedo = sssAlbedo;
                sample.mediumG = sssG;
                sample.mediumEta = transmissionEtaS;
                sample.mediumBulkSss = true;
            }
        }
    }

    if (!haveCoatDir) {
        sample.direction = normalize(toWorld(wiLocal, tOut, bOut, nOut));
    }
    if (!all(isfinite(sample.direction))) {
        sample.weight = 0.0.xxx;
        sample.pdf = 0.0;
        return sample;
    }
    // A coat sampled in a tilted coat frame may land in the base back hemisphere,
    // where NEE (which rejects dot(wi,N)<=0) cannot match it — reject for MIS consistency.
    if (haveCoatDir && dot(sample.direction, Ns) <= 0.0) {
        sample.weight = 0.0.xxx;
        return sample;
    }
    // Generic non-delta refraction and the rough thin-wall early return share this resolution.
    // Medium-entry tint/Beer-Lambert ownership remains in evalBSDF and the walk, respectively.
    return resolveContinuousSample(mat, wo, sample, N, T, B, cN, cT, cB, exiting, importance, meshNormal, geoNormal);
}

/// Light-path / photon continuation: identical lobe selection and RNG stream, with inverse
// (importance) transport through refractive interfaces instead of camera-radiance transport.
BSDFSample sampleBSDFImportance(GpuMaterial mat, float3 wo, float3 N, float3 T, float3 B,
    float3 cN, float3 cT, float3 cB, bool exiting, inout RngState seed,
    float3 meshNormal = 0.0.xxx, float3 geoNormal = 0.0.xxx) {
    return sampleBSDF(mat, wo, N, T, B, cN, cT, cB, exiting, seed, true, meshNormal, geoNormal);
}
