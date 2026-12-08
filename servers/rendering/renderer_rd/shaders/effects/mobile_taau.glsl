#[vertex]
#version 450
#VERSION_DEFINES
layout(location=0) out vec2 uv;
void main() {
	uv=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2);
	gl_Position=vec4(2.0*uv-1.0,0,1);
}
#[fragment]
#version 450
#VERSION_DEFINES
layout(location=0) in vec2 uv;
layout(push_constant,std430) uniform Params {
	mat4 reprojection;
	vec2 target_size, inv_target_size, jitter;
	float near_z, far_z;
	uint reset, ortho;
	vec2 previous_jitter;
	uint multiview, static_motion;
} params;
vec3 ycocg(vec3 c) { return vec3(dot(c,vec3(.25,.5,.25)),(c.r-c.b)*.5,(-c.r+2.0*c.g-c.b)*.25); }
vec3 rgb(vec3 c) { return vec3(c.x+c.y-c.z,c.x+c.z,c.x-c.y-c.z); }
vec3 finite_hdr(vec3 c) {
	return clamp(mix(c, vec3(0.0), isnan(c)), vec3(0.0), vec3(65000.0));
}
#ifdef RESTORE_EXPOSURE
layout(set=0,binding=0) uniform sampler2D radiance;
layout(set=0,binding=3) uniform sampler2D shading_exposure;
layout(location=0) out vec4 resolved;
void main() {
	resolved = texelFetch(radiance, ivec2(uv * params.target_size), 0);
	resolved.rgb = finite_hdr(resolved.rgb * texelFetch(shading_exposure, ivec2(0), 0).r);
}
#elif defined(CONVERT)
layout(set=0,binding=1) uniform sampler2D depth;
layout(set=0,binding=2) uniform sampler2D velocity;
layout(location=0) out vec4 motion;
layout(set=0,binding=0) uniform sampler2D color;
#ifdef NATIVE_CONVERT
layout(set=0,binding=3) uniform sampler2D shading_exposure;
layout(location=1) out vec4 radiance;
#else
layout(set=0,binding=3) uniform sampler2D old_depth;
layout(location=1) out vec4 mean_color;
layout(location=2) out vec4 sigma_color;
#ifdef SAVE_DEPTH
layout(location=3) out float saved_depth;
#endif
float linear_z(float z) {
	float n=params.near_z,f=params.far_z;
	return params.ortho!=0u ? mix(f,n,z) : n*f/(n+z*(f-n));
}
#endif
void main() {
	ivec2 p=ivec2(gl_FragCoord.xy), size=textureSize(depth,0);
	ivec2 closest=p;
	float nearest_z=texelFetch(depth,p,0).r;
#ifdef SAVE_DEPTH
	saved_depth=nearest_z;
#endif
	vec3 mean=vec3(0), m2=vec3(0);
	for(int i=0;i<9;i++) {
		ivec2 q=clamp(p+ivec2(i%3-1,i/3-1),ivec2(0),size-1);
		float z=texelFetch(depth,q,0).r;
		if(z>nearest_z) { nearest_z=z; closest=q; }
#ifndef NATIVE_CONVERT
		vec3 c=ycocg(finite_hdr(texelFetch(color,q,0).rgb));
		vec3 delta=c-mean;
		mean+=delta/float(i+1);
		m2+=delta*(c-mean);
#endif
	}
	vec2 center=(vec2(closest)+.5)/vec2(size);
	vec2 unjittered = center-params.jitter/vec2(size);
	vec4 prev=params.reprojection*vec4(2.0*unjittered-1.0,nearest_z,1.0);
	vec3 ndc=prev.xyz/max(prev.w,1e-7);
	vec2 v=texelFetch(velocity,closest,0).rg;
	if(params.static_motion!=0u || all(equal(v,vec2(-1))) || any(isnan(v)) || any(isinf(v))) v=ndc.xy*.5+.5-unjittered;
	else if(params.multiview!=0u) v*=vec2(-.5,.5);
	motion=vec4(v,0,0);
#ifdef NATIVE_CONVERT
	float P = texelFetch(shading_exposure, ivec2(0), 0).r;
	radiance = texelFetch(color, p, 0);
	radiance.rgb = finite_hdr(radiance.rgb / max(P, 1e-6));
#else
	vec2 old_uv=unjittered+v+params.previous_jitter;
	float expected=linear_z(clamp(ndc.z,0.0,1.0));
	float observed=linear_z(textureLod(old_depth,old_uv,0.0).r);
	bool inside=prev.w>0.0 && all(greaterThanEqual(old_uv,vec2(0))) && all(lessThanEqual(old_uv,vec2(1)));
	motion.z=float(params.reset==0u && inside && abs(expected-observed)<=max(.02,.025*expected));
	mean_color=vec4(mean,0);
	sigma_color=vec4(sqrt(max(m2/9.0,vec3(0))),0);
#endif
}
#else
layout(set=0,binding=0) uniform sampler2D color;
layout(set=0,binding=1) uniform sampler2D motion;
layout(set=0,binding=2) uniform sampler2D mean_tex;
layout(set=0,binding=3) uniform sampler2D sigma_tex;
layout(set=0,binding=4) uniform sampler2D u_history;
layout(set=0,binding=5) uniform sampler2D pre_exposure;
layout(set=0,binding=6) uniform sampler2D reactive;
layout(location=0) out vec4 resolved;
vec3 sample_history_catmull_rom_5(highp vec2 uv) {
	highp vec2 sample_pos = uv * params.target_size;
	highp vec2 tc1 = floor(sample_pos - 0.5) + 0.5;
	highp vec2 f = sample_pos - tc1;
	if (abs(f.x) < 1e-4 && abs(f.y) < 1e-4) {
		return max(textureLod(u_history, uv, 0.0).rgb, vec3(0.0));
	}
	if (abs(f.y) < 1e-4) {
		highp float fx = f.x;
		highp float fx2 = fx * fx;
		highp float w0x = fx * (-0.5 * fx2 + fx - 0.5);
		highp float w2x = fx * (-1.5 * fx2 + 2.0 * fx + 0.5);
		highp float w3x = fx2 * (0.5 * fx - 0.5);
		highp float w12x = 1.0 + fx * (0.5 - 0.5 * fx);
		highp float tc0x = (tc1.x - 1.0) * params.inv_target_size.x;
		highp float tc3x = (tc1.x + 2.0) * params.inv_target_size.x;
		highp float tc12x = (tc1.x + w2x / max(w12x, 1e-5)) * params.inv_target_size.x;
		vec3 accum =
				textureLod(u_history, vec2(tc12x, uv.y), 0.0).rgb * w12x +
				textureLod(u_history, vec2(tc0x, uv.y), 0.0).rgb * w0x +
				textureLod(u_history, vec2(tc3x, uv.y), 0.0).rgb * w3x;
		return max(accum, vec3(0.0));
	}
	if (abs(f.x) < 1e-4) {
		highp float fy = f.y;
		highp float fy2 = fy * fy;
		highp float w0y = fy * (-0.5 * fy2 + fy - 0.5);
		highp float w2y = fy * (-1.5 * fy2 + 2.0 * fy + 0.5);
		highp float w3y = fy2 * (0.5 * fy - 0.5);
		highp float w12y = 1.0 + fy * (0.5 - 0.5 * fy);
		highp float tc0y = (tc1.y - 1.0) * params.inv_target_size.y;
		highp float tc3y = (tc1.y + 2.0) * params.inv_target_size.y;
		highp float tc12y = (tc1.y + w2y / max(w12y, 1e-5)) * params.inv_target_size.y;
		vec3 accum =
				textureLod(u_history, vec2(uv.x, tc12y), 0.0).rgb * w12y +
				textureLod(u_history, vec2(uv.x, tc0y), 0.0).rgb * w0y +
				textureLod(u_history, vec2(uv.x, tc3y), 0.0).rgb * w3y;
		return max(accum, vec3(0.0));
	}
	highp vec2 f2 = f * f;

	highp vec2 w0 = f * (-0.5 * f2 + f - 0.5);
	highp vec2 w2 = f * (-1.5 * f2 + 2.0 * f + 0.5);
	highp vec2 w3 = f2 * (0.5 * f - 0.5);
	highp vec2 w12 = 1.0 + f * (0.5 - 0.5 * f);

	highp vec2 tc0 = (tc1 - 1.0) * params.inv_target_size;
	highp vec2 tc3 = (tc1 + 2.0) * params.inv_target_size;
	highp vec2 tc12 = (tc1 + w2 / max(w12, vec2(1e-5))) * params.inv_target_size;

	float wc = w12.x * w12.y;
	float wl = w0.x * w12.y;
	float wr = w3.x * w12.y;
	float wt = w12.x * w0.y;
	float wb = w12.x * w3.y;
	float w_sum = w12.y + w12.x * (1.0 - w12.y);

	vec3 accum =
			textureLod(u_history, vec2(tc12.x, tc12.y), 0.0).rgb * wc +
			textureLod(u_history, vec2(tc0.x, tc12.y), 0.0).rgb * wl +
			textureLod(u_history, vec2(tc3.x, tc12.y), 0.0).rgb * wr +
			textureLod(u_history, vec2(tc12.x, tc0.y), 0.0).rgb * wt +
			textureLod(u_history, vec2(tc12.x, tc3.y), 0.0).rgb * wb;
	return max(accum / max(w_sum, 1e-5), vec3(0.0));
}


void main() {
	vec2 coord=uv+params.jitter/vec2(textureSize(color,0));
	resolved=textureLod(color,coord,0.0);
	resolved.rgb = finite_hdr(resolved.rgb);
	vec3 mv=textureLod(motion,coord,0.0).xyz;
	vec2 old_uv=uv+mv.xy;
	if(mv.z<.5 || any(lessThan(old_uv,vec2(0))) || any(greaterThan(old_uv,vec2(1)))) return;
	vec2 P=texelFetch(pre_exposure,ivec2(0),0).rg;
	vec3 history=ycocg(sample_history_catmull_rom_5(old_uv)*(P.x/P.y));
	vec3 mean=textureLod(mean_tex,coord,0.0).rgb,sigma=textureLod(sigma_tex,coord,0.0).rgb;
	float coverage=textureLod(reactive,coord,0.0).r;
	float stable=1.0-smoothstep(.25,1.5,length(mv.xy*params.target_size));
	float luma_consistency=1.0-smoothstep(1.0,2.5,abs(history.x-mean.x)/max(sigma.x,.01));
	float lock=stable*luma_consistency*smoothstep(.08,.35,sigma.x/max(mean.x,.01))*(1.0-coverage);
	history=clamp(history,mean-(1.25+.75*lock)*sigma,mean+(1.25+.75*lock)*sigma);
	resolved.rgb=mix(resolved.rgb,finite_hdr(rgb(history)),mix(.90,.98,lock)*(1.0-coverage));
}
#endif
