import common;
import math;
import bsdf;
import medium_walk;
import path_integrator;
import photon_source;

struct MeasurePush { float4* outputs; };
[[vk::push_constant]] MeasurePush pc;

/// True when `mode` lies in the inclusive range [first, last] of measurement modes.
bool ownsMode(uint mode, uint first, uint last) {
    return mode>=first && mode<=last;
}

GpuMaterial makeThinProbe(float roughness, float transmission, float specularWeight, float3 tint) {
    GpuMaterial probe={};
    probe.baseColorWeight=float4(1,1,1,0);
    probe.specularColorWeight=float4(1,1,1,specularWeight);
    probe.specularRoughAnisoIor=float4(roughness,0,1.5,0);
    probe.transmissionColorWeight=float4(tint,transmission);
    probe.transmissionParams=float4(0,roughness,0,20);
    probe.coatColorWeight=float4(1,1,1,0);
    probe.fuzzColorWeight=float4(1,1,1,0);
    probe.textureIndices=probe.textureIndices2=probe.textureIndices3=probe.textureIndices4=kNoTexture.xxxx;
    probe.opacityFlagsPad=float4(1,0,0,1);
    return probe;
}

GpuMaterial makeCoatRatioProbe(float roughness, float anisotropy, float coatIor) {
    GpuMaterial probe={};
    probe.baseColorWeight=float4(.8,.8,.8,1);
    probe.specularColorWeight=float4(1,1,1,0);
    probe.specularRoughAnisoIor=float4(.3,0,1.5,0);
    probe.coatColorWeight=float4(1,1,1,1);
    probe.coatRoughAnisoIorDark=float4(roughness,anisotropy,coatIor,0);
    probe.fuzzColorWeight=float4(1,1,1,0);
    probe.textureIndices=probe.textureIndices2=probe.textureIndices3=probe.textureIndices4=kNoTexture.xxxx;
    probe.opacityFlagsPad=float4(1,0,0,0);
    return probe;
}

GpuMaterial makeSmoothTirProbe(float transmission) {
    GpuMaterial probe=makeThinProbe(0,transmission,1,1.0.xxx);
    probe.opacityFlagsPad.w=0;
    return probe;
}

GpuMaterial makeSolidInteriorProbe() {
    GpuMaterial probe=makeThinProbe(.2,.5,1,1.0.xxx);
    probe.opacityFlagsPad.w=0;
    probe.coatColorWeight=float4(.25,.5,.75,1);
    probe.coatRoughAnisoIorDark=float4(.1,0,1.7,1);
    probe.fuzzColorWeight=float4(.45,.45,.45,.4);
    probe.fuzzRoughPad=float4(.8,0,0,0);
    return probe;
}

GpuMaterial makeAdobeCase13() {
    GpuMaterial probe={};
    probe.baseColorWeight=float4(.2,.5,.1,1);
    probe.specularColorWeight=float4(.521,.521,.521,.5);
    probe.specularRoughAnisoIor=float4(.3,0,1.1,0);
    probe.coatColorWeight=float4(.46778,1,.46778,1);
    probe.coatRoughAnisoIorDark=float4(.1,0,1.7,1);
    probe.fuzzColorWeight=float4(.45,.45,.45,.4);
    probe.fuzzRoughPad=float4(.8,0,0,0);
    probe.textureIndices=probe.textureIndices2=probe.textureIndices3=probe.textureIndices4=kNoTexture.xxxx;
    probe.opacityFlagsPad=float4(1,0,0,0);
    return probe;
}

float evalCoatBaseRatio(GpuMaterial full, float3 wo, float3 wi,
    float3 n, float3 t, float3 b, float3 coatN, float3 coatT, float3 coatB, bool exiting) {
    GpuMaterial coatOnly=full;
    coatOnly.baseColorWeight.w=0;
    GpuMaterial uncoated=full;
    uncoated.coatColorWeight.w=0;
    const float combined=evalBSDF(full,wo,wi,n,t,b,coatN,coatT,coatB,exiting).x;
    const float coat=evalBSDF(coatOnly,wo,wi,n,t,b,coatN,coatT,coatB,exiting).x;
    const float base=evalBSDF(uncoated,wo,wi,n,t,b,coatN,coatT,coatB,exiting).x;
    return (combined-coat)/base;
}

float transmittedMean(GpuMaterial probe, float3 wo,
    float3 n, float3 t, float3 b, float3 coatN, float3 coatT, float3 coatB, bool exiting) {
    float sum=0;
    uint count=0;
    for(uint attempt=0;attempt<256u;++attempt) {
        RngState rng=makeRngState(123u,attempt);
        BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,coatN,coatT,coatB,exiting,rng);
        if(dot(sampled.direction,n)<0 && sampled.weight.x>0) { sum+=sampled.weight.x; ++count; }
    }
    return count != 0u ? sum/count : 0;
}

float2 transmittedMeanAndCos(GpuMaterial probe, float3 wo,
    float3 n, float3 t, float3 b, float3 coatN, float3 coatT, float3 coatB, bool exiting) {
    float sum=0,cosSum=0;
    uint count=0;
    for(uint attempt=0;attempt<256u;++attempt) {
        RngState rng=makeRngState(123u,attempt);
        BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,coatN,coatT,coatB,exiting,rng);
        if(dot(sampled.direction,n)<0 && sampled.weight.x>0) {
            sum+=sampled.weight.x;
            cosSum+=abs(dot(sampled.direction,coatN));
            ++count;
        }
    }
    return count != 0u ? float2(sum,cosSum)/float(count) : 0.0.xx;
}

float2 coatedWhiteFurnace(float coatRoughness, float anisotropy, bool tiltedCoat, bool coatEnabled = true, bool thinFilm = false) {
    GpuMaterial probe=makeCoatRatioProbe(coatRoughness,anisotropy,1.7);
    probe.coatColorWeight.w=coatEnabled ? 1 : 0;
    if (thinFilm) {
        probe.thinFilmParams=float4(500,1.4,1,0);
    }
    probe.baseColorWeight.xyz=1.0.xxx;
    probe.coatRoughAnisoIorDark.w=1;
    const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
    const float3 wo=normalize(float3(1,0,1));
    const float3 coatN=tiltedCoat ? normalize(float3(.25,0,1)) : n;
    const float3 coatT=tiltedCoat ? normalize(float3(coatN.z,0,-coatN.x)) : t;
    const float3 coatB=cross(coatN,coatT);
    GpuMaterial coatOnly=probe;
    coatOnly.baseColorWeight.w=0;
    // Remove every base closure: specular_weight=0 alone still leaves a dielectric closure
    // whose base film is allowed to respond. This control must contain the separate coat only.
    coatOnly.baseMetalnessDiffRough.x=1;
    coatOnly.specularColorWeight.w=0;
    float2 sums=0.0.xx;
    const uint sampleCount=4096u;
    for(uint attempt=0;attempt<sampleCount;++attempt) {
        RngState rng=makeRngState(991u,attempt);
        const float3 wi=toWorld(sampleCosineHemisphere(randFloat2(rng)),t,b,n);
        sums.x+=evalBSDF(probe,wo,wi,n,t,b,coatN,coatT,coatB,false).x*kPi;
        sums.y+=evalBSDF(coatOnly,wo,wi,n,t,b,coatN,coatT,coatB,false).x*kPi;
    }
    return sums/float(sampleCount);
}

float deltaReflectionMean(GpuMaterial probe, float3 wo,
    float3 n, float3 t, float3 b, float3 coatN, float3 coatT, float3 coatB, bool exiting) {
    float sum=0;
    uint count=0;
    for(uint attempt=0;attempt<256u;++attempt) {
        RngState rng=makeRngState(123u,attempt);
        BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,coatN,coatT,coatB,exiting,rng);
        if(sampled.isDelta && dot(sampled.direction,n)>0 && sampled.weight.x>0) { sum+=sampled.weight.x; ++count; }
    }
    return count != 0u ? sum/count : 0;
}

GpuMaterial makeExactCoatedRoughThinWall() {
    // Match work/adobe_oracle/constant_jar.materials.toml through Aether defaults
    // and MaterialLibrary.cpp's GpuMaterial packing. No production material override.
    GpuMaterial probe={};
    probe.baseColorWeight=float4(.8,.8,.8,1);
    probe.baseMetalnessDiffRough=float4(0,0,0,0);
    probe.specularColorWeight=float4(1,1,1,.5);
    probe.specularRoughAnisoIor=float4(.3,0,1.0010000467300415,0);
    probe.transmissionColorWeight=float4(.9723213911056519,1,.949999988079071,.9800000190734863);
    probe.transmissionParams=float4(1.0000000474974514e-5,.3,0,20);
    probe.transmissionScatter=float4(1,.9999899864196777,.9999899864196777,0);
    probe.subsurfaceColorWeight=float4(.5080849528312683,.831602931022644,.9740633964538574,0);
    probe.subsurfaceRadiusScale=float4(1,.5,.25,1.0000000474974514e-5);
    probe.coatColorWeight=float4(1,1,1,1);
    probe.coatRoughAnisoIorDark=float4(.1,0,1.4700000286102295,1);
    probe.fuzzColorWeight=float4(1,1,1,0);
    probe.fuzzRoughPad=float4(.5,0,0,0);
    probe.thinFilmParams=float4(500,1.4,0,0);
    probe.emissionColorLum=float4(1,1,1,0);
    probe.textureIndices=probe.textureIndices2=probe.textureIndices3=probe.textureIndices4=kNoTexture.xxxx;
    probe.opacityFlagsPad=float4(1,0,0,1);
    return probe;
}

float3 sphericalDirectionalAlbedo(GpuMaterial probe, float3 wo, bool exiting, bool unitLambertian = false) {
    // Deterministic equal-area quadrature over BOTH hemispheres. On each hemisphere
    // z is uniform in [0,1], phi is uniform in [0,2pi), and dω = dz dphi. Since the
    // cosine is z, E = 2pi/(Nphi*Nz) * sum(f*z) over the two hemispheres.
    const uint phiSteps=128u,zSteps=128u;
    const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
    float3 sum=0.0.xxx;
    for(uint iz=0u;iz<zSteps;++iz) {
        const float z=(float(iz)+.5)/float(zSteps);
        const float r=sqrt(max(1-z*z,0));
        float3 rowSum=0.0.xxx;
        for(uint ip=0u;ip<phiSteps;++ip) {
            const float phi=2*kPi*(float(ip)+.5)/float(phiSteps);
            const float3 upper=float3(r*cos(phi),r*sin(phi),z);
            const float3 wiU=toWorld(upper,t,b,n);
            const float3 wiL=toWorld(float3(upper.x,upper.y,-upper.z),t,b,n);
            const float3 fU=unitLambertian ? kInvPi.xxx : evalBSDF(probe,wo,wiU,n,t,b,n,t,b,exiting);
            const float3 fL=unitLambertian ? 0.0.xxx : evalBSDF(probe,wo,wiL,n,t,b,n,t,b,exiting);
            rowSum+=(fU+fL)*z;
        }
        sum+=rowSum;
    }
    return sum*(2*kPi/float(phiSteps*zSteps));
}

float4 sampledSphericalDirectionalAlbedo(GpuMaterial probe, float3 wo, bool exiting) {
    // E = integral(f*|cos| dwi) is exactly E_sample[weight], because
    // sampleBSDF returns f*|cos|/pdf for continuous events. The exact test
    // materials have no delta events. Four independent batches expose finite-
    // sample precision instead of hiding it in a tolerance.
    const uint batchCount=4u,sampleCount=65536u;
    float3 means[batchCount];
    for(uint batch=0u;batch<batchCount;++batch) {
        float3 sum=0.0.xxx;
        for(uint attempt=0u;attempt<sampleCount;++attempt) {
            RngState rng=makeRngState(991u+batch*7919u,attempt);
            const BSDFSample sampled=sampleBSDF(probe,wo,
                float3(0,0,1),float3(1,0,0),float3(0,1,0),
                float3(0,0,1),float3(1,0,0),float3(0,1,0),exiting,rng);
            sum+=sampled.weight;
        }
        means[batch]=sum/float(sampleCount);
    }
    float3 mean=0.0.xxx;
    for(uint batch=0u;batch<batchCount;++batch) mean+=means[batch];
    mean/=float(batchCount);
    float spread=0;
    for(uint batch=0u;batch<batchCount;++batch) spread=max(spread,maxComp(abs(means[batch]-mean)));
    return float4(mean,spread);
}

float4 sampledCoatAndBaseGreen(GpuMaterial full, GpuMaterial coatOnly, float3 wo) {
    const uint batchCount=4u,sampleCount=65536u;
    const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
    float3 ns,ts,bs;
    orientFrame(wo,n,t,b,ns,ts,bs);
    float4 sums=0.0.xxxx;
    for(uint batch=0u;batch<batchCount;++batch) {
        for(uint attempt=0u;attempt<sampleCount;++attempt) {
            RngState rng=makeRngState(991u+batch*7919u,attempt);
            const BSDFSample sampled=sampleBSDF(full,wo,n,t,b,n,t,b,false,rng);
            if(sampled.pdf<=0) continue;
            const float cosine=abs(dot(sampled.direction,ns));
            const float fullValue=evalBSDF(full,wo,sampled.direction,n,t,b,n,t,b,false).y;
            const float coatValue=evalBSDF(coatOnly,wo,sampled.direction,n,t,b,n,t,b,false).y;
            const float baseValue=fullValue-coatValue;
            const float scale=cosine/sampled.pdf;
            sums.x+=coatValue*scale;
            if(dot(sampled.direction,ns)>0) sums.y+=baseValue*scale;
            else sums.z+=baseValue*scale;
            sums.w+=fullValue*scale;
        }
    }
    return sums/float(batchCount*sampleCount);
}

GpuMaterial makeGlossyDiffuseProbe(float3 color, float baseWeight, float specularWeight) {
    GpuMaterial probe={};
    probe.baseColorWeight=float4(color,baseWeight);
    probe.baseMetalnessDiffRough=float4(0,0,0,0);
    probe.specularColorWeight=float4(1,1,1,specularWeight);
    probe.specularRoughAnisoIor=float4(.3,0,1.5,0);
    probe.transmissionColorWeight=float4(1,1,1,0);
    probe.subsurfaceColorWeight=float4(1,1,1,0);
    probe.coatColorWeight=float4(1,1,1,0);
    probe.fuzzColorWeight=float4(1,1,1,0);
    probe.textureIndices=probe.textureIndices2=probe.textureIndices3=probe.textureIndices4=kNoTexture.xxxx;
    probe.opacityFlagsPad=float4(1,0,0,0);
    return probe;
}

/// Actual smooth dispersion must produce three geometrically distinct Snell
/// clusters on both sides of a solid interface. Expected directions use literal
/// IORs and the library refract(), not the production dispersion helper.
float4 dispersiveDirectionClusters(bool exiting) {
    GpuMaterial probe=makeThinProbe(0,1,1,1.0.xxx);
    probe.opacityFlagsPad.w=0;
    probe.transmissionParams=float4(0,0,1,9);
    const float3 n=exiting ? float3(0,0,-1) : float3(0,0,1);
    const float3 t=float3(1,0,0);
    const float3 b=exiting ? float3(0,-1,0) : float3(0,1,0);
    const float3 wo=exiting ? float3(.5,0,-sqrt(.75)) : normalize(float3(1,0,1));
    const float3 woL=toLocal(wo,t,b,n);
    const float3 etas=float3(1.4444444444,1.5,1.5555555556);
    float3 expected[3];
    for(uint ch=0u;ch<3u;++ch) {
        const float etaRatio=exiting ? etas[ch] : 1.0/etas[ch];
        expected[ch]=refract(-woL,float3(0,0,1),etaRatio);
    }
    uint counts[3]={0u,0u,0u};
    uint invalid=0u;
    for(uint attempt=0u;attempt<256u;++attempt) {
        RngState rng=makeRngState(8441u,attempt);
        const BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,exiting,rng);
        const float3 local=toLocal(sampled.direction,t,b,n);
        if(local.z>=0) continue; // Separate continuous reflection lobe.
        const bool finite=all(isfinite(sampled.weight)) && isfinite(sampled.pdf) && all(isfinite(sampled.direction));
        if(sampled.isDelta || !finite || sampled.pdf<=0 || maxComp(sampled.weight)<=0) {
            ++invalid;
            continue;
        }
        uint best=0u;
        float bestDistance=1.0e30;
        for(uint ch=0u;ch<3u;++ch) {
            const float distance=length(local-expected[ch]);
            if(distance<bestDistance) {
                bestDistance=distance;
                best=ch;
            }
        }
        if(bestDistance>.005) ++invalid;
        else ++counts[best];
    }
    return float4(counts[0],counts[1],counts[2],invalid);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,0u,11u) && !ownsMode(mode,151u,167u)) return;
    if(mode==167u) {
        // Weight-vector AOV conservation + exact per-bucket routing (Cycles pass_diffuse_weight /
        // pass_glossy_weight ratios; transmission weight = 1 - wD - wG). Each bucket is checked
        // against its explicitly assembled expected sum, and the bucket total must equal the
        // total input contribution.
        AovBuckets a = aovEmpty();
        const float3 wMix = float3(0.25, 0.5, 0.75), gMix = float3(0.5, 0.25, 0.0);
        const float3 one = 1.0.xxx, zero = 0.0.xxx;
        const float3 c0 = float3(1, 2, 3), c1 = float3(4, 5, 6), c2 = float3(7, 8, 9), c3 = float3(10, 11, 12);
        aovAccumSurfaceNEEW(a, one, zero, 0u, c0);        // 100% diffuse DIRECT
        aovAccumSurfaceNEEW(a, wMix, gMix, 2u, c1);      // mixed split INDIRECT (depth 2)
        aovAccumSurfaceNEEW(a, zero, zero, 0u, c2);      // 100% transmission DIRECT (wT = 1)
        aovAccumEmissionW(a, one, zero, 0u, c3);         // camera-ray EMIT
        const float3 c4 = float3(13, 14, 15), c5 = float3(16, 17, 18), c6 = float3(19, 20, 21), c7 = float3(22, 23, 24);
        aovAccumLightHitW(a, wMix, gMix, 1u, c4);        // light hit at surface count 1: mixed DIRECT
        aovAccumLightHitW(a, zero, zero, 3u, c5);        // light hit at surface count 3: transmission INDIRECT
        aovAccumEmissionW(a, zero, one, 1u, c6);         // emitter hit at surface count 1: glossy DIRECT
        aovAccumEmissionW(a, one, zero, 0u, c7);         // camera sees emitter: EMIT
        a.environment += float3(2, 1, 0);                // camera-ray environment bucket

        const float3 eDiffDir = c0 + wMix * c4;
        const float3 eDiffInd = wMix * c1;
        const float3 eGlossDir = gMix * c4 + c6;
        const float3 eGlossInd = gMix * c1;
        const float3 eTransDir = (1.0.xxx - zero - zero) * c2 + (1.0.xxx - wMix - gMix) * c4;
        const float3 eTransInd = (1.0.xxx - wMix - gMix) * c1 + c5;
        const float3 eEnv = float3(2, 1, 0);
        const float3 eEmit = c3 + c7;

        float routingError = 0.0;
        routingError += maxComp(abs(a.diffuseDirect - eDiffDir));
        routingError += maxComp(abs(a.diffuseIndirect - eDiffInd));
        routingError += maxComp(abs(a.glossyDirect - eGlossDir));
        routingError += maxComp(abs(a.glossyIndirect - eGlossInd));
        routingError += maxComp(abs(a.transmissionDirect - eTransDir));
        routingError += maxComp(abs(a.transmissionIndirect - eTransInd));
        routingError += maxComp(abs(a.environment - eEnv));
        routingError += maxComp(abs(a.emit - eEmit));

        const float3 totalIn = c0 + c1 + c2 + c3 + c4 + c5 + c6 + c7 + eEnv;
        const float3 totalOut = a.diffuseDirect + a.diffuseIndirect + a.glossyDirect + a.glossyIndirect
                              + a.transmissionDirect + a.transmissionIndirect + a.environment + a.emit;
        const float conservationError = maxComp(abs(totalIn - totalOut));
        pc.outputs[mode] = float4(conservationError, routingError, maxComp(abs(totalIn)), 1.0);
        return;
    }
    if(mode==166u) {
        // Adjoint control for the reference non-reciprocal substrate coupling.
        // Subtract the identical spec-only material on both sides so the check
        // isolates diffuse transport even if specular compensation is directional.
        const GpuMaterial full=makeGlossyDiffuseProbe(1.0.xxx,1,1);
        const GpuMaterial specular=makeGlossyDiffuseProbe(1.0.xxx,0,1);
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1)),wi=normalize(float3(.2,0,1));
        const float3 diffuseR=evalBSDF(full,wo,wi,n,t,b,n,t,b,false,false)
            -evalBSDF(specular,wo,wi,n,t,b,n,t,b,false,false);
        const float3 diffuseA=evalBSDF(full,wi,wo,n,t,b,n,t,b,false,true)
            -evalBSDF(specular,wi,wo,n,t,b,n,t,b,false,true);
        const float error=maxComp(abs(diffuseR-diffuseA))/max(maxComp(abs(diffuseR)),1e-6);
        const float guard=min(maxComp(abs(diffuseR)),maxComp(abs(diffuseA)));
        pc.outputs[mode]=float4(error,guard,maxComp(abs(diffuseR)),maxComp(abs(diffuseA)));
        return;
    }
    if(mode>=161u) {
        const bool grey=mode==163u;
        const bool specularOnly=mode==164u;
        const bool noInterface=mode==165u;
        GpuMaterial probe=makeGlossyDiffuseProbe(
            grey ? .5.xxx : 1.0.xxx,
            specularOnly ? 0 : 1,
            noInterface ? 0 : 1);
        const float3 wo=mode==162u ? normalize(float3(1,0,1)) : float3(0,0,1);
        const float3 energy=sphericalDirectionalAlbedo(probe,wo,false);
        pc.outputs[mode]=float4(energy,0);
        return;
    }
    if(mode==158u || mode==159u) {
        pc.outputs[mode]=dispersiveDirectionClusters(mode==159u);
        return;
    }
    if(mode==160u) {
        // specular_weight=0 is an index-matched interface. Dispersion at IOR 1
        // has no physical meaning and must not recreate reflection/transport.
        GpuMaterial probe=makeThinProbe(0,1,0,1.0.xxx);
        probe.opacityFlagsPad.w=0;
        probe.transmissionParams=float4(0,0,1,20);
        float etaError=0;
        for(uint ch=0u;ch<3u;++ch) etaError=max(etaError,abs(openpbrDispersionEtaS(1,probe,ch)-1));
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(.999847695,0,.017452406));
        const float3 wi=reflect(-wo,n);
        const float3 reflected=evalBSDF(probe,wo,wi,n,t,b,n,t,b,false);
        float sampledReflection=0;
        uint invalid=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(8441u,attempt);
            const BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
            if(!all(isfinite(sampled.weight)) || !isfinite(sampled.pdf) || !all(isfinite(sampled.direction))) ++invalid;
            if(sampled.direction.z>0) sampledReflection=max(sampledReflection,maxComp(abs(sampled.weight)));
        }
        pc.outputs[mode]=float4(etaError,maxComp(abs(reflected)),sampledReflection,invalid);
        return;
    }
    if(mode==157u) {
        // Nonzero coated reflection known answer. Derive each relative-IOR Fresnel
        // value directly instead of calling the dispersed thin-film wrapper under test.
        GpuMaterial probe=makeThinProbe(.2,1,1,1.0.xxx);
        probe.opacityFlagsPad.w=0;
        probe.coatColorWeight=float4(1,1,1,1);
        probe.coatRoughAnisoIorDark=float4(0,0,1.6,1);
        probe.transmissionParams=float4(0,.2,1,20);
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        const float3 wi=normalize(float3(-.75,0,.35));
        const float3 actual=evalBSDF(probe,wo,wi,n,t,b,n,t,b,false);
        float alphaX,alphaY,coatAlphaX,coatAlphaY;
        computeAlpha(.2,0,alphaX,alphaY);
        computeAlpha(0,0,coatAlphaX,coatAlphaY);
        const float coatF=fresnelDielectric(wo.z,1.6);
        const float3 coat=evalReflectionMicrofacetDielectric(1.6,1.0.xxx,wo,wi,coatAlphaX,coatAlphaY);
        const float VoH=saturate(dot(wo,normalize(wo+wi)));
        const float3 etas=float3(1.0633333333,1.0666666667,1.07);
        float3 expected=coat;
        for(uint ch=0u;ch<3u;++ch) {
            const float eta=etas[ch];
            const float F=fresnelDielectric(VoH,eta);
            const float F0=iorToF0(eta).x;
            const float3 base=evalReflectionMicrofacetWithFresnel(F.xxx,F0.xxx,wo,wi,alphaX,alphaY);
            expected[ch]+=(1-coatF)*base[ch];
        }
        const float relativeError=maxComp(abs(actual-expected))/max(maxComp(abs(expected)),1e-6);
        pc.outputs[mode]=float4(relativeError,maxComp(actual),maxComp(expected),maxComp(abs(actual-expected)));
        return;
    }
    if(mode==155u || mode==156u) {
        // OpenPBR 1.1.2 reduction: f_SSS carries (1-T)S. Exercise the actual
        // lobe-selection PMF and conditional delta-entry weight independently.
        const float transmission=mode==155u ? .17308 : .5;
        GpuMaterial sss={};
        sss.baseColorWeight=float4(0,0,0,1);
        sss.specularColorWeight=float4(1,1,1,1);
        sss.specularRoughAnisoIor=float4(0,0,1.5,0);
        sss.transmissionColorWeight=float4(1,1,1,transmission);
        sss.subsurfaceColorWeight=float4(1,1,1,1);
        sss.subsurfaceRadiusScale=float4(1,.5,.25,.01);
        sss.coatColorWeight=float4(1,1,1,0);
        sss.fuzzColorWeight=float4(1,1,1,0);
        sss.textureIndices=sss.textureIndices2=sss.textureIndices3=sss.textureIndices4=kNoTexture.xxxx;
        sss.opacityFlagsPad=float4(1,0,.25,0);
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const uint sampleCount=65536u;
        float entrySum=0;
        float firstEntryWeight=0;
        uint entryCount=0u,invalidCount=0u;
        for(uint attempt=0u;attempt<sampleCount;++attempt) {
            RngState rng=makeRngState(1771u,attempt);
            const BSDFSample sampled=sampleBSDF(sss,n,n,t,b,n,t,b,false,rng);
            const bool finite=all(isfinite(sampled.weight)) && isfinite(sampled.pdf) &&
                all(isfinite(sampled.direction)) && all(isfinite(sampled.mediumSigmaT)) &&
                all(isfinite(sampled.mediumAlbedo)) && isfinite(sampled.mediumG) && isfinite(sampled.mediumEta);
            if(!finite) ++invalidCount;
            // Measure lobe-1 SSS medium entry (lobeType 0) separately from transmission-lobe
            // entry (lobeType 2): both refract into the shared interior medium on entry, but
            // only lobe 1 carries the authored (1-T)S allocation tested here.
            if(sampled.entersMedium && sampled.lobeType==0u) {
                entrySum+=sampled.weight.y;
                ++entryCount;
                if(entryCount==1u) firstEntryWeight=sampled.weight.y;
                else if(abs(sampled.weight.y-firstEntryWeight)>1e-6) ++invalidCount;
                if(!sampled.isDelta || sampled.pdf<=0 || sampled.weight.y<=0 || sampled.direction.z>=0) ++invalidCount;
            }
        }
        // The smooth entry is deterministic. Use its actual value plus a constancy
        // guard for the tight oracle; a float32 sum of 65536 events has visible
        // accumulation error at the 1e-6 assertion scale.
        const float conditional=firstEntryWeight;
        pc.outputs[mode]=float4(conditional,entrySum/float(sampleCount),entryCount,invalidCount);
        return;
    }
    if (mode>=151u) {
        if(mode>=155u) return;
        if(mode==151u) {
            GpuMaterial dispersed=makeThinProbe(.2,1,1,1.0.xxx);
            dispersed.opacityFlagsPad.w=0;
            dispersed.coatColorWeight=float4(1,1,1,1);
            dispersed.coatRoughAnisoIorDark=float4(0,0,1.6,1);
            dispersed.transmissionParams=float4(0,.2,1e-6,20);
            GpuMaterial reference=dispersed;
            reference.transmissionParams.z=0;
            const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
            const float3 wo=normalize(float3(1,0,1)),wi=-wo;
            const float3 transA=evalBSDF(dispersed,wo,wi,n,t,b,n,t,b,false);
            const float3 transB=evalBSDF(reference,wo,wi,n,t,b,n,t,b,false);
            const float pdfA=pdfBSDF(dispersed,wo,wi,n,t,b,n,t,b,false);
            const float pdfB=pdfBSDF(reference,wo,wi,n,t,b,n,t,b,false);
            const float3 reflA=evalBSDF(dispersed,wo,wo,n,t,b,n,t,b,false);
            const float3 reflB=evalBSDF(reference,wo,wo,n,t,b,n,t,b,false);
            const float transError=maxComp(abs(transA-transB))/max(maxComp(abs(transB)),1e-6);
            const float pdfError=abs(pdfA-pdfB)/max(abs(pdfB),1e-6);
            const float reflError=maxComp(abs(reflA-reflB))/max(maxComp(abs(reflB)),1e-6);
            const float knownAnswerGuard=min(min(maxComp(abs(transB)),maxComp(abs(reflB))),pdfB);
            pc.outputs[mode]=float4(transError,pdfError,reflError,knownAnswerGuard);
            return;
        }
        const uint sourceMode=147u+(mode-152u);
        const float roughness=sourceMode==147u ? 0 : .2;
        const float depth=sourceMode==149u ? .01 : 0;
        GpuMaterial probe=makeThinProbe(roughness,1,1,1.0.xxx);
        probe.opacityFlagsPad.w=0;
        probe.transmissionParams=float4(depth,roughness,1,20);
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        uint valid=0u,delta=0u,nullSamples=0u,nonFinite=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(8441u,attempt);
            const BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
            const bool finite=all(isfinite(sampled.weight)) && isfinite(sampled.pdf) &&
                all(isfinite(sampled.direction)) && all(isfinite(sampled.mediumSigmaT)) &&
                all(isfinite(sampled.mediumAlbedo)) && isfinite(sampled.mediumG) && isfinite(sampled.mediumEta);
            if(!finite) ++nonFinite;
            if(sampled.isDelta) ++delta;
            if(!sampled.isDelta && finite && sampled.pdf>0 && maxComp(sampled.weight)>0) ++valid;
            else if(!sampled.isDelta) ++nullSamples;
        }
        pc.outputs[mode]=float4(valid,delta,nullSamples,nonFinite);
        return;
    }
    GpuMaterial mat={};
    mat.baseColorWeight=float4(1,1,1,1);
    mat.specularColorWeight=float4(1,1,1,1);
    mat.specularRoughAnisoIor=float4(mode==1u || mode==3u || mode==8u || mode==11u ? .2 : 0,0,1.5,0);
    // Modes 5/6 are the two sides of the reference's own bound for a SOLID: alpha_x*alpha_y =
    // r^4 against 2e-10 (Cycles f93 `alpha_is_almost_specular`, bsdf_microfacet.h:899-902), i.e.
    // r_b = (2e-10)^(1/4) = 0.003761. (Until 2026-12-20 they pinned a private 0.05 threshold.)
    if (mode==5u) mat.specularRoughAnisoIor.x=.0038;  // r^4 = 2.085e-10 > 2e-10: continuous
    if (mode==6u) mat.specularRoughAnisoIor.x=.0037;  // r^4 = 1.874e-10 <= 2e-10: discrete
    if (mode==7u) mat.transmissionParams.z=1;
    mat.transmissionColorWeight=float4(1,1,1,1);
    mat.coatColorWeight=float4(1,1,1,mode==4u || mode==9u ? .5 : 0);
    mat.coatRoughAnisoIorDark=float4(.3,0,1.6,0);
    mat.opacityFlagsPad=float4(1,mode==2u ? 3 : 2,0,mode==3u || mode==8u || mode==11u ? 1 : 0);
    if (mode==8u) {
        mat.opacityFlagsPad.y=0;
        mat.transmissionColorWeight.w=.4;
        mat.subsurfaceColorWeight=float4(1,1,1,.5);
    }
    if (mode==2u) { mat.baseMetalnessDiffRough.x=1; mat.transmissionColorWeight.w=0; }
    float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
    float3 wo=mode>=10u ? float3(sqrt(.75),0,.5) : n;
    float3 wi=mode==2u || mode==4u || mode==9u ? n : -n;
    if (mode==10u) wi=reflect(-wo,n);
    float3 coatN=mode==9u ? normalize(float3(0,1,1)) : n;
    float3 coatB=mode==9u ? normalize(float3(0,1,-1)) : b;
    float3 value=evalBSDF(mat,wo,wi,n,t,b,coatN,t,coatB,mode>=10u);
    float pdf=pdfBSDF(mat,wo,wi,n,t,b,coatN,t,coatB,mode>=10u);
    RngState rng=makeRngState(123u,0u);
    BSDFSample sampled=sampleBSDF(mat,wo,n,t,b,coatN,t,coatB,mode>=10u,rng);
    pc.outputs[mode]=float4(value.y,pdf,sampled.isDelta ? 1 : 0,sampled.pdf);
}

/// Entry-point split. Slang's aggressive optimization level (-O2, the level every shader
/// of this repository is compiled at) is super-linear in the size of ONE entry point: with
/// all mode blocks in a single `main`, the compile of this shader grew to 25 GB of memory
/// and aborted with an internal error (slangc 2026.17), while the groups below compile in
/// well under a minute each. The modes are therefore spread over `main` and the `partNN`
/// entry points below. Every entry point gets the same dispatch (one thread per mode) and
/// writes only the modes it owns. The C++ side dispatches every entry point and merges the
/// outputs (`kBsdfMeasureParts` in `tests/component/test_bsdf_measure.cpp`). A new mode
/// goes into the entry point whose range fits, or into a new one that is added here, in
/// `tests/CMakeLists.txt` and in `kBsdfMeasureParts`. Mode table (entry point: modes):
///   main    0-11, 151-167
///   part02  102, 109-150
///   part03  99-101, 103-108
///   part04  91-98
///   part05  83-90
///   part06  73-82
///   part07  64-72
///   part08  54-63
///   part09  40-53
///   part168 168
///   part10  12-39
///
/// Owning a range is enforced, not assumed. In the single-`main` chain every block ended in
/// `return`, so a descending `mode >= k` block only ever saw the modes below the block before it.
/// A split entry point is dispatched for every mode, so its first statement returns for every mode
/// outside its range: otherwise its blocks run for higher modes too, and `runShaderParts` merges
/// the modules in table order with the later row winning, so a leaking block silently replaces the
/// results of the entry points before it. Every new entry point starts with the same `ownsMode`
/// line, and its `kBsdfMeasureParts` position must follow the table order.

[shader("compute")]
[numthreads(64, 1, 1)]
void part02(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,109u,150u) && mode!=102u) return;
    if (mode>=147u) {
        const float roughness=mode==147u ? 0 : .2;
        const float depth=mode==147u || mode==148u ? 0 : .01;
        GpuMaterial probe=makeThinProbe(roughness,1,1,1.0.xxx);
        probe.opacityFlagsPad.w=0;
        probe.transmissionParams=float4(depth,roughness,1,20);
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        if(mode==150u) {
            // This control must be smooth apart from dispersion; roughness .2
            // would make glassMode false without exercising the dispersion gate.
            probe.specularRoughAnisoIor.x=0;
            probe.transmissionParams.y=0;
            float diffuseWeight,subsurfaceWeight,specularWeight,metalWeight,transmissionWeight,coatWeight,fuzzWeight,diffuseTransWeight;
            bool mirrorMode,glassMode;
            computeLobeWeights(probe,diffuseWeight,subsurfaceWeight,specularWeight,metalWeight,transmissionWeight,coatWeight,fuzzWeight,diffuseTransWeight,mirrorMode,glassMode);
            uint mediumCount=0u,deltaCount=0u,nonFiniteCount=0u;
            for(uint attempt=0u;attempt<256u;++attempt) {
                RngState rng=makeRngState(8441u,attempt);
                const BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
                const bool finite=all(isfinite(sampled.weight)) && isfinite(sampled.pdf) &&
                    all(isfinite(sampled.direction)) && all(isfinite(sampled.mediumSigmaT)) &&
                    all(isfinite(sampled.mediumAlbedo)) && isfinite(sampled.mediumG) && isfinite(sampled.mediumEta);
                const bool validContinuous=!sampled.isDelta && finite && sampled.pdf>0 && maxComp(sampled.weight)>0;
                if(sampled.entersMedium && validContinuous) ++mediumCount;
                if(sampled.isDelta) ++deltaCount;
                if(!finite) ++nonFiniteCount;
            }
            pc.outputs[mode]=float4(glassMode ? 1 : 0,mediumCount,deltaCount,nonFiniteCount);
            return;
        }
        uint validContinuous=0u,deltaCount=0u;
        float maxRelativePdfError=0,maxRelativeWeightError=0;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(8441u,attempt);
            const BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
            if(sampled.isDelta) ++deltaCount;
            if(!sampled.isDelta && sampled.pdf>0 && isfinite(sampled.pdf) && maxComp(sampled.weight)>0 &&
               all(isfinite(sampled.weight)) && all(isfinite(sampled.direction))) {
                ++validContinuous;
                float3 ns,ts,bs;
                orientFrame(wo,n,t,b,ns,ts,bs);
                const float expectedPdf=pdfBSDF(probe,wo,sampled.direction,n,t,b,n,t,b,false);
                const float3 expectedWeight=evalBSDF(probe,wo,sampled.direction,n,t,b,n,t,b,false)
                    * (abs(dot(sampled.direction,ns))/expectedPdf);
                maxRelativePdfError=max(maxRelativePdfError,abs(sampled.pdf-expectedPdf)/max(expectedPdf,1e-6));
                maxRelativeWeightError=max(maxRelativeWeightError,
                    maxComp(abs(sampled.weight-expectedWeight))/max(maxComp(expectedWeight),1e-6));
            }
        }
        pc.outputs[mode]=float4(maxRelativePdfError,maxRelativeWeightError,validContinuous,deltaCount);
        return;
    }
    if (mode>=140u) {
        GpuMaterial probe=makeThinProbe(0,1,1,1.0.xxx);
        probe.coatColorWeight=float4(1,1,1,1);
        probe.coatRoughAnisoIorDark=float4(.1,0,1.47,1);
        if (mode==141u) {
            probe.specularRoughAnisoIor.x=.049;
            probe.coatColorWeight.w=0;
        } else if (mode==142u) {
            probe.specularRoughAnisoIor.x=.051;
            probe.coatColorWeight.w=0;
        } else if (mode==143u || mode==146u) {
            probe.opacityFlagsPad.w=0;
        } else if (mode==144u) {
            probe.coatColorWeight.w=0;
        } else if (mode==145u) {
            // Continuous transmission UNDER the coat: raw r = 0.05 keeps the thin sheet continuous
            // (alpha_t = 0.05^2 * 3.4*0.020408*0.520408^2/1.020408^3 = 4.43e-5, alpha_t^2 > 2e-10)
            // where r = 0 is the reference's discrete sheet (mode 140).
            probe.specularRoughAnisoIor.x=.05;
        }
        float diffuseWeight,subsurfaceWeight,specularWeight,metalWeight,transmissionWeight,coatWeight,fuzzWeight,diffuseTransWeight;
        bool mirrorMode,glassMode;
        computeLobeWeights(probe,diffuseWeight,subsurfaceWeight,specularWeight,metalWeight,transmissionWeight,coatWeight,fuzzWeight,diffuseTransWeight,mirrorMode,glassMode);
        uint deltaCount=0u,validContinuous=0u,nonFiniteCount=0u;
        float maxRelativePdfError=0,maxRelativeWeightError=0;
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(7331u,attempt);
            const BSDFSample sampled=sampleBSDF(probe,n,n,t,b,n,t,b,false,rng);
            if(sampled.isDelta) ++deltaCount;
            if(!all(isfinite(sampled.weight)) || !isfinite(sampled.pdf)) ++nonFiniteCount;
            if(!sampled.isDelta && sampled.pdf>0 && isfinite(sampled.pdf) && maxComp(sampled.weight)>0 &&
               all(isfinite(sampled.weight)) && all(isfinite(sampled.direction))) {
                ++validContinuous;
                if(mode>=145u) {
                    const float expectedPdf=pdfBSDF(probe,n,sampled.direction,n,t,b,n,t,b,false);
                    const float3 expectedWeight=evalBSDF(probe,n,sampled.direction,n,t,b,n,t,b,false)
                        * (abs(sampled.direction.z)/expectedPdf);
                    maxRelativePdfError=max(maxRelativePdfError,abs(sampled.pdf-expectedPdf)/max(expectedPdf,1e-6));
                    maxRelativeWeightError=max(maxRelativeWeightError,
                        maxComp(abs(sampled.weight-expectedWeight))/max(maxComp(expectedWeight),1e-6));
                }
            }
        }
        if(mode>=145u) {
            pc.outputs[mode]=float4(maxRelativePdfError,maxRelativeWeightError,validContinuous,nonFiniteCount);
            return;
        }
        pc.outputs[mode]=float4(isDeltaTransmission(probe) ? 1 : 0,glassMode ? 1 : 0,deltaCount,validContinuous);
        return;
    }
    if (mode>=137u) {
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        if (mode==139u) {
            GpuMaterial halfTint=makeThinProbe(0,.5,1,.5.xxx);
            const float transmitted=transmittedMean(halfTint,n,n,t,b,n,t,b,false);
            pc.outputs[mode]=float4(transmitted,0,0,0);
            return;
        }
        if (mode==137u) {
            GpuMaterial black=makeThinProbe(0,1,1,0.0.xxx);
            float sum=0;
            const uint sampleCount=65536u;
            for(uint attempt=0u;attempt<sampleCount;++attempt) {
                RngState rng=makeRngState(123u,attempt);
                const BSDFSample sampled=sampleBSDF(black,n,n,t,b,n,t,b,false,rng);
                sum+=sampled.weight.x;
            }
            pc.outputs[mode]=float4(sum/float(sampleCount),0,0,0);
            return;
        }
        const float transmission=.5;
        GpuMaterial black=makeThinProbe(0,transmission,1,0.0.xxx);
        GpuMaterial white=makeThinProbe(0,transmission,1,1.0.xxx);
        // rough=0 thin-walled reflection is singular (Cycles bsdf_microfacet_eval_flag clears
        // SR_BSDF_HAS_EVAL and sample uses H=N delta mirror), so continuous evalBSDF is 0 and
        // reflection lives on the delta sampler lobe-2 branch (isDelta && lobeType==1). Its conditional
        // weight is deterministic per fixed wo: total*reflCoeff with reflCoeff = F for black (c=0)
        // and lerp(F, clearR, t) for white — the exact ladder expectations checked in C++.
        float meanB=0.0,meanW=0.0;
        uint cntB=0u,cntW=0u;
        const uint sampleCount=65536u;
        for(uint attempt=0u;attempt<sampleCount;++attempt) {
            RngState rngB=makeRngState(321u,attempt);
            RngState rngW=makeRngState(654u,attempt);
            const BSDFSample sb=sampleBSDF(black,n,n,t,b,n,t,b,false,rngB);
            const BSDFSample sw=sampleBSDF(white,n,n,t,b,n,t,b,false,rngW);
            if(sb.isDelta && sb.lobeType==1u) {
                ++cntB;
                meanB+=(sb.weight.x-meanB)/float(cntB);
            }
            if(sw.isDelta && sw.lobeType==1u) {
                ++cntW;
                meanW+=(sw.weight.x-meanW)/float(cntW);
            }
        }
        const float blackValue=cntB>0u?meanB:0.0;
        const float whiteValue=cntW>0u?meanW:0.0;
        pc.outputs[mode]=float4(whiteValue>0.0?blackValue/whiteValue:0.0,blackValue,whiteValue,0);
        return;
    }
    if (mode==136u) {
        // Actual continuous unit-energy Lambertian: zero specular weight index-matches
        // the dielectric, leaving white diffuse as the only nonzero closure.
        GpuMaterial unit={};
        unit.baseColorWeight=float4(1,1,1,1);
        unit.specularColorWeight=float4(1,1,1,0);
        unit.specularRoughAnisoIor=float4(.3,0,1.5,0);
        unit.transmissionColorWeight=float4(1,1,1,0);
        unit.coatColorWeight=float4(1,1,1,0);
        unit.fuzzColorWeight=float4(1,1,1,0);
        unit.textureIndices=unit.textureIndices2=unit.textureIndices3=unit.textureIndices4=kNoTexture.xxxx;
        unit.opacityFlagsPad=float4(1,0,0,0);
        pc.outputs[mode]=sampledSphericalDirectionalAlbedo(unit,float3(0,0,1),false);
        return;
    }
    if (mode>=131u) {
        GpuMaterial coatOnly=makeExactCoatedRoughThinWall();
        coatOnly.baseColorWeight.w=0;
        coatOnly.baseMetalnessDiffRough.x=1;
        coatOnly.specularColorWeight.w=0;
        coatOnly.transmissionColorWeight.w=0;
        const GpuMaterial full=makeExactCoatedRoughThinWall();
        const uint angleIndex=mode-131u;
        const float angle=radians(angleIndex==0u ? 0 : angleIndex==1u ? 30 : angleIndex==2u ? 60 : angleIndex==3u ? 75 : 85);
        const float3 wo=float3(sin(angle),0,cos(angle));
        const float4 components=sampledCoatAndBaseGreen(full,coatOnly,wo);
        const float analyticCoat=1-openpbrCoatDirectionalTransmittance(1.4700000286102295,1,.1*.1,wo.z);
        pc.outputs[mode]=float4(components.x,analyticCoat,components.y,components.z);
        return;
    }
    if (mode>=113u) {
        GpuMaterial probe=makeExactCoatedRoughThinWall();
        if (mode==128u) {
            const float3 energy=sphericalDirectionalAlbedo(probe,float3(0,0,1),false,true);
            pc.outputs[mode]=float4(energy,maxComp(energy));
            return;
        }
        uint angleIndex=0u;
        bool backside=false;
        if (mode>=129u) {
            angleIndex=mode==129u ? 2u : 3u;
            backside=true;
        } else if (mode>=123u) {
            probe.transmissionColorWeight.w=0;
            angleIndex=mode-123u;
        } else if (mode>=118u) {
            probe.coatColorWeight.w=0;
            angleIndex=mode-118u;
        } else {
            angleIndex=mode-113u;
        }
        const float angle=radians(angleIndex==0u ? 0 : angleIndex==1u ? 30 : angleIndex==2u ? 60 : angleIndex==3u ? 75 : 85);
        float3 wo=float3(sin(angle),0,cos(angle));
        if (backside) wo.z=-wo.z;
        const float4 energy=sampledSphericalDirectionalAlbedo(probe,wo,backside);
        pc.outputs[mode]=energy;
        return;
    }
    if (mode>=109u) {
        GpuMaterial probe=makeAdobeCase13();
        if(mode==110u) {
            // A white base channel stays white; a black base channel exposes the colored glossy term.
            probe.baseColorWeight=float4(1,0,0,1);
            probe.specularColorWeight=float4(1,.5,0,1);
            probe.specularRoughAnisoIor=float4(.3,0,1.5,0);
            probe.coatColorWeight.w=0;
        } else if(mode==111u) {
            probe.subsurfaceColorWeight=float4(.8,.6,.4,.25);
        } else if(mode==112u) {
            probe.baseMetalnessDiffRough.x=1;
        }
        const float3 Ebase=openpbrBaseAlbedoEstimate(probe);
        const float darkening=mode==109u ? openpbrCoatDarkening(probe,1.7,1).value.y : 1;
        pc.outputs[mode]=float4(Ebase,darkening);
        return;
    }
    if (mode==102u) {
        // Fractional smooth material at 60 degrees from IOR 1.5 to air: every
        // transmission-branch result is TIR and must not become a delta reflection.
        GpuMaterial probe=makeSmoothTirProbe(.75);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=float3(sqrt(.75),0,.5);
        uint deltaCount=0u,rejectedTransmissionCount=0u,validCount=0u,nonFiniteCount=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(938u,attempt);
            BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,true,rng);
            if(sampled.isDelta && sampled.direction.z>0 && sampled.weight.x>0) ++deltaCount;
            // A rejected smooth transmission consumes only its lobe-selection draw.
            // This distinguishes the branch from a mutant that simply skips transmission.
            if(rng.dim==1u && sampled.pdf==0 && maxComp(sampled.weight)==0 && !sampled.isDelta)
                ++rejectedTransmissionCount;
            if(sampled.pdf>0 && maxComp(sampled.weight)>0) ++validCount;
            if(!all(isfinite(sampled.weight)) || !isfinite(sampled.pdf)) ++nonFiniteCount;
        }
        pc.outputs[mode]=float4(deltaCount,rejectedTransmissionCount,validCount,nonFiniteCount);
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part03(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,99u,108u) || mode==102u) return;
    if (mode==103u) {
        // The separate continuous dielectric reflection owns the TIR direction and
        // therefore has nonzero value and density there even when transmission fails.
        GpuMaterial probe=makeSmoothTirProbe(.75);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=float3(sqrt(.75),0,.5);
        float3 wi=reflect(-wo,n);
        float value=evalBSDF(probe,wo,wi,n,t,b,n,t,b,true).x;
        float pdf=pdfBSDF(probe,wo,wi,n,t,b,n,t,b,true);
        pc.outputs[mode]=float4(value,pdf,wi.z,1);
        return;
    }
    if (mode==106u) {
        // Same black-tint counterexample with an active physical thin film. The
        // opaque zero-tint fraction must not evaluate a different Airy film.
        GpuMaterial probe=makeSmoothTirProbe(.75);
        probe.specularColorWeight.xyz=0.0.xxx;
        probe.thinFilmParams=float4(500,1.5,1,0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=float3(sqrt(.75),0,.5);
        float3 wi=reflect(-wo,n);
        float3 actual=evalBSDF(probe,wo,wi,n,t,b,n,t,b,true);
        float pdf=pdfBSDF(probe,wo,wi,n,t,b,n,t,b,true);
        pc.outputs[mode]=float4(actual,pdf);
        return;
    }
    if (mode==107u || mode==108u) {
        // Partial nonwhite tint with a physical thin film: record actual and white
        // RGB separately so the host checks q+(1-q)*specColor independently.
        GpuMaterial probe=makeSmoothTirProbe(.75);
        probe.specularColorWeight.xyz=float3(.2,.4,.6);
        probe.thinFilmParams=float4(500,1.5,1,0);
        GpuMaterial white=makeSmoothTirProbe(.75);
        white.thinFilmParams=probe.thinFilmParams;
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=float3(sqrt(.75),0,.5);
        float3 wi=reflect(-wo,n);
        GpuMaterial subject=mode==107u ? probe : white;
        float3 value=evalBSDF(subject,wo,wi,n,t,b,n,t,b,true);
        float pdf=pdfBSDF(subject,wo,wi,n,t,b,n,t,b,true);
        pc.outputs[mode]=float4(value,pdf);
        return;
    }
    if (mode==105u) {
        // OpenPBR specular_color tints only initial reflection from above. On a
        // solid exit the translucent fraction remains untinted, even at zero
        // specular_color; the opaque fraction retains the authored tint.
        GpuMaterial probe=makeSmoothTirProbe(.75);
        probe.specularColorWeight.xyz=0.0.xxx;
        GpuMaterial white=makeSmoothTirProbe(.75);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=float3(sqrt(.75),0,.5);
        float3 wi=reflect(-wo,n);
        float actual=evalBSDF(probe,wo,wi,n,t,b,n,t,b,true).x;
        float expectedWhite=evalBSDF(white,wo,wi,n,t,b,n,t,b,true).x;
        float pdf=pdfBSDF(probe,wo,wi,n,t,b,n,t,b,true);
        uint validCount=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(938u,attempt);
            BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,true,rng);
            if(!sampled.isDelta && maxComp(sampled.weight)>0) ++validCount;
        }
        pc.outputs[mode]=float4(actual,expectedWhite,pdf,validCount);
        return;
    }
    if (mode==104u) {
        // Full glass keeps its Fresnel-split TIR reflection. It has no separate
        // fractional specular/transmission ownership overlap and must not change.
        GpuMaterial probe=makeSmoothTirProbe(1);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=float3(sqrt(.75),0,.5);
        uint deltaCount=0u,reflectionCount=0u,nonFiniteCount=0u;
        float reflectionWeightSum=0;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(938u,attempt);
            BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,true,rng);
            if(sampled.isDelta) ++deltaCount;
            if(sampled.direction.z>0 && sampled.weight.x>0) {
                ++reflectionCount;
                reflectionWeightSum+=sampled.weight.x;
            }
            if(!all(isfinite(sampled.weight)) || !isfinite(sampled.pdf)) ++nonFiniteCount;
        }
        pc.outputs[mode]=float4(deltaCount,reflectionCount,
            reflectionCount!=0u ? reflectionWeightSum/reflectionCount : 0,nonFiniteCount);
        return;
    }
    if (mode==101u) {
        GpuMaterial coated=makeSolidInteriorProbe();
        // Base IOR 2.25 under the 1.5 coat at weight 1 gives eta_s = ratio(2.25,1.5) = 1.5 and
        // closure eta = openpbrModulatedEta(1.5, w=1) = 1.5 exactly; the eval direction below is
        // refracted at that closure eta.
        coated.specularRoughAnisoIor.z=2.25;
        coated.transmissionColorWeight.w=1;
        coated.coatRoughAnisoIorDark.z=1.5;
        coated.coatRoughAnisoIorDark.w=0;
        coated.fuzzColorWeight.w=0;
        GpuMaterial reference=coated;
        reference.coatColorWeight.w=0;
        reference.specularRoughAnisoIor.z=1.5;
        // Give the reference the same transmission alpha, isolating absorption from roughness.
        reference.specularRoughAnisoIor.x=openpbrEffectiveSpecularRoughness(.2,.1,1);
        reference.transmissionParams.y=reference.specularRoughAnisoIor.x;
        const float3 n=float3(0,0,-1),t=float3(1,0,0),b=cross(n,t);
        const float3 wo=float3(.5,0,-sqrt(.75));
        float3 ns,ts,bs;
        orientFrame(wo,n,t,b,ns,ts,bs);
        const float3 woL=toLocal(wo,ts,bs,ns);
        const float closureEta=openpbrClosureEta(coated);
        const float3 wiLocal=refract(-woL,float3(0,0,1),closureEta);
        const float3 wi=toWorld(wiLocal,ts,bs,ns);
        const float actual=evalBSDF(coated,wo,wi,n,t,b,n,t,b,true).x;
        const float uncoated=evalBSDF(reference,wo,wi,n,t,b,n,t,b,true).x;
        pc.outputs[mode]=float4(actual/uncoated,actual,uncoated,-wiLocal.z);
        return;
    }
    if (mode==100u) {
        // OpenPBR's film belongs to the base, not the separate coat. Both sequences must remain
        // bit-identical when only the unused coat-film parameter is changed on this diffuse base.
        const float2 withFilm=coatedWhiteFurnace(.2,0,false,true,true);
        const float2 withoutFilm=coatedWhiteFurnace(.2,0,false,true,false);
        pc.outputs[mode]=float4(withFilm,withoutFilm);
        return;
    }
    if (mode==99u) {
        pc.outputs[mode]=float4(
            openpbrCoatDirectionalTransmittance(1.5,1,.04,0),
            openpbrCoatDirectionalTransmittance(1.5,1,.04,-.5),
            openpbrCoatDirectionalTransmittance(1.5,1,0,0),
            openpbrCoatDirectionalTransmittance(1.5,1,0,-.5));
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part04(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,91u,98u)) return;
    if (mode==98u) {
        GpuMaterial coated=makeSolidInteriorProbe();
        // Closure-eta rule (2026-12-25): refraction bends by the reference's closure IOR
        // `specular.ior` (openpbrClosureEta), not an interior IOR. Row 98 needs both materials
        // to refract alike so only coat absorption differs: choose the coated probe's base IOR
        // z_c so its coat-aware base IOR eta_s equals the uncoated probe's base IOR, giving both
        // the same closure eta = openpbrModulatedEta(eta_s, w) with w = specular weight 1 (so
        // closure eta = eta_s exactly). eta_s = 1.5: for the coated side eta_s = ratio(z_c, 1.5)
        // = z_c/1.5 = 1.5 -> z_c = 2.25; for the uncoated side (coat weight 0) eta_s = z_u = 1.5.
        coated.specularRoughAnisoIor=float4(0,0,2.25,0);
        coated.transmissionParams=float4(0,0,0,20);
        coated.transmissionColorWeight.w=1;
        coated.coatRoughAnisoIorDark.z=1.5;
        // Darkening off (coatRoughAnisoIorDark.w = 0 -> unit factor, openpbr_util.h:241-245):
        // this row isolates the passage absorption multiplier, which is darkening-free.
        coated.coatRoughAnisoIorDark.w=0;
        coated.fuzzColorWeight.w=0;
        GpuMaterial uncoated=coated;
        uncoated.coatColorWeight.w=0;
        // Match the reference transmission alpha so only coat absorption differs.
        uncoated.specularRoughAnisoIor.x=openpbrEffectiveSpecularRoughness(0,.1,1);
        uncoated.specularRoughAnisoIor.z=1.5;
        uncoated.transmissionParams.y=uncoated.specularRoughAnisoIor.x;
        const float3 n=float3(0,0,-1),t=float3(1,0,0),b=cross(n,t);
        const float3 wo=float3(.5,0,-sqrt(.75));
        uint directionMismatch=0u,pairs=0u;
        float maxRatioError=0,maxRelativePdfError=0;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rngA=makeRngState(123u,attempt),rngB=makeRngState(123u,attempt);
            const BSDFSample a=sampleBSDF(coated,wo,n,t,b,n,t,b,true,rngA);
            const BSDFSample c=sampleBSDF(uncoated,wo,n,t,b,n,t,b,true,rngB);
            if(dot(a.direction,n)>=0 || a.weight.x<=0 || a.pdf<=0) continue;
            ++pairs;
            if(!all(abs(a.direction-c.direction)<=1e-5.xxx)) ++directionMismatch;
            maxRelativePdfError=max(maxRelativePdfError,abs(a.pdf-c.pdf)/max(abs(c.pdf),1e-6));
            const float expected=openpbrCoatPassageColorMultiplier(
                coated.coatColorWeight.xyz,coated.coatColorWeight.w,coated.coatRoughAnisoIorDark.z,
                -dot(a.direction,n)).x;
            maxRatioError=max(maxRatioError,abs(a.weight.x/c.weight.x-expected));
        }
        pc.outputs[mode]=float4(directionMismatch,maxRelativePdfError,maxRatioError,pairs);
        return;
    }
    if (mode==97u) {
        GpuMaterial coated=makeSolidInteriorProbe();
        coated.specularRoughAnisoIor.x=0;
        coated.transmissionParams.y=0;
        coated.transmissionColorWeight.w=0; // reflection-only identity; transmission is tested below
        coated.fuzzColorWeight.w=0;
        GpuMaterial uncoated=coated;
        uncoated.coatColorWeight.w=0;
        const float3 n=float3(0,0,-1),t=float3(1,0,0),b=cross(n,t);
        const float3 wo=normalize(float3(1,0,-1));
        uint directionMismatch=0,pdfMismatch=0,reflectionMismatch=0;
        int validDifference=0;
        for(uint attempt=0;attempt<1024u;++attempt) {
            RngState rngA=makeRngState(7719u,attempt),rngB=makeRngState(7719u,attempt);
            const BSDFSample a=sampleBSDF(coated,wo,n,t,b,n,t,b,true,rngA);
            const BSDFSample bSample=sampleBSDF(uncoated,wo,n,t,b,n,t,b,true,rngB);
            if(!all(abs(a.direction-bSample.direction)<=1e-5.xxx)) ++directionMismatch;
            if(abs(a.pdf-bSample.pdf)>1e-6) ++pdfMismatch;
            if((dot(a.direction,n)>0 || dot(bSample.direction,n)>0) && maxComp(abs(a.weight-bSample.weight))>1e-5)
                ++reflectionMismatch;
            validDifference+=int(a.pdf>0)-int(bSample.pdf>0);
        }
        pc.outputs[mode]=float4(float(directionMismatch),float(pdfMismatch),float(reflectionMismatch),float(validDifference));
        return;
    }
    if (mode==96u) {
        GpuMaterial coated=makeSolidInteriorProbe();
        GpuMaterial uncoated=coated;
        uncoated.coatColorWeight.w=0;
        const float3 n=float3(0,0,-1),t=float3(1,0,0),b=cross(n,t);
        const float3 wo=normalize(float3(1,0,-1));
        const float3 wi=reflect(-wo,n);
        const float actual=evalBSDF(coated,wo,wi,n,t,b,n,t,b,true).x;
        const float reference=evalBSDF(uncoated,wo,wi,n,t,b,n,t,b,true).x;
        float3 ns,ts,bs;
        orientFrame(wo,n,t,b,ns,ts,bs);
        const float3 woL=toLocal(wo,ts,bs,ns),wiL=toLocal(wi,ts,bs,ns);
        const float passage=openpbrCoatPassageColorMultiplier(coated.coatColorWeight.xyz,1,1.7,woL.z).x;
        const float expected=reference+(passage-1)*.4*evalSheen(.45.xxx,.8,woL,wiL).x;
        const float pdf=pdfBSDF(coated,wo,wi,n,t,b,n,t,b,true);
        const float pdfReference=pdfBSDF(uncoated,wo,wi,n,t,b,n,t,b,true);
        pc.outputs[mode]=float4(actual,expected,pdf,pdfReference);
        return;
    }
    if (mode==95u) {
        GpuMaterial coated=makeCoatRatioProbe(.2,0,1.7);
        coated.coatColorWeight.xyz=.25.xxx;
        GpuMaterial coatOnly=coated;
        coatOnly.baseColorWeight.w=0;
        GpuMaterial uncoated=coated;
        uncoated.coatColorWeight.w=0;
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        const float combined=evalBSDF(coated,wo,wo,n,t,b,n,t,b,false).x;
        const float coat=evalBSDF(coatOnly,wo,wo,n,t,b,n,t,b,false).x;
        const float base=evalBSDF(uncoated,wo,wo,n,t,b,n,t,b,false).x;
        const float direct=openpbrCoatColorAttenuation(.25.xxx,1,1.7,wo.z,wo.z).x
            *openpbrCoatDirectionalTransmittance(1.7,1,.04,wo.z);
        pc.outputs[mode]=float4(combined,coat,base,direct);
        return;
    }
    if (mode==94u) {
        const float2 energy=coatedWhiteFurnace(.2,0,true);
        const float tiltedCos=dot(normalize(float3(1,0,1)),normalize(float3(.25,0,1)));
        const float transmittance=openpbrCoatDirectionalTransmittance(1.7,1,.04,tiltedCos);
        pc.outputs[mode]=float4(energy,transmittance,0);
        return;
    }
    if (mode==93u) {
        const float2 energy=coatedWhiteFurnace(.2,.8,false);
        const float transmittance=openpbrCoatDirectionalTransmittance(1.7,1,.04,sqrt(.5));
        pc.outputs[mode]=float4(energy,transmittance,0);
        return;
    }
    if (mode==92u) {
        const float2 energy=coatedWhiteFurnace(.2,0,false);
        const float transmittance=openpbrCoatDirectionalTransmittance(1.7,1,.04,sqrt(.5));
        pc.outputs[mode]=float4(energy,transmittance,coatedWhiteFurnace(.2,0,false,false).x);
        return;
    }
    if (mode==91u) {
        GpuMaterial coated=makeThinProbe(0,1,1,1.0.xxx);
        // Base IOR 3 gives this normal-incidence delta-reflection probe ample events;
        // the coat-absorption expectation is independent of that fixture choice.
        coated.specularRoughAnisoIor.z=3;
        coated.opacityFlagsPad.w=0;
        coated.coatColorWeight=float4(.25,.25,.25,1);
        coated.coatRoughAnisoIorDark=float4(0,0,1.7,0);
        GpuMaterial uncoated=coated;
        uncoated.coatColorWeight.w=0;
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float coatedMean=deltaReflectionMean(coated,n,n,t,b,n,t,b,false);
        const float uncoatedMean=deltaReflectionMean(uncoated,n,n,t,b,n,t,b,false);
        pc.outputs[mode]=float4((coatedMean/uncoatedMean)/2,coatedMean,uncoatedMean,0);
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part05(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,83u,90u)) return;
    if (mode==90u) {
        GpuMaterial coated=makeCoatRatioProbe(.2,0,1.7);
        coated.coatColorWeight.xyz=.25.xxx;
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        const float active=evalCoatBaseRatio(coated,wo,wo,n,t,b,n,t,b,false);
        GpuMaterial off=coated;
        off.coatColorWeight.w=0;
        const float inactive=evalCoatBaseRatio(off,wo,wo,n,t,b,n,t,b,false);
        pc.outputs[mode]=float4(active,inactive,0,0);
        return;
    }
    if (mode==89u) {
        const float cos45=sqrt(.5);
        pc.outputs[mode]=float4(
            openpbrCoatColorAttenuation(.25.xxx,1,1.5,cos45,cos45).x,
            openpbrCoatColorAttenuation(.25.xxx,1,1.5,1,1).x,
            openpbrCoatPassageColorMultiplier(.25.xxx,1,1.5,1).x,
            openpbrCoatColorAttenuation(.25.xxx,0,1.5,cos45,cos45).x);
        return;
    }
    if (mode==88u) {
        const GpuMaterial probe=makeAdobeCase13();
        const OpenPbrCoatDarkening darkening=openpbrCoatDarkening(probe,1.7,sqrt(.5));
        pc.outputs[mode]=float4(darkening.Ks,darkening.K,0,0);
        return;
    }
    if (mode==87u) {
        const GpuMaterial probe=makeAdobeCase13();
        const OpenPbrCoatDarkening darkening=openpbrCoatDarkening(probe,1.7,1);
        pc.outputs[mode]=float4(darkening.EF,darkening.Kr,darkening.Ks,darkening.K);
        return;
    }
    if (mode==86u) {
        const GpuMaterial probe=makeAdobeCase13();
        const float relativeBase=openpbrCoatAwareBaseIor(1.1,1.7,1);
        const float f0sqrt=(1-relativeBase)/(1+relativeBase);
        const float Fs=f0sqrt*f0sqrt;
        const OpenPbrCoatDarkening darkening=openpbrCoatDarkening(probe,1.7,1);
        pc.outputs[mode]=float4(Fs,.5*Fs,darkening.rd,darkening.rb);
        return;
    }
    if (mode==85u) {
        // Stipulated rb=0 smooth equation-kernel endpoint, independent of material rd activation.
        const OpenPbrCoatDarkening darkening=openpbrEvaluateCoatDarkening(0.0.xxx,1.5,1,0);
        pc.outputs[mode]=float4(darkening.rb,darkening.Ks,darkening.K,darkening.value.x);
        return;
    }
    if (mode==84u) {
        GpuMaterial rough={};
        rough.baseColorWeight=float4(.5,.5,.5,1);
        rough.specularColorWeight=float4(1,1,1,0);
        rough.specularRoughAnisoIor=float4(.3,0,1.5,0);
        rough.coatColorWeight=float4(1,1,1,1);
        rough.coatRoughAnisoIorDark=float4(0,0,1.5,1);
        rough.opacityFlagsPad=float4(1,0,0,0);
        const OpenPbrCoatDarkening darkening=openpbrCoatDarkening(rough,1.5,1);
        pc.outputs[mode]=float4(darkening.EF,darkening.Kr,darkening.value.x,darkening.rb);
        return;
    }
    if (mode==83u) {
        const float cos45=sqrt(.5);
        pc.outputs[mode]=float4(
            openpbrCoatDirectionalTransmittance(1.5,1,0,.5),
            openpbrCoatDirectionalTransmittance(1.5,1,0,0),
            openpbrCoatDirectionalTransmittance(1.5,1,.04,-1),
            openpbrCoatDirectionalTransmittance(1.7,0,.04,cos45));
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part06(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,73u,82u)) return;
    if (mode==82u) {
        GpuMaterial coated=makeThinProbe(0,.5,1,1.0.xxx);
        coated.coatColorWeight=float4(1,1,1,1);
        coated.coatRoughAnisoIorDark=float4(0,0,1.7,0);
        GpuMaterial uncoated=coated;
        uncoated.coatColorWeight.w=0;
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        const float3 coatN=wo,coatT=normalize(float3(wo.z,0,-wo.x)),coatB=float3(0,1,0);
        const float coatedMean=transmittedMean(coated,wo,n,t,b,coatN,coatT,coatB,false);
        const float uncoatedMean=transmittedMean(uncoated,wo,n,t,b,coatN,coatT,coatB,false);
        pc.outputs[mode]=float4((coatedMean/uncoatedMean)/(2.5/1.5),coatedMean,uncoatedMean,0);
        return;
    }
    if (mode==81u) {
        GpuMaterial coated=makeThinProbe(0,.5,0,1.0.xxx);
        coated.opacityFlagsPad.w=0;
        coated.coatColorWeight=float4(1,1,1,1);
        coated.coatRoughAnisoIorDark=float4(0,0,1.6,0);
        GpuMaterial uncoated=coated;
        uncoated.coatColorWeight.w=0;
        const float3 n=float3(0,0,-1),t=float3(1,0,0),b=cross(n,t);
        const float3 wo=float3(0,0,-1);
        const float coatedMean=transmittedMean(coated,wo,n,t,b,n,t,b,true);
        const float uncoatedMean=transmittedMean(uncoated,wo,n,t,b,n,t,b,true);
        // Solid interior selection owns no coat event, so coated and uncoated totals are both
        // 1.5. Compare the raw transmission values; no former coat-inclusive 2.5/1.5 normalization.
        pc.outputs[mode]=float4(coatedMean/uncoatedMean,coatedMean,uncoatedMean,0);
        return;
    }
    if (mode==80u) {
        GpuMaterial front=makeCoatRatioProbe(.2,0,1.7);
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        const float3 coatN=wo,coatT=normalize(float3(wo.z,0,-wo.x)),coatB=float3(0,1,0);
        const float ordinary=evalCoatBaseRatio(front,wo,n,n,t,b,n,t,b,false);
        const float tilted=evalCoatBaseRatio(front,wo,n,n,t,b,coatN,coatT,coatB,false);
        const float3 backN=-n,backT=t,backB=cross(backN,t);
        const float3 backWo=float3(wo.x,0,-wo.z);
        const float solid=evalCoatBaseRatio(front,backWo,backN,backN,backT,backB,backN,backT,backB,true);
        GpuMaterial thin=front;
        thin.opacityFlagsPad.w=1;
        const float thinBack=evalCoatBaseRatio(thin,backWo,backN,backN,backT,backB,backN,backT,backB,true);
        pc.outputs[mode]=float4(ordinary,tilted,solid,thinBack);
        return;
    }
    if (mode==79u) {
        GpuMaterial isotropic=makeCoatRatioProbe(.2,0,1.7);
        GpuMaterial anisotropic=makeCoatRatioProbe(.2,.8,1.7);
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        const float iso=evalCoatBaseRatio(isotropic,wo,n,n,t,b,n,t,b,false);
        const float aniso=evalCoatBaseRatio(anisotropic,wo,n,n,t,b,n,t,b,false);
        float alphaX,alphaY;
        computeAlpha(.2,.8,alphaX,alphaY);
        const float anisoAlpha=sqrt(max(alphaX*alphaY,1.0e-8));
        pc.outputs[mode]=float4(iso,aniso,
            openpbrCoatDirectionalTransmittance(1.7,1,.04,wo.z),
            openpbrCoatDirectionalTransmittance(1.7,1,anisoAlpha,wo.z));
        return;
    }
    if (mode==78u) {
        const float cos45=sqrt(.5);
        const float transmitted=openpbrCoatDirectionalTransmittance(1.7,1,.04,cos45);
        pc.outputs[mode]=float4(transmitted,
            openpbrCoatDirectionalTransmittance(1.1,1,.09,.5),
            openpbrCoatDirectionalTransmittance(1.01,1,.25,.2),
            openpbrCoatDirectionalTransmittance(1.7,.5,.04,cos45));
        return;
    }
    if (mode>=75u) {
        const uint channel=mode-75u;
        GpuMaterial full=makeAdobeCase13();
        GpuMaterial base=full;
        base.coatColorWeight.w=0;
        base.fuzzColorWeight.w=0;
        // Isolate the substrate while retaining the full material's coat-adjusted base
        // roughness and coat-relative dielectric IOR. Otherwise this assembly oracle would
        // incorrectly compare against a differently roughened and uncoated-IOR substrate.
        base.specularRoughAnisoIor.x=openpbrEffectiveSpecularRoughness(.3,.1,1);
        base.specularRoughAnisoIor.z=openpbrCoatAwareBaseIor(1.1,1.7,1);
        GpuMaterial coat=full;
        coat.baseColorWeight.w=0;
        coat.specularColorWeight.w=0;
        coat.fuzzColorWeight.w=0;
        GpuMaterial fuzz=full;
        fuzz.baseColorWeight.w=0;
        fuzz.specularColorWeight.w=0;
        fuzz.coatColorWeight.w=0;
        const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float3 wo=normalize(float3(1,0,1));
        float values[4]={
            evalBSDF(full,wo,n,n,t,b,n,t,b,false)[channel],
            evalBSDF(base,wo,n,n,t,b,n,t,b,false)[channel],
            evalBSDF(coat,wo,n,n,t,b,n,t,b,false)[channel],
            evalBSDF(fuzz,wo,n,n,t,b,n,t,b,false)[channel]};
        const float fuzzAtten=1-mx_zeltner_sheen_dir_albedo(wo.z,.8)*.4;
        const OpenPbrCoatDarkening darkening=openpbrCoatDarkening(full,1.7,wo.z);
        const float absorption=openpbrCoatColorAttenuation(full.coatColorWeight.xyz,1,1.7,wo.z,1)[channel];
        const float directional=openpbrCoatDirectionalTransmittance(1.7,1,.1*.1,wo.z);
        const float expected=values[1]*darkening.value[channel]*absorption*directional*fuzzAtten
            +values[2]*fuzzAtten+values[3];
        pc.outputs[mode]=float4(values[0],expected,fuzzAtten,darkening.value[channel]);
        return;
    }
    if (mode==74u) {
        GpuMaterial full={};
        full.baseColorWeight=float4(.8,.8,.8,1);
        full.specularColorWeight=float4(1,1,1,0);
        full.specularRoughAnisoIor=float4(.3,0,1.5,0);
        full.transmissionColorWeight=float4(1,1,1,0);
        full.coatColorWeight=float4(1,1,1,1);
        full.coatRoughAnisoIorDark=float4(.1,0,1.47,1);
        full.fuzzColorWeight=float4(1,1,1,0);
        full.textureIndices=full.textureIndices2=full.textureIndices3=full.textureIndices4=kNoTexture.xxxx;
        full.opacityFlagsPad=float4(1,0,0,0);
        GpuMaterial coatOnly=full;
        coatOnly.baseColorWeight.w=0;
        GpuMaterial uncoated=full;
        uncoated.coatColorWeight.w=0;
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=normalize(float3(1,0,1));
        float combined=evalBSDF(full,wo,n,n,t,b,n,t,b,false).x;
        float coat=evalBSDF(coatOnly,wo,n,n,t,b,n,t,b,false).x;
        float base=evalBSDF(uncoated,wo,n,n,t,b,n,t,b,false).x;
        pc.outputs[mode]=float4((combined-coat)/base,combined,coat,base);
        return;
    }
    if (mode==73u) {
        // A continuous (slightly rough) probe set: at roughness zero the solid no-film
        // reflection is a discrete Fresnel event (SmoothSingular owns that delta), so
        // evalBSDF(solid)=0 and cannot yield the microfacet scale. Matching roughness
        // keeps one shared peak; the thin-film blend is roughness-independent.
        GpuMaterial thin=makeThinProbe(.1,.5,1,1.0.xxx);
        GpuMaterial solid=thin;
        solid.opacityFlagsPad.w=0;
        GpuMaterial thinFilm=thin;
        thinFilm.thinFilmParams=float4(500,1.4,1,0);
        GpuMaterial solidFilm=thinFilm;
        solidFilm.opacityFlagsPad.w=0;
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        const float solidBase=evalBSDF(solid,n,n,n,t,b,n,t,b,false).x;
        const float thinLayer=evalBSDF(thinFilm,n,n,n,t,b,n,t,b,false).x;
        const float solidLayer=evalBSDF(solidFilm,n,n,n,t,b,n,t,b,false).x;
        // F=.04 and Rwindow=1/13 at normal incidence. Recover the shared microfacet
        // scale from the solid no-film query, then predict (1-t)A+tR at full film weight.
        const float microfacetScale=solidBase/.04;
        const float expected=.5*solidLayer+.5*(1.0/13.0)*microfacetScale;
        pc.outputs[mode]=float4(thinLayer/expected,expected,thinLayer,microfacetScale);
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part07(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,64u,72u)) return;
    if (mode==72u) {
        GpuMaterial probe=makeThinProbe(0,1,0,.64.xxx);
        probe.coatColorWeight=float4(1,1,1,1);
        probe.coatRoughAnisoIorDark=float4(0,0,1.6,0);
        float means[2];
        for(uint side=0;side<2u;++side) {
            float3 n=float3(0,0,side==0u ? 1 : -1),t=float3(1,0,0),b=cross(n,t);
            float3 wo=normalize(float3(sqrt(.75),0,side==0u ? .5 : -.5));
            float sum=0;uint count=0;
            for(uint attempt=0;attempt<256u;++attempt) {
                RngState rng=makeRngState(123u,attempt);
                BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,side!=0u,rng);
                if(dot(sampled.direction,n)<0 && sampled.weight.x>0) {sum+=sampled.weight.x;++count;}
            }
            means[side]=count != 0u ? sum/count : 0;
        }
        pc.outputs[mode]=float4(means[0],means[1],0,0);
        return;
    }
    if (mode==71u || mode==70u) {
        const bool full=mode==71u;
        GpuMaterial probe=makeThinProbe(0,full ? 1 : .5,1,1.0.xxx);
        probe.coatColorWeight=float4(1,1,1,1);
        probe.coatRoughAnisoIorDark=float4(0,0,1.6,0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float sum=0;uint count=0;
        for(uint attempt=0;attempt<256u;++attempt) {
            RngState rng=makeRngState(123u,attempt);
            BSDFSample sampled=sampleBSDF(probe,n,n,t,b,n,t,b,false,rng);
            if(sampled.direction.z<0 && sampled.weight.x>0) {sum+=sampled.weight.x;++count;}
        }
        pc.outputs[mode]=float4(count != 0u ? sum/count : 0,count,0,0);
        return;
    }
    if (mode==69u) {
        // Use a continuous (slightly rough) thin/solid pair. At roughness zero the solid
        // dielectric reflection is a discrete Fresnel event (SmoothSingular owns that delta),
        // so evalBSDF(solid)=0 and cannot serve as a reference. The reflection blend
        // lerp(F,Rwindow,transmission) is a normal-incidence Fresnel ratio and therefore
        // roughness-independent; matching roughness makes the GGX peaks cancel exactly.
        GpuMaterial thin=makeThinProbe(.1,.5,1,1.0.xxx);
        GpuMaterial solid=thin;
        solid.opacityFlagsPad.w=0;
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float thinValue=evalBSDF(thin,n,n,n,t,b,n,t,b,false).x;
        float solidValue=evalBSDF(solid,n,n,n,t,b,n,t,b,false).x;
        pc.outputs[mode]=float4(thinValue/solidValue,thinValue,solidValue,0);
        return;
    }
    if (mode==68u) {
        GpuMaterial probe=makeThinProbe(0,1,1,.64.xxx);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=normalize(float3(sqrt(.75),0,.5));
        float sum=0;uint count=0;
        for(uint attempt=0;attempt<256u;++attempt) {
            RngState rng=makeRngState(123u,attempt);
            BSDFSample sampled=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
            if(sampled.direction.z<0 && sampled.weight.x>0) {sum+=sampled.weight.x;++count;}
        }
        pc.outputs[mode]=float4(count != 0u ? sum/count : 0,count,0,0);
        return;
    }
    if (mode==67u) {
        GpuMaterial probe=makeThinProbe(0,1,1,1.0.xxx);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        uint reflected=0,total=0;
        for(uint attempt=0;attempt<16384u;++attempt) {
            RngState rng=makeRngState(123u,attempt);
            BSDFSample sampled=sampleBSDF(probe,n,n,t,b,n,t,b,false,rng);
            if(sampled.pdf>0 && sampled.weight.x>0) {
                ++total;
                if(sampled.direction.z>0) ++reflected;
            }
        }
        pc.outputs[mode]=float4(total != 0u ? float(reflected)/total : 0,total,0,0);
        return;
    }
    if (mode==66u) {
        GpuMaterial probe=makeThinProbe(.2,1,1,1.0.xxx);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        uint transmitted=0,delta=0,valid=0;
        float maxWeightError=0;
        for(uint attempt=0;attempt<128u;++attempt) {
            RngState rng=makeRngState(123u,attempt);
            BSDFSample sampled=sampleBSDF(probe,n,n,t,b,n,t,b,false,rng);
            if(sampled.direction.z<0) {
                ++transmitted;
                if(sampled.isDelta) ++delta;
                if(sampled.pdf>0 && sampled.weight.x>0 && isfinite(sampled.weight.x)) {
                    ++valid;
                    const float expected=evalBSDF(probe,n,sampled.direction,n,t,b,n,t,b,false).x * abs(sampled.direction.z) / sampled.pdf;
                    maxWeightError=max(maxWeightError,abs(sampled.weight.x-expected)/max(abs(expected),1.0e-6));
                }
            }
        }
        pc.outputs[mode]=float4(transmitted,delta,valid,maxWeightError);
        return;
    }
    if (mode==65u) {
        GpuMaterial probe=makeThinProbe(.2,1,1,1.0.xxx);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=normalize(float3(1,0,1));
        float3 wi=-wo;
        float value=evalBSDF(probe,wo,wi,n,t,b,n,t,b,false).x;
        float pdf=pdfBSDF(probe,wo,wi,n,t,b,n,t,b,false);
        pc.outputs[mode]=float4(value,pdf,0,0);
        return;
    }
    if (mode==64u) {
        GpuMaterial probe=makeThinProbe(0,.5,1,1.0.xxx);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float sum=0;uint count=0,delta=0;
        for(uint attempt=0;attempt<64u;++attempt) {
            RngState rng=makeRngState(123u,attempt);
            BSDFSample sampled=sampleBSDF(probe,n,n,t,b,n,t,b,false,rng);
            if(sampled.direction.z<0 && sampled.weight.x>0) {
                sum+=sampled.weight.x;++count;
                if(sampled.isDelta) ++delta;
            }
        }
        pc.outputs[mode]=float4(count != 0u ? sum/count : 0,count,delta,0);
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part08(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,54u,63u)) return;
    if (mode==63u) {
        SurfaceHit surface={};
        surface.normal=float3(0,0,1);
        surface.geoNormal=float3(0,0,1);
        float3 front=surfaceShadowOrigin(surface,float3(0,0,1));
        float3 transmitted=surfaceShadowOrigin(surface,float3(0,0,-1));
        pc.outputs[mode]=float4(front.z,transmitted.z,
            surfaceShadowTMax(surface,float3(0,0,1),10.0),
            surfaceShadowTMax(surface,float3(0,0,-1),10.0));
        return;
    }
    if (mode==62u) {
        uint failures=0u,total=0u,entryCount=0u,exitCount=0u;
        for (uint kind=0u;kind<3u;++kind) {
            GpuMaterial probe={};
            probe.baseColorWeight=1.0.xxxx;
            probe.specularColorWeight=1.0.xxxx;
            probe.specularRoughAnisoIor=float4(kind==1u ? .2 : 0,0,1.5,0);
            probe.coatColorWeight=float4(1,1,1,0);
            probe.coatRoughAnisoIorDark=float4(0,0,1.6,0);
            probe.fuzzColorWeight=float4(1,1,1,0);
            probe.fuzzRoughPad=float4(.5,0,0,0);
            probe.textureIndices=probe.textureIndices2=probe.textureIndices3=probe.textureIndices4=kNoTexture.xxxx;
            probe.opacityFlagsPad=float4(1,kind==0u ? 2 : 0,0,0);
            if (kind<2u) {
                probe.transmissionColorWeight=1.0.xxxx;
                probe.transmissionParams=float4(1,probe.specularRoughAnisoIor.x,0,20);
            } else {
                probe.subsurfaceColorWeight=float4(.8,.8,.8,1);
                probe.subsurfaceRadiusScale=1.0.xxxx;
            }
            for (uint side=0u;side<2u;++side) {
                bool exiting=side!=0u;
                float3 n=float3(0,0,exiting ? -1 : 1),t=float3(1,0,0),b=cross(n,t);
                for (uint i=0u;i<64u;++i) {
                    RngState rng=makeRngState(123u+i,kind*2u+side);
                    BSDFSample sampled=sampleBSDF(probe,n,n,t,b,n,t,b,exiting,rng);
                    if (sampled.pdf<=0.0 || dot(sampled.direction,n)>=0.0) continue;
                    ++total;
                    if (exiting) ++exitCount; else ++entryCount;
                    if (sampled.entersMedium==exiting) ++failures;
                }
            }
        }
        pc.outputs[mode]=float4(float(failures),float(total),float(entryCount),float(exitCount));
        return;
    }
    if (mode==61u) {
        float3 sigmaT=float3(2,3,4),albedo=float3(.25,.5,.75);
        float3 freeWeight=mediumFreeFlightWeight(sigmaT,albedo,1.0.xxx,.2);
        float3 collision=1.0.xxx;
        mediumCollisionWeight(collision,sigmaT,albedo,.2);
        pc.outputs[mode]=float4(freeWeight.x,collision.x/freeWeight.x,
            collision.y/freeWeight.y,collision.z/freeWeight.z);
        return;
    }
    if (mode==60u) {
        pc.outputs[mode]=float4(evalHenyeyGreenstein(0,0),evalHenyeyGreenstein(1,.5),
            evalHenyeyGreenstein(-1,.5),1);
        return;
    }
    if (mode==59u) {
        float sum=0;
        uint count=0u;
        for(uint attempt=0u;attempt<64u;++attempt) {
            float3 throughput=1.0.xxx,outOrigin,outDir;
            RngState rng=makeRngState(123u,attempt);
            bool exited=mediumResolveExit(throughput,rng,1.5,float3(0,0,1),float3(0,0,1),
                0.0.xxx,outOrigin,outDir,true);
            if(exited) { sum+=throughput.x; ++count; }
        }
        pc.outputs[mode]=float4(count != 0 ? sum/count : 0,count,0,1);
        return;
    }
    if (mode==58u) {
        GpuMaterial sss={};
        sss.baseColorWeight=float4(0,0,0,1);
        sss.specularColorWeight=float4(1,1,1,1);
        sss.specularRoughAnisoIor=float4(0,0,1.5,0);
        sss.transmissionColorWeight=float4(1,1,1,0);
        sss.subsurfaceColorWeight=float4(.8,.5,.2,1);
        sss.subsurfaceRadiusScale=float4(1,.5,.25,.01);
        sss.coatColorWeight=float4(1,1,1,0);
        sss.fuzzColorWeight=float4(1,1,1,0);
        sss.opacityFlagsPad=float4(1,0,.25,0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float sum=0;
        uint count=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(1771u,attempt);
            BSDFSample sampled=sampleBSDFImportance(sss,n,n,t,b,n,t,b,false,rng);
            if(sampled.entersMedium) { sum+=sampled.weight.y; ++count; }
        }
        pc.outputs[mode]=float4(count != 0 ? sum/count : 0,count,0,1);
        return;
    }
    if (mode==57u) {
        GpuMaterial glass={};
        glass.baseColorWeight=float4(.8,.8,.8,1);
        glass.specularColorWeight=float4(1,1,1,1);
        glass.specularRoughAnisoIor=float4(0,0,1.5,0);
        glass.transmissionColorWeight=float4(1,1,1,1);
        glass.coatColorWeight=float4(1,1,1,0);
        glass.fuzzColorWeight=float4(1,1,1,0);
        glass.opacityFlagsPad=float4(1,0,0,0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float sum=0;
        uint count=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(7713u,attempt);
            BSDFSample sampled=sampleBSDFImportance(glass,n,n,t,b,n,t,b,false,rng);
            if(sampled.direction.z<0 && sampled.weight.y>0) { sum+=sampled.weight.y; ++count; }
        }
        pc.outputs[mode]=float4(count != 0 ? sum/count : 0,count,0,1);
        return;
    }
    if (mode>=54u) {
        GpuMaterial coated={};
        coated.baseColorWeight=float4(.08,.3,.05,1);
        coated.specularColorWeight=float4(1,1,1,1);
        coated.subsurfaceColorWeight=float4(.8,.8,.8,0);
        coated.transmissionColorWeight=float4(1,1,1,mode==54u ? 1 : .5);
        coated.coatColorWeight=float4(1,1,1,1);
        coated.coatRoughAnisoIorDark=float4(.1,0,1.47,1);
        float3 Ebase=openpbrBaseAlbedoEstimate(coated);
        pc.outputs[mode]=float4(Ebase,1);
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part09(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,40u,53u)) return;
    if (mode==53u) {
        float3 n=float3(0,0,1);
        float3 ordinary=surfaceContinuationOrigin(0.0.xxx,n,float3(0,0,1),false);
        float3 medium=surfaceContinuationOrigin(0.0.xxx,n,float3(0,0,-1),true);
        float3 farPosition=float3(1e6,0,1e6);
        float3 far=surfaceContinuationOrigin(farPosition,n,float3(0,0,1),false);
        float3 farNull=numericalRayOrigin(farPosition,n,float3(0,0,1),kNullInteractionEpsilon);
        float3 throughput=1.0.xxx;
        RngState exitRng=makeRngState(123u,0u);
        float3 exitOrigin,exitDirection;
        mediumResolveExit(throughput,exitRng,1.5,normalize(float3(sqrt(.75),0,.5)),n,farPosition,exitOrigin,exitDirection);
        GpuEmissiveTriangle emitter={};
        emitter.v0_area=float4(farPosition,1);
        emitter.edge1_emitR=float4(1,0,0,1);
        emitter.edge2_emitG=float4(0,1,0,1);
        emitter.normal_emitB=float4(0,0,1,1);
        EnvironmentPhotonSample source;
        bool sampled=sampleTrianglePhoton(emitter,photonTriangleBarycentric(float2(.25,.5)),float2(.25,.75),1.0.xxx,1.0,source);
        bool extra=farNull.z!=farPosition.z && exitOrigin.z!=farPosition.z && sampled && source.origin.z!=farPosition.z;
        pc.outputs[mode]=float4(ordinary.z,medium.z,far.z-1e6,extra ? 1 : 0);
        return;
    }
    if (mode==52u) {
        GpuMaterial coated={};
        coated.baseColorWeight=float4(.8,.8,.8,1);
        coated.specularColorWeight=float4(1,1,1,.5);
        coated.specularRoughAnisoIor=float4(0,0,1.001,0);
        coated.transmissionColorWeight=float4(1,1,1,1);
        coated.coatColorWeight=float4(1,1,1,1);
        coated.coatRoughAnisoIorDark=float4(0,0,1.47,1);
        coated.fuzzColorWeight=float4(1,1,1,0);
        coated.opacityFlagsPad=float4(1,0,0,0);
        float angle=radians(45.0);
        float3 wo=float3(sin(angle),0,cos(angle));
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float2 sum=0.0.xx;
        uint count=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(7727u,attempt);
            BSDFSample sampled=sampleBSDF(coated,wo,n,t,b,n,t,b,false,rng);
            if(sampled.direction.z<0 && sampled.weight.y>0) { sum+=float2(sampled.direction.x,sampled.direction.z); ++count; }
        }
        pc.outputs[mode]=float4(count != 0 ? sum.x/count : 0,count != 0 ? sum.y/count : 0,count,0);
        return;
    }
    if (mode>=49u) {
        GpuMaterial tape={};
        tape.baseColorWeight=float4(.8,.8,.8,1);
        tape.specularColorWeight=float4(1,1,1,1);
        tape.specularRoughAnisoIor=float4(.29487,0,1.5,0);
        tape.transmissionColorWeight=float4(1,1,1,.73718);
        tape.coatColorWeight=float4(1,1,1,0);
        tape.fuzzColorWeight=float4(1,1,1,0);
        tape.opacityFlagsPad=float4(1,0,0,0);
        float angle=radians(45.0);
        float3 wo=float3(sin(angle),0,cos(angle));
        float3 wi=mode==49u ? float3(-sin(angle),0,cos(angle)) : float3(0,0,1);
        if(mode==51u) {
            float refracted=radians(-28.125518);
            wi=float3(sin(refracted),0,-cos(refracted));
        }
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 value=evalBSDF(tape,wo,wi,n,t,b,n,t,b,false);
        float pdf=pdfBSDF(tape,wo,wi,n,t,b,n,t,b,false);
        pc.outputs[mode]=float4(value,pdf);
        return;
    }
    if (mode==48u) {
        GpuMaterial sss={};
        sss.baseColorWeight=float4(0,0,0,1);
        sss.specularColorWeight=float4(1,1,1,1);
        sss.specularRoughAnisoIor=float4(0,0,1.5,0);
        sss.transmissionColorWeight=float4(1,1,1,0);
        sss.subsurfaceColorWeight=float4(.8,.5,.2,1);
        sss.subsurfaceRadiusScale=float4(1,.5,.25,.01);
        sss.coatColorWeight=float4(1,1,1,0);
        sss.fuzzColorWeight=float4(1,1,1,0);
        sss.opacityFlagsPad=float4(1,0,.25,0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float entrySum=0;
        uint entryCount=0u,deltaReflectionCount=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(1771u,attempt);
            BSDFSample sampled=sampleBSDF(sss,n,n,t,b,n,t,b,false,rng);
            if(sampled.entersMedium) { entrySum+=sampled.weight.y; ++entryCount; }
            else if(sampled.isDelta && sampled.direction.z>0) ++deltaReflectionCount;
        }
        pc.outputs[mode]=float4(entryCount != 0 ? entrySum/entryCount : 0,entryCount,deltaReflectionCount,1);
        return;
    }
    if (mode==47u) {
        GpuMaterial sss={};
        sss.baseColorWeight=float4(0,0,0,1);
        sss.specularColorWeight=float4(1,1,1,1);
        sss.specularRoughAnisoIor=float4(0,0,1.5,0);
        sss.transmissionColorWeight=float4(1,1,1,0);
        sss.subsurfaceColorWeight=float4(.8,.5,.2,1);
        sss.subsurfaceRadiusScale=float4(1,.5,.25,.01);
        sss.coatColorWeight=float4(1,1,1,0);
        sss.fuzzColorWeight=float4(1,1,1,0);
        sss.opacityFlagsPad=float4(1,0,.25,0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 sum=0.0.xxx;
        uint count=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(1771u,attempt);
            BSDFSample sampled=sampleBSDF(sss,n,n,t,b,n,t,b,false,rng);
            if(sampled.entersMedium) { sum+=sampled.mediumAlbedo; ++count; }
        }
        pc.outputs[mode]=float4(count != 0 ? sum/count : 0.0.xxx,count);
        return;
    }
    if (mode>=43u) {
        GpuMaterial probe={};
        probe.baseColorWeight=float4(0,0,0,1);
        probe.specularColorWeight=float4(1,1,1,mode<=44u ? 0 : 1);
        probe.specularRoughAnisoIor=float4(.3,0,1.5,0);
        probe.transmissionColorWeight=float4(1,1,1,0);
        probe.coatColorWeight=float4(1,1,1,0);
        probe.fuzzColorWeight=float4(.45,.45,.45,mode<=44u ? 1 : 0);
        probe.fuzzRoughPad=float4(.8,0,0,0);
        probe.opacityFlagsPad=float4(1,0,0,0);
        float angle=radians(60.0);
        if(mode==45u) {
            probe.baseColorWeight.xyz=float3(.8,.3,.1);
            probe.baseMetalnessDiffRough.x=1;
            probe.specularColorWeight.xyz=float3(.9,.8,.7);
            probe.specularRoughAnisoIor=float4(.3,0,1.5,0);
        }
        if(mode==46u) {
            probe.baseColorWeight.xyz=float3(.2,.5,.1);
            probe.specularColorWeight=float4(.521,.521,.521,.5);
            probe.specularRoughAnisoIor=float4(.3,0,1.1,0);
            probe.coatColorWeight=float4(.46778,1,.46778,1);
            probe.coatRoughAnisoIorDark=float4(.1,0,1.7,1);
            probe.fuzzColorWeight.w=.4;
            angle=radians(45.0);
        }
        float3 wo=float3(sin(angle),0,cos(angle));
        float3 wi=(mode==44u || mode==46u) ? float3(0,0,1) : float3(-sin(angle),0,cos(angle));
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 value=evalBSDF(probe,wo,wi,n,t,b,n,t,b,false);
        float pdf=pdfBSDF(probe,wo,wi,n,t,b,n,t,b,false);
        pc.outputs[mode]=float4(value,pdf);
        return;
    }
    if (mode==42u) {
        GpuMaterial rough={};
        rough.baseColorWeight=float4(0,0,0,1);
        rough.specularColorWeight=float4(1,1,1,1);
        rough.specularRoughAnisoIor=float4(.4,0,1.5,0);
        rough.transmissionColorWeight=float4(1,1,1,1);
        rough.coatColorWeight=float4(1,1,1,0);
        rough.fuzzColorWeight=float4(1,1,1,0);
        rough.opacityFlagsPad=float4(1,0,0,0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 wo=float3(sqrt(.75),0,.5);
        uint validCount=0u,deltaCount=0u,nonFiniteCount=0u;
        for(uint attempt=0u;attempt<256u;++attempt) {
            RngState rng=makeRngState(938u,attempt);
            BSDFSample sampled=sampleBSDF(rough,wo,n,t,b,n,t,b,true,rng);
            if(sampled.pdf>0 && maxComp(sampled.weight)>0) ++validCount;
            if(sampled.isDelta) ++deltaCount;
            if(!all(isfinite(sampled.weight)) || !isfinite(sampled.pdf)) ++nonFiniteCount;
        }
        pc.outputs[mode]=float4(deltaCount,validCount,nonFiniteCount,1);
        return;
    }
    if (mode>=40u) {
        float3 n=float3(0,0,1);
        float3 rayDir=mode==41u ? float3(sqrt(.75),0,.5) : n;
        if(mode==41u) {
            float3 throughput=1.0.xxx,outOrigin,outDir;
            RngState rng=makeRngState(123u,0u);
            bool exited=mediumResolveExit(throughput,rng,1.5,rayDir,n,float3(0,0,0),outOrigin,outDir);
            pc.outputs[mode]=float4(throughput.x,exited ? 1 : 0,outDir.z,1);
            return;
        }
        float exitSum=0,reflectionSum=0;
        uint exitCount=0u,reflectionCount=0u;
        for(uint attempt=0u;attempt<64u;++attempt) {
            float3 throughput=1.0.xxx,outOrigin,outDir;
            RngState rng=makeRngState(123u,attempt);
            bool exited=mediumResolveExit(throughput,rng,1.5,rayDir,n,float3(0,0,0),outOrigin,outDir);
            if(exited) { exitSum+=throughput.x; ++exitCount; }
            else { reflectionSum+=throughput.x; ++reflectionCount; }
        }
        pc.outputs[mode]=float4(exitCount != 0 ? exitSum/exitCount : 0,exitCount,
            reflectionCount != 0 ? reflectionSum/reflectionCount : 0,reflectionCount);
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part10(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (!ownsMode(mode,12u,39u)) return;
    if (mode>=30u) {
        // Differential probe against Adobe Eclair openpbr-bsdf c91aad1 (OpenPBR 1.1.1).
        // Each row matches tools/adobe_openpbr_probe.cpp; evalBSDF is f, while Adobe returns f*cos.
        GpuMaterial probe={};
        probe.baseColorWeight=float4(0,0,0,1);
        probe.specularColorWeight=float4(1,1,1,1);
        probe.specularRoughAnisoIor=float4(.2,0,1.5,0);
        probe.transmissionColorWeight=float4(1,1,1,0);
        probe.coatColorWeight=float4(1,1,1,0);
        probe.fuzzColorWeight=float4(1,1,1,0);
        probe.opacityFlagsPad=float4(1,0,0,0);
        if(mode==31u) probe.specularRoughAnisoIor.x=.5;
        if(mode>=32u && mode<=35u) probe.transmissionColorWeight.w=1;
        if(mode>=36u) {
            probe.baseColorWeight.xyz=float3(.08,.3,.05);
            probe.specularRoughAnisoIor.x=.25;
            probe.coatColorWeight=float4(.46778,1,.46778,1);
            probe.coatRoughAnisoIorDark=float4(.2,0,1.7,1);
        }
        if(mode>=40u-2u) {
            probe.baseColorWeight.xyz=0.0.xxx;
            probe.transmissionColorWeight.w=1;
            probe.transmissionParams.x=.0025;
        }
        float angle=radians(60.0);
        if(mode>=34u) angle=radians(45.0);
        float3 wo=float3(sin(angle),0,cos(angle));
        float3 wi=float3(-sin(angle),0,cos(angle));
        if(mode==32u || mode==33u) { wo=float3(0,0,1); wi=float3(0,0,mode==32u ? -1 : 1); }
        if(mode==34u || mode==38u) {
            float refracted=radians(-28.125518);
            wi=float3(sin(refracted),0,-cos(refracted));
        }
        if(mode==37u) wi=float3(0,0,1);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 value=evalBSDF(probe,wo,wi,n,t,b,n,t,b,false);
        float pdf=pdfBSDF(probe,wo,wi,n,t,b,n,t,b,false);
        pc.outputs[mode]=float4(value,pdf);
        return;
    }
    if (mode==25u || mode==26u) {
        // Full evalBSDF, not just weights: base_weight=0 removes the metal closure. At metalness
        // 0.5 the surviving dielectric closure must be exactly half of the pure-dielectric reference.
        GpuMaterial metalMix={};
        metalMix.baseColorWeight=float4(0,0,0,0);
        metalMix.baseMetalnessDiffRough=float4(mode==25u ? .5 : 0,0,0,0);
        metalMix.specularColorWeight=float4(1,1,1,1);
        metalMix.specularRoughAnisoIor=float4(.2,0,1.5,0);
        metalMix.transmissionColorWeight=float4(1,1,1,0);
        metalMix.coatColorWeight=float4(1,1,1,0);
        metalMix.fuzzColorWeight=float4(1,1,1,0);
        metalMix.opacityFlagsPad=float4(1,0,0,0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float3 value=evalBSDF(metalMix,n,n,n,t,b,n,t,b,false);
        pc.outputs[mode]=float4(value,1);
        return;
    }
    if (mode>=27u) {
        // Conditional value of actual delta transmission samples. Fractional smooth (27) and
        // smooth thin-walled (28) materials have specular=1, transmission=.5, total=1.5. The solid
        // interface applies camera-radiance 1/eta^2 transport; the thin wall has no net medium
        // change and carries the two-interface Fresnel series. Full smooth glass (29) keeps
        // Fresnel-split ownership. Counts prove real samples.
        GpuMaterial deltaMat={};
        deltaMat.baseColorWeight=float4(1,1,1,0);
        deltaMat.specularColorWeight=float4(1,1,1,1);
        deltaMat.specularRoughAnisoIor=float4(0,0,1.5,0);
        deltaMat.transmissionColorWeight=float4(1,1,1,mode==29u ? 1 : .5);
        deltaMat.transmissionParams=float4(0,0,0,0);
        deltaMat.coatColorWeight=float4(1,1,1,0);
        deltaMat.fuzzColorWeight=float4(1,1,1,0);
        deltaMat.opacityFlagsPad=float4(1,0,0,mode==28u ? 1 : 0);
        float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
        float sum=0;
        uint count=0u;
        for(uint attempt=0u;attempt<64u;++attempt){
            RngState rng=makeRngState(123u,attempt);
            BSDFSample sampled=sampleBSDF(deltaMat,n,n,t,b,n,t,b,false,rng);
            if(sampled.direction.z<0 && sampled.weight.y>0){sum+=sampled.weight.y;++count;}
        }
        pc.outputs[mode]=float4(count != 0 ? sum/count : 0,count,sum,0);
        return;
    }
    if (mode>=18u) {
        // OpenPBR 1.1.2 reduction to lobes: the dielectric reflection sits above the whole
        // dielectric substrate; transmission mixes only the opaque and translucent substrates.
        // Modes 19/20 carry the legacy full-glass flag on purpose: a fractional authored weight
        // must override that stale host classification. Mode 21 has no flag: full transmission
        // is recognized from the resolved material, including a textured weight reaching one.
        // Mode 21 is smooth full glass; mode 24 is rough full glass and must retain its GGX reflection.
        GpuMaterial layered={};
        layered.baseColorWeight=float4(1,1,1,mode==23u ? 0 : 1);
        layered.baseMetalnessDiffRough=float4(mode==22u ? .25 : 0,0,0,0);
        layered.specularColorWeight=float4(1,1,1,1);
        layered.specularRoughAnisoIor=float4(mode==21u ? 0 : .2,0,1.5,0);
        layered.transmissionColorWeight=float4(1,1,1,
            mode==18u ? .25 : (mode==19u || mode==22u || mode==23u ? .5 : (mode==20u ? .75 : 1)));
        layered.subsurfaceColorWeight=float4(1,1,1,.5);
        layered.coatColorWeight=float4(1,1,1,0);
        layered.fuzzColorWeight=float4(1,1,1,0);
        layered.opacityFlagsPad=float4(1,mode==19u || mode==20u ? 2 : 0,0,0);
        float diffuseWeight,subsurfaceWeight,specularWeight,metalWeight,transmissionWeight;
        float coatWeight,fuzzWeight,diffuseTransWeight;
        bool mirrorMode,glassMode;
        computeLobeWeights(layered,diffuseWeight,subsurfaceWeight,specularWeight,metalWeight,
            transmissionWeight,coatWeight,fuzzWeight,diffuseTransWeight,mirrorMode,glassMode);
        pc.outputs[mode]=float4(diffuseWeight,subsurfaceWeight,specularWeight,transmissionWeight);
        return;
    }
    if (mode>=12u) {
        // 12..17: the direction in which anisotropy stretches the specular highlight. The light
        // leaves the mirror direction (the normal, at normal incidence) by 15 degrees, toward +X
        // (12, 14, 16) or toward +Y (13, 15, 17): at anisotropy 0.9 (12, 13) and at 0 (14, 15)
        // with T = +X; then with the frame turned, T = +Y (16, 17). Base specular alone: the
        // base weight (baseColorWeight.w) keeps the specular lobe, a black base colour removes
        // the diffuse one.
        GpuMaterial an={};
        an.baseColorWeight=float4(0,0,0,1);
        an.specularColorWeight=float4(1,1,1,1);
        an.specularRoughAnisoIor=float4(.3, mode==14u || mode==15u ? 0 : .9, 1.5, 0);
        an.opacityFlagsPad=float4(1,0,0,0);
        float3 n=float3(0,0,1);
        float3 t=mode==16u || mode==17u ? float3(0,1,0) : float3(1,0,0);
        float3 b=cross(n,t);
        float a=radians(15.0);
        float3 wi=mode==12u || mode==14u || mode==16u ? float3(sin(a),0,cos(a)) : float3(0,sin(a),cos(a));
        float3 value=evalBSDF(an,n,wi,n,t,b,n,t,b,false);
        pc.outputs[mode]=float4(value.y,0,0,0);
        return;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part168(uint3 id : SV_DispatchThreadID) {
    const uint mode=id.x;
    if (mode!=168u) return;
    // Known answer for the closure-eta refraction rule (item k): a solid with a coat of
    // its own IOR at full weight has closure IOR = specular.ior = 1 (openpbr_specular
    // Eq. 60: mix(ior, ratio(1.5,1.5)=1, 1) = 1; modulation with F0=0 -> 1). Every
    // transmitted sample therefore travels exactly straight through (direction = -wo),
    // and the estimator's mean sampled radiance is 1 (unit transport - no 1/eta^2 scale).
    // The layer/lobe PMF allocates branch weights (transmitted branch weight != mean); the
    // unbiased check is the mean over all samples. 32768 samples: MC standard error of the
    // two-point branch weights is ~0.0025, so the 0.02 tolerance is ~8 standard errors.
    GpuMaterial probe=makeThinProbe(0,1,1,1.0.xxx);
    probe.opacityFlagsPad=float4(1,0,0,0);
    probe.specularColorWeight=float4(1,1,1,1);
    probe.specularRoughAnisoIor=float4(0,0,1.5,0);
    probe.coatRoughAnisoIorDark=float4(0,0,1.5,0);
    probe.coatColorWeight=float4(1,1,1,1);
    probe.fuzzColorWeight=float4(1,1,1,0);
    const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
    const float3 wo=float3(0.5,0,sqrt(0.75));
    float maxDirErr=0.0, sumW=0.0; uint tCnt=0u; const uint nSamples=32768u;
    for(uint attempt=0u;attempt<nSamples;++attempt) {
        RngState rng=makeRngState(4242u,attempt);
        const BSDFSample s=sampleBSDF(probe,wo,n,t,b,n,t,b,false,rng);
        sumW += s.weight.x;
        if (s.direction.z<0.0) {
            ++tCnt;
            maxDirErr=max(maxDirErr,maxComp(abs(s.direction-(-wo))));
        }
    }
    pc.outputs[mode]=float4(maxDirErr, sumW/float(nSamples), openpbrClosureEta(probe), float(tCnt));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void part169(uint3 id : SV_DispatchThreadID) {
    const uint mode=id.x;
    if (mode!=169u) return;
    // Exact lobe-identity tagging (BSDFSample.lobeType) on samples that carry radiance
    // (weight > 0 - the only ones that continue a path and carry pass weights downstream):
    // - metal probe (only the metal reflection lobe): every tagged 1;
    // - glass probe (the dielectric lobe): tag 2 on refraction (z < 0), tag 1 on its
    //   Fresnel-split reflection (z > 0);
    // - diffuse-layered probe (diffuse lobe + the always-present dielectric reflection lobe):
    //   tag follows the lobe actually sampled (lobeAlpha == 1.0 marks lobe 0 diffuse here,
    //   lobeAlpha 0.3 marks lobe 2 reflection), with both kinds present in positive weight.
    GpuMaterial diff = makeThinProbe(0.3, 0, 1, 1.0.xxx);
    diff.baseColorWeight = float4(1,1,1,1);
    diff.opacityFlagsPad = float4(1,0,0,0);
    GpuMaterial metal = makeThinProbe(0.2, 0, 1, 1.0.xxx);
    metal.baseMetalnessDiffRough = float4(1,0,0,0);
    metal.baseColorWeight = float4(1,1,1,1);
    GpuMaterial glass = makeThinProbe(0.2, 1, 1, 1.0.xxx);
    glass.opacityFlagsPad = float4(1,0,0,0);
    glass.coatColorWeight.w = 0;
    const float3 n=float3(0,0,1),t=float3(1,0,0),b=float3(0,1,0);
    const float3 wo=float3(0.5,0,sqrt(0.75));
    uint m=0u, gBad=0u, rBad=0u, d0=0u, d1=0u, rCnt=0u;
    for(uint attempt=0u;attempt<512u;++attempt) {
        RngState r1=makeRngState(11u,attempt);
        const BSDFSample sd=sampleBSDF(diff,wo,n,t,b,n,t,b,false,r1);
        if (sd.weight.x > 0.0) {
            const uint expect = (sd.lobeAlpha < 0.999) ? 1u : 0u;
            if (sd.lobeType!=expect) ++m;
            if (expect==0u) ++d0; else ++d1;
        }
        RngState r2=makeRngState(22u,attempt);
        const BSDFSample sm=sampleBSDF(metal,wo,n,t,b,n,t,b,false,r2);
        if (sm.weight.x > 0.0) { ++rCnt; if (sm.lobeType!=1u) ++rBad; }
        RngState r3=makeRngState(33u,attempt);
        const BSDFSample sg=sampleBSDF(glass,wo,n,t,b,n,t,b,false,r3);
        if (sg.weight.x > 0.0) {
            if (sg.direction.z<0.0) { if (sg.lobeType!=2u) ++gBad; }
            else                    { if (sg.lobeType!=1u) ++gBad; }
        }
    }
    const float coverage = (d0>64u && d1>64u && rCnt>64u) ? 0.0 : 1.0;
    pc.outputs[mode]=float4(float(m) + coverage, float(rBad), float(gBad), float(d0 + d1));
}
