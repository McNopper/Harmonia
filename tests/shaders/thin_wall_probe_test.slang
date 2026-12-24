// thin_wall_probe_test.slang - D-B unit probe of the thin-wall transmission lobe (R1b, 2026-12-20).
//
// Measures, through the ACTUAL pipeline (sampleBSDF -> resolveContinuousSample -> pdfBSDF/evalBSDF),
// the sampled energy of the white thin-wall transmission lobe as a function of the remapped
// transmission alpha alpha_t (Cycles f93 `bsdf_thin_glass_transmission_alpha`,
// kernel/closure/bsdf_microfacet.h:1544-1547) and decomposes it:
//
//   E[w | transmitted] / (2 T_window)  =  E_ss(mu, alpha_t) / E_fit(mu, alpha_t)
//
// where E_ss is the EXACT white-furnace albedo of the shader's own GGX lobe (D = GGX_D,
// G2 = 1/(1+Lambda_o+Lambda_i), integrated here in normalized-slope space: D(m) dw_m = p22 dx dy)
// and E_fit = `mx_ggx_dir_albedo_limit_corrected`, the 1/E energy scale of eval (A1). The
// conditional weight of a sampled lobe is (sum/w_lobe) * integral f_lobe cos dw, so for a sampler
// whose pdf is its exact density   E[w | transmitted] / (2 T_window) == E_ss / E_fit
// whatever the pdf. An energy below E_ss/E_fit is a sampler, pdf or resolve defect; E_ss/E_fit
// below 1 is the evaluated lobe and its energy scale.
//
// Material: pure white sheet (specular weight 1, IOR 1.5, transmission 1, no coat, thin-walled,
// no maps; sum = 2: specular 1 + transmission 1). alpha_t = sqr(r) * 3.4 * (eta-1) * (eta-0.5)^2
// / eta^3 with k(1.5) = 1.7/3.375.
//
// Every long accumulation is a two-level block sum (see BlockSum): a plain float32 sum of a fixed
// increment rounds to the same side every step (measured +1.7e-3 over 1.3e5 sample weights of 2R,
// +2.4e-3 over 5e5 quadrature terms), and a Kahan compensation is reassociated away by the shader
// compiler (measured: the identical bias with and without it).
//
// Row layout (one thread per row):
//   CONTINUOUS ladder: case = alphaIndex * 4 + angleIndex over
//     kAlphaT[7] = {2.8e-2, 1e-2, 1e-3, 1.8e-4, 5e-5, 2e-5, 1.5000001e-5},
//     kAngleDeg[4] = {0, 30, 60, 75}; rows case*3 + {0,1,2}:
//       0: (E[w|transmitted]/(2T), its standard error, E_ss, E_fit)
//       1: (min transmitted weight / 2T, max transmitted weight / 2T, energy of the whole sheet,
//           E[w|reflected]/(2R) - the reflection lobe keeps the RAW alpha sqr(r), not alpha_t)
//       2: (max |sample.pdf - pdfBSDF| / pdf, max |sample.weight - f cos/p| / w, alpha_t in use,
//           null fraction of the samples)
//     -> rows 0..83.
//   DELTA class (reference rule: alpha_t^2 <= 2e-10, i.e. alpha_t <= sqrt(2e-10) = 1.41421356e-5):
//     rows 84 + case*2 + k over kAlphaDelta[5] = {1.4140e-5 (alpha_t^2 = 1.99939e-10: below the
//     bound by 0.03%, discrete), 1.4144e-5 (alpha_t^2 = 2.00053e-10: above, continuous), 7.7e-6,
//     1.0e-6, 0} and the same 4 angles; case = alphaIndex*4 + angleIndex (0..19):
//       0: (E of the sheet, min weight, max weight, isDeltaTransmission)
//       1: (alpha_t, roughness, transmission lobe weight, glassMode)
//     -> rows 84..123.
//   JAR-material boundary (coat on: 1.0 / 0.1 / 1.47; specular weight 0.5, IOR 1.001,
//   transmission 0.98): rows 124 + i, i = 0..3:
//     r_b = (sqrt(2e-10) / k(eta))^(1/2) is the roughness at which alpha_t^2 = 2e-10 exactly
//     (eta = the closure ior `openpbrThinGlassIor`). 0: coat on, r = r_b*(1-1e-3); 1: coat on,
//     r = r_b*(1+1e-3); 2: coat off, r = r_b*(1-1e-3); 3: coat off, r = r_b*(1+1e-3):
//       (isDeltaTransmission, glassMode, r_b, alpha_t)
//   FACTORS of ONE sample weight, alpha_t 1.8e-4 (rows 128..131):
//     128, transmitted, 30 degrees: (f cos/pdf / (2 T_ladder), (1/E_fit) G2 (k mu+t)/mu, E_fit, G2)
//     129: (D_eval / D_pdf, (k mu+t)/mu, T_ladder / T_window, 0)
//     130, reflected, 0 degrees:   (weight / (2R), f cos/pdf / (2R), compWindow, R_ladder / R_window)
//     131: (alpha of the reflection lobe, D, G2, k mu + t)
//   SOLID class (rows 132..137; see the block in main):
//     (isDeltaTransmission, glassMode, closure ior `openpbrModulatedEta`, delta events / 256)

import common;
import math;
import bsdf;
import rng;

struct ProbePush { float4* outputs; };
[[vk::push_constant]] ProbePush pc;

static const float kAlphaT[7] = {2.8e-2, 1.0e-2, 1.0e-3, 1.8e-4, 5.0e-5, 2.0e-5, 1.5000001e-5};
static const float kAlphaDelta[5] = {1.4140e-5, 1.4144e-5, 7.7e-6, 1.0e-6, 0.0};
static const float kAngleDeg[4] = {0.0, 30.0, 60.0, 75.0};

/// Two-level float32 block sum: 256 blocks of at most 1024 plain adds. Each block stays below
/// 2^10·max|x| and the top level adds at most 256 block sums, so no long run rounds a fixed
/// increment to the same side.
struct BlockSum {
    float blocks[256];
};

BlockSum blockSum() {
    BlockSum s;
    [unroll]
    for (uint i=0u;i<256u;++i) {
        s.blocks[i]=0.0;
    }
    return s;
}

/// `index` is the term's ordinal in its stream (it selects the block).
void add(inout BlockSum s, uint index, float x) {
    s.blocks[(index>>10u)&255u]+=x;
}

float sumOf(BlockSum s) {
    float t=0.0;
    [unroll]
    for (uint i=0u;i<256u;++i) {
        t+=s.blocks[i];
    }
    return t;
}

/// Pure white thin sheet: no coat, no maps; r >= 0.0053 is continuous at IOR 1.5, below discrete.
GpuMaterial makePureSheet(float roughness) {
    GpuMaterial probe={};
    probe.baseColorWeight=float4(1,1,1,0);
    probe.specularColorWeight=float4(1,1,1,1);
    probe.specularRoughAnisoIor=float4(roughness,0,1.5,0);
    probe.transmissionColorWeight=float4(1,1,1,1);
    probe.transmissionParams=float4(0,roughness,0,20);
    probe.coatColorWeight=float4(1,1,1,0);
    probe.fuzzColorWeight=float4(1,1,1,0);
    probe.textureIndices=probe.textureIndices2=probe.textureIndices3=probe.textureIndices4=probe.textureIndices5=kNoTexture.xxxx;
    probe.opacityFlagsPad=float4(1,0,0,1);
    return probe;
}

/// The jar glass of the meetMAT package, white and without maps: coat on or off.
GpuMaterial makeJarSheet(float roughness, float coatWeight) {
    GpuMaterial probe=makePureSheet(roughness);
    probe.specularColorWeight=float4(1,1,1,0.5);
    probe.specularRoughAnisoIor=float4(roughness,0,1.001,0);
    probe.transmissionColorWeight=float4(1,1,1,0.98);
    probe.coatColorWeight=float4(1,1,1,coatWeight);
    probe.coatRoughAnisoIorDark=float4(.1,0,1.47,1);
    return probe;
}

/// k(eta) = 3.4 (eta-1)(eta-0.5)^2/eta^3, the Kulla-Conty factor at the pure sheet's IOR 1.5.
float roughnessForAlphaT(float alphaT) {
    return sqrt(alphaT / (3.4 * 0.5 * 1.0 / 3.375));
}

/// Exact white-furnace albedo of the shader's single-scatter GGX lobe:
/// E_ss = integral D(m) G2(i,o(m)) (o.m)/o.z dw_m over m with o(m).z > 0.
/// With normalized slopes m=(alpha*x~,alpha*y~,1)/sqrt(1+alpha²rho²), the solid-angle Jacobian
/// gives D(m) dw_m = p22(x~,y~) dx~ dy~ / m.z (equivalently D(m)(o.m)dw = p22(o.m)/m.z),
/// NOT p22 alone. In polar coordinates D(m)(o.m)/o.z dw_m = (1/2pi) G2 (o.m)/(m.z o.z) ds dphi,
/// s=1/(1+rho²). Midpoint rule on 1024 x 2048 cells. Omitting 1/m.z created the formerly recorded
/// +0.22..0.62% "sampler excess"; the corrected float64 normal-incidence integral is 0.999181904
/// at alpha=0.028 and equals the independent deterministic sampler/pdf integral.
float whiteFurnaceAlbedo(float mu, float alpha) {
    const uint nPhi=1024u, nS=2048u;
    const float sx=sqrt(max(1.0-mu*mu,0.0));
    BlockSum total=blockSum();
    for (uint i=0u;i<nS;++i) {
        const float s=(float(i)+.5)/float(nS);
        const float rho=sqrt(max(1.0/s-1.0,0.0));
        float rowSum=0.0;
        for (uint j=0u;j<nPhi;++j) {
            const float phi=2.0*kPi*(float(j)+.5)/float(nPhi);
            const float xt=rho*cos(phi), yt=rho*sin(phi);
            const float nrm=sqrt(1.0+alpha*alpha*(xt*xt+yt*yt));
            const float3 m=float3(alpha*xt,alpha*yt,1.0)/nrm;
            const float odm=sx*m.x+mu*m.z;
            const float3 wi=2.0*odm*m-float3(sx,0.0,mu);
            if (wi.z>0.0) {
                rowSum+=GGX_G2(wi,float3(sx,0.0,mu),alpha,alpha)*odm/m.z;
            }
        }
        add(total,i,rowSum);
    }
    // midpoint rule: (dphi = 2pi/nPhi) (ds = 1/nS), times the measure factor 1/(2pi)
    return sumOf(total)/float(nPhi*nS)/mu;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (mode>=138u) return;
    const uint sampleCount=262144u;
    const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
    if (mode>=132u) {
        // SOLID class (rows 132..137): the reference's ordinary microfacet pair. It is singular iff
        // the coat-roughened alpha product <= 2e-10 (bsdf_microfacet.h:1025) or the refraction is
        // index-matched on the CLOSURE ior (bsdf_microfacet.h:1089) - and `openpbr_specular`
        // modulates that ior by the coat (OpenPBR Eq. 74) and the specular weight (Eq. 25/26)
        // before any closure sees it (openpbr_util.h:184-196): `openpbrModulatedEta`.
        //   132: no coat, r = .0038: r^4 = 2.085e-10 > 2e-10                          continuous
        //   133: no coat, r = .0037: r^4 = 1.874e-10 <= 2e-10                         singular
        //   134: coat weight 1, coat ior = base ior 1.5, r = .2: closure ior = 1      singular
        //   135: the same coat, base ior 1.5005: closure ior = 1.000333              continuous
        //   136: row 134 with transmission dispersion on (per-channel lobes)           continuous
        //   137: coat weight .5, coat ior = base ior: closure ior = 1.25              continuous
        // (isDeltaTransmission, glassMode, closure ior, delta events among 256 samples)
        GpuMaterial probe=makePureSheet(mode==132u ? .0038 : (mode==133u ? .0037 : .2));
        probe.opacityFlagsPad.w=0.0;
        if (mode==134u || mode==135u || mode==136u) probe.coatColorWeight=float4(1,1,1,1);
        if (mode==137u) probe.coatColorWeight=float4(1,1,1,.5);
        if (mode>=134u) probe.coatRoughAnisoIorDark=float4(.1,0,1.5,1);
        if (mode==135u) probe.specularRoughAnisoIor.z=1.5005;
        if (mode==136u) probe.transmissionParams.z=1.0;
        const float eta=openpbrModulatedEta(openpbrClosureIor(probe.specularRoughAnisoIor.z),max(probe.specularColorWeight.w,0.0),
            openpbrClosureIor(probe.coatRoughAnisoIorDark.z),saturate(probe.coatColorWeight.w));
        float dW,ssW,spW,mW,tW,cW,fzW,dtW;
        bool mm,gm;
        computeLobeWeights(probe,dW,ssW,spW,mW,tW,cW,fzW,dtW,mm,gm);
        uint deltas=0u;
        for (uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(6607u,attempt);
            if (sampleBSDF(probe,n,n,t,b,n,t,b,false,rng).isDelta) ++deltas;
        }
        pc.outputs[mode]=float4(isDeltaTransmission(probe)?1.0:0.0,gm?1.0:0.0,eta,float(deltas));
        return;
    }
    if (mode>=128u) {
        // factors of one sample weight
        const float alphaT=1.8e-4;
        const float r=roughnessForAlphaT(alphaT);
        const GpuMaterial probe=makePureSheet(r);
        float aX,aY,taX,taY;
        openpbrThinGlassAlphas(probe,r,aX,aY,taX,taY);
        if (mode<130u) {
            // transmitted sample, 30 degrees
            const float mu=cos(radians(30.0));
            const float3 wo=float3(sqrt(max(1.0-mu*mu,0.0)),0.0,mu);
            RngState rng=makeRngState(9241u,0u);
            const BSDFSample s=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
            const float3 wi=s.direction;
            const float pdf=pdfBSDF(probe,wo,wi,n,t,b,n,t,b,false);
            const float3 f=evalBSDF(probe,wo,wi,n,t,b,n,t,b,false);
            const float3 wiR=float3(wi.x,wi.y,-wi.z);
            const float3 h=normalize(wo+wiR);
            const float D=GGX_D(h,taX,taX);
            const float G=GGX_G2(wiR,wo,taX,taX);
            const float tt=sqrt(sqr(taX*wo.x)+sqr(taX*wo.y)+wo.z*wo.z);
            const float aa=saturate(taX);
            const float sLen=1.0+length(wo.xy);
            const float kk=(1.0-aa*aa)*sLen*sLen/(sLen*sLen+aa*aa*wo.z*wo.z);
            const float eFit=mx_ggx_dir_albedo_limit_corrected(saturate(wo.z),taX);
            float3 rl,tl;
            openpbrSmoothThinWallCoefficients(1.5,mu,1.0.xxx,1.0.xxx,rl,tl);
            const float Tl=tl.x;
            const float T=openpbrThinWallTransmittance(1.5,mu);
            const float theory=Tl*(1.0/eFit)*G*(kk*mu+tt)/mu;
            // f cos / pdf over the same normalizer; the ratio of the two is D_eval/D_pdf.
            const float actual=f.x*abs(wi.z)/pdf;
            if (mode==128u) {
                pc.outputs[mode]=float4(actual/(2.0*Tl),theory/(2.0*Tl),eFit,G);
            } else {
                pc.outputs[mode]=float4(actual/theory,(kk*mu+tt)/mu,Tl/T,0.0);
            }
            return;
        }
        // reflected sample, normal incidence: the reflection lobe keeps the raw alpha sqr(r) =
        // 2 alpha_t under the window coefficient R' = F + T F and the Fss = 1 compensation.
        const float3 wo=float3(0.0,0.0,1.0);
        const float3 wi=float3(0.0,0.0,1.0);
        BSDFSample s;
        s.weight=0.0.xxx;
        for (uint attempt=0u;attempt<64u;++attempt) {
            RngState rng=makeRngState(9241u,attempt);
            s=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
            if (s.pdf>0.0 && s.direction.z>0.0) break;
        }
        const float pdf=pdfBSDF(probe,wo,s.direction,n,t,b,n,t,b,false);
        const float3 f=evalBSDF(probe,wo,s.direction,n,t,b,n,t,b,false);
        const float3 h=normalize(wo+s.direction);
        const float D=GGX_D(h,aX,aX);
        const float G=GGX_G2(s.direction,wo,aX,aX);
        const float tt=sqrt(sqr(aX*wo.x)+sqr(aX*wo.y)+wo.z*wo.z);
        const float aa=saturate(aX);
        const float sLen=1.0+length(wo.xy);
        const float kk=(1.0-aa*aa)*sLen*sLen/(sLen*sLen+aa*aa*wo.z*wo.z);
        const float comp=ggxMultiScatterCompensationFss(1.0.xxx,wo.z,aX).x;
        float3 rl,tl;
        openpbrSmoothThinWallCoefficients(1.5,1.0,1.0.xxx,1.0.xxx,rl,tl);
        const float R=openpbrThinWallReflectance(1.5,1.0);
        if (mode==130u) {
            pc.outputs[mode]=float4(s.weight.x/(2.0*R),(f.x*s.direction.z/pdf)/(2.0*R),comp,rl.x/R);
        } else {
            pc.outputs[mode]=float4(aX,D,G,kk*wo.z+tt);
        }
        return;
    }
    if (mode<84u) {
        const uint aIdx=mode/12u, angIdx=(mode/3u)%4u, k=mode%3u;
        const float alphaT=kAlphaT[aIdx];
        const float r=roughnessForAlphaT(alphaT);
        const GpuMaterial probe=makePureSheet(r);
        const float mu=cos(radians(kAngleDeg[angIdx]));
        const float3 wo=float3(sqrt(max(1.0-mu*mu,0.0)),0.0,mu);
        float aX,aY,taX,taY;
        openpbrThinGlassAlphas(probe,r,aX,aY,taX,taY);
        const float T=openpbrThinWallTransmittance(1.5,mu);
        const float R=openpbrThinWallReflectance(1.5,mu);
        // The direction EXACTLY as resolveContinuousSample evaluated it (never re-normalized: a
        // narrow lobe's half-vector is sensitive to the last bit of the direction, and the
        // pipeline's eval and pdf share this one value).
        if (k==0u) {
            const float ess=whiteFurnaceAlbedo(mu,taX);
            // Centered moments: mean = 1 + E[d], var = E[d^2] - E[d]^2 with d = w/(2T) - 1, so a
            // weight of 1 + 4e-5 keeps all its digits (E[w^2] - E[w]^2 cancels them away).
            BlockSum ds=blockSum(), d2s=blockSum();
            uint transmitted=0u;
            for (uint attempt=0u;attempt<sampleCount;++attempt) {
                RngState rng=makeRngState(9241u,attempt);
                const BSDFSample s=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
                if ((s.pdf<=0.0)||!all(isfinite(s.weight))||maxComp(s.weight)<=0.0) continue;
                if (dot(s.direction,n)<0.0) {
                    ++transmitted;
                    const float d=s.weight.x/(2.0*T)-1.0;
                    add(ds,attempt,d);
                    add(d2s,attempt,d*d);
                }
            }
            const float nn=float(transmitted);
            const float centered=sumOf(ds)/nn;
            const float variance=max(sumOf(d2s)/nn-centered*centered,0.0);
            pc.outputs[mode]=float4(1.0+centered,sqrt(variance/nn),ess,mx_ggx_dir_albedo_limit_corrected(mu,taX));
            return;
        }
        BlockSum allSum=blockSum(), reflSum=blockSum();
        float minW=1e30, maxW=0;
        float maxPdfErr=0, maxWeightErr=0;
        uint nulls=0u, transmitted=0u;
        for (uint attempt=0u;attempt<sampleCount;++attempt) {
            RngState rng=makeRngState(9241u,attempt);
            const BSDFSample s=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
            const bool nullS=(s.pdf<=0.0)||!all(isfinite(s.weight))||maxComp(s.weight)<=0.0;
            if (nullS) { ++nulls; continue; }
            add(allSum,attempt,s.weight.x);
            const float3 wi=s.direction;
            if (dot(wi,n)<0.0) {
                ++transmitted;
                minW=min(minW,s.weight.x);
                maxW=max(maxW,s.weight.x);
                const float pdf=pdfBSDF(probe,wo,wi,n,t,b,n,t,b,false);
                const float3 f=evalBSDF(probe,wo,wi,n,t,b,n,t,b,false);
                const float3 w=f*(abs(wi.z)/pdf);
                maxPdfErr=max(maxPdfErr,abs(s.pdf-pdf)/max(pdf,1e-6));
                maxWeightErr=max(maxWeightErr,maxComp(abs(s.weight-w))/max(maxComp(w),1e-6));
            } else {
                add(reflSum,attempt,s.weight.x);
            }
        }
        pc.outputs[mode]= k==1u
            ? float4(minW/(2.0*T),maxW/(2.0*T),sumOf(allSum)/float(sampleCount-nulls),
                     (sumOf(reflSum)/float(sampleCount-nulls-transmitted))/(2.0*R))
            : float4(maxPdfErr,maxWeightErr,taX,float(nulls)/float(sampleCount));
        return;
    }
    if (mode<124u) {
        const uint aIdx=(mode-84u)/8u, angIdx=((mode-84u)/2u)%4u, k=(mode-84u)%2u;
        const float alphaT=kAlphaDelta[aIdx];
        const float r=roughnessForAlphaT(alphaT);
        const GpuMaterial probe=makePureSheet(r);
        const float mu=cos(radians(kAngleDeg[angIdx]));
        const float3 wo=float3(sqrt(max(1.0-mu*mu,0.0)),0.0,mu);
        if (k==1u) {
            float aX,aY,taX,taY;
            openpbrThinGlassAlphas(probe,r,aX,aY,taX,taY);
            float dW,ssW,spW,mW,tW,cW,fzW,dtW;
            bool mm,gm;
            computeLobeWeights(probe,dW,ssW,spW,mW,tW,cW,fzW,dtW,mm,gm);
            pc.outputs[mode]=float4(taX,r,tW,gm?1.0:0.0);
            return;
        }
        BlockSum sum=blockSum();
        float minW=1e30, maxW=0;
        for (uint attempt=0u;attempt<sampleCount;++attempt) {
            RngState rng=makeRngState(9241u,attempt);
            const BSDFSample s=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
            add(sum,attempt,s.weight.x);
            minW=min(minW,s.weight.x);
            maxW=max(maxW,s.weight.x);
        }
        pc.outputs[mode]=float4(sumOf(sum)/float(sampleCount),minW,maxW,isDeltaTransmission(probe)?1.0:0.0);
        return;
    }
    // jar-material boundary, rows 124..127
    const uint i=mode-124u;
    const float coatWeight=(i<2u)?1.0:0.0;
    const float side=(i%2u==0u)?0.999:1.001;
    GpuMaterial probe=makeJarSheet(0.3,coatWeight);
    const float eta=openpbrThinGlassIor(probe);
    // r_b: alpha_t(r)^2 = 2e-10  <=>  sqr(r) * k(eta) = sqrt(2e-10)
    const float kEta=3.4*(eta-1.0)*sqr(eta-0.5)/(sqr(eta)*eta);
    const float rB=sqrt(sqrt(2.0e-10)/kEta);
    probe.specularRoughAnisoIor.x=rB*side;
    float aX,aY,taX,taY;
    openpbrThinGlassAlphas(probe,probe.specularRoughAnisoIor.x,aX,aY,taX,taY);
    float dW,ssW,spW,mW,tW,cW,fzW,dtW;
    bool mm,gm;
    computeLobeWeights(probe,dW,ssW,spW,mW,tW,cW,fzW,dtW,mm,gm);
    pc.outputs[mode]=float4(isDeltaTransmission(probe)?1.0:0.0,gm?1.0:0.0,rB,taX);
}
