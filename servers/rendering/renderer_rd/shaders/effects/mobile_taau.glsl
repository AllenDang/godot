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
#if defined(TSR) || defined(PUBLISH)
#ifdef TSR
#define TEMPORAL_INPUT
#define TEMPORAL_HISTORY
#endif
#include "temporal_reconstruction_inc.glsl"
layout(location = 0) out vec4 resolved;
#ifdef TSR
layout(set = 0, binding = 6) uniform sampler2D prev_depth_vel;
layout(location = 1) out vec4 depth_vel;

// Sub-pixel thin-feature ridge detector (opposing 1D luminance gradient lock).
float thin_feature_lock(vec3 c_m, vec3 c_l, vec3 c_r, vec3 c_u, vec3 c_d) {
	float lm = c_m.x;
	float ridge_h = max(0.0, min(lm - c_l.x, lm - c_r.x)) + max(0.0, min(c_l.x - lm, c_r.x - lm));
	float ridge_v = max(0.0, min(lm - c_u.x, lm - c_d.x)) + max(0.0, min(c_u.x - lm, c_d.x - lm));
	return smoothstep(0.04, 0.18, max(ridge_h, ridge_v) / max(lm, 0.08));
}

float linear_depth_at(ivec2 tap, ivec2 size) {
	float z = finite_value(texelFetch(depth, tap, 0).r);
	vec2 tap_uv = (vec2(tap) + 0.5 + params.jitter) / vec2(size);
	vec4 view = params.inverse_projection * vec4(2.0 * tap_uv - 1.0, z, 1.0);
	return clamp(finite_value(-view.z / max(view.w, 1e-8)), 0.0, 65000.0);
}

vec3 unpack_oct_normal(vec2 f) {
	f = f * 2.0 - 1.0;
	vec3 n = vec3(f, 1.0 - abs(f.x) - abs(f.y));
	n.xy -= sign(n.xy) * max(-n.z, 0.0);
	return normalize(n);
}

void main() {
	ivec2 size = ivec2(params.render_size);
	vec2 q = uv * vec2(size) - params.jitter;
	ivec2 center = ivec2(floor(q));
	ivec2 base = ivec2(floor(q - 0.5));
	vec3 low = vec3(65000.0), high = -low;
	vec3 sum = vec3(0.0);
	float mass = 0.0;
	vec3 mu = vec3(0.0), m2 = vec3(0.0);
	float weight = 0.0;
	vec3 y_taps[9];
	for (int i = 0; i < 9; ++i) {
		ivec2 tap = center + ivec2(i % 3 - 1, i / 3 - 1);
		vec2 d = vec2(tap) + 0.5 - q;
		vec3 c = finite_hdr(texelFetch(color, clamp(tap, ivec2(0), size - 1), 0).rgb);
		vec3 y = to_perceptual(ycocg(c));
		y_taps[i] = y;
		float r2 = dot(d, d);
		// Karis specular-firefly weight suppresses sub-pixel highlight shimmer while staying neutral on uniform surfaces.
		float karis = 1.0 / (1.0 + 1.5 * max(y.x, 0.0));
		float sharp = exp(-4.5 * r2) * step(r2, 1.05 * 1.05) * karis;
		sum += sharp * y;
		mass += sharp;
		if (central_tap(tap, base)) {
			low = min(low, y);
			high = max(high, y);
		}
		// The wider kernel estimates variance only. Perceptual compression
		// already accounts for luminance in both current and history.
		float w = exp(-2.29 * r2) * step(r2, 1.5 * 1.5);
		vec3 delta = y - mu;
		weight += w;
		mu += delta * (w / max(weight, 1e-12));
		m2 += w * delta * (y - mu);
	}
	vec3 current = clamp(sum / max(mass, 1e-12), low, high);
	vec3 sigma = sqrt(max(m2 / max(weight, 1e-12), vec3(0.0)));
	Geometry g = geometry_at(center);
	depth_vel = vec4(g.linear_z, g.motion, mu.x);
	vec2 old_uv = uv + g.motion;
	vec2 reactive_uv = clamp(q, vec2(0.5), vec2(size) - 0.5) / vec2(textureSize(reactive, 0));
	vec2 rm_raw = textureLod(reactive, reactive_uv, 0.0).rg;
	float coverage = clamp(finite_value(rm_raw.r), 0.0, 1.0);
	float shading_change = clamp(finite_value(rm_raw.g), 0.0, 1.0);
	float mat_thin = 0.0;
	if (params.has_normals != 0u) {
		ivec2 c_ip = clamp(center, ivec2(0), size - 1);
		vec4 nr_c = texelFetch(normal_roughness, c_ip, 0);
		if (nr_c.a > 0.0) {
			mat_thin = (nr_c.a > 0.25 && nr_c.a < 0.75) ? 1.0 : 0.0;
			vec3 n_c = unpack_oct_normal(nr_c.xy);
			vec4 nr_r = texelFetch(normal_roughness, clamp(c_ip + ivec2(1, 0), ivec2(0), size - 1), 0);
			vec4 nr_d = texelFetch(normal_roughness, clamp(c_ip + ivec2(0, 1), ivec2(0), size - 1), 0);
			float curv = 0.0;
			if (nr_r.a > 0.0) {
				curv += length(n_c - unpack_oct_normal(nr_r.xy));
			}
			if (nr_d.a > 0.0) {
				curv += length(n_c - unpack_oct_normal(nr_d.xy));
			}
			float gloss = 1.0 - clamp(nr_c.b, 0.0, 1.0);
			float fresnel = pow(1.0 - clamp(g.guard, 0.0, 1.0), 4.0);
			float opaque_sc = gloss * gloss * clamp(4.0 * curv + fresnel, 0.0, 1.0);
			shading_change = max(shading_change, opaque_sc);
		}
	}
	float confidence = 0.0;
	if (params.reset == 0u && inside(old_uv) && g.expected_z >= 0.0 && coverage <= 0.85) {
		vec3 old = textureLod(prev_depth_vel, old_uv, 0.0).xyz;
		float error = abs(g.expected_z - old.x) / max(g.expected_z, 0.01);
		float divergence = length((g.motion - old.yz) * params.target_size);
		if (error <= 0.035 + 0.08 * (1.0 - g.guard) + 0.04 * mat_thin && divergence <= 2.5) {
			confidence = (1.0 - 0.85 * coverage) * (1.0 - 0.55 * shading_change);
		}
	}
	// 3x3 Bilateral depth-aware spatial inpainting on moving geometric disocclusion (removes 1-frame stair-stepping).
	// Anchor depth to the undilated center texel so background pixels near silhouettes never bleed foreground color.
	float speed = length(g.motion * params.target_size);
	if (confidence < 0.05 && coverage <= 0.5 && speed > 0.25) {
		float center_z = linear_depth_at(clamp(center, ivec2(0), size - 1), size);
		vec3 inpaint_sum = vec3(0.0);
		float inpaint_w = 0.0;
		for (int i = 0; i < 9; ++i) {
			ivec2 tap = clamp(center + ivec2(i % 3 - 1, i / 3 - 1), ivec2(0), size - 1);
			float dz = abs(linear_depth_at(tap, size) - center_z) / max(center_z, 0.05);
			vec2 td = vec2(tap) + 0.5 - q;
			float w = exp(-2.0 * dot(td, td)) * step(dz, 0.05);
			inpaint_sum += y_taps[i] * w;
			inpaint_w += w;
		}
		if (inpaint_w > 1e-4) {
			current = inpaint_sum / inpaint_w;
		}
	}
	float thin_lock = max(thin_feature_lock(y_taps[4], y_taps[3], y_taps[5], y_taps[1], y_taps[7]), mat_thin);
	float gamma = mix(1.35, 0.85, smoothstep(0.0, 1.5, speed)) +
			0.45 * pow(1.0 - g.roughness, 2.0) * step(speed, 0.5) +
			0.35 * thin_lock * (1.0 - coverage) * step(speed, 1.25);
	gamma *= mix(1.0, 0.72, shading_change);
	float d_min = clamp(length(floor(q) + 0.5 - q), 0.0, 0.75);
	float proximity = mix(0.25, 1.0, exp(-3.5 * d_min * d_min));
	float alpha_min = mix(0.04, 0.02, thin_lock * (1.0 - coverage) * step(speed, 0.75));
	resolved = accumulate_history(old_uv, current, mu, gamma * sigma, confidence, alpha_min, proximity);
}
#else
layout(set = 0, binding = 1) uniform sampler2D history_color;
layout(set = 0, binding = 2) uniform sampler2D scene_color;
#ifdef DIAPHRAGM
layout(set = 0, binding = 3) uniform sampler2D full_coc;
#endif

vec3 load_color(ivec2 p) {
	return finite_hdr(texelFetch(history_color, clamp(p, ivec2(0), textureSize(history_color, 0) - 1), 0).rgb);
}

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	vec2 q_px = clamp(uv * params.render_size - params.jitter, vec2(0.5), params.render_size - 0.5);
	vec2 q = q_px / vec2(textureSize(scene_color, 0));
	vec3 c = load_color(p);
	resolved = vec4(c, clamp(finite_value(textureLod(scene_color, q, 0.0).a), 0.0, 1.0));
	float sharpness = params.sharpness;
#ifdef DIAPHRAGM
	// Do not sharpen a resolved aperture back into the temporal sample pattern.
	float bokeh_confidence = smoothstep(0.5, 4.0, abs(textureLod(full_coc, q, 0.0).r));
	sharpness *= 1.0 - bokeh_confidence;
#endif
	if (sharpness <= 0.0) {
		return;
	}
	vec3 b = load_color(p + ivec2(0, -1)), d = load_color(p + ivec2(-1, 0));
	vec3 f = load_color(p + ivec2(1, 0)), h = load_color(p + ivec2(0, 1));
	vec3 lo = min(min(b, d), min(f, h)), hi = max(max(b, d), max(f, h));
	vec3 mn = min(lo, c), mx = max(hi, c);
	for (int i = 0; i < 4; ++i) {
		vec3 corner = load_color(p + ivec2((i % 2) * 2 - 1, (i / 2) * 2 - 1));
		mn = min(mn, corner);
		mx = max(mx, corner);
	}
	// RCAS cross lobes, with a local white level for pre-exposed HDR.
	vec3 white = max(vec3(1.0), mx * 1.25);
	vec3 hit_min = min(lo, c) / max(4.0 * hi, vec3(1e-6));
	vec3 hit_max = (white - max(hi, c)) / max(4.0 * (white - lo), vec3(1e-6));
	vec3 safe_lobe = -min(hit_min, hit_max);
	float lobe = clamp(max(max(safe_lobe.r, safe_lobe.g), safe_lobe.b), -0.1875, 0.0) * sharpness;
	resolved.rgb = clamp(finite_hdr((c + lobe * (b + d + f + h)) / (1.0 + 4.0 * lobe)), mn, mx);
}
#endif
#else
layout(push_constant,std430) uniform Params {
	mat4 reprojection;
	vec2 target_size, inv_target_size, jitter;
	float near_z, far_z;
	uint reset, ortho;
	vec2 previous_jitter;
	uint multiview, static_motion;
	uint render_size_packed, prev_render_size_packed;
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
layout(set=0,binding=4) uniform sampler2D reactive_in;
layout(location=1) out vec4 radiance;
layout(location=2) out float reactive_out;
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
	ivec2 p=ivec2(gl_FragCoord.xy);
	ivec2 size=ivec2(params.render_size_packed & 0xffffu, params.render_size_packed >> 16u);
	ivec2 closest=clamp(p,ivec2(0),size-1);
	float nearest_z=texelFetch(depth,closest,0).r;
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
	vec2 rm = texelFetch(reactive_in, p, 0).rg;
	reactive_out = clamp(max(rm.r, rm.g * 0.65), 0.0, 1.0);
#else
	vec2 old_uv=unjittered+v+params.previous_jitter;
	float expected=linear_z(clamp(ndc.z,0.0,1.0));
	vec2 prev_rsize=vec2(params.prev_render_size_packed & 0xffffu, params.prev_render_size_packed >> 16u);
	vec2 old_depth_uv=clamp(old_uv*prev_rsize,vec2(0.5),prev_rsize-0.5)/vec2(textureSize(old_depth,0));
	float observed=linear_z(textureLod(old_depth,old_depth_uv,0.0).r);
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
#endif
#endif

#if !defined(CONVERT) && !defined(RESTORE_EXPOSURE) && !defined(PUBLISH)
#include "temporal_catmull_rom_inc.glsl"
#ifndef TSR
void main() {
	vec2 rsize=vec2(params.render_size_packed & 0xffffu, params.render_size_packed >> 16u);
	vec2 coord=clamp(uv*rsize+params.jitter,vec2(0.5),rsize-0.5)/vec2(textureSize(color,0));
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
#endif
