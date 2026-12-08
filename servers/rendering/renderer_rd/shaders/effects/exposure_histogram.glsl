#[compute]
#version 450
#VERSION_DEFINES
layout(local_size_x=16,local_size_y=16) in;
layout(set=0,binding=0,std430) buffer Histogram { uint count[64]; uint fraction[64]; };
layout(set=0,binding=1) uniform sampler2D analysis;
layout(set=0,binding=2) uniform sampler2D previous;
layout(rgba32f,set=0,binding=3) uniform writeonly image2D result;
#ifdef RESOLVE
layout(r16f,set=0,binding=4) uniform writeonly image2D native_exposure;
#endif
layout(push_constant,std430) uniform Settings {
	float min_ev, max_ev, speed, dt;
	float compensation;
	uint snap;
} meter;
shared uint mass[64];
shared uint offsets[64];
void main() {
	uint lane = gl_LocalInvocationIndex;
#ifdef RESOLVE
	if (lane != 0u) return;
	float N = 0.0;
	for (int i=0; i<64; i++) N += float(count[i]);
	float cursor=0.0, sum=0.0, accepted=0.0;
	for (int i=0; i<64; i++) {
		float n=float(count[i]);
		float keep=max(0.0,min(cursor+n,.95*N)-max(cursor,.50*N));
		if (keep>0.0) {
			sum += keep*(-16.0 + (float(i) + float(fraction[i])/(15.0*n))*(40.0/64.0));
			accepted+=keep;
		}
		cursor+=n;
	}
	vec4 history=texelFetch(previous,ivec2(0),0);
	float target=accepted>0.0 ? sum/accepted : (meter.snap!=0u ? meter.min_ev : history.b);
	target=clamp(target,meter.min_ev,meter.max_ev);
	float rate=meter.speed*(target>history.b ? 3.0 : 1.0);
	float ev=meter.snap!=0u ? target : mix(history.b,target,1.0-exp(-meter.dt*rate));
	float E=144.0*exp2(-ev)*meter.compensation;
	// The next frame shades with P. This frame shaded with history.r.
	// Round once so scene shading, FS history and the R16F MetalFX input agree.
	float P = unpackHalf2x16(packHalf2x16(vec2(clamp(E, 1.0 / 256.0, 256.0), 0.0))).x;
	imageStore(result, ivec2(0), vec4(P, history.r, ev, E));
	imageStore(native_exposure, ivec2(0), vec4(P));
#else
	if (lane<64u) {mass[lane]=0u;offsets[lane]=0u;}
	barrier();
	ivec2 pixel=ivec2(gl_GlobalInvocationID.xy), size=textureSize(analysis,0);
	if (all(lessThan(pixel,size))) {
		vec4 sample_value = texelFetch(analysis, pixel, 0);
		float L = max(max(sample_value.r, sample_value.g), sample_value.b);
		if (L>0.0) {
			float b=clamp(((sample_value.a + log2(800.0))+16.0)*(64.0/40.0),0.0,64.0);
			uint i=min(uint(b),63u);
			vec2 p=(vec2(pixel)+.5)/vec2(size)*2.0-1.0;
			// A bin accumulates both mass and a four-bit fractional EV. Bound
			// their worst-case sum even if every sample hits one bin.
			uint max_weight = clamp((0xffffffffu / 15u) / (uint(size.x) * uint(size.y)), 1u, 8u);
			uint w = 1u + uint(round(float(max_weight - 1u) * max(0.0,1.0-dot(p,p))));
			atomicAdd(mass[i],w);
			atomicAdd(offsets[i],w*uint(round(15.0*(b-float(i)))));
		}
	}
	barrier();
	if(lane<64u && mass[lane]!=0u) {
		atomicAdd(count[lane],mass[lane]);
		atomicAdd(fraction[lane],offsets[lane]);
	}
#endif
}
