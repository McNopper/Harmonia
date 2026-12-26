import common;
import math;

struct BSDFSample {
    float3 direction;
    float3 weight;
    float  pdf; // continuous density; delta branches use a legacy sentinel, not a full event PMF
    bool   isDelta;
    // Gap B (Theia/PLAN ae00516): linear roughness of the lobe ACTUALLY SAMPLED
    // at this vertex, for the paper's lobe-specific connectability
    // min(a_{k-1}, a_k) >= a_min - ReSTIR PT Enhanced 2.3: "with alpha from the
    // path's sampled lobes"; Foundations of ReSTIR 7.6: "we examine the roughness
    // of just the selected lobe". diffuse/subsurface/sheen -> 1.0 (rougher than
    // the per-lobe GGX 0.2 threshold); delta/mirror interfaces -> 0.0 (Enhanced:
    // delta/mirror bounces have zero footprint); GGX/conductor/coat/rough
    // transmission -> that lobe's own linear roughness. sampleBSDF defaults it to
    // the material proxy, so any path that does not set it keeps today's behaviour.
    float  lobeAlpha;
    /// Explicit identity of the SAMPLED lobe for the light-path AOV (independent of `lobeAlpha`,
    /// which is ReSTIR's hybrid roughness proxy and conflates roughness with lobe kind):
    /// 0 = diffuse/subsurface, 1 = glossy reflection (specular/metal/coat/fuzz and dielectric
    /// lobe's reflection events), 2 = transmission refraction (+ diffuse transmission).
    uint   lobeType;
    // Step 3 (bulk subsurface random walk): set when this sample refracts INTO a bulk
    // subsurface medium instead of continuing as an ordinary surface bounce. The renderer's
    // path integrator hands off to its own volumetric random-walk loop when `entersMedium`
    // is true, using the accompanying medium parameters. Harmless/unused for renderers that
    // don't implement the walk yet (defaults to false/0).
    bool   entersMedium;
    float3 mediumSigmaT; ///< G5/G6: per-channel extinction coefficient, 1/mean-free-path (RGB)
    float3 mediumAlbedo; ///< per-channel single-scatter albedo (≈ subsurface_color / scatter)
    float  mediumG;      ///< Henyey-Greenstein anisotropy (subsurface_scatter_anisotropy)
    float  mediumEta;    ///< relative IOR of the medium's dielectric boundary (specular_ior)
    /// True when `entersMedium` is a BULK SUBSURFACE walk (the lobe-1 substrate entry); false
    /// for a transmission-scatter volume. Only the bulk walk's exit point is Cycles'
    /// white-diffuse vertex (subsurface_shader_data_setup), so the classification must travel
    /// WITH the walk. Re-deriving it at the exit from the untextured material loses every
    /// material whose subsurface_weight exists only as a texture (host scalar 0): measured on
    /// the crumpledPaper probe, the exit vertex then never collected the analytic light
    /// (median 0.44x of the scalar-weight control).
    bool   mediumBulkSss;
};

static const float kBsdfGrazingCosine = 1.0e-5;
/// Cycles f93/fd544 `CLOSURE_EPS` (kernel/constants.h:28), used for both OpenPBR base and coat IOR
/// (kernel/closure/openpbr_util.h:132 and :178 in fd544; the same semantics in f93).
static const float kClosureIorEpsilon = 1.0e-5;
float openpbrClosureIor(float ior) { return max(ior, kClosureIorEpsilon); }

/// Cycles f93 `alpha_is_almost_specular` (kernel/closure/bsdf_microfacet.h:899-902): a microfacet
/// closure whose alpha_x*alpha_y is at most 2e-10 has no continuous evaluation
/// (`bsdf_microfacet_eval_flag`, :905-908) and is sampled as a delta (:1025-1033). This is the ONE
/// singularity rule of the dielectric transmission lobe; eval, pdf and sample read it through
/// `isDeltaTransmission`, and the full-glass Fresnel split exists exactly when it holds.
static const float kAlmostSpecularAlphaProduct = 2.0e-10;
/// Cycles f93 samples refraction through an index-matched interface as a delta event
/// (bsdf_microfacet.h:1089, `fabsf(m_eta - 1.0f) < 1e-4f`).
static const float kIndexMatchedIorEpsilon = 1.0e-4;

bool alphaIsAlmostSpecular(float alphaX, float alphaY) {
    return alphaX * alphaY <= kAlmostSpecularAlphaProduct;
}

/// G4: official OpenPBR 1.1.2 specification, Roughening equation (local spec lines
/// 1031-1037), and v1.1.2/reference/open_pbr_surface.mtlx `effective_specular_roughness`.
float openpbrEffectiveSpecularRoughness(float specularRoughness, float coatRoughness, float coatWeight)
{
    float combined = pow(min(1.0, 2.0 * pow(coatRoughness, 4.0) + pow(specularRoughness, 4.0)), 0.25);
    return lerp(specularRoughness, combined, saturate(coatWeight));
}

/// Absolute interior IOR for one uniformly selected RGB hero channel. The
/// existing linearized Abbe spread is unchanged; eval/PDF/sample all share it.
float openpbrDispersionEtaS(float baseEtaS, GpuMaterial mat, uint channel) {
    // IOR 1 is an index-matched absent interface, not a material to disperse.
    // Preserve the exact OpenPBR specular_weight=0 limit; the numerical floor
    // below must never recreate Fresnel reflection or non-unit transport.
    if (baseEtaS == 1.0) {
        return 1.0;
    }
    const float spread = (baseEtaS - 1.0) * max(mat.transmissionParams.z, 0.0) /
                         max(mat.transmissionParams.w, 1.0);
    return max(baseEtaS + spread * (float(channel) - 1.0), 1.001);
}

/// Total two-interface reflection of an infinitesimally thin dielectric sheet, including
/// the complete internal-reflection ladder. With equal exterior media and no absorption,
/// Rwindow = F + (1-F)²F/(1-F²) = 2F/(1+F). Adobe openpbr_thin_wall_fresnel uses the same
/// closed form; Twindow = 1-Rwindow = (1-F)/(1+F).
float openpbrThinWallReflectance(float eta, float cosTheta)
{
    const float F = fresnelDielectric(abs(cosTheta), eta);
    return 2.0 * F / max(1.0 + F, 1.0e-6);
}

float openpbrThinWallTransmittance(float eta, float cosTheta)
{
    return 1.0 - openpbrThinWallReflectance(eta, cosTheta);
}

/// Exact smooth absorbing-sheet ladder (Cycles f93 bsdf_microfacet.h:1502-1513). c is
/// single-pass absorption (already angle-adjusted). The reference copies the back-side
/// coefficients BEFORE tinting the front (`back = front` :1502, then
/// `front.reflectance *= tint.reflectance` :1505-1507): the specular_color tint applies
/// to the INITIAL reflection only - the spec's "specular_color tints the initial
/// reflection from above" semantics - while the interface transmittances (1-F) and the
/// internal-bounce reflectance stay physical (untinted):
///   t' = c(1-F)^2/(1-(F c)^2),  r' = F*tint + t'*F*c   (:1509-1513)
/// The 2026-12-18 A2 revision used a SYMMETRIC tinted ladder (Fs=F*tint in the front,
/// back and denominator) which conserves by construction but diverges from both the
/// reference and the spec for every specular_color != 1; the no-hacks audit (2026-12-18,
/// finding D1) caught the false :1509-1513 citation and this is the reference-faithful
/// correction. c=1,tint=1 reduces to Rwindow/Twindow; c=0 gives front reflection F*tint.
void openpbrSmoothThinWallCoefficients(float eta, float cosTheta, float3 absorption, float3 tint,
    out float3 reflectance, out float3 transmittance)
{
    const float F = fresnelDielectric(abs(cosTheta), eta);
    const float3 backR = F.xxx;
    const float3 frontR = F * saturate3(tint);
    const float3 c = saturate3(absorption);
    const float3 denominator = max(1.0.xxx - (backR * c) * (backR * c), 1.0e-6.xxx);
    transmittance = c * ((1.0 - F) * (1.0 - F)) / denominator;
    reflectance = frontR + transmittance * backR * c;
}

/// transmission_color is the sheet's normal-incidence absorption. Apply Beer-Lambert over
/// the angle-dependent internal path, with transmission_depth ignored in thin-wall mode.
/// This follows Adobe openpbr_compute_final_transmission_tint and OpenPBR §thin-wall dielectric.
float3 openpbrThinWallTransmissionTint(float3 color, float cosTheta, float refractionEta)
{
    const float cosI = saturate(abs(cosTheta));
    const float eta = max(abs(refractionEta), 1.0e-4);
    const float sin2I = max(1.0 - cosI * cosI, 0.0);
    const float sin2T = sin2I / (eta * eta);
    if (sin2T >= 1.0) {
        return 0.0.xxx;
    }
    const float relativePath = rsqrt(max(1.0 - sin2T, 1.0e-6));
    return pow(saturate3(color), relativePath.xxx);
}

float3 saturate3(float3 v)
{
    return clamp(v, 0.0.xxx, 1.0.xxx);
}

float luminance(float3 c)
{
    return dot(c, kRec2020Luma);
}

float3 toLocal(float3 v, float3 T, float3 B, float3 N)
{
    return float3(dot(v, T), dot(v, B), dot(v, N));
}

// ── Step 3: bulk subsurface — shared volumetric random-walk primitives ──────────────────
// OpenPBR 1.1.2 models subsurface as light entering through the SAME dielectric interface as
// specular/transmission, undergoing multiple scattering in a homogeneous medium, then exiting.
// These are the shared "volume primitives" (per-channel extinction mapping + phase-function
// sampling) used by the chromatic (hero-wavelength) volumetric random walk (G5/G6). The same
// primitives serve bulk subsurface AND transmission_scatter media (the spec `anisotropic_vdf`).

/// G5: per-channel extinction σ_t.rgb = 1/(subsurface_radius · subsurface_radius_scale.rgb) for
/// the bulk subsurface medium — chromatic mean free paths (skin reddening at silhouettes, etc.).
float3 sssExtinction(float radius, float3 radiusScale)
{
    float3 mfp = max(radius, 1.0e-4) * max(saturate3(radiusScale), 1.0e-4.xxx);
    return 1.0.xxx / max(mfp, 1.0e-4.xxx);
}

/// Convert observed multiple-scattering subsurface_color C to the medium's
/// single-scattering albedo alpha using the van de Hulst inversion, matching Cycles f93
/// (kernel/integrator/subsurface_random_walk.h) as the designated raw-parity target:
///   s    = 4.20863 C - sqrt(9.59217 + 41.6808 C + 17.7126 C²) + 4.09712
///   alpha = (1 - s²) / (1 - g s²)
/// OpenPBR permits implementation-specific inversion approximations; the prior
/// Hyperion/Arnold mapping (Portsmouth/Kutz/Hill eq. 48/50) is a different permitted
/// approximation and is retained only for historical controls. Thin-walled SSS never calls it.
float3 sssSingleScatterAlbedo(float3 color, float anisotropy)
{
    float3 C = saturate3(color);
    float3 s = 4.20863 * C - sqrt(9.59217 + 41.6808 * C + 17.7126 * C * C) + 4.09712;
    float3 s_sq = s * s;
    return saturate3((1.0.xxx - s_sq) / max(1.0.xxx - anisotropy * s_sq, 1.0e-4.xxx));
}

/// G6: per-channel absorption/scattering coefficients for the transmission volume, per the spec
/// `dielectric_volume` VDF: σ_t = -ln(transmission_color)/transmission_depth (extinction);
/// σ_s = transmission_scatter/transmission_depth (scattering). Spec §translucent-base:
/// μ_a = μ_t − μ_s; if any μ_a component is negative, shift μ_a by enough gray to make all
/// components non-negative (chromaticity-preserving uniform shift — the reference graph's
/// behaviour), then σ_t' = μ_a' + μ_s. Returns σ_t in `sigmaT` and the per-channel
/// single-scatter albedo (σ_s/σ_t) in `albedo`. Caller gates on transmission_depth>0.
void transmissionVolumeCoeffs(float3 transmissionColor, float3 transmissionScatter, float depth,
                              out float3 sigmaT, out float3 albedo)
{
    float d = max(depth, 1.0e-4);
    float3 extinction = -log(max(saturate3(transmissionColor), 1.0e-4.xxx)) / d; // absorption+scatter
    float3 scattering = max(saturate3(transmissionScatter), 0.0.xxx) / d;
    float3 muA = extinction - scattering;
    float grayShift = max(0.0, -min(min(muA.x, muA.y), muA.z)); // spec gray-shift of negative μ_a
    sigmaT = extinction + grayShift.xxx;
    albedo = saturate3(scattering / max(sigmaT, 1.0e-4.xxx));
}

/// Henyey-Greenstein phase-function importance sample. `wi` is the ray's current travel
/// direction (pointing INTO the scatter point); returns a new travel direction distributed
/// per HG(cosTheta, g) relative to `wi` continuing forward. g=0 → isotropic (uniform sphere);
/// g>0 → forward-scattering; g<0 → back-scattering. Mean cosine of the returned distribution
/// equals `g` by construction — this is what OpenPBR's subsurface_scatter_anisotropy controls.
/// Ref: Henyey & Greenstein 1941; PBR Book 4e §11.3.2 "The Henyey-Greenstein Phase Function".
float3 sampleHenyeyGreenstein(float3 wi, float g, float2 xi)
{
    float cosTheta;
    if (abs(g) < 1.0e-3) {
        cosTheta = 1.0 - 2.0 * xi.x;
    } else {
        float sqrTerm = (1.0 - g * g) / (1.0 + g - 2.0 * g * xi.x);
        cosTheta = -(1.0 + g * g - sqrTerm * sqrTerm) / (2.0 * g);
    }
    float sinTheta = safeSqrt(1.0 - cosTheta * cosTheta);
    float phi = 2.0 * kPi * xi.y;
    float3x3 basis = buildTBN(wi);
    // Z-component is negated: the (1+g²-2g·xi)-form solves for cosTheta measured against the
    // REVERSED travel direction (standard phase-function convention); negating gives the mean
    // cosine relative to the FORWARD continuation direction, matching g's intended sign
    // (g>0 → new direction biased toward continuing forward along `wi`).
    float3 localDir = float3(sinTheta * cos(phi), sinTheta * sin(phi), -cosTheta);
    return normalize(basis[0] * localDir.x + basis[1] * localDir.y + wi * localDir.z);
}

/// Evaluate the same Henyey-Greenstein phase density returned by sampleHenyeyGreenstein.
/// cosTheta is measured against the FORWARD incident travel direction; g=0 is 1/(4π).
float evalHenyeyGreenstein(float cosTheta, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1.0e-8);
    return (1.0 - g2) / (4.0 * kPi * denom * safeSqrt(denom));
}

float3 toWorld(float3 v, float3 T, float3 B, float3 N)
{
    return T * v.x + B * v.y + N * v.z;
}

void orientFrame(float3 wo, float3 N, float3 T, float3 B, out float3 Ns, out float3 Ts, out float3 Bs)
{
    if (dot(wo, N) >= 0.0) {
        Ns = N;
        Ts = T;
        Bs = B;
    } else {
        Ns = -N;
        Ts = -T;
        Bs = B;
    }
}

float sqrLength(float3 v)
{
    return dot(v, v);
}

float3 iorToF0(float eta)
{
    float x = (eta - 1.0) / max(eta + 1.0, 1.0e-4);
    return (x * x).xxx;
}

void computeAlpha(float roughness, float anisotropy, out float alphaX, out float alphaY)
{
    float r = max(roughness, 0.02);
    float a = clamp(anisotropy, 0.0, 0.98);
    alphaX = r * r * sqrt(2.0 / (1.0 + sqr(1.0 - a)));
    alphaY = (1.0 - a) * alphaX;
    alphaX = max(alphaX, 0.001);
    alphaY = max(alphaY, 0.001);
}

// ── OpenPBR 1.1.2 layer algebra (spec nodegraph, open_pbr_surface.mtlx) ──────────────────
// Exact ports of the scalar coupling formulas the MaterialX nodegraph applies between layers,
// replacing earlier approximations. See files/openpbr-1.1.1-gap-audit.md (G1-G4,G7).

/// Official graph's unmodulated, coat-aware relative base IOR (`eta_s`), including its
/// coat-TIR inversion. This is the eta_s used by the spec's unmodulated_fresnel equation.
float openpbrCoatAwareBaseIor(float specularIor, float coatIor, float coatWeight)
{
    specularIor = openpbrClosureIor(specularIor);
    coatIor = openpbrClosureIor(coatIor);
    float ratio = specularIor / coatIor;
    if (ratio < 1.0) {
        ratio = coatIor / specularIor;
    }
    return lerp(specularIor, ratio, saturate(coatWeight));
}

/// G3: the dielectric base F0/eta modulated by specular_weight, and — when a coat is present —
/// seen through the coat's relative IOR. Spec: eta_s = mix(specular_ior, specular_ior/coat_ior
/// [TIR-safe inverted], coat_weight); F0 = ((eta_s-1)/(eta_s+1))²; scaled_F0 = specular_weight·F0;
/// then re-derive the modulated eta from the (sign-preserving) sqrt of scaled F0.
/// Cycles f93/fd544 `openpbr_modulate_ior` calls `ior_from_F0`: sqrt(clamp(F0,0,0.99)) and a direct
/// quotient (openpbr_util.h:161-169; bsdf_util.h:289-297). The former 0.99999/1e-4 denominator
/// pair was neither the reference clamp nor an identity at high F0.
/// Returns the effective relative IOR.
float openpbrModulatedEta(float specularIor, float specularWeight, float coatIor, float coatWeight)
{
    float etaS = openpbrCoatAwareBaseIor(specularIor, coatIor, coatWeight);
    float f0sqrt = (etaS - 1.0) / (etaS + 1.0);
    float f0 = f0sqrt * f0sqrt;
    float eps = sqrt(clamp(max(specularWeight, 0.0) * f0, 0.0, 0.99));
    float modulated = (1.0 + eps) / (1.0 - eps);
    return etaS < 1.0 ? 1.0 / modulated : modulated;
}

/// The dielectric closure's IOR: `specular.ior` after the reference's openpbr_specular (OpenPBR
/// Eq. 60/74 coat-TIR-safe ratio via lerp, Eq. 25/26 weight modulation - openpbr_util.h:171-196).
/// The reference uses this ONE value for both the reflection closure (`bsdf->ior = specular.ior`,
/// fd544 svm/closure.h:674) and the solid transmission closure (`glass_ior = backfacing ?
/// 1.0f/specular.ior : specular.ior`, :630/637) as well as the thin-glass closure (:619).
float openpbrClosureEta(GpuMaterial mat) {
    return openpbrModulatedEta(openpbrClosureIor(mat.specularRoughAnisoIor.z),
        max(mat.specularColorWeight.w, 0.0), openpbrClosureIor(mat.coatRoughAnisoIorDark.z),
        saturate(mat.coatColorWeight.w));
}

/// The thin-glass closure's index (openpbrClosureEta - the reference hands `specular.ior` to
/// `bsdf_thin_glass_setup`, fd544 svm/closure.h:619). A thin sheet never inverts it on its back
/// side: `backfacing = (SR_BACKFACING) && !thin_wall` (svm/closure.h:552).
float openpbrThinGlassIor(GpuMaterial mat) {
    return openpbrClosureEta(mat);
}

/// The thin sheet's base alpha: RAW sqr(specular_roughness), not coat-roughened. The reference
/// hands `sqr(specular.roughness)` to `bsdf_thin_glass_setup` (svm/closure.h:624), which stores
/// it on the reflection closure (bsdf_microfacet.h:1530) as well as the transmission closure
/// (:1575); the coat roughening of Eq. 73 (`openpbr_specular_roughness`, svm/closure.h:563) feeds
/// the base of a SOLID only - the thin-wall branch at :615-629 bypasses it.
float openpbrThinGlassAlpha(float roughness) {
    return max(sqr(roughness), 1.0e-8);
}

/// Kulla-Conty remap of a thin sheet's alpha for its transmission lobe ("Roughen the transmission
/// lobe since it undergoes two refraction events"): Cycles f93 `bsdf_thin_glass_transmission_alpha`,
/// kernel/closure/bsdf_microfacet.h:1544-1547 (Kulla & Conty 2017 p.40; its "3.7" is 1.7*2 = 3.4).
float openpbrThinGlassTransmissionAlpha(float alpha, float eta) {
    return saturate(alpha * 3.4 * (eta - 1.0) * sqr(eta - 0.5) / (sqr(eta) * eta));
}

/// Singularity of the dielectric TRANSMISSION lobe, by the reference's own criterion. Discrete
/// events are the exact-Snell solid interface and the straight-through thin sheet; every other
/// transmission is a continuous GGX lobe (OpenPBR 1.1.2 §thin-wall dielectric).
///  - A dispersive solid keeps its continuous per-channel lobe (three index channels are no single
///    delta event), as before.
///  - Thin-walled: the thin-glass transmission closure's alpha is the remapped raw base alpha
///    (svm/closure.h:616-628 -> `bsdf_thin_glass_transmission_setup`, bsdf_microfacet.h:1575); it is
///    discrete iff alpha_t^2 <= 2e-10 (`alpha_is_almost_specular(transmission_alpha,
///    transmission_alpha)`, :1558-1560 and :1606-1619: a camera ray takes `wo = -wi` as a singular
///    event, every other ray a transparent closure).
///  - Solid: the ordinary microfacet pair, coat-roughened (openpbr_util.h:207-212, OpenPBR Eq. 73)
///    and anisotropic (`openpbr_anisotropic_roughness`, bsdf_microfacet.h:1658-1673); discrete iff
///    alpha_x*alpha_y <= 2e-10 (:1025) or the refraction is index-matched, |eta - 1| < 1e-4 (:1089).
///    eta is the closure's ior as the reference hands it over: `specular.ior` AFTER
///    `openpbr_specular` mixed it with the TIR-safe coat ratio (OpenPBR Eq. 74) and modulated it
///    by specular_weight (Eq. 25/26), openpbr_util.h:184-196 - `openpbrModulatedEta`. A coat of
///    the base's own IOR at full weight is therefore an index-matched solid.
///    The anisotropic mapping is skipped for an almost-specular base (:1664) and clamps an applied
///    pair to alpha >= 1.5e-5 (:1669), so the isotropic product alpha^2 decides either way.
bool isDeltaTransmission(GpuMaterial mat) {
    const bool thinWalled = mat.opacityFlagsPad.w > 0.5;
    if (!thinWalled && mat.transmissionParams.z > 0.0) {
        return false;
    }
    const float coatWeight = saturate(mat.coatColorWeight.w);
    if (thinWalled) {
        const float alphaT = openpbrThinGlassTransmissionAlpha(
            openpbrThinGlassAlpha(saturate(mat.specularRoughAnisoIor.x)), openpbrThinGlassIor(mat));
        return alphaIsAlmostSpecular(alphaT, alphaT);
    }
    const float roughness = openpbrEffectiveSpecularRoughness(
        saturate(mat.specularRoughAnisoIor.x), saturate(mat.coatRoughAnisoIorDark.x), coatWeight);
    const float alpha = sqr(roughness);
    const float eta = openpbrClosureEta(mat);
    return alphaIsAlmostSpecular(alpha, alpha) || abs(eta - 1.0) < kIndexMatchedIorEpsilon;
}

/// Estimate the normal-incidence albedo of the entire base beneath the coat. This is kept
/// identical in eval and sampling; the OpenPBR 1.1.2 coat-darkening section defines E_b as
/// the mix of the component slabs, not simply base_color regardless of transmission.
float3 openpbrBaseAlbedoEstimate(GpuMaterial mat)
{
    float3 baseColor = saturate3(mat.baseColorWeight.xyz);
    float3 Emetal = baseColor * saturate(mat.specularColorWeight.w);
    // Spec lines 658-671 define the bare opaque glossy-diffuse normal albedo as
    // E_glossy + (1-E_glossy)*base_color. Use the modulated, coat-relative dielectric IOR:
    // specular_weight is therefore applied exactly once through F0, and specular_color tints
    // only the glossy interface contribution. Cycles clean-room commit
    // 1db8da84a861fa12b27fb9449eb7418ab82e2f60 independently implements the same redistribution.
    const float dielectricEta = openpbrModulatedEta(openpbrClosureIor(mat.specularRoughAnisoIor.z),
        max(mat.specularColorWeight.w, 0.0), openpbrClosureIor(mat.coatRoughAnisoIorDark.z),
        saturate(mat.coatColorWeight.w));
    const float3 F0 = iorToF0(dielectricEta);
    const float3 Eglossy = F0 * saturate3(mat.specularColorWeight.xyz);
    const float3 EglossyDiffuse = Eglossy + (1.0.xxx - Eglossy) * baseColor;
    float3 EopaqueDielectric = lerp(EglossyDiffuse, saturate3(mat.subsurfaceColorWeight.xyz), saturate(mat.subsurfaceColorWeight.w));
    // Cycles-compatible entire-base estimate: the translucent slab's albedo is
    // E_glossy + (1-F0)*transmission_color, so transmission_color owns its absorption.
    const float3 Etranslucent = Eglossy + (1.0.xxx - F0) * saturate3(mat.transmissionColorWeight.xyz);
    float3 Edielectric = lerp(EopaqueDielectric, Etranslucent, saturate(mat.transmissionColorWeight.w));
    return lerp(Edielectric, Emetal, saturate(mat.baseMetalnessDiffRough.x));
}

/// The specification's printed analytical approximation for hemispherical Fresnel
/// albedo EF (local OpenPBR 1.1.2 spec lines 1681-1689), including its eta<1 symmetry.
/// This deliberately is not Adobe openpbr-bsdf's different polynomial average.
float openpbrSpecAverageFresnelAboveOne(float eta)
{
    return log((10893.0 * eta - 1438.2) / (-774.4 * sqr(eta) + 10212.0 * eta + 1.0));
}

float openpbrSpecAverageFresnel(float eta)
{
    return eta < 1.0
        ? 1.0 - sqr(eta) * (1.0 - openpbrSpecAverageFresnelAboveOne(1.0 / eta))
        : openpbrSpecAverageFresnelAboveOne(eta);
}

struct OpenPbrCoatDarkening {
    float3 Ebase;
    float3 value;
    float EF;
    float Ks;
    float Kr;
    float K;
    float rd;
    float rb;
};

/// Darkening equation kernel with a separately computed effective base roughness.
/// Official OpenPBR 1.1.2 lines 975-1009: directional Ks=F(wo,eta_c), Kr from EF,
/// K=lerp(Ks,Kr,rb), Delta=(1-K)/(1-Eb*K), then coat weight/darkening modulation.
OpenPbrCoatDarkening openpbrEvaluateCoatDarkening(float3 Ebase, float coatIor, float cosTheta, float rb)
{
    OpenPbrCoatDarkening result;
    result.Ebase = Ebase;
    result.EF = openpbrSpecAverageFresnel(coatIor);
    result.Ks = fresnelDielectric(cosTheta, coatIor);
    result.Kr = 1.0 - (1.0 - result.EF) / sqr(coatIor);
    result.K = lerp(result.Ks, result.Kr, rb);
    result.rd = rb;
    result.rb = rb;
    const float3 delta = (1.0 - result.K).xxx / (1.0.xxx - Ebase * result.K);
    // This kernel is also the endpoint oracle; the material wrapper applies presence below.
    result.value = delta;
    return result;
}

/// Material-level spec chain. Fs is the UNMODULATED normal-incidence Fresnel factor of
/// the official graph's coat-aware eta_s (spec lines 502-509), not an average Fresnel.
/// rd/rm/rb follow lines 995-1003 exactly; Ebase remains the separately tested component-
/// slab estimate above (line 1011). Adobe's adjusted roughness and component-specularity
/// weighting are intentionally not used.
OpenPbrCoatDarkening openpbrCoatDarkening(GpuMaterial mat, float coatIor, float cosTheta)
{
    // Cycles openpbr_util.h:236-245 returns before evaluating K when either presence is zero.
    // Besides being the exact absent-layer limit, this prevents 0 * non-finite arithmetic at the
    // reference's legitimate CLOSURE_EPS IOR sanitization limit.
    if (saturate(mat.coatColorWeight.w) <= 0.0 || saturate(mat.coatRoughAnisoIorDark.w) <= 0.0) {
        OpenPbrCoatDarkening inactive;
        inactive.Ebase = openpbrBaseAlbedoEstimate(mat);
        inactive.value = 1.0.xxx;
        inactive.EF = inactive.Ks = inactive.Kr = inactive.K = inactive.rd = inactive.rb = 0.0;
        return inactive;
    }
    const uint flags = (uint)mat.opacityFlagsPad.y;
    const float metalness = flags == 1u ? 1.0 : saturate(mat.baseMetalnessDiffRough.x);
    const float specularRoughness = saturate(mat.specularRoughAnisoIor.x);
    const float specularWeight = max(mat.specularColorWeight.w, 0.0);
    const float relativeBaseIor = openpbrCoatAwareBaseIor(
        openpbrClosureIor(mat.specularRoughAnisoIor.z), coatIor, saturate(mat.coatColorWeight.w));
    const float f0sqrt = (1.0 - relativeBaseIor) / (1.0 + relativeBaseIor);
    const float Fs = sqr(f0sqrt);
    const float rd = lerp(1.0, specularRoughness, clamp(specularWeight * Fs, 0.0, 1.0));
    const float rb = lerp(rd, specularRoughness, metalness);
    OpenPbrCoatDarkening result = openpbrEvaluateCoatDarkening(
        openpbrBaseAlbedoEstimate(mat), coatIor, cosTheta, rb);
    result.rd = rd;
    result.value = lerp(1.0.xxx, result.value,
        saturate(mat.coatColorWeight.w) * saturate(mat.coatRoughAnisoIorDark.w));
    return result;
}

/// Passage exponent evaluator for a cosine already measured in the transmitted medium.
/// Callers derive that cosine from the raw exterior/transmitted direction exactly once.
float3 openpbrCoatTransmittedPassageColorMultiplier(float3 coatColor, float coatWeight, float muTransmitted)
{
    if (muTransmitted < 0.0) {
        return 1.0.xxx;
    }
    const float3 effectiveColor = lerp(1.0.xxx, saturate3(coatColor), saturate(coatWeight));
    const float3 transmissionAtNormal = sqrt(effectiveColor);
    return pow(transmissionAtNormal, (1.0 / max(muTransmitted, 1.0e-6)).xxx);
}

/// One passage through an absorbing coat. Official OpenPBR 1.1.2 lines 1014-1024:
/// Tcoat²=coat_color, so Tcoat=sqrt(coat_color), and a refracted path contributes
/// exponent 1/mu_t. Nonpositive cosines do not make an exterior-coat passage.
float3 openpbrCoatPassageColorMultiplier(float3 coatColor, float coatWeight, float coatIor, float cosTheta)
{
    if (coatWeight <= 0.0) {
        return 1.0.xxx;
    }
    if (cosTheta <= 0.0) {
        return 1.0.xxx;
    }
    const float muTransmitted = sqrt(max(0.0, 1.0 - (1.0 - sqr(cosTheta)) / sqr(coatIor)));
    return openpbrCoatTransmittedPassageColorMultiplier(coatColor, coatWeight, muTransmitted);
}

/// Spec view-dependent absorption for the input and output passages. The official
/// reference graph's simple coat_color mix is a normal-incidence simplification.
float3 openpbrCoatColorAttenuation(
    float3 coatColor, float coatWeight, float coatIor, float cosInput, float cosOutput)
{
    return openpbrCoatPassageColorMultiplier(coatColor, coatWeight, coatIor, cosInput)
         * openpbrCoatPassageColorMultiplier(coatColor, coatWeight, coatIor, cosOutput);
}

// ─── OpenPBR 1.1.2 thin-film iridescence — faithful MaterialX mx_fresnel_airy port ───
// Spec model for the OpenPBR `thin_film` lobe (Belcour & Barla 2017), ported 1:1 from
// MaterialX `mx_fresnel_airy`: a full s/p-polarized Airy summation with the spectral
// Gaussian sensitivity, supporting BOTH a Schlick (F0/F82) dielectric base AND a
// CONDUCTOR base with complex IOR (n,k). The metal lobe uses the true conductor phase
// (mx_fresnel_conductor_phase_polarized); a real-IOR approximation cannot reproduce the
// vivid anodized-metal colour shift, so (n,k) is recovered from the artist-friendly
// (reflectivity, edge-tint) parameters via Gulbrandsen 2014 (`mx_artistic_ior`).
// Refs: Belcour & Barla, ACM TOG 2017; OpenPBR Surface v1.1.2 §thin_film;
//       MaterialX libraries/pbrlib/genglsl/lib/mx_microfacet_specular.glsl.

/// Generalized-Schlick conductor Fresnel with F82-tint (OpenPBR Surface spec).
///   F0  = reflectance at normal incidence (base_color for metals)
///   F82 = tint at the 82° grazing peak  (specular_color)
/// Declared here so the thin-film Schlick base below can reuse it.
///
/// Grazing limit (C1): plain Schlick pins F90 = 1, which leaves a phantom grazing-white
/// sheet as F0 → 0. The spec has no such lobe: specular_weight modulates the dielectric
/// eta toward 1 (openpbrModulatedEta), and the EXACT Fresnel of an eta→1 interface loses
/// its energy at ALL angles (the grazing spike narrows to measure zero). Emulate that
/// limit in Schlick space with the standard F90 fade F90 = saturate(50·F0) (Lagarde &
/// de Rousiers, "Moving Frostbite to PBR", §4.4; also adopted by Filament/glTF): an exact
/// no-op for every physical F0 (≥0.02 — all metals and the IOR-1.5 dielectric 0.04), it
/// only removes the phantom term in the vanishing-interface regime, letting the dielectric
/// lobe vanish smoothly WITHOUT any lobe-weight gate in computeLobeWeights.
float3 mx_fresnel_F82(float3 F0, float3 F82, float cosTheta)
{
    const float muBar = 1.0 / 7.0;
    const float denom = muBar * pow(1.0 - muBar, 6.0); // μ̄(1-μ̄)^6
    float mu = saturate(cosTheta);
    float3 F90 = saturate3(50.0 * F0);                            // vanishing-interface fade
    float3 fSchlickBar = F0 + (F90 - F0) * pow(1.0 - muBar, 5.0); // F_Schlick(μ̄)
    float3 a = fSchlickBar * (1.0 - F82) / denom;                 // [F_Schlick(μ̄) - F(μ̄)] / denom
    float3 fSchlick = F0 + (F90 - F0) * pow(1.0 - mu, 5.0);
    return saturate3(fSchlick - a * mu * pow(1.0 - mu, 6.0));
}

/// "Artist Friendly Metallic Fresnel" (Gulbrandsen 2014): map a reflectivity (F0) and
/// edge tint (F82) to a complex index of refraction (n, k) for the conductor Airy base.
void mx_artistic_ior(float3 reflectivity, float3 edgeColor, out float3 ior, out float3 extinction)
{
    float3 r = clamp(reflectivity, 0.0.xxx, 0.99.xxx);
    float3 rSqrt = sqrt(r);
    float3 nMin = (1.0.xxx - r) / (1.0.xxx + r);
    float3 nMax = (1.0.xxx + rSqrt) / max(1.0.xxx - rSqrt, float3(1.0e-4, 1.0e-4, 1.0e-4));
    ior = lerp(nMax, nMin, saturate3(edgeColor));
    float3 np1 = ior + 1.0.xxx;
    float3 nm1 = ior - 1.0.xxx;
    float3 k2 = (np1 * np1 * r - nm1 * nm1) / max(1.0.xxx - r, float3(1.0e-4, 1.0e-4, 1.0e-4));
    extinction = sqrt(max(k2, 0.0.xxx));
}

/// Polarized dielectric Fresnel (Rp, Rs) for a real relative IOR.
void mx_fresnel_dielectric_polarized(float cosTheta, float ior, out float Rp, out float Rs)
{
    float c2 = saturate(cosTheta) * saturate(cosTheta);
    float s2 = 1.0 - c2;
    float t0 = max(ior * ior - s2, 0.0);
    float t1 = t0 + c2;
    float t2 = 2.0 * sqrt(t0) * cosTheta;
    Rs = (t1 - t2) / max(t1 + t2, 1.0e-6);
    float t3 = c2 * t0 + s2 * s2;
    float t4 = t2 * s2;
    Rp = Rs * (t3 - t4) / max(t3 + t4, 1.0e-6);
}

/// Polarized conductor Fresnel (Rp, Rs) for relative complex IOR (n, k).
void mx_fresnel_conductor_polarized(float cosTheta, float3 n, float3 k, out float3 Rp, out float3 Rs)
{
    float c2 = saturate(cosTheta) * saturate(cosTheta);
    float s2 = 1.0 - c2;
    float3 n2 = n * n;
    float3 k2 = k * k;
    float3 t0 = n2 - k2 - float3(s2, s2, s2);
    float3 a2b2 = sqrt(max(t0 * t0 + 4.0 * n2 * k2, 0.0.xxx));
    float3 t1 = a2b2 + float3(c2, c2, c2);
    float3 a = sqrt(max(0.5 * (a2b2 + t0), 0.0.xxx));
    float3 t2 = 2.0 * a * cosTheta;
    Rs = (t1 - t2) / max(t1 + t2, float3(1.0e-6, 1.0e-6, 1.0e-6));
    float3 t3 = c2 * a2b2 + float3(s2 * s2, s2 * s2, s2 * s2);
    float3 t4 = t2 * s2;
    Rp = Rs * (t3 - t4) / max(t3 + t4, float3(1.0e-6, 1.0e-6, 1.0e-6));
}

/// Reflection phase shift (phiP, phiS) at a film→conductor interface (Belcour 2017).
void mx_fresnel_conductor_phase_polarized(float cosTheta, float eta1, float3 eta2, float3 kappa2,
                                     out float3 phiP, out float3 phiS)
{
    float3 k2 = kappa2 / eta2;
    float s2 = 1.0 - cosTheta * cosTheta;
    float3 A = eta2 * eta2 * (1.0.xxx - k2 * k2) - (eta1 * eta1) * float3(s2, s2, s2);
    float3 twoE2k2 = 2.0 * eta2 * eta2 * k2;
    float3 B = sqrt(max(A * A + twoE2k2 * twoE2k2, 0.0.xxx));
    float3 U = sqrt(max(0.5 * (A + B), 0.0.xxx));
    float3 V = max(0.0.xxx, sqrt(max(0.5 * (B - A), 0.0.xxx)));
    float e1c = eta1 * cosTheta;
    phiS = atan2(2.0 * eta1 * V * cosTheta, U * U + V * V - float3(e1c * e1c, e1c * e1c, e1c * e1c));
    float3 e22c = eta2 * eta2 * cosTheta;
    float3 num = 2.0 * eta1 * e22c * (2.0 * k2 * U - (1.0.xxx - k2 * k2) * V);
    float3 t = eta2 * eta2 * (1.0.xxx + k2 * k2) * cosTheta;
    float3 den = t * t - (eta1 * eta1) * (U * U + V * V);
    phiP = atan2(num, den);
}

/// Belcour Gaussian-fit colour-matching sensitivity (returns XYZ; `opd` in metres).
float3 mx_eval_sensitivity(float opd, float3 shift)
{
    float phase = 2.0 * kPi * opd;
    float3 val = float3(5.4856e-13, 4.4201e-13, 5.2481e-13);
    float3 pos = float3(1.6810e+06, 1.7953e+06, 2.2084e+06);
    float3 var = float3(4.3278e+09, 9.3046e+09, 6.6121e+09);
    float3 xyz = val * sqrt(2.0 * kPi * var) * cos(pos * phase + shift) * exp(-var * phase * phase);
    xyz.x += 9.7470e-14 * sqrt(2.0 * kPi * 4.5282e+09) * cos(2.2399e+06 * phase + shift.x)
           * exp(-4.5282e+09 * phase * phase);
    return xyz / 1.0685e-7;
}

/// XYZ → CIE RGB (neutral E illuminant), matching MaterialX mx_fresnel_airy.
float3 mx_xyz_to_rgb(float3 v)
{
    return float3(
        dot(float3( 2.3706743, -0.9000405, -0.4706338), v),
        dot(float3(-0.5138850,  1.4253036,  0.0885814), v),
        dot(float3( 0.0052982, -0.0146949,  1.0093968), v));
}

/// Recover the (real) base IOR from a normal-incidence reflectance F0.
float3 mx_f0_to_ior(float3 f0)
{
    float3 s = sqrt(clamp(f0, 0.0.xxx, 0.9999.xxx));
    return (1.0.xxx + s) / max(1.0.xxx - s, 1.0e-4.xxx);
}

/// Full Airy iridescent reflectance for a thin film over a base — faithful to MaterialX
/// mx_fresnel_airy. `isConductor` selects the complex-IOR conductor base (n,k) versus the
/// Schlick (F0/F82) dielectric base. Returns linear RGB reflectance.
float3 mx_fresnel_airy(float cosTheta, bool isConductor, float3 F0, float3 F82,
                    float3 nCond, float3 kCond, float tfThicknessNm, float tfIor)
{
    float eta1 = 1.0;
    float eta2 = max(tfIor, eta1);
    float ct = saturate(cosTheta);
    float cosTtSq = 1.0 - (1.0 - ct * ct) * (eta1 / eta2) * (eta1 / eta2);
    bool tir = (cosTtSq <= 0.0);
    float cosTt = sqrt(max(cosTtSq, 0.0));

    // First interface (air → film), polarized dielectric.
    float R12p, R12s;
    mx_fresnel_dielectric_polarized(ct, eta2 / eta1, R12p, R12s);
    if (tir) { R12p = 1.0; R12s = 1.0; }
    float T121p = 1.0 - R12p;
    float T121s = 1.0 - R12s;

    // Second interface (film → base): conductor (n,k) or Schlick dielectric.
    float3 R23p, R23s, phi23p, phi23s;
    if (isConductor) {
        mx_fresnel_conductor_polarized(cosTt, nCond / eta2, kCond / eta2, R23p, R23s);
        mx_fresnel_conductor_phase_polarized(cosTt, eta2, nCond, kCond, phi23p, phi23s);
    } else {
        float3 f = 0.5 * mx_fresnel_F82(F0, F82, cosTt);
        R23p = f;
        R23s = f;
        float3 eta3 = mx_f0_to_ior(F0);
        phi23p = float3(eta3.x < eta2 ? kPi : 0.0, eta3.y < eta2 ? kPi : 0.0, eta3.z < eta2 ? kPi : 0.0);
        phi23s = phi23p;
    }

    // First-interface phase shift (p flips past Brewster; s is always π).
    float cosB = cos(atan(eta2 / eta1));
    float phi21p = (ct < cosB) ? 0.0 : kPi;
    float phi21s = kPi;

    float3 r123p = sqrt(max(float3(R12p, R12p, R12p) * R23p, 0.0.xxx));
    float3 r123s = sqrt(max(float3(R12s, R12s, R12s) * R23s, 0.0.xxx));

    float opd = 2.0 * eta2 * cosTt * max(tfThicknessNm, 0.0) * 1.0e-9; // metres

    float3 I = 0.0.xxx;
    float3 Cm, Sm;

    // Parallel polarization.
    float3 Rsp = (T121p * T121p * R23p) / max(1.0.xxx - float3(R12p, R12p, R12p) * R23p, float3(1.0e-4, 1.0e-4, 1.0e-4));
    I += float3(R12p, R12p, R12p) + Rsp;
    Cm = Rsp - float3(T121p, T121p, T121p);
    [unroll]
    for (int m = 1; m <= 2; ++m) {
        Cm *= r123p;
        Sm = 2.0 * mx_eval_sensitivity(float(m) * opd, float(m) * (phi23p + float3(phi21p, phi21p, phi21p)));
        I += Cm * Sm;
    }

    // Perpendicular polarization.
    float3 Rss = (T121s * T121s * R23s) / max(1.0.xxx - float3(R12s, R12s, R12s) * R23s, float3(1.0e-4, 1.0e-4, 1.0e-4));
    I += float3(R12s, R12s, R12s) + Rss;
    Cm = Rss - float3(T121s, T121s, T121s);
    [unroll]
    for (int m = 1; m <= 2; ++m) {
        Cm *= r123s;
        Sm = 2.0 * mx_eval_sensitivity(float(m) * opd, float(m) * (phi23s + float3(phi21s, phi21s, phi21s)));
        I += Cm * Sm;
    }

    I *= 0.5; // average the two polarizations
    return saturate3(mx_xyz_to_rgb(I));
}

/// OpenPBR thin-film Fresnel for the glossy base: the Schlick (dielectric) and conductor
/// (metal) Airy reflectances blended by metalness — matching OpenPBR's outer
/// lerp(dielectric_brdf, conductor_brdf, base_metalness).
float3 thinFilmFresnel(float metalness, float3 dielectricF0, float3 baseColor, float3 F82,
                       float cosTheta, float tfThicknessNm, float tfIor)
{
    float ior = max(tfIor, 1.0);
    float3 schlick = mx_fresnel_airy(cosTheta, false, dielectricF0, F82, 0.0.xxx, 0.0.xxx, tfThicknessNm, ior);
    if (metalness <= 0.0) {
        return schlick;
    }
    float3 n, k;
    mx_artistic_ior(baseColor, F82, n, k);
    float3 conductor = mx_fresnel_airy(cosTheta, true, baseColor, F82, n, k, tfThicknessNm, ior);
    return lerp(schlick, conductor, saturate(metalness));
}

/// Untinted dielectric interface Fresnel blended with the MaterialX Airy thin-film reflectance.
/// Shared by transmission eval and delta-sample Fresnel splitting so transmission uses 1 - F on
/// the EXACT SAME F that reflection uses (normative OpenPBR reference `openpbr_transmission_coefficient`,
/// openpbr_reflection_transmission_coefficient.h:150-176: `transmission * (1 - reflectance_dielectric)`
/// mixed by thin_film_presence; Cycles `microfacet_fresnel` `FresnelCoeff::operator*` = `(F, 1-F)`,
/// bsdf_microfacet.h:58-63,611). Pairing Airy F_tf on reflection with plain 1-F_diel on transmission
/// created energy where F_tf > F_diel (+3.76% G measured at 400 nm) and destroyed it where F_tf < F_diel
/// (-4.07% R measured at 550 nm). When thin film is absent this returns fresnelDielectric unchanged.
float3 openpbrDielectricThinFilmFresnelRGB(float eta, float VoH, float3 f82Tint,
    float tfThicknessNm, float tfIor, float tfWeight)
{
    const float Fd = fresnelDielectric(VoH, eta);
    if (tfWeight <= 0.0 || tfThicknessNm <= 0.0) {
        return Fd.xxx;
    }
    const float3 F0 = iorToF0(eta);
    const float3 Ftf = mx_fresnel_airy(VoH, false, F0, f82Tint, 0.0.xxx, 0.0.xxx, tfThicknessNm, max(tfIor, 1.0));
    return lerp(Fd.xxx, Ftf, saturate(tfWeight));
}

/// Generalized-Schlick conductor Fresnel with F82-tint is defined above (moved earlier so
/// the thin-film Schlick base can reuse it).

// Fujii improved Oren-Nayar constants.
// Ref: https://mimosa-pudica.net/improved-oren-nayar.html
//      MaterialX mx_oren_nayar_compensated_diffuse
//      OpenPBR Surface spec §base/glossy-diffuse
static const float kFujiiC1 = 0.5  - 2.0 / (3.0 * kPi);        // ≈ 0.14697
static const float kFujiiC2 = 2.0 / 3.0 - 28.0 / (15.0 * kPi); // ≈ 0.06495

/// Directional albedo of the Fujii diffuse BRDF (view-angle dependent, no color).
/// Models single-scatter energy leaving a rough diffuse surface toward wo.
float diffuseDirAlbedoFujii(float cosTheta, float roughness)
{
    float A  = 1.0 / (1.0 + kFujiiC1 * roughness);
    float B  = roughness * A;
    float Si = safeSqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    float G  = Si * (acos(clamp(cosTheta, -1.0, 1.0)) - Si * cosTheta)
             + 2.0 * ((Si / max(cosTheta, 1.0e-4)) * (1.0 - Si * Si * Si) - Si) / 3.0;
    return A + B * G * kInvPi;
}

/// Cosine-weighted hemisphere average of the Fujii directional albedo.
/// Used by the multi-scatter energy compensation term.
float diffuseAvgAlbedoFujii(float roughness)
{
    float A = 1.0 / (1.0 + kFujiiC1 * roughness);
    return A * (1.0 + kFujiiC2 * roughness);
}

/// OpenPBR energy-compensated diffuse BRDF (Fujii model).
/// Single-scatter lobe + multi-scatter compensation lobe for full energy conservation.
/// wo/wi are in local (tangent) space with z = cos(theta).
float3 evalDiffuse(float3 color, float roughness, float3 wo, float3 wi)
{
    if (wo.z <= 0.0 || wi.z <= 0.0) {
        return 0.0.xxx;
    }

    float NdotV = wo.z;
    float NdotL = wi.z;
    float s     = dot(wi, wo) - NdotL * NdotV;
    float stinv = (s > 0.0) ? s / max(NdotL, NdotV) : s;

    float  A          = 1.0 / (1.0 + kFujiiC1 * roughness);
    float3 lobeSingle = color * A * (1.0 + roughness * stinv);

    float  dAlbedoV = diffuseDirAlbedoFujii(NdotV, roughness);
    float  dAlbedoL = diffuseDirAlbedoFujii(NdotL, roughness);
    float  avgA     = diffuseAvgAlbedoFujii(roughness);
    float3 colorMS  = color * color * avgA
                    / max(0.0001.xxx, 1.0.xxx - color * max(0.0, 1.0 - avgA));
    // The multi-scatter complement vanishes when either directional albedo
    // reaches one. Numerator epsilon floors would manufacture energy in the
    // smooth white-Lambertian limit; only the division needs a guard.
    float3 lobeMS   = colorMS
                    * max(0.0, 1.0 - dAlbedoV)
                    * max(0.0, 1.0 - dAlbedoL)
                    / max(1.0e-4, 1.0 - avgA);

    return kInvPi * (lobeSingle + lobeMS);
}

/// Directional albedo for IBL diffuse under the OpenPBR Fujii model.
/// Replaces the plain color factor in the Lambertian IBL formula, encoding
/// the roughness-dependent energy loss plus multi-scatter compensation.
///
/// IBL usage:  Lo_diffuse = kInvPi * E_irradiance * diffuseColorDirAlbedo(NoV, roughness, color)
float3 diffuseColorDirAlbedo(float cosTheta, float roughness, float3 color)
{
    float  dAlbedo = diffuseDirAlbedoFujii(cosTheta, roughness);
    float  avgA    = diffuseAvgAlbedoFujii(roughness);
    float3 colorMS = color * color * avgA
                   / max(0.0001.xxx, 1.0.xxx - color * max(0.0, 1.0 - avgA));
    return lerp(colorMS, color, dAlbedo);
}

// ── OpenPBR sheen — Zeltner et al. 2022 ──────────────────────────────────────────────────
// "Practical Multiple-Scattering Sheen Using Linearly Transformed Cosines" — the OpenPBR-
// specified fuzz model (replacing the older Disney retroreflective sheen). Faithful port of
// MaterialX `mx_microfacet_sheen.glsl`: the LTC matrix coefficients and the sheen directional
// albedo are CLOSED-FORM rational/Gaussian fits, so NO precomputed LUT is required.
// Refs: https://github.com/tizian/ltc-sheen ;
//       MaterialX libraries/pbrlib/genglsl/lib/mx_microfacet_sheen.glsl

/// Gaussian fit to the Zeltner sheen directional-albedo table. Drives both the sheen lobe
/// magnitude and the physically-correct (view-dependent) attenuation of the layers below it.
float mx_zeltner_sheen_dir_albedo(float cosTheta, float roughness)
{
    float x = saturate(cosTheta);
    float y = clamp(roughness, 0.01, 1.0);
    float s = y * (0.0206607 + 1.58491 * y) / (0.0379424 + y * (1.32227 + y));
    float m = y * (-0.193854 + y * (-1.14885 + y * (1.7932 - 0.95943 * y * y))) / (0.046391 + y);
    float o = y * (0.000654023 + (-0.0207818 + 0.119681 * y) * y) / (1.26264 + y * (-1.92021 + y));
    return saturate(exp(-0.5 * sqr((x - m) / s)) / (s * sqrt(2.0 * kPi)) + o);
}

/// Rational fits to the inverse LTC matrix coefficients
/// (M^-1 = [[aInv, 0, bInv], [0, aInv, 0], [0, 0, 1]]).
float mx_zeltner_sheen_ltc_aInv(float cosTheta, float roughness)
{
    float x = cosTheta, y = roughness;
    return (2.58126 * x + 0.813703 * y) * y / (1.0 + 0.310327 * x * x + 2.60994 * x * y);
}

float mx_zeltner_sheen_ltc_bInv(float cosTheta, float roughness)
{
    float x = cosTheta, y = roughness;
    return safeSqrt(1.0 - x) * (y - 1.0) * y * y * y
         / (0.0000254053 + 1.71228 * x - 1.71506 * x * y + 1.34174 * y * y);
}

/// Zeltner LTC sheen BRDF×cosine in the local shading frame (N = +Z). An LTC fits BRDF·cosθ
/// to a transformed clamped-cosine, so the returned value ALREADY includes the N·L cosine.
float mx_zeltner_sheen_brdf(float3 wo, float3 wi, float roughness)
{
    float NdotV = clamp(wo.z, 1.0e-4, 1.0);

    // Tangent in the plane of V and N (= +Z) to orient the LTC lobe; cross(N, X) = (-X.y, X.x, 0).
    float3 w;
    float3 Xax = float3(wo.x, wo.y, 0.0);
    float lenSq = dot(Xax, Xax);
    if (lenSq > 1.0e-8) {
        Xax *= rsqrt(lenSq);
        float3 Yax = float3(-Xax.y, Xax.x, 0.0);
        w = float3(dot(Xax, wi), dot(Yax, wi), wi.z);
    } else {
        w = wi; // V == N: any orthonormal basis works.
    }

    float aInv = mx_zeltner_sheen_ltc_aInv(NdotV, roughness);
    float bInv = mx_zeltner_sheen_ltc_bInv(NdotV, roughness);

    // wo' = M^-1 · w (back to the clamped-cosine configuration).
    float3 wo2 = float3(aInv * w.x + bInv * w.z, aInv * w.y, w.z);
    float l2 = dot(wo2, wo2);
    float Do = max(wo2.z, 0.0) * kInvPi;       // clamped-cosine PDF
    return Do * sqr(aInv / max(l2, 1.0e-8));   // Do(wo') · |M^-1| / ||M^-1·w||^4
}

/// OpenPBR fuzz/sheen lobe. Returns the BRDF WITHOUT the cosine (our eval convention — the
/// integrator multiplies by N·L), so the LTC's built-in cosine is divided back out. The lobe
/// is scaled by its directional albedo for energy conservation; the same factor attenuates the
/// layers beneath the fuzz (see `baseLayerScale` in each renderer's evalBSDF).
float3 evalSheen(float3 color, float roughness, float3 wo, float3 wi)
{
    if (wo.z <= 0.0 || wi.z <= 0.0) {
        return 0.0.xxx;
    }
    float r = clamp(roughness, 0.01, 1.0);
    float dirAlbedo = mx_zeltner_sheen_dir_albedo(wo.z, r);
    float brdfCos = mx_zeltner_sheen_brdf(wo, wi, r);
    return color * dirAlbedo * brdfCos / max(wi.z, 1.0e-4);
}

/// Importance-sample the Zeltner LTC sheen lobe — matches `mx_zeltner_sheen_brdf`, so for a
/// sampled direction f·cos/pdf collapses to color·dirAlbedo (near-zero variance) instead of
/// the high-variance cosine-hemisphere sample that used to under-converge grazing sheen into
/// dark patches. Returns a unit direction in the local shading frame (N = +Z).
/// Method (Heitz 2016, LTC sampling): draw a canonical clamped-cosine direction d, transform
/// by the FORWARD matrix M (M⁻¹ is the [[aInv,0,bInv],[0,aInv,0],[0,0,1]] form used in
/// mx_zeltner_sheen_brdf), and map back from the V-N-aligned frame to the local frame.
float3 sampleSheenLtc(float3 wo, float roughness, float2 xi)
{
    float NdotV = clamp(wo.z, 1.0e-4, 1.0);
    float r = clamp(roughness, 0.01, 1.0);
    float3 d = sampleCosineHemisphere(xi); // canonical clamped-cosine base distribution Do
    float aInv = mx_zeltner_sheen_ltc_aInv(NdotV, r);
    float bInv = mx_zeltner_sheen_ltc_bInv(NdotV, r);
    float a = 1.0 / max(aInv, 1.0e-6);     // M = (M⁻¹)⁻¹
    float b = -bInv / max(aInv, 1.0e-6);
    float3 md = normalize(float3(a * d.x + b * d.z, a * d.y, d.z));
    // Rebuild the same V-N-aligned frame mx_zeltner_sheen_brdf uses (Xax = wo projected).
    float3 Xax = float3(wo.x, wo.y, 0.0);
    float lenSq = dot(Xax, Xax);
    float3 wi;
    if (lenSq > 1.0e-8) {
        Xax *= rsqrt(lenSq);
        float3 Yax = float3(-Xax.y, Xax.x, 0.0);
        wi = normalize(Xax * md.x + Yax * md.y + float3(0.0, 0.0, 1.0) * md.z);
    } else {
        wi = md; // wo ≈ N: frame degenerate, any orthonormal basis is equivalent.
    }
    return wi;
}

/// Solid-angle pdf of `sampleSheenLtc` — the LTC density, i.e. the uncoloured BRDF·cosine
/// `mx_zeltner_sheen_brdf` (a normalised density over the hemisphere by LTC construction).
float sheenLtcPdf(float3 wo, float3 wi, float roughness)
{
    if (wo.z <= 0.0 || wi.z <= 0.0) {
        return 0.0;
    }
    return mx_zeltner_sheen_brdf(wo, wi, clamp(roughness, 0.01, 1.0));
}

float reflectionPdf(float3 wo, float3 wi, float alphaX, float alphaY)
{
    if (wo.z <= 0.0 || wi.z <= 0.0) {
        return 0.0;
    }

    float3 h = normalize(wo + wi);
    float VoH = abs(dot(wo, h));
    if (VoH <= 0.0) {
        return 0.0;
    }

    // Half-vector density converted to solid angle by |dm/do| = 1/(4|i.m|).
    // Delegates to GGX_VNDF_PDF so this CANNOT drift from sampleGGX_VNDF: the
    // reflection lobes are sampled by the C9 bounded sampler, so their density must
    // be Eq. 8 (k*i_z + t), not the unbounded Eq. 7. This is exactly Listing 2's
    // solid-angle form D / (2 (k i_z + t)) once the 4*VoH cancels. (wo.z > 0 here,
    // so the Eq. 8 branch applies.)
    return GGX_VNDF_PDF(h, wo, alphaX, alphaY) / max(4.0 * VoH, 1.0e-5);
}

/// Raw rational-fit coefficients (A = F0 scale, B = F90 scale) for the GGX directional
/// albedo, via the MaterialX analytic fit (`mx_ggx_dir_albedo_analytic`).
/// `AB = clamp(r.xy / r.zw, 0, 1)` evaluated in (x = NdotV, y = alpha).
/// Ref: MaterialX libraries/pbrlib/genglsl/lib/mx_microfacet_specular.glsl
float2 mx_ggx_dir_albedo_ab(float NdotV, float alpha)
{
    float x = saturate(NdotV), y = saturate(alpha);
    float x2 = x * x, y2 = y * y;
    float4 r = float4( 0.1003,  0.9345, 1.0,    1.0   )
             + float4(-0.6303, -2.323, -1.765,   0.2281) * x
             + float4( 9.748,   2.229,  8.263,  15.94  ) * y
             + float4(-2.038,  -3.748, 11.53,  -55.83  ) * x * y
             + float4(29.34,    1.424, 28.96,   13.08  ) * x2
             + float4(-8.245,  -0.7684,-7.507,  41.26  ) * y2
             + float4(-26.44,   1.436,-36.11,   54.9   ) * x2 * y
             + float4(19.99,    0.2913,15.86,  300.2   ) * x * y2
             + float4(-5.448,   0.6286,33.37, -285.1   ) * x2 * y2;
    return clamp(r.xy / r.zw, 0.0.xx, 1.0.xx);
}

/// Directional albedo of the single-scattering GGX reflection BRDF with F=1 (white-furnace
/// reflectance), via the MaterialX analytic fit (`mx_ggx_dir_albedo_analytic`). With F0=F90=1
/// the directional albedo is A+B. Used for GGX multiple-scattering energy compensation.
/// `alpha` is the GGX roughness² (isotropic; pass sqrt(alphaX*alphaY) for anisotropic).
/// Ref: MaterialX libraries/pbrlib/genglsl/lib/mx_microfacet_specular.glsl
float mx_ggx_dir_albedo(float NdotV, float alpha)
{
    float2 ab = mx_ggx_dir_albedo_ab(NdotV, alpha);
    return saturate(ab.x + ab.y);
}

/// Cosine-weighted hemisphere average of the white-furnace GGX directional albedo,
/// E_avg(alpha) = integral_0^1 mx_ggx_dir_albedo(mu, alpha, 1, 1) * 2*mu dmu. Matches Cycles'
/// `ggx_Eavg` LUT (cycles_precompute.cpp: "Overall albedo of the GGX microfacet BRDF, averaged
/// over cosI"). Quintic fit in alpha; max abs error < 0.002 against the numeric integral.
float ggxDirAlbedoAverage(float alpha)
{
    float a = saturate(alpha);
    float a2 = a * a;
    return 0.998534277
         - 0.089436338 * a
         - 2.139027280 * a2
         + 3.146569475 * a2 * a
         - 2.058569363 * a2 * a2
         + 0.555267075 * a2 * a2 * a;
}

/// Limit-corrected GGX directional albedo for the thin-glass energy scale. The MaterialX
/// analytic fit under-resolves the smooth-mirror limit at grazing NdotV: measured 0.9155 at
/// mu=0.087/alpha->0 where the exact value is 1.0 (a mirror conserves; the fit's x=1 row is
/// exact). The single-scatter GGX lobe's integral is exactly 1 at alpha=0 for EVERY mu, so
/// renormalize the fit's alpha=0 row to that limit and keep its alpha dependence. Without
/// this the thin-glass 1/E scale over-restores by up to 9% and the conserving G channel of
/// the constant-jar energy gate trips (AOV_NOOK_LOCALIZATION_20261218.md section 14).
float mx_ggx_dir_albedo_limit_corrected(float NdotV, float alpha)
{
    const float e = mx_ggx_dir_albedo(NdotV, alpha);
    const float e0 = max(mx_ggx_dir_albedo(NdotV, 0.0f), 1.0e-3);
    return min(e / e0, 1.0);
}

/// Multiple-scattering energy compensation for a GGX microfacet lobe. Both branches below are
/// OpenPBR 1.1.2 §2.2-sanctioned multi-scatter schemes and both preserve a white furnace at F=1;
/// the default reproduces the reference renderer (Blender 5.4 ShaderNodeBsdfOpenPBR / Cycles
/// `microfacet_ggx_preserve_energy`), which is the f93 acceptance gate.
///   - CyclesKullaConty: net multiplier on the single-scatter lobe is 1 + Fms*(1-E)/E, where
///     Fms = Fss*E_avg / (1 - Fss*(1-E_avg)) is the Kulla-Conty multi-bounce Fresnel darkening.
///     The E_avg damping of Fss is what makes rough metals match Cycles (bare-Fss over-compensates).
///   - MaterialXTurquin: the OpenPBR/MaterialX reference graph's mx_ggx_energy_compensation,
///     1 + Fss*(1-Ess)/Ess. Kept as the alternative OpenPBR-true reference.
/// E = mx_ggx_dir_albedo(NdotV, alpha, 1, 1) is the white-furnace directional albedo (== Cycles'
/// ggx_E LUT). Fss = mx_fresnel_average = F0 + (F90-F0)/21 (F90 = 1).
/// Ref: Turquin, "Practical multiple scattering compensation for microfacet models" (2019);
///      Kulla & Conty, "Revisiting Physically Based Shading at Imageworks" (SIGGRAPH 2017).
/// Multiple-scattering energy compensation for a GGX microfacet lobe, keyed on the lobe's
/// Fss COLOR directly: Cycles f93 microfacet_ggx_preserve_energy (:673-689) computes
/// Fms = Fss*Eavg/(1-Fss*(1-Eavg)) and factor = 1 + Fms*(1-E)/E. The E is the
/// limit-corrected albedo: the fit under-resolves the smooth corner (section 14) and
/// over-compensated near-smooth lobes (the coat at alpha=0.01 fed the same corner error
/// into (1-E)/E). A smooth mirror needs no compensation: E=1 -> the factor is exactly 1.
float3 ggxMultiScatterCompensationFss(float3 Fss, float NdotV, float alpha, bool useCyclesScheme = true)
{
    float E = mx_ggx_dir_albedo_limit_corrected(NdotV, alpha);
    if (useCyclesScheme) {
        float Eavg = ggxDirAlbedoAverage(alpha);
        float3 Fms = Fss * Eavg / (1.0.xxx - Fss * (1.0 - Eavg));
        return 1.0.xxx + Fms * (1.0 - E) / max(E, 1.0e-3);
    }
    // MaterialX mx_ggx_energy_compensation (OpenPBR reference graph): 1 + Fss*(1-Ess)/Ess.
    return 1.0.xxx + Fss * (1.0 - E) / max(E, 1.0e-3);
}

/// F0-keyed wrapper. The derivation Fss = F0 + (1-F0)/21 is the recorded parity-plan C1
/// divergence from Cycles' constant-fresnel Fss; callers that mirror a Cycles closure whose
/// Fss color is known exactly (the thin-glass reflection closure: specular.color,
/// bsdf_microfacet.h:1648 -> :1533) pass it through ggxMultiScatterCompensationFss.
float3 ggxMultiScatterCompensation(float3 F0, float NdotV, float alpha, bool useCyclesScheme = true)
{
    return ggxMultiScatterCompensationFss(
        F0 + (1.0.xxx - F0) * (1.0 / 21.0), NdotV, alpha, useCyclesScheme);
}

/// Multiple-scattering energy-compensation factor for the rough dielectric transmission BTDF.
/// The single-scatter lobe transmits only Ess of the energy (the rest is lost to shadowing);
/// scale by 1/Ess so rough glass stops losing energy. Dielectric (no F0 tint) → near-achromatic.
/// Ref: Turquin 2019; Kulla-Conty 2017 (dielectric variant). Caller multiplies the BTDF by this.
float ggxTransmissionMultiScatterCompensation(float NdotV, float alpha)
{
    float Ess = mx_ggx_dir_albedo_limit_corrected(NdotV, alpha);
    return 1.0 / max(Ess, 1.0e-3);
}

/// Per-unit-weight directional albedo estimate of a dielectric microfacet reflection lobe evaluated
/// by evalReflectionMicrofacetWithFresnel (exact dielectric Fresnel tinted by `color`, compensated by
/// ggxMultiScatterCompensation(iorToF0(eta)*color, mu, alpha)). Uses the exact-dielectric smooth-limit
/// renormalization of openpbrCoatDirectionalTransmittance (Schlick F90 shape re-anchored to exact
/// dielectric Fresnel, never TIR-blind on internal exits) times the lobe's own `color` and compensation.
/// Used for the opaque dielectric complement (1 - E) attenuating diffuse beneath specular.
float3 openpbrDielectricDirectionalAlbedo(float eta, float3 color, float alpha, float cosTheta)
{
    const float mu = saturate(cosTheta);
    const float f0 = iorToF0(eta).x;
    const float2 ab = mx_ggx_dir_albedo_ab(mu, alpha);
    const float2 ab0 = mx_ggx_dir_albedo_ab(mu, 0.0);
    const float single = f0 * ab.x + ab.y;
    const float singleSmooth = max(f0 * ab0.x + ab0.y, 1.0e-6);
    const float exactSmooth = fresnelDielectric(mu, eta);
    const float singleRenorm = saturate(single * (exactSmooth / singleSmooth));
    const float3 comp = ggxMultiScatterCompensation(iorToF0(eta) * color, mu, max(alpha, 1.0e-8));
    return saturate3((singleRenorm * color) * comp);
}

/// Core microfacet reflection eval with a caller-supplied angular Fresnel `F` (already
/// evaluated at VoH). Applies GGX D·G/(4·NoL·NoV)·F plus multiple-scattering compensation
/// keyed on F0. Shared by the plain-Fresnel and thin-film wrappers below.
float3 evalReflectionMicrofacetWithFresnel(float3 F, float3 F0, float3 wo, float3 wi, float alphaX, float alphaY,
                                           bool energyCompensation = true)
{
    if (wo.z <= 0.0 || wi.z <= 0.0) {
        return 0.0.xxx;
    }

    float3 h = normalize(wo + wi);
    float NoH = saturate(h.z);
    float NoL = saturate(wi.z);
    float NoV = saturate(wo.z);
    float VoH = saturate(dot(wo, h));
    if (NoH <= 0.0 || NoL <= 0.0 || NoV <= 0.0 || VoH <= 0.0) {
        return 0.0.xxx;
    }

    float D = GGX_D(h, alphaX, alphaY);
    float G = GGX_G2(wi, wo, alphaX, alphaY);
    float3 single = (D * G / max(4.0 * NoL * NoV, 1.0e-5)) * F;
    if (!energyCompensation) {
        return single;
    }
    // GGX multiple-scattering energy compensation (recovers energy lost at high roughness).
    float alpha = sqrt(max(alphaX * alphaY, 1.0e-8));
    return single * ggxMultiScatterCompensation(F0, NoV, alpha);
}

float3 evalReflectionMicrofacet(float3 F0, float3 F82, float3 wo, float3 wi, float alphaX, float alphaY)
{
    if (wo.z <= 0.0 || wi.z <= 0.0) {
        return 0.0.xxx;
    }
    float3 h = normalize(wo + wi);
    float VoH = saturate(dot(wo, h));
    float3 F = mx_fresnel_F82(F0, F82, VoH);
    return evalReflectionMicrofacetWithFresnel(F, F0, wo, wi, alphaX, alphaY);
}

/// Exact dielectric GGX reflection without thin-film modification. OpenPBR's thin film belongs
/// to the base microfacet interface, not the separate coat closure in the reference graph.
float3 evalReflectionMicrofacetDielectric(float eta, float3 color, float3 wo, float3 wi, float alphaX, float alphaY)
{
    if (wo.z <= 0.0 || wi.z <= 0.0) {
        return 0.0.xxx;
    }
    const float3 h = normalize(wo + wi);
    const float3 F = fresnelDielectric(saturate(dot(wo, h)), eta) * color;
    return evalReflectionMicrofacetWithFresnel(F, iorToF0(eta) * color, wo, wi, alphaX, alphaY);
}

// ── OpenPBR layer stacking — directional-albedo coupling (spec §"layer") ─────────────────
// OpenPBR composites layers as R_out = R_top + (1 - E_top(ωo)) · R_base, NOT a linear blend, so
// the substrate is attenuated by the top layer's view-dependent directional albedo E_top and
// total energy never exceeds 1. These helpers return that E_top for the coat and specular layers
// (Fresnel-weighted GGX albedo), so each lower lobe can be scaled by (1 - E_above). Replaces the
// old crude `rcp(coatEta²)` coat-darkening. Ref: OpenPBR Surface v1.1.2 "Coat"/"layer";
// MaterialX libraries/pbrlib/genglsl/lib/mx_microfacet_specular.glsl directional-albedo coupling.

/// Directional albedo (reflectance) of a Fresnel-weighted GGX lobe with normal-incidence
/// reflectance f0, honoring roughness via the MaterialX rational fit
/// (`mx_ggx_dir_albedo_analytic`): `F0*A + F90*B`. This is the fraction of energy the
/// specular layer removes from the substrate (diffuse-under-specular coupling).
/// The previous Schlick form ignored alpha and under-estimated the rough-layer albedo, leaking
/// too much energy to the diffuse base (floor too bright). Ref: MaterialX mx_ggx_dir_albedo.
/// F90 = saturate(50·f0), matching mx_fresnel_F82's vanishing-interface fade (C1): as
/// specular_weight→0 the modulated eta→1, f0→0, and the layer must stop removing energy
/// from the substrate at ALL angles — with a pinned F90=1 the B term kept darkening the
/// diffuse base under a nonexistent specular layer.
float fresnelGgxDirAlbedo(float NdotV, float f0, float alpha)
{
    float2 ab = mx_ggx_dir_albedo_ab(NdotV, alpha);
    return saturate(f0 * ab.x + saturate(50.0 * f0) * ab.y);   // F0*A + F90*B
}

/// Official OpenPBR 1.1.2 spec lines 187-194 define 1-Ecoat(wo): the base is attenuated by
/// the coat BSDF's OWN directional albedo, so the estimate must model the same lobe that is
/// evaluated - the exact-dielectric-Fresnel GGX reflection with the Kulla-Conty Fms
/// compensation. The previous estimate used the MaterialX Schlick-F0 albedo fit with its own
/// compensation and section 16 measured its divergence from the validated coat-lobe integral:
/// +7% at 0 deg, -22% at 60 deg, +7% at 85 deg (Schlick under-resolves the mid-angle dielectric
/// Fresnel bulge and over-resolves the grazing rise). Cycles' ggx_gen_schlick_ior_s estimate is
/// likewise computed from the real dielectric Fresnel (bsdf_microfacet.h:773) and tracks its
/// lobe to 0.3%. Two repairs (2026-12-18, post no-hacks audit), both limit-law/reference
/// provenance and analytic (the recorded no-LUT decision stands):
///   1. the fit's smooth-mirror row is renormalized to the EXACT smooth Fresnel - the same
///      limit law as mx_ggx_dir_albedo_limit_corrected (sections 14-15): at alpha=0 the
///      estimate is exactly fresnelDielectric for every angle;
///   2. the energy compensation is the evaluated lobe's own ggxMultiScatterCompensation
///      call (same key/alpha/NdotV), so estimate and lobe share one energy model by
///      construction. (At a colored coat the lobe's compensation is RGB through the F0
///      tint; this scalar estimate keeps the color's energy in openpbrCoatColorAttenuation.)
/// The measured actual-lobe furnace approximation remains documented separately; it is not
/// hidden by a tolerance or replaced with a LUT/per-evaluation integration loop.
/// The separate coat closure has no thin film in OpenPBR; base thin film is evaluated below it.
float openpbrCoatDirectionalTransmittance(float coatIor, float coatWeight, float coatAlpha, float cosTheta)
{
    if (coatWeight <= 0.0) {
        return 1.0;
    }
    // Negative means no exterior passage. At cos=0 the analytic/ smooth limits are evaluated,
    // not skipped: exact smooth Fresnel is one, while the rough model evaluates its horizon value.
    if (cosTheta < 0.0) {
        return 1.0;
    }
    const float coatF0 = iorToF0(coatIor).x;
    const float2 ab = mx_ggx_dir_albedo_ab(cosTheta, coatAlpha);
    const float2 ab0 = mx_ggx_dir_albedo_ab(cosTheta, 0.0);
    const float single = saturate(coatF0 * ab.x + ab.y);
    const float singleSmooth = max(coatF0 * ab0.x + ab0.y, 1.0e-6);
    const float exactSmooth = fresnelDielectric(cosTheta, coatIor);
    const float singleRenorm = saturate(single * (exactSmooth / singleSmooth));
    const float compensation = ggxMultiScatterCompensation(coatF0.xxx, cosTheta, coatAlpha).x;
    const float reflected = singleRenorm * compensation;
    return 1.0 - saturate(coatWeight) * reflected;
}

/// Microfacet reflection with the OpenPBR thin-film lobe. The dielectric base uses exact
/// unpolarized Fresnel tinted by specular_color; the conductor base uses generalized Schlick
/// with F82 edge tint. Thin-film Airy reflectance is blended over the standard reflection.
/// Callers evaluate the dielectric and conductor closures separately, so metalness is 0 or 1.
float3 evalReflectionMicrofacetThinFilm(float dielectricEta, float3 dielectricColor, float3 baseColor, float3 F82, float metalness,
                                        float3 wo, float3 wi, float alphaX, float alphaY,
                                        float tfThicknessNm, float tfIor, float tfWeight,
                                        float thinWallTransmission = 0.0,
                                        float3 thinWallTransmissionColor = 1.0.xxx,
                                        float thinWallRefractionEta = 1.0,
                                        bool smoothAbsorbingLadder = false,
                                        float3 dispersedReflectionEta = 0.0.xxx)
{
    if (wo.z <= 0.0 || wi.z <= 0.0) {
        return 0.0.xxx;
    }
    float m = saturate(metalness);
    float3 h = normalize(wo + wi);
    float VoH = saturate(dot(wo, h));
    float3 dielectricF0 = iorToF0(dielectricEta) * dielectricColor;
    float3 dielectricF = fresnelDielectric(VoH, dielectricEta) * dielectricColor;
    if (m <= 0.0 && dispersedReflectionEta.x > 0.0) {
        for (uint ch = 0u; ch < 3u; ++ch) {
            dielectricF0[ch] = iorToF0(dispersedReflectionEta[ch]).x * dielectricColor[ch];
            dielectricF[ch] = fresnelDielectric(VoH, dispersedReflectionEta[ch]) * dielectricColor[ch];
        }
    }
    float3 glossyF0 = lerp(dielectricF0, baseColor, m);
    float3 F = m <= 0.0
             ? dielectricF
             : mx_fresnel_F82(baseColor, F82, VoH);
    if (tfWeight > 0.0 && tfThicknessNm > 0.0) {
        float3 Ftf = thinFilmFresnel(m, dielectricF0, baseColor, F82, VoH, tfThicknessNm, max(tfIor, 1.0));
        F = lerp(F, Ftf, saturate(tfWeight));
    }
    if (m <= 0.0 && thinWallTransmission > 0.0) {
        // Replace the translucent fraction AFTER the ordinary/thin-film mix. If A is that mixed
        // result, Adobe's assembly is (1-t)A + t*Rwindow: the translucent fraction is not also
        // left with its original front-interface reflection.
        float3 windowF;
        if (smoothAbsorbingLadder) {
            // A3: the absorption path uses the modulated coat-relative specular IOR
            // (Cycles' thin-glass closure ior), not the absolute refraction eta.
            const float3 absorption = openpbrThinWallTransmissionTint(
                thinWallTransmissionColor, wo.z, dielectricEta);
            float3 absorbingT;
            openpbrSmoothThinWallCoefficients(
                dielectricEta, wo.z, absorption, dielectricColor, windowF, absorbingT);
        } else {
            windowF = openpbrThinWallReflectance(dielectricEta, abs(wo.z)).xxx * dielectricColor;
        }
        // Reference-exact two-closure split (Cycles f93 bsdf_thin_glass_setup :1647-1650
        // allocates the thin-glass reflection and the ordinary share as separate closures
        // sharing the same D*G). The window fraction is the constant-fresnel closure
        // (:1533): its Kulla-Conty Fss color is specular.color exactly (:1648
        // tint.reflectance), while the ladder R is the closure AMPLITUDE (:1648
        // fresnel.reflectance*weight) - the darkening keys on Fss (:676-688) and is
        // exactly 1 for white specular_color. The ordinary share keeps the opaque Fss
        // derivation (parity-plan item C1, recorded divergence). Found by the no-hacks
        // audit 2026-12-18 (finding D2: the key had been the ladder R).
        const float alphaAvg = sqrt(max(alphaX * alphaY, 1.0e-8));
        const float3 compWindow = ggxMultiScatterCompensationFss(dielectricColor, wo.z, alphaAvg);
        const float3 compOpaque = ggxMultiScatterCompensation(glossyF0, wo.z, alphaAvg);
        const float3 Fcomp =
            lerp(F * compOpaque, windowF * compWindow, saturate(thinWallTransmission));
        return evalReflectionMicrofacetWithFresnel(Fcomp, glossyF0, wo, wi, alphaX, alphaY, false);
    }
    // For the ordinary opaque case the Kulla-Conty darkening keys on the base F0 (as
    // before; the Fss-formula divergence from Cycles is parity-plan item C1, recorded).
    const float3 compensationKey = (thinWallTransmission > 0.0) ? F : glossyF0;
    return evalReflectionMicrofacetWithFresnel(F, compensationKey, wo, wi, alphaX, alphaY);
}

// ─── A3: GGX VNDF dielectric microfacet BTDF (PBRT-v4 DielectricBxDF, Radiance transport) ───
// The generalized half-vector wm = wi*etap + wo (PBRT-v4), FaceForward to +z, is shared by
// eval and pdf and matches the VNDF sampler. Transport mode is Radiance (camera paths), so the
// non-symmetric 1/etap² radiance factor is applied to f here, NOT in the PDF. The previous form
// used the reflection denom 4*|NoV|*|NoL| and a normal-angle Jacobian, which made the throughput
// weight f*NoL/pdf wrong by ~(VoH+eta*LoH)²/(4*VoH) (~1.56x at normal incidence, eta 1.5).
// Ref: PBRT-v4 src/pbrt/bxdfs.cpp DielectricBxDF::f/PDF; Walter et al. 2007.
// `eta` is the absolute-interior geometric refraction ratio. `fresnelEta` is the
// relative base/coat reflection ratio; they differ only for a coated dielectric.
float3 evalTransmissionMicrofacet(float3 color, float depth, float eta, float fresnelEta, float alphaX, float alphaY, float3 wo, float3 wi, bool importance = false,
    float tfThicknessNm = 0.0, float tfIor = 1.0, float tfWeight = 0.0, float3 tfF82 = 1.0.xxx)
{
    // Transmission only: wo, wi must lie in opposite hemispheres.
    if (wo.z * wi.z >= 0.0) {
        return 0.0.xxx;
    }

    // Generalized half-vector wm = wi*etap + wo (etap = eta entering, 1/eta exiting).
    const float cosTheta_o = wo.z;
    const float cosTheta_i = wi.z;
    const float etap = cosTheta_o > 0.0 ? eta : (1.0 / eta);
    float3 wm = wi * etap + wo;
    if (dot(wm, wm) < 1.0e-12) {
        return 0.0.xxx;
    }
    wm = normalize(wm);
    if (wm.z < 0.0) {
        wm = -wm;   // FaceForward to +z
    }
    // Discard backfacing microfacets.
    if (dot(wm, wi) * cosTheta_i < 0.0 || dot(wm, wo) * cosTheta_o < 0.0) {
        return 0.0.xxx;
    }

    // Complementary (F, 1-F) microfacet split with the paired dielectric reflection lobe:
    // F includes Airy thin-film reflectance when present (untinted by specular_color on transmission).
    const float3 F = openpbrDielectricThinFilmFresnelRGB(fresnelEta, abs(dot(wo, wm)), tfF82, tfThicknessNm, tfIor, tfWeight);
    const float D = GGX_D(wm, alphaX, alphaY);
    const float G = GGX_G2(wi, wo, alphaX, alphaY);
    float denom = dot(wi, wm) + dot(wo, wm) / etap;
    denom = denom * denom * abs(cosTheta_i) * abs(cosTheta_o);
    float3 ft = D * (1.0.xxx - F) * G * abs(dot(wi, wm) * dot(wo, wm)) / max(denom, 1.0e-12);
    ft *= transmissionTransportScale(etap, importance);   // Radiance/importance transport selection

    // Rough-dielectric MS energy compensation (Turquin/Kulla-Conty 1/Ess boost).
    const float msAlpha = sqrt(max(alphaX * alphaY, 1.0e-8));
    ft *= ggxTransmissionMultiScatterCompensation(abs(wo.z), msAlpha);

    // C5 — MaterialX dielectric_bsdf tint semantics (open_pbr_surface.mtlx): with
    // transmission_depth == 0 the BTDF itself is tinted by transmission_color at each
    // interface crossing; with depth > 0 the interface is UNTINTED (white) and the color
    // is realized volumetrically by the interior `dielectric_volume` VDF
    // (σ_t = -ln(transmission_color)/depth, see transmissionVolumeCoeffs) over the ACTUAL
    // traveled path — applied by the renderers' shared random walk. The previous
    // exp(-depth·(1-color))·color factor was neither: it double-counted the tint per
    // crossing AND used a fixed path length, over-darkening glass at depth > 0.
    const float3 tint = depth > 1.0e-4 ? 1.0.xxx : saturate3(color);
    return tint * ft;
}

// Solid-angle PDF of the refracted ray, matching evalTransmissionMicrofacet (PBRT-v4
// DielectricBxDF::PDF): VNDF half-vector pdf times the refraction Jacobian dwm/dwi.
float transmissionPdf(float eta, float alphaX, float alphaY, float3 wo, float3 wi)
{
    if (wo.z * wi.z >= 0.0) {
        return 0.0;
    }
    const float cosTheta_o = wo.z;
    const float cosTheta_i = wi.z;
    const float etap = cosTheta_o > 0.0 ? eta : (1.0 / eta);
    float3 wm = wi * etap + wo;
    if (dot(wm, wm) < 1.0e-12) {
        return 0.0;
    }
    wm = normalize(wm);
    if (wm.z < 0.0) {
        wm = -wm;
    }
    if (dot(wm, wi) * cosTheta_i < 0.0 || dot(wm, wo) * cosTheta_o < 0.0) {
        return 0.0;
    }

    // Unbounded Heitz VNDF half-vector pdf, paired with sampleGGX_VNDF_Unbounded in sampleBSDF's
    // solid refraction lobe (bounded VNDF's half-vector cap truncates valid refracted directions).
    const float pdf_h = ggxVndfPdfUnbounded(wm, wo, alphaX, alphaY);
    const float denom = dot(wi, wm) + dot(wo, wm) / etap;
    const float dwm_dwi = abs(dot(wi, wm)) / max(denom * denom, 1.0e-12);
    return pdf_h * dwm_dwi;
}

void computeLobeWeights(
    GpuMaterial mat,
    out float diffuseWeight,
    out float subsurfaceWeight,
    out float specularWeight,
    out float metalWeight,
    out float transmissionWeight,
    out float coatWeight,
    out float fuzzWeight,
    out float diffuseTransWeight,
    out bool mirrorMode,
    out bool glassMode)
{
    uint flags = (uint)mat.opacityFlagsPad.y;
    mirrorMode = (flags == 3u);
    float baseWeight = saturate(mat.baseColorWeight.w);
    float metalness = flags == 1u ? 1.0 : saturate(mat.baseMetalnessDiffRough.x);
    float transmission = saturate(mat.transmissionColorWeight.w);
    // OpenPBR 1.1.2's reduction to lobes: transmission_weight mixes the opaque and translucent
    // substrates, while the primary dielectric reflection is layered above their entire mixture.
    // Only a fully transmitting, nonmetallic SMOOTH dielectric uses the optimized R+T Fresnel-split
    // delta path: "smooth" is exactly the singularity rule of the transmission lobe
    // (isDeltaTransmission), so the split never meets a continuous transmission lobe.
    // Resolve this from the textured material rather than a host-side scalar threshold.
    glassMode = transmission >= 1.0 && metalness <= 0.0 && isDeltaTransmission(mat);
    float dielectricBase = 1.0 - metalness;
    float opaqueBase = dielectricBase * (1.0 - transmission);
    coatWeight = saturate(mat.coatColorWeight.w);
    fuzzWeight = saturate(mat.fuzzColorWeight.w);
    float subsurface = saturate(mat.subsurfaceColorWeight.w);
    subsurfaceWeight = opaqueBase * subsurface;
    // base_weight scales base_color for the diffuse and metal closures (MaterialX
    // diffuse_bsdf.weight and metal_reflectivity), not the dielectric interface or SSS.
    diffuseWeight = baseWeight * opaqueBase * (1.0 - subsurface);
    // G3 (spec): specular_weight modulates the dielectric F0/eta (see openpbrModulatedEta), NOT the
    // dielectric lobe weight — so the dielectric reflection carries the full base allocation and its
    // brightness is governed by the scaled Fresnel. For the METAL base, the spec applies
    // specular_weight directly as the generalized-Schlick BSDF weight (metal_bsdf weight=specular_weight).
    // At specular_weight=0 the modulated eta → 1 (no interface → zero reflection at ALL angles);
    // the Fresnel itself now honors that limit (mx_fresnel_F82 / fresnelGgxDirAlbedo fade
    // F90 = saturate(50·F0), exact-Fresnel vanishing-interface behavior), so NO lobe-weight
    // gate is needed here (the former SYN7 smoothstep hack is gone — C1).
    float specularParam = saturate(mat.specularColorWeight.w);
    specularWeight = glassMode ? 0.0 : dielectricBase;
    metalWeight = baseWeight * metalness * specularParam;
    transmissionWeight = dielectricBase * transmission;

    // Thin-walled subsurface degenerates into a diffuse reflection + diffuse transmission
    // sheet, split by the scatter anisotropy g per OpenPBR (reflect ½S(1-g), transmit ½S(1+g)).
    diffuseTransWeight = 0.0;
    bool thinWalled = mat.opacityFlagsPad.w > 0.5;
    if (thinWalled && subsurfaceWeight > 0.0) {
        float gss = clamp(mat.opacityFlagsPad.z, -1.0, 1.0);
        float ssFull = subsurfaceWeight;
        subsurfaceWeight = ssFull * 0.5 * (1.0 - gss);
        diffuseTransWeight = ssFull * 0.5 * (1.0 + gss);
    }

    float total = diffuseWeight + subsurfaceWeight + specularWeight + metalWeight + transmissionWeight + coatWeight + fuzzWeight + diffuseTransWeight;
    if (total <= 0.0) {
        diffuseWeight = 1.0;
        subsurfaceWeight = 0.0;
        specularWeight = 0.0;
        metalWeight = 0.0;
        transmissionWeight = 0.0;
        coatWeight = 0.0;
        fuzzWeight = 0.0;
        diffuseTransWeight = 0.0;
    }
}

/// Effective microfacet BTDF lobe weight at a surface hit. On solid exit (`exiting` non-thin-walled)
/// of a bulk-SSS material, non-walk rays inside the object (entered through the translucent lobe with
/// transmission_depth == 0) meet a dielectric boundary: their refraction out is owned by the
/// microfacet BTDF weighted by the translucent plus interior (bulk SSS) share, never by an unpaired
/// SSS-exit delta ray absent from evalBSDF/pdfBSDF. Entering hits and thin walls are unchanged.
float openpbrSurfaceTransmissionWeight(GpuMaterial mat, float transmissionWeight, float subsurfaceWeight, bool exiting)
{
    const bool bulkSss = mat.opacityFlagsPad.w <= 0.5 && mat.subsurfaceRadiusScale.w > 0.0;
    return (exiting && bulkSss) ? (transmissionWeight + subsurfaceWeight) : transmissionWeight;
}

/// OpenPBR interior volume ownership on entry refraction (reference openpbr_bsdf.h:46-49:
/// prepared.volume "applies to ray segments traveling inside the object after a transmission event").
/// When a solid has a bulk subsurface medium and no separate transmission_depth interior volume,
/// EVERY ray refracting into its interior enters that medium — never a clear straight-through
/// bypass that leaks unattenuated light through subsurface_color. Materials with t = 0 never select
/// the transmission lobe, so pure SSS entry is unchanged; thin walls have no interior medium.
bool openpbrBulkSssEntryMedium(GpuMaterial mat, bool exiting, out float3 sigmaT, out float3 albedo, out float g)
{
    sigmaT = 0.0.xxx;
    albedo = 0.0.xxx;
    g = 0.0;
    const bool bulkSss = mat.opacityFlagsPad.w <= 0.5 && mat.subsurfaceRadiusScale.w > 0.0;
    const float sssParam = saturate(mat.subsurfaceColorWeight.w);
    if (exiting || !bulkSss || sssParam <= 0.0 || mat.transmissionParams.x > 1.0e-4) {
        return false;
    }
    const float radius = max(mat.subsurfaceRadiusScale.w, 1.0e-4);
    const float gss = clamp(mat.opacityFlagsPad.z, -0.95, 0.95);
    sigmaT = sssExtinction(radius, saturate3(mat.subsurfaceRadiusScale.xyz));
    albedo = sssSingleScatterAlbedo(mat.subsurfaceColorWeight.xyz, gss);
    g = gss;
    return true;
}

// -----------------------------------------------------------------------------
// Bump/normal-map & smooth-normal shadow-terminator handling — Cycles fd544 per-closure model
// (Blender 5.4 fd544825489a):
//   - kernel/closure/bsdf_util.h:327-414: ensure_valid_specular_reflection /
//     maybe_ensure_valid_specular_reflection (microfacet closure normal valid_reflection_N).
//   - kernel/closure/bsdf.h:94-156: bump_shadowing_term (relative to the unperturbed smooth mesh
//     normal sd->N, with Ng used by maybe_ensure and the `<0` wedge gate), driven by Blender's
//     material `use_bump_map_correction` (default True, properties.py:1229).
//
// Estimator construction (provably unbiased, MIS-balanced):
// Cycles applies bump_shadowing per closure inside bsdf_eval and inside bsdf_sample's non-transmit
// branch with an unchanged lobe pdf, using a hybrid per-closure mix for continuation. Harmonia uses
// ONE symmetric effective BSDF f_eff = sum_c M_c(wi) f_c(wo, wi) shared identically by evalBSDF and
// sampleBSDF's continuous weight f_eff * |cos| / pdf_proposal, where M_c is Cycles' `bump_shadowing`
// with the is_eval=true `<0` wedge rule on all closures plus the GGX G softening on diffuse-class
// closures (CLOSURE_IS_BSDF_DIFFUSE, which includes sheen/fuzz and rough translucent). Because M_c
// multiplies eval identically for NEE and for BSDF-sampled continuations while pdfBSDF remains the
// exact continuous sampler proposal density, standard importance-sampling and balance-heuristic
// identities hold exactly: E[sample.weight] = integral f_eff*|cos| dOmega and NEE/continuation MIS
// weights pair the same integrand f_eff. No scalar terminator factor multiplies throughput after
// MIS, so transmitted continuations receive no extra post-MIS attenuation.
//
// M_c is a multiplier in [0, 1] and microfacet normals are rotated only toward Ng, so bump handling
// attenuates/shifts microstructure without manufacturing white-furnace energy. When callers omit
// meshNormal (zero vector), every M_c is exact 1.0 and microfacet frames stay on Ns, making all BSDF
// entry points bit-identical to the unperturbed legacy BSDF.
// -----------------------------------------------------------------------------

/// Cycles ensure_valid_specular_reflection (bsdf_util.h:327-398): rotates N toward Ng just enough
/// that mirror reflection of `wo` (direction toward viewer) has dot(Ng, R) >= min(0.9*dot(wo,Ng), 0.01).
float3 ensureValidSpecularReflection(float3 Ng, float3 wo, float3 N)
{
    const float3 R = 2.0 * dot(N, wo) * N - wo;
    const float Iz = dot(wo, Ng);
    const float threshold = min(0.9 * Iz, 0.01);
    if (dot(Ng, R) >= threshold) {
        return N;
    }
    const float3 Xraw = N - dot(N, Ng) * Ng;
    const float xlen = length(Xraw);
    const float3 X = xlen != 0.0 ? Xraw * (1.0 / xlen) : N; // safe_normalize_fallback
    const float Ix = dot(wo, X);
    const float a = Ix * Ix + Iz * Iz;
    const float b = 2.0 * (a + Iz * threshold);
    const float c = (threshold + Iz) * (threshold + Iz);
    const float disc = max(b * b - 4.0 * a * c, 0.0);
    const float safeA = max(a, 1.0e-20);
    const float Nz2 = (Ix < 0.0) ? (0.25 * (b + sqrt(disc)) / safeA)
                                 : (0.25 * (b - sqrt(disc)) / safeA);
    return sqrt(max(1.0 - Nz2, 0.0)) * X + sqrt(max(Nz2, 0.0)) * Ng;
}

/// Cycles maybe_ensure_valid_specular_reflection (bsdf_util.h:404-414, non-curve geometry).
float3 maybeEnsureValidSpecularReflection(float3 Ng, float3 wo, float3 N)
{
    if (all(Ng == N)) {
        return N;
    }
    return ensureValidSpecularReflection(Ng, wo, N);
}

/// Symmetric effective-BSDF multiplier M_c from Cycles bump_shadowing_term (bsdf.h:94-156).
/// Nm = unperturbed smooth mesh normal (sd->N, facing wo); scN = closure normal (Nb/cNb or Ns,
/// facing wo for diffuse); wi = direction toward light / sampled direction (away from surface).
float bumpShadowTerm(float3 Nm, float3 scN, float3 wi, bool isDiff)
{
    if (all(scN == Nm)) {
        return 1.0;
    }
    const float cosNsI = dot(Nm, wi);
    const float cosNsN = dot(Nm, scN);
    const float cosNI = dot(scN, wi);
    if (cosNsI * cosNsN * cosNI < 0.0) {
        return 0.0;
    }
    if (!isDiff) {
        return 1.0;
    }
    const float cos_i = abs(cosNsI);
    const float cos_d = abs(cosNsN);
    if (cos_d >= 1.0 || cos_i >= 1.0) {
        return 1.0;
    }
    if (cos_i < 1.0e-6) {
        return 0.0;
    }
    const float tan2_d = 1.0 / (cos_d * cos_d) - 1.0;
    const float bumpAlpha2 = saturate(0.125 * tan2_d);
    // bsdf_G<MicrofacetType::GGX>(bump_alpha2, cos_i): bsdf_lambda multiplies alpha2*tan^2 once.
    const float lam = 0.5 * (sqrt(1.0 + bumpAlpha2 * max(1.0 / (cos_i * cos_i) - 1.0, 0.0)) - 1.0);
    return 1.0 / (1.0 + lam);
}

/// Tangent frame around a (possibly rotated) microfacet normal following Cycles
/// make_orthonormals_tangent (sample/mapping.h:46-53: Y = normalize(cross(N,T)), X = cross(Y,N)),
/// with a safe fallback when T is parallel to N. Shared by eval/pdf/sample so proposal and pdf match.
void bumpValidMicroFrame(float3 wo, float3 Nb, float3 T, out float3 NsV, out float3 TsV, out float3 BsV)
{
    NsV = Nb;
    if (dot(NsV, wo) < 0.0) NsV = -NsV;
    float3 b = cross(NsV, T);
    if (dot(b, b) < 1.0e-20) {
        b = cross(NsV, abs(NsV.x) < 0.9 ? float3(1.0, 0.0, 0.0) : float3(0.0, 1.0, 0.0));
    }
    BsV = normalize(b);
    TsV = cross(BsV, NsV);
}

/// Resolved microfacet frames and reference normal for bump/terminator handling at one vertex.
struct OpenpbrBumpFrames {
    bool active;
    float3 Nm;             ///< sd->N: unperturbed smooth normal facing wo (== Ns when inactive)
    float3 nNb, tNb, bNb;  ///< base microfacet valid normal frame (== Ns,Ts,Bs when inactive)
    float3 nCb, tCb, bCb;  ///< coat microfacet valid normal frame (== cNs,cTs,cBs when inactive)
};

OpenpbrBumpFrames makeOpenpbrBumpFrames(float3 wo, float3 Ns, float3 Ts, float3 Bs,
                                       float3 cNs, float3 cTs, float3 cBs,
                                       float3 meshNormal, float3 geoNormal)
{
    OpenpbrBumpFrames bf;
    bf.active = (dot(meshNormal, meshNormal) > 0.25);
    bf.Nm = Ns;
    bf.nNb = Ns; bf.tNb = Ts; bf.bNb = Bs;
    bf.nCb = cNs; bf.tCb = cTs; bf.bCb = cBs;
    if (!bf.active) {
        return bf;
    }
    bf.Nm = normalize(meshNormal);
    if (dot(bf.Nm, wo) < 0.0) bf.Nm = -bf.Nm;
    float3 NgO = (dot(geoNormal, geoNormal) > 0.25) ? normalize(geoNormal) : bf.Nm;
    if (dot(NgO, wo) < 0.0) NgO = -NgO;

    const float3 Nb = maybeEnsureValidSpecularReflection(NgO, wo, Ns);
    bumpValidMicroFrame(wo, Nb, Ts, bf.nNb, bf.tNb, bf.bNb);
    const float3 cNb = maybeEnsureValidSpecularReflection(NgO, wo, cNs);
    bumpValidMicroFrame(wo, cNb, cTs, bf.nCb, bf.tCb, bf.bCb);
    return bf;
}
