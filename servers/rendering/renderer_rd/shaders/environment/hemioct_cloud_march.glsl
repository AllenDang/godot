#[compute]

#version 450
#VERSION_DEFINES

#if defined(CLOUD_NOISE) || defined(CLOUD_WEATHER)
uint hash3(uvec3 p) {
	p = p * uvec3(1597334677u,3812015801u,2798796415u);
	uint h = p.x ^ p.y ^ p.z;
	h ^= h >> 16u; h *= 2246822519u;
	return h ^ (h >> 13u);
}
vec3 random3(ivec3 p,int period) {
	uint h = hash3(uvec3((p % period + period) % period));
	return vec3(h & 1023u,(h >> 10u)&1023u,(h >> 20u)&1023u)/1023.0;
}
float perlin(vec3 p,int period) {
	ivec3 base=ivec3(floor(p)); vec3 f=fract(p), w=f*f*f*(f*(f*6.-15.)+10.);
	float sum=0.;
	for(int i=0;i<8;++i) {
		ivec3 c=ivec3(i&1,(i>>1)&1,(i>>2)&1);
		vec3 weight=mix(1.-w,w,vec3(c));
		sum+=dot(random3(base+c,period)*2.-1.,f-vec3(c))*weight.x*weight.y*weight.z;
	}
	return sum;
}
#ifdef CLOUD_NOISE
layout(local_size_x=4,local_size_y=4,local_size_z=4) in;
layout(r8,set=0,binding=0) uniform writeonly image3D noise_out;
void main() {
	ivec3 id=ivec3(gl_GlobalInvocationID);vec3 uv=(vec3(id)+.5)/32., p=uv*4.;
	ivec3 cell=ivec3(floor(p));float nearest=2.;
	for(int z=-1;z<=1;++z)for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){
		ivec3 c=cell+ivec3(x,y,z);vec3 delta=vec3(c)+random3(c,4)-p;
		nearest=min(nearest,dot(delta,delta));
	}
	imageStore(noise_out,id,vec4(clamp(.48+.55*perlin(p,4)+.22*perlin(uv*8.,8)+.30*(.6-sqrt(nearest)),0.,1.)));
}
#else
layout(local_size_x=8,local_size_y=8) in;
layout(rgba8,set=0,binding=0) uniform writeonly image2D weather_out;
void main() {
	ivec2 id=ivec2(gl_GlobalInvocationID.xy);vec3 p=vec3((vec2(id)+.5)/256.,.27);
	float broad=perlin(p*4.,4),detail=perlin(p*16.,16);
	imageStore(weather_out,id,vec4(clamp(.5+1.1*broad+.35*detail,0.,1.),.3+.35*detail,.58+.45*broad,.4-.55*detail));
}
#endif
#else
#include "../hemioct_cloud_inc.glsl"
layout(local_size_x=8,local_size_y=8) in;
layout(rgba16f,set=0,binding=0) uniform writeonly image2D cache_out;
layout(set=0,binding=1) uniform sampler3D erosion_tex;
layout(set=0,binding=2) uniform sampler2D weather_tex;
layout(set=0,binding=3) uniform sampler2D distant_sky;
layout(push_constant,std430) uniform Params {
	vec4 observer_radius; // world km, planet radius km
	vec4 shell; // base, thickness, coverage, opacity
	vec4 wind; // absolute advection km
	vec4 sun; // primary light direction, energy
	vec4 sun_color; // graded direct and ambient
	vec4 horizon;
	vec4 extinction;
	ivec4 sweep; // tile period, x/y offset, steps
} p;
float density_at(vec3 pos,float altitude) {
	vec2 advected=pos.xz+p.wind.xy;
	vec4 weather=textureLod(weather_tex,advected/64.,0.);
	float h=(altitude-p.shell.x)/p.shell.y;
	h=(h-.24*weather.g)/(.46+.48*weather.b);
	float envelope=smoothstep(0.,.18,h)*(1.-smoothstep(.70,1.,h));
	float erosion=textureLod(erosion_tex,vec3(advected*.125,pos.y*.35),0.).r;
	float cover=clamp((weather.r + p.shell.z - 1.)*2.8 + .32*weather.a*h,0.,1.);
	return envelope * max(0.,cover-(1.-erosion)*.60)*p.shell.w;
}
float phase_hg(float c,float g) {
	float d=1.+g*g-2.*g*c;return (1.-g*g)/(d*sqrt(d));
}
void main() {
	ivec2 pixel=ivec2(gl_GlobalInvocationID.xy)*p.sweep.x+p.sweep.yz;
	vec3 dir=cloud_hemi_decode((vec2(pixel)+.5)/512.);
	vec3 o=p.observer_radius.xyz;float planet=p.observer_radius.w;
	// Use the planet tangent below the observer; world XZ only advects density.
	vec3 radial=vec3(0,o.y,0);
	vec2 outer=cloud_sphere(radial,dir,planet,p.shell.x+p.shell.y),inner=cloud_sphere(radial,dir,planet,p.shell.x);
	float begin=max(0.,outer.x),end=outer.y;
	if(o.y < p.shell.x) begin=max(begin,inner.y);
	else if(inner.x>0. && inner.y>=inner.x) end=min(end,inner.x);
	vec2 ground=cloud_sphere(radial,dir,planet,0.);
	if(ground.x>0. && ground.y>=ground.x) end=min(end,ground.x);
	if(o.y<=0. && dir.y<0.) end=0.;
	float T=1.,weighted_distance=0.;vec3 L=vec3(0);
	if(end>begin && p.shell.z>0. && p.shell.w>0.){
		float mu=dot(dir,p.sun.xyz);
		float phase=.82*phase_hg(mu,.58)+.18*phase_hg(mu,-.25);
		float start=begin;
		for(int i=0;i<p.sweep.w;++i) {
			float f=float(i+1)/float(p.sweep.w);
			float stop=mix(begin,end,f*(.77+.23*f));
			float dist=(start+stop)*.5,ds=stop-start;start=stop;
			vec3 pos=o+dir*dist;
			float alt=o.y+dist*dir.y+dist*dist*(1.-dir.y*dir.y)/ (2.*planet);
			float rho=density_at(pos,alt);
			if(rho>0.) {
				float light_step=p.shell.y*.38;
				float shadow_tau=density_at(pos+p.sun.xyz*light_step,alt+p.sun.y*light_step)*light_step*2.2;
				float tau=ds*rho*2.2;
				float beer=exp(-tau),powder=1.-exp(-2.*rho);
				float direct=exp(-shadow_tau)*phase*(.62+.76*powder);
				float multiple=.35*exp(-.5*shadow_tau)+.1225*exp(-.25*shadow_tau);
				vec3 source=p.horizon.rgb*.28+p.sun_color.rgb*p.sun.w*(direct+multiple)*.34;
				float w=T*(1.-beer); L+=w*source;weighted_distance+=w*dist;T*=beer;
				if(T<.008)break;
			}
		}
	}
	float mean=weighted_distance/max(1.-T,1e-5);
	vec3 air=exp(-mean*p.extinction.rgb);
	vec3 haze=p.extinction.w>0. ? texelFetch(distant_sky,ivec2(0),0).rgb : p.horizon.rgb;
	L=L*air+haze*(1.-air)*(1.-T);
	imageStore(cache_out,pixel,vec4(L,T));
}
#endif
