#[compute]
#version 450
#VERSION_DEFINES
layout(push_constant,std430) uniform Settings { int axis; float alpha; } settings;
layout(rg16f,set=0,binding=1) uniform writeonly image3D dst;
#ifdef TEMPORAL
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0) uniform sampler3D src;
layout(set=0,binding=2) uniform sampler3D previous;
void main() {
	ivec3 p = ivec3(gl_GlobalInvocationID);
	vec2 sums = texelFetch(src, p, 0).rg;
	// Snap without sampling uninitialized history. Filter numerator and mass together.
	if (settings.alpha < 1.0) {
		sums = mix(texelFetch(previous, p, 0).rg, sums, settings.alpha);
	}
	imageStore(dst, p, vec4(sums, 0.0, 0.0));
}
#elif defined(BLUR)
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(set=0,binding=0) uniform sampler3D src;
void main() {
	ivec3 p = ivec3(gl_GlobalInvocationID);
	ivec3 dir = ivec3(int(settings.axis == 0), int(settings.axis == 1), int(settings.axis == 2));
	vec2 sum=vec2(0);
	if (settings.axis == 2) {
		// Edge-preserving range kernel (~0.90 EV bin spacing over [-14, +14] EV).
		sum = texelFetch(src, clamp(p - dir, ivec3(0), ivec3(15, 11, 31)), 0).rg
				+ 6.0 * texelFetch(src, p, 0).rg
				+ texelFetch(src, clamp(p + dir, ivec3(0), ivec3(15, 11, 31)), 0).rg;
		imageStore(dst, p, vec4(sum / 8.0, 0, 0));
	} else {
		for(int i=-2;i<=2;i++) {
			float w=i==0 ? 6.0 : abs(i)==1 ? 4.0 : 1.0;
			sum+=texelFetch(src,clamp(p+i*dir,ivec3(0),ivec3(15,11,31)),0).rg*w;
		}
		imageStore(dst,p,vec4(sum/16.0,0,0));
	}
}
#else
layout(local_size_x=64) in;
layout(set=0,binding=0) uniform sampler2D src;
shared vec2 bins[32][64];
void main() {
	int lane=int(gl_LocalInvocationIndex);
	ivec2 tile=ivec2(gl_WorkGroupID.xy), size=textureSize(src,0);
	ivec2 lo=tile*size/ivec2(16,12), hi=(tile+1)*size/ivec2(16,12);
	int width=hi.x-lo.x, count=width*(hi.y-lo.y);
	for(int z=0;z<32;z++) bins[z][lane]=vec2(0);
	for(int i=lane;i<count;i+=64) {
		float y=texelFetch(src,lo+ivec2(i%width,i/width),0).a;
		float z = clamp((y + 14.0) * 31.0 / 28.0, 0.0, 31.0);
		int a=int(z);
		bins[a][lane]+=vec2(y,1)*(1.0-fract(z));
		bins[min(a + 1, 31)][lane]+=vec2(y,1)*fract(z);
	}
	barrier();
	if (lane < 32) {
		vec2 sum=vec2(0);
		for(int i=0;i<64;i++) sum+=bins[lane][i];
		// Common scale for all cells, including partial edge tiles.
		imageStore(dst,ivec3(tile,lane),vec4(sum*(192.0/float(size.x*size.y)),0,0));
	}
}
#endif
