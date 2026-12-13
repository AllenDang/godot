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

AirSegment air_from_fog(vec4 fog) {
	return AirSegment(fog.rgb, vec3(fog.a));
}

AirSegment air_compose(AirSegment near_air, AirSegment far_air) {
	return AirSegment(near_air.inscatter + near_air.transmittance * far_air.inscatter,
			near_air.transmittance * far_air.transmittance);
}

vec3 near_volume_coord(vec2 uv, float d) {
	float w = clamp(log2(max(0.5, d) / 0.5) / 7.5849625, 0.0, 1.0);
	return vec3(uv, (clamp(w * 24.0 - 1.0, 0.0, 23.0) + 0.5) / 24.0);
}
AirSegment near_reconstruct(vec4 integrated, float analytic_t, float max_opacity, float d) {
	// Before the first stored boundary the optical-depth modulation converges to one at the eye.
	float tau_ratio = mix(1.0, clamp(integrated.a, 0.65, 1.35), clamp(d / 0.622455, 0.0, 1.0));
	float t = analytic_t >= 1.0 - 1e-6 ? 1.0 : clamp(exp2(log2(max(analytic_t, 1e-6)) * tau_ratio), 1.0 - max_opacity, 1.0);
	return AirSegment(integrated.rgb * (1.0 - t), vec3(t));
}

vec3 ap_sample_coord(vec2 uv, float distance_m, float start_m, ivec3 ap_dim) {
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

AirSegment eval_chromatic_ap(vec4 raw, vec3 k) {
	float log_tg = log2(max(raw.a, 1e-6));
	vec2 rb = exp2(k.rb * log_tg);
	return AirSegment(raw.rgb, clamp(vec3(rb.x, raw.a, rb.y), vec3(0.0), vec3(1.0)));
}

// Intersections retain the world-distance ray parameter after the affine transform.
vec2 lfv_interval(vec3 o, vec3 d, float dist, bool box) {
	vec2 t = vec2(0.0, dist);
	if (box) {
		for (int i = 0; i < 3; ++i) {
			if (d[i] == 0.0) {
				if (abs(o[i]) > 1.0) return vec2(0);
			} else {
				vec2 face = (vec2(-1,1) - o[i]) / d[i];
				t = vec2(max(t.x,min(face.x,face.y)), min(t.y,max(face.x,face.y)));
			}
		}
	} else {
		float a = dot(d,d), b = dot(o,d), c = dot(o,o)-1.0;
		float disc = b*b - a*c;
		if (disc <= 0.0 || a == 0.0) return vec2(0);
		float root = sqrt(disc);
		t = vec2(max((-b-root)/a,0.0), min((-b+root)/a,dist));
	}
	return t;
}

float height_fog_roughness(float base, float start_m, float distance_m, bool infinite_ray) {
	float far_roughness = min(base, 0.05);
	return infinite_ray ? far_roughness : mix(max(base, 0.75), far_roughness,
			smoothstep(start_m, start_m + 600.0, distance_m));
}

float fog_hg(float cosine, float g) {
	float d = 1.0 + g * g - 2.0 * g * clamp(cosine, -1.0, 1.0);
	return (1.0 - g * g) * inversesqrt(d) / d;
}

float fog_dual_hg(float cosine, float forward_g) {
	return (0.86 * fog_hg(cosine, forward_g) + 0.14 * fog_hg(cosine, -0.25)) * (1.0 / (4.0 * 3.141592653589793));
}
#endif
