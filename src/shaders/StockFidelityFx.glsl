// FSR2 2.2.1 SDR kernels. The layer supplies paired depth, motion and
// rejection instead of running AMD's standalone texture backend.
#define FFX_GPU 1
#define FFX_GLSL 1
#define FFX_HALF 0
#define FFX_FSR2_OPTION_HDR_COLOR_INPUT 0
#define FFX_FSR2_OPTION_UPSAMPLE_USE_LANCZOS_TYPE 2
#include "ffx_core.h"

ivec2 RenderSize() {return size;}
ivec2 DisplaySize() {return ivec2(s.dw,s.dh);}
vec2 DownscaleFactor() {return vec2(size)/vec2(DisplaySize());}
vec2 Jitter() {return sampleUV.xy*vec2(size);}
// Prototypes needed by unused paths in the common headers. Calls to
// those paths must fail linking rather than inventing view parameters.
vec4 DeviceToViewSpaceTransformFactors();
float ViewSpaceToMetersFactor();
float PreExposure();
float SampleLanczos2Weight(float x);
#include "ffx_fsr2_common.h"
#include "ffx_fsr2_sample.h"
vec3 LoadPreparedInputColor(ivec2 p) {return RGBToYCoCg(tap(p).rgb);}
#include "ffx_fsr2_upsample.h"
#include "FidelityFxAccumulation.glsl"

// A zero-jitter horizontal expansion already lands on the exact source
// scanline. Keep AMD's weights, rectification and accumulation without
// filtering two extra rows into thin lines at the source height.
layout(constant_id=0) const bool horizontalFx=false;
// Three packed samples from this invocation's monotone cubic footprint.
// Specialization removes this state from the two-axis pipeline.
uvec3 rowTaps;
vec4 upsampleRow(AccumulationPassCommonParams params,inout RectificationBox box,float reactive) {
    float center=params.fHrUv.x*float(size.x);
    int x=int(floor(center));
    float maxBias=ComputeMaxKernelWeight()*(1.-reactive);
    float bias=mix(maxBias,1.,reactive);
    float curve=mix(-2.,-3.,min(1.,params.fHrVelocity/50.));
    vec4 sum=vec4(0.);
    for(int i=-1;i<=1;++i) {
        int col=x+i;
        float delta=float(col)+.5-center;
        vec3 c=RGBToYCoCg(unpackUnorm4x8(rowTaps[i+1]).rgb);
        RectificationBoxAddSample(i==-1,box,c,exp(curve*delta*delta));
        if(col>=0 && col<size.x) sum+=vec4(c,1.)*GetUpsampleLanczosWeight(vec2(delta,0.),bias);
    }
    RectificationBoxComputeVarianceBoxData(box);
    if(sum.w>FSR2_EPSILON) {
        sum.xyz/=sum.w;
        sum.w*=fUpsampleLanczosWeightScale;
        Deringing(box,sum.xyz);
    }
    return sum;
}

vec3 fidelity(vec2 uv,vec2 velocity,vec3 now,vec3 history,float confidence) {
    AccumulationPassCommonParams params;
    params.iPxHrPos=ivec2(gl_GlobalInvocationID.xy);
    params.fHrUv=uv;
    params.fLrUv_HwSampler=uv+sampleUV.xy;
    params.fMotionVector=-velocity;
    params.fReprojectedHrUv=uv-velocity;
    params.fHrVelocity=length(velocity*vec2(DisplaySize()));
    params.fDepthClipFactor=0.;
    params.fDilatedReactiveFactor=1.-confidence;
    params.fAccumulationMask=1.-confidence;
    params.bIsResetFrame=false;
    params.bIsExistingSample=true;
    params.bIsNewSample=false;
    RectificationBox box;
    RectificationBoxReset(box);
    // Limit the footprint bias on Detroit's non-square source samples.
    float reactive=max(1.-confidence,.26);
    vec4 current;
    if(horizontalFx) current=upsampleRow(params,box,reactive);
    else current=ComputeUpsampledColorAndWeight(params,box,reactive);
    if(!(current.w>FSR2_EPSILON)) return now;
    vec3 prior=RGBToYCoCg(history);
    vec3 weights=ComputeBaseAccumulationWeight(params,reactive,false,current.w,LockState(false,false));
    RectifyHistory(params,box,prior,weights,0.,reactive,0.);
    // The game already applies post effects. Limit persistence instead
    // of using long-lived locks on an unverified second layer of TAA.
    float cap=s.weight==2 ? .40 : s.weight==3 ? 2. : 1.15;
    weights=min(weights,vec3(cap*confidence*current.w));
    Accumulate(params,prior,weights,current);
    return clamp(prior,0.,1.);
}
