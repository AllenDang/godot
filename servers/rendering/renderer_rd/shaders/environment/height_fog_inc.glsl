#ifndef HEIGHT_FOG_INC_GLSL
#define HEIGHT_FOG_INC_GLSL

#include "unified_air_transport_inc.glsl"

// Canonical linear radiance. CPU transport is RendererEnvironmentStorage::HeightFogData.
struct HeightFogData {
	vec4 density;
	vec4 control;
	vec4 source;
	vec4 options;
	vec4 direction0;
	vec4 color0;
	vec4 direction1;
	vec4 color1;
	vec4 secondary;
};

float height_fog_log_phi(const float x) {
	if (x < 0.001) {
		return log(1.0 - x * 0.5 + x * x / 6.0 - x * x * x / 24.0);
	}
	return x > 50.0 ? -log(min(x, 1e30)) : log((1.0 - exp(-x)) / x);
}

// Use the denser endpoint and a positive phi argument; this avoids cancellation
// of two overflowing exponentials on long downward rays.
float height_fog_log_tau(const HeightFogData fog, const vec3 origin, const vec3 ray, const float distance_to_surface, const bool infinite_ray) {
	float beta = fog.density.x;
	float falloff = fog.density.y;
	float start = fog.density.w;
	if (beta <= 0.0 || (!infinite_ray && distance_to_surface <= start)) {
		return -1e30;
	}
	if (falloff <= 0.0) {
		return infinite_ray ? 1e30 : log(beta) + log(distance_to_surface - start);
	}
	float start_height = origin.y + ray.y * start;
	float log_density = log(beta);
	float log_tau;
	if (infinite_ray) {
		if (falloff <= 0.0 || ray.y <= 0.0) {
			return 1e30;
		}
		log_tau = log_density - clamp(falloff * (start_height - fog.density.z), -1e30, 1e30) - log(falloff) - log(ray.y);
	} else {
		float remaining = distance_to_surface - start;
		float end_height = origin.y + ray.y * distance_to_surface;
		float dense_height = min(start_height, end_height);
		float x = min(falloff * abs(ray.y) * remaining, 1e30);
		log_tau = log_density - clamp(falloff * (dense_height - fog.density.z), -1e30, 1e30) + log(remaining) + height_fog_log_phi(x);
	}
	return log_tau;
}

// Direct optical-depth evaluation avoiding log/exp roundtrips in the normal FP32 range.
// Falls back to log-domain evaluation for infinite rays or extreme exponents.
bool height_fog_layer_tau(const HeightFogData fog, const vec3 origin, const vec3 ray, const float distance_to_surface, const bool infinite_ray, out float out_tau, out float out_log_tau) {
	float beta = fog.density.x;
	float falloff = fog.density.y;
	float start = fog.density.w;
	if (beta <= 0.0 || (!infinite_ray && distance_to_surface <= start)) {
		out_tau = 0.0;
		out_log_tau = -1e30;
		return true;
	}
	if (!infinite_ray) {
		float remaining = distance_to_surface - start;
		if (falloff <= 0.0) {
			float tau = beta * remaining;
			if (tau < 1e20) {
				out_tau = tau;
				out_log_tau = 0.0;
				return true;
			}
		} else {
			float start_height = origin.y + ray.y * start;
			float end_height = origin.y + ray.y * distance_to_surface;
			float dense_height = min(start_height, end_height);
			float neg_exp = -falloff * (dense_height - fog.density.z);
			if (abs(neg_exp) <= 40.0) {
				float x = falloff * abs(ray.y) * remaining;
				float phi;
				if (x < 0.001) {
					phi = 1.0 - x * (0.5 - x * (1.0 / 6.0 - x * (1.0 / 24.0)));
				} else if (x > 50.0) {
					phi = 1.0 / x;
				} else {
					phi = (1.0 - exp2(-x * 1.44269504089)) / x;
				}
				float tau = beta * exp2(neg_exp * 1.44269504089) * remaining * phi;
				if (tau < 1e20) {
					out_tau = tau;
					out_log_tau = 0.0;
					return true;
				}
			}
		}
	} else if (falloff > 0.0 && ray.y > 0.0) {
		float start_height = origin.y + ray.y * start;
		float neg_exp = -falloff * (start_height - fog.density.z);
		if (abs(neg_exp) <= 40.0) {
			float tau = beta * exp2(neg_exp * 1.44269504089) / (falloff * ray.y);
			if (tau < 1e20) {
				out_tau = tau;
				out_log_tau = 0.0;
				return true;
			}
		}
	}
	out_log_tau = height_fog_log_tau(fog, origin, ray, distance_to_surface, infinite_ray);
	out_tau = exp(clamp(out_log_tau, -80.0, 69.0));
	return false;
}

bool height_fog_eval_tau(HeightFogData fog, const vec3 origin, const vec3 ray, const float distance_to_surface, const bool infinite_ray, out float tau, out float log_tau) {
	bool direct = height_fog_layer_tau(fog, origin, ray, distance_to_surface, infinite_ray, tau, log_tau);
	if (fog.secondary.x <= 0.0) {
		return direct;
	}
	fog.density.xyz = fog.secondary.xyz;
	float second, log_second;
	bool second_direct = height_fog_layer_tau(fog, origin, ray, distance_to_surface, infinite_ray, second, log_second);
	if (!direct || !second_direct) {
		// Retain the log-domain tail for infinite rays and extreme altitudes.
		float a = direct ? (tau > 0.0 ? log(tau) : -1e30) : log_tau;
		float b = second_direct ? (second > 0.0 ? log(second) : -1e30) : log_second;
		log_tau = max(a, b) + log(1.0 + exp(-abs(a - b)));
	}
	tau += second;
	return direct && second_direct;
}

// Integrates height fog scattering from pre-evaluated optical depth and transmittance.
vec4 height_fog_integrate_from_tau(const HeightFogData fog, const vec3 ray, const float distance_to_surface, const bool infinite_ray, const vec3 capture_color, const bool capture_ready, const float tau, const float log_tau, const bool direct_tau, const float raw_transmittance, const float transmittance) {
	float strength = capture_ready ? fog.source.w : 0.0;
	vec3 source = mix(fog.source.rgb, capture_color, strength);
	vec3 scattering = source * (1.0 - transmittance);
	float directional_opacity = 0.0;
	bool has_dir0 = any(greaterThan(fog.color0.rgb, vec3(0.0)));
	bool has_dir1 = any(greaterThan(fog.color1.rgb, vec3(0.0)));
	if ((has_dir0 || has_dir1) && strength < 1.0) {
		if (infinite_ray) {
			directional_opacity = (1.0 - raw_transmittance) * (1.0 - strength);
		} else {
			float remaining = max(distance_to_surface - fog.density.w, 0.0);
			if (remaining > 0.0) {
				if (fog.control.y == 0.0) {
					directional_opacity = (1.0 - raw_transmittance) * (1.0 - strength);
				} else {
					float directional_fraction = max(1.0 - fog.control.y / remaining, 0.0);
					if (directional_fraction > 0.0) {
						float directional_tau = (direct_tau || log_tau < 69.0) ? (tau * directional_fraction) : exp(clamp(log_tau + log(directional_fraction), -80.0, 69.0));
						directional_opacity = (1.0 - exp2(-directional_tau * 1.44269504089)) * (1.0 - strength);
					}
				}
			}
		}
	}
	if (directional_opacity > 0.0) {
		vec3 directional = vec3(0.0);
		if (has_dir0) {
			directional += fog.color0.rgb * fog_dual_hg(dot(ray, fog.direction0.xyz), fog.options.w);
		}
		if (has_dir1) {
			directional += fog.color1.rgb * fog_dual_hg(dot(ray, fog.direction1.xyz), fog.options.w);
		}
		scattering += directional * directional_opacity;
	}
	return vec4(scattering, transmittance);
}

// Returns accumulated in-scattering L and transmittance T. Optional capture
// scattering is disabled by the caller for every reflection capture view.
vec4 height_fog_integrate(const HeightFogData fog, const vec3 origin, const vec3 ray, const float distance_to_surface, const bool infinite_ray, const vec3 capture_color, const bool capture_ready) {
	if (fog.control.w == 0.0 || fog.control.x == 0.0) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	float tau;
	float log_tau;
	bool direct_tau = height_fog_eval_tau(fog, origin, ray, distance_to_surface, infinite_ray, tau, log_tau);
	float raw_transmittance = exp2(-tau * 1.44269504089);
	float transmittance = max(raw_transmittance, 1.0 - fog.control.x);
	return height_fog_integrate_from_tau(fog, ray, distance_to_surface, infinite_ray, capture_color, capture_ready, tau, log_tau, direct_tau, raw_transmittance, transmittance);
}

// Transmittance-only fast path for G-buffer emission attenuation (identical to height_fog_integrate().a
// without sky capture sampling or directional scattering).
float height_fog_transmittance(const HeightFogData fog, const vec3 origin, const vec3 ray, const float distance_to_surface) {
	if (fog.control.w == 0.0 || fog.control.x == 0.0) {
		return 1.0;
	}
	float tau;
	float log_tau;
	height_fog_eval_tau(fog, origin, ray, distance_to_surface, false, tau, log_tau);
	return max(exp2(-tau * 1.44269504089), 1.0 - fog.control.x);
}

#endif
