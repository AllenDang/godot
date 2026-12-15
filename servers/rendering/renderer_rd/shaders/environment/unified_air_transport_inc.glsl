#ifndef UNIFIED_AIR_TRANSPORT_INC_GLSL
#define UNIFIED_AIR_TRANSPORT_INC_GLSL

struct UnifiedAirTransportGPU {
	vec4 ap_extinction_ratio_and_start;
	vec4 hfog_phase_and_mip;
	vec4 froxel_params;
	vec4 cloud_shadow_params;
	vec4 cloud_shadow_origin_and_rect;
};

struct AirSegment {
	vec3 inscatter;
	vec3 transmittance;
};

AirSegment air_identity() {
	return AirSegment(vec3(0.0), vec3(1.0));
}

AirSegment air_from_fog(const vec4 fog) {
	return AirSegment(fog.rgb, vec3(fog.a));
}

AirSegment air_compose(const AirSegment near_air, const AirSegment far_air) {
	return AirSegment(near_air.inscatter + near_air.transmittance * far_air.inscatter,
			near_air.transmittance * far_air.transmittance);
}

// params = mode, far boundary, reciprocal log span, number of slices.
// Each texel stores the integral through the END of its logarithmic cell.
vec3 near_volume_coord(const vec2 uv, const float d, const vec4 params) {
	float w = log2(max(0.5, d) * 2.0) * params.z;
	return vec3(uv, (clamp(w * params.w - 1.0, 0.0, params.w - 1.0) + 0.5) / params.w);
}
AirSegment near_reconstruct(const vec4 integrated, const float tau, const float max_opacity) {
	float t = max(1.0 - max_opacity, exp(-tau * integrated.a));
	return AirSegment(integrated.rgb * (1.0 - t), vec3(t));
}

vec3 ap_sample_coord(const vec2 uv, const float distance_m, const float start_m, const ivec3 ap_dim) {
	float last = float(ap_dim.z - 1);
	vec2 edge = 0.5 / vec2(ap_dim.xy);
	float span = 96000.0 - start_m;
	float depth = clamp(distance_m - start_m, 0.0, span);
	float slice = min(floor(sqrt(depth / span) * last), last - 1.0);
	float d0 = span * (slice / last) * (slice / last);
	float d1 = span * ((slice + 1.0) / last) * ((slice + 1.0) / last);
	float w = clamp((depth - d0) / (d1 - d0), 0.0, 1.0);
	return vec3(clamp(uv, edge, 1.0 - edge), (0.5 + slice + w) / float(ap_dim.z));
}

AirSegment eval_chromatic_ap(const vec4 raw, const vec3 k) {
	float log_tg = log2(max(raw.a, 1e-6));
	vec2 rb = exp2(k.rb * log_tg);
	return AirSegment(raw.rgb, clamp(vec3(rb.x, raw.a, rb.y), vec3(0.0), vec3(1.0)));
}

// Intersections retain the world-distance ray parameter after the affine transform.
vec2 lfv_interval(const vec3 o, const vec3 d, const float dist, const bool box) {
	if (box) {
		bvec3 zero = equal(d, vec3(0.0));
		if ((zero.x && abs(o.x) > 1.0) || (zero.y && abs(o.y) > 1.0) || (zero.z && abs(o.z) > 1.0)) {
			return vec2(0.0);
		}
		vec3 safe_d = mix(d, vec3(1.0), zero);
		vec3 inv_d = 1.0 / safe_d;
		vec3 t_a = (-1.0 - o) * inv_d;
		vec3 t_b = (1.0 - o) * inv_d;
		vec3 t_lo = mix(min(t_a, t_b), vec3(0.0), zero);
		vec3 t_hi = mix(max(t_a, t_b), vec3(dist), zero);
		float enter_t = max(0.0, max(t_lo.x, max(t_lo.y, t_lo.z)));
		float exit_t = min(dist, min(t_hi.x, min(t_hi.y, t_hi.z)));
		return vec2(enter_t, exit_t);
	}
	float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 1.0;
	float disc = b * b - a * c;
	if (disc <= 0.0 || a == 0.0) return vec2(0.0);
	float root = sqrt(disc);
	float inv_a = 1.0 / a;
	return vec2(max((-b - root) * inv_a, 0.0), min((-b + root) * inv_a, dist));
}

float height_fog_roughness(const float base, const float start_m, const float distance_m, const bool infinite_ray) {
	float far_roughness = min(base, 0.05);
	return infinite_ray ? far_roughness : mix(max(base, 0.75), far_roughness,
			smoothstep(start_m, start_m + 600.0, distance_m));
}

float fog_hg(const float cosine, const float g) {
	float d = 1.0 + g * g - 2.0 * g * clamp(cosine, -1.0, 1.0);
	float r = inversesqrt(max(d, 1e-6));
	return (1.0 - g * g) * (r * r * r);
}

float fog_dual_hg(const float cosine, const float forward_g) {
	float c = clamp(cosine, -1.0, 1.0);
	float df = 1.0 + forward_g * forward_g - 2.0 * forward_g * c;
	float rf = inversesqrt(max(df, 1e-6));
	float db = 1.0625 + 0.5 * c;
	float rb = inversesqrt(max(db, 1e-6));
	return (0.86 * (1.0 - forward_g * forward_g) * (rf * rf * rf) + (0.14 * 0.9375) * (rb * rb * rb)) * (1.0 / (4.0 * 3.141592653589793));
}
#endif
