import common;
import math;
import bsdf;
import medium_walk;
import path_integrator;
import photon_source;

struct MeasurePush { float4* outputs; };
[[vk::push_constant]] MeasurePush pc;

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

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint mode=id.x;
    if (mode>=74u) return;
    if (mode==73u) {
        GpuMaterial thin=makeThinProbe(0,.5,1,1.0.xxx);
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
        GpuMaterial thin=makeThinProbe(0,.5,1,1.0.xxx);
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
        float3 freeWeight=mediumFreeFlightWeight(sigmaT,.2);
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
        pc.outputs[mode]=float4(count ? sum/count : 0,count,0,1);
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
        pc.outputs[mode]=float4(count ? sum/count : 0,count,0,1);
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
        pc.outputs[mode]=float4(count ? sum/count : 0,count,0,1);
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
        pc.outputs[mode]=float4(count ? sum.x/count : 0,count ? sum.y/count : 0,count,0);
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
        pc.outputs[mode]=float4(entryCount ? entrySum/entryCount : 0,entryCount,deltaReflectionCount,1);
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
        pc.outputs[mode]=float4(count ? sum/count : 0.0.xxx,count);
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
        pc.outputs[mode]=float4(exitCount ? exitSum/exitCount : 0,exitCount,
            reflectionCount ? reflectionSum/reflectionCount : 0,reflectionCount);
        return;
    }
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
        pc.outputs[mode]=float4(count ? sum/count : 0,count,sum,0);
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
    GpuMaterial mat={};
    mat.baseColorWeight=float4(1,1,1,1);
    mat.specularColorWeight=float4(1,1,1,1);
    mat.specularRoughAnisoIor=float4(mode==1u || mode==3u || mode==8u || mode==11u ? .2 : 0,0,1.5,0);
    if (mode==5u) mat.specularRoughAnisoIor.x=.05;
    if (mode==6u) mat.specularRoughAnisoIor.x=.049;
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
