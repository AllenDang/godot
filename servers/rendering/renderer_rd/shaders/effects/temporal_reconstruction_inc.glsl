layout(set = 0, binding = 0, std140) uniform ReconstructionUniforms {
	mat4 reprojection, inverse_projection, previous_inverse_projection, camera;
	vec2 target_size, inv_target_size, jitter, previous_jitter;
	uint reset, multiview, static_motion, has_normals;
	float sharpness, orthogonal;
	vec2 inv_internal_size;
	vec2 render_size, prev_render_size;
}
params;

float finite_value(float v) {
	return isnan(v) || isinf(v) ? 0.0 : v;
}

vec3 finite_hdr(vec3 c) {
	return clamp(mix(c, vec3(0.0), isnan(c)), vec3(0.0), vec3(65000.0));
}

vec3 ycocg(vec3 c) {
	return vec3(dot(c, vec3(0.25, 0.5, 0.25)), (c.r - c.b) * 0.5, (-c.r + 2.0 * c.g - c.b) * 0.25);
}

vec3 rgb(vec3 c) {
	return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

bool inside(vec2 uv) {
	return all(greaterThanEqual(uv, vec2(0))) && all(lessThanEqual(uv, vec2(1)));
}

// Intersection of the segment from mu to history with the symmetric variance box.
vec3 clip_aabb_ycocg(vec3 mu, vec3 extent, vec3 history, out float clip_amount) {
	vec3 ray = history - mu;
	vec3 ratio = abs(ray) / max(extent, vec3(1e-5));
	float t = 1.0 / max(1.0, max(max(ratio.x, ratio.y), ratio.z));
	clip_amount = 1.0 - t;
	return mu + ray * t;
}

#ifdef HALF_INC_H
hvec3 finite_hdr_h(hvec3 c) {
	return clamp(mix(c, hvec3(0.0), isnan(c)), hvec3(0.0), hvec3(65000.0));
}

hvec3 ycocg_h(hvec3 c) {
	// Overflow-safe FP16 YCoCg (never forms 2.0 * c.g which could overflow half at 65000).
	half rb = (c.r + c.b) * half(0.25);
	half g_half = c.g * half(0.5);
	return hvec3(rb + g_half, (c.r - c.b) * half(0.5), g_half - rb);
}

hvec3 to_perceptual_h(hvec3 y) {
	return y * (half(1.0) / (half(1.0) + max(y.x, half(0.0))));
}

hvec3 clip_aabb_ycocg_h(hvec3 mu, hvec3 extent, hvec3 history, out half clip_amount) {
	hvec3 ray = history - mu;
	hvec3 ratio = abs(ray) / max(extent, hvec3(1e-4));
	half t = half(1.0) / max(half(1.0), max(max(ratio.x, ratio.y), ratio.z));
	clip_amount = half(1.0) - t;
	return mu + ray * t;
}
#endif

#ifdef TEMPORAL_INPUT
layout(set = 0, binding = 1) uniform sampler2D color;
layout(set = 0, binding = 2) uniform sampler2D depth;
layout(set = 0, binding = 3) uniform sampler2D velocity;
layout(set = 0, binding = 4) uniform sampler2D reactive;
#ifdef TSR
layout(set = 0, binding = 5) uniform sampler2D normal_roughness;
#endif

#ifdef ASR_PREPARE
// Row-major neighborhood. At an integer gather coordinate, w,z are the
// preceding row and x,y the current row. Clamp to the active DRS extent.
struct DepthRows {
	vec3 top;
	vec3 mid;
	vec3 bottom;
};

DepthRows gather_depth_rows(ivec2 p, ivec2 next) {
	vec2 inv_tex = params.inv_internal_size;
	vec4 a = textureGather(depth, vec2(p) * inv_tex, 0);
	vec4 b = textureGather(depth, vec2(next.x, p.y) * inv_tex, 0);
	vec4 c = textureGather(depth, vec2(p.x, next.y) * inv_tex, 0);
	return DepthRows(vec3(a.wz, b.z), vec3(a.xy, b.y), vec3(c.xy, texelFetch(depth, next, 0).r));
}

void closest_depth(DepthRows d, ivec3 cx, ivec3 cy, out ivec2 closest, out float z) {
	z = finite_value(d.mid.y);
	closest = ivec2(cx.y, cy.y);
	vec3 peaks = max(max(d.top, d.bottom), d.mid);
	float z_max = max(max(peaks.x, peaks.y), peaks.z);
	// Center wins equal depths, then the first maximum in raster order.
	if (z_max > z) {
		z = z_max;
		if (d.top.x == z) {
			closest = ivec2(cx.x, cy.x);
		} else if (d.top.y == z) {
			closest = ivec2(cx.y, cy.x);
		} else if (d.top.z == z) {
			closest = ivec2(cx.z, cy.x);
		} else if (d.mid.x == z) {
			closest = ivec2(cx.x, cy.y);
		} else if (d.mid.z == z) {
			closest = ivec2(cx.z, cy.y);
		} else if (d.bottom.x == z) {
			closest = ivec2(cx.x, cy.z);
		} else if (d.bottom.y == z) {
			closest = ivec2(cx.y, cy.z);
		} else {
			closest = ivec2(cx.z, cy.z);
		}
	}
}
#endif

struct Geometry {
	vec2 motion;
	float linear_z;
	float expected_z;
	float guard;
	float roughness;
};

Geometry geometry_at(ivec2 p) {
	ivec2 size = ivec2(params.render_size);
	ivec2 closest = clamp(p, ivec2(0), size - 1);
	float z = finite_value(texelFetch(depth, closest, 0).r);
	// Reverse Z. Dilate the foreground vector across the silhouette.
	for (int i = 0; i < 9; ++i) {
		ivec2 tap = clamp(p + ivec2(i % 3 - 1, i / 3 - 1), ivec2(0), size - 1);
		float d = finite_value(texelFetch(depth, tap, 0).r);
		if (d > z) {
			z = d;
			closest = tap;
		}
	}
	vec2 uv = (vec2(closest) + 0.5 + params.jitter) / vec2(size);
	vec4 clip = vec4(2.0 * uv - 1.0, z, 1.0);
	vec4 view = params.inverse_projection * clip;
	vec4 prev = params.reprojection * clip;
	float old_vz = dot(vec4(params.previous_inverse_projection[0].z, params.previous_inverse_projection[1].z, params.previous_inverse_projection[2].z, params.previous_inverse_projection[3].z), prev);
	float old_vw = dot(vec4(params.previous_inverse_projection[0].w, params.previous_inverse_projection[1].w, params.previous_inverse_projection[2].w, params.previous_inverse_projection[3].w), prev);
	Geometry g;
	g.linear_z = clamp(finite_value(-view.z / max(view.w, 1e-8)), 0.0, 65000.0);
	g.expected_z = prev.w > 0.0 ? clamp(finite_value(-old_vz / max(old_vw, 1e-8)), 0.0, 65000.0) : -1.0;
	vec2 v = texelFetch(velocity, closest, 0).rg;
	if (params.static_motion != 0u || all(equal(v, vec2(-1))) || any(isnan(v)) || any(isinf(v))) {
		v = prev.xy / max(prev.w, 1e-8) * 0.5 + 0.5 - uv;
	} else if (params.multiview != 0u) {
		v *= vec2(-0.5, 0.5);
	}
	g.motion = clamp(vec2(finite_value(v.x), finite_value(v.y)), vec2(-2.0), vec2(2.0));
	g.roughness = 0.5;
	g.guard = 1.0;
#ifdef TSR
	if ((params.has_normals & 1u) != 0u) {
		vec4 nr = texelFetch(normal_roughness, closest, 0);
		if (nr.a > 0.0) {
			vec2 f = nr.xy * 2.0 - 1.0;
			vec3 n = vec3(f, 1.0 - abs(f.x) - abs(f.y));
			n.xy -= sign(n.xy) * max(-n.z, 0.0);
			vec3 dir = params.orthogonal > 0.0 ? vec3(0, 0, -1) : view.xyz;
			dir = mat3(params.camera) * dir;
			g.guard = clamp(abs(dot(normalize(n), dir / max(length(dir), 1e-7))), 0.0, 1.0);
			g.roughness = nr.b;
		}
	}
#endif
	return g;
}
#endif

#ifdef TEMPORAL_HISTORY
layout(set = 0, binding = 7) uniform sampler2D u_history;
vec4 sample_history_catmull_rom_5_rgba(highp vec2 uv);
vec3 sample_history_catmull_rom_5(highp vec2 uv);
#ifdef HALF_INC_H
hvec4 sample_history_catmull_rom_5_rgba_h(highp vec2 uv);
#endif
layout(set = 0, binding = 8) uniform sampler2D pre_exposure;

// Filter and clip in a bounded domain. Persistent history stays linear HDR.
vec3 to_perceptual(vec3 y) {
	return y / (1.0 + max(y.x, 0.0));
}

vec3 from_perceptual(vec3 p) {
	return p / max(1.0 - p.x, 1e-4);
}

bool central_tap(ivec2 tap, ivec2 base) {
	return all(greaterThanEqual(tap, base)) && all(lessThanEqual(tap, base + 1));
}

// Only RGB uses negative lobes. The effective sample count stays bilinear.
vec4 accumulate_history(vec2 uv, vec3 current, vec3 mu, vec3 extent, float confidence, float alpha_min, float proximity) {
	if (confidence <= 0.0 || !inside(uv) || params.reset != 0u) {
		return vec4(finite_hdr(rgb(from_perceptual(current))), 1.0);
	}
	vec2 exposure = texelFetch(pre_exposure, ivec2(0), 0).rg;
	vec4 history_rgba = sample_history_catmull_rom_5_rgba(uv);
	vec3 linear_history = history_rgba.rgb * (exposure.x / max(exposure.y, 1e-6));
	vec3 history = to_perceptual(ycocg(finite_hdr(linear_history)));
	float prev_n = clamp(finite_value(history_rgba.a), 0.0, 24.0);
	float clip_amount;
	vec3 clipped = clip_aabb_ycocg(mu, extent, history, clip_amount);
	float valid = prev_n * confidence * exp2((-2.0 * 1.44269504089) * clip_amount);
	float count = min(valid + 1.0, 24.0);
	float alpha = count <= 1.5 ? 1.0 : max(1.0 / count, alpha_min) * proximity;
	return vec4(finite_hdr(rgb(from_perceptual(mix(clipped, current, alpha)))), count);
}

#ifdef HALF_INC_H
vec4 accumulate_history_h(highp vec2 uv, hvec3 current, hvec3 mu, hvec3 extent, half confidence, half alpha_min, half proximity) {
	if (confidence <= half(0.0) || !inside(uv) || params.reset != 0u) {
		return vec4(finite_hdr(rgb(from_perceptual(vec3(current)))), 1.0);
	}
	vec2 exposure = texelFetch(pre_exposure, ivec2(0), 0).rg;
	half exp_ratio = half(clamp(exposure.x / max(exposure.y, 1e-6), 0.0, 65000.0));
#ifdef TSR_ZERO_MOTION
	// History is always target-sized, even across DRS changes. At a texel center
	// Catmull-Rom has unit center weight and zero side weights. Keep alpha intact.
#ifdef TSR_COMPUTE
	hvec4 history_rgba = hvec4(texelFetch(u_history, ivec2(gl_GlobalInvocationID.xy), 0));
#else
	hvec4 history_rgba = hvec4(texelFetch(u_history, ivec2(gl_FragCoord.xy), 0));
#endif
	history_rgba.rgb = max(history_rgba.rgb, hvec3(0.0));
#else
	hvec4 history_rgba = sample_history_catmull_rom_5_rgba_h(uv);
#endif
	hvec3 linear_history = finite_hdr_h(history_rgba.rgb * exp_ratio);
	hvec3 history = to_perceptual_h(ycocg_h(linear_history));
	half prev_n = clamp(isnan(history_rgba.a) ? half(0.0) : history_rgba.a, half(0.0), half(24.0));
	half clip_amount;
	hvec3 clipped = clip_aabb_ycocg_h(mu, extent, history, clip_amount);
	half valid = prev_n * confidence * exp2(half(-2.0 * 1.44269504089) * clip_amount);
	half count = min(valid + half(1.0), half(24.0));
	half alpha = count <= half(1.5) ? half(1.0) : max(half(1.0) / count, alpha_min) * proximity;
	// Keep final inverse perceptual transform in FP32 to preserve HDR precision above L > 100.
	return vec4(finite_hdr(rgb(from_perceptual(vec3(mix(clipped, current, alpha))))), float(count));
}
#endif
#endif
