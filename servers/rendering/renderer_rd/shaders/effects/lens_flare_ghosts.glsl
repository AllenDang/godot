#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1, DST_FORMAT) uniform writeonly image2D dst;
layout(set = 0, binding = 2, std140) uniform EmitterParams {
	mat4 inv_projection;
	vec4 pos_uv_z_radius[16];
	vec4 color_type[16];
	uint count;
	float ema_alpha;
	float z_near;
	float z_far;
	uint orthogonal;
	uint reset;
	float aspect;
	uint pad;
} emitters;
layout(set = 0, binding = 3) uniform sampler2D flare_vis;

layout(push_constant, std430) uniform Params {
	float ghost_dispersion, halo_radius, aspect_ratio, cam_yaw;
	ivec2 axis;
	float starburst_intensity;
	float blade_rotation_rad;
	int aperture_blades;
	uint occlusion_enabled;
	float exposure_scale;
	uint pad;
} params;

const float T_GHOST[8] = float[](0.38, 0.62, 0.90, 1.25, 1.65, 2.15, -0.48, -0.82);
const vec3 COATING[4] = vec3[](vec3(0.8, 1.08, 1.12), vec3(1.1, 0.82, 1.08), vec3(1.1, 1.1, 0.8), vec3(1.0));

vec3 bounded(vec2 uv) {
	if (any(greaterThan(abs(uv - 0.5), vec2(0.5)))) return vec3(0.0);
	return textureLod(src, uv, 0.0).rgb;
}

vec3 dispersed(vec2 uv, float shift) {
	vec2 delta = normalize(uv - 0.5 + vec2(1e-6)) * shift;
	return vec3(bounded(uv - delta).r, bounded(uv).g, bounded(uv + delta).b);
}

vec3 reflections(vec2 uv) {
	vec2 d = 0.5 - uv;
	float scale = mix(0.65, 1.35, clamp(params.ghost_dispersion * 0.5, 0.0, 1.0));
	vec3 ghosts = vec3(0.0);
	for (int k = 0; k < 8; ++k) {
		vec2 g_uv = 0.5 + d * (T_GHOST[k] * scale);
		if (any(greaterThan(abs(g_uv - 0.5), vec2(0.5)))) continue;
		float rw = pow(clamp(1.0 - length(g_uv - 0.5) / 0.78, 0.0, 1.0), 2.0);
		ghosts += dispersed(g_uv, 0.014 * params.ghost_dispersion) * COATING[k % 4] * (0.18 * rw);
	}
	vec2 aspect = vec2(params.aspect_ratio, 1.0);
	vec2 p = (uv - 0.5) * aspect;
	vec2 flipped = 1.0 - uv;
	vec2 h_uv = flipped + normalize(0.5 - flipped + vec2(1e-6)) / aspect * params.halo_radius;
	float dist = length((h_uv - 0.5) * aspect);
	float hw = pow(clamp(1.0 - dist / 0.78, 0.0, 1.0), 2.5);
	float r = (length(p) - params.halo_radius * 0.5) / 0.14;
	vec3 halo = dispersed(h_uv, 0.018 * max(params.ghost_dispersion, 0.25)) * hw * exp(-r * r);
	float theta = (dot(p, p) > 0.0 ? atan(p.y, p.x) : 0.0) + params.cam_yaw;
	float star = 0.60 + 0.40 * pow(0.5 + 0.5 * cos(theta * 6.0), 2.0) * (0.65 + 0.35 * cos(theta * 12.0 + 0.5));
	return ghosts * star + halo * (0.55 * star);
}

vec3 occluded_emitter_ghosts(vec2 uv) {
	vec2 aspect = vec2(params.aspect_ratio, 1.0);
	float scale = mix(0.65, 1.35, clamp(params.ghost_dispersion * 0.5, 0.0, 1.0));
	vec3 out_col = vec3(0.0);
	uint n = min(emitters.count, 16u);
	for (uint i = 0u; i < n; ++i) {
		float vis = texelFetch(flare_vis, ivec2(int(i), 0), 0).r;
		if (vis <= 1e-4) continue;
		vec2 e_uv = emitters.pos_uv_z_radius[i].xy;
		vec3 e_col = min(emitters.color_type[i].rgb * params.exposure_scale, vec3(8.0)) * vis;
		vec2 axis_dir = normalize((e_uv - 0.5) * aspect + vec2(1e-6));
		vec3 ghosts = vec3(0.0);
		for (int k = 0; k < 8; ++k) {
			vec2 g_pos = mix(vec2(0.5), e_uv, -T_GHOST[k] * scale);
			vec2 dg = (uv - g_pos) * aspect;
			float rad = mix(0.032, 0.085, fract(float(k) * 0.37 + 0.19));
			float disp = 0.016 * params.ghost_dispersion;
			float r_r = length(dg - axis_dir * disp) / rad;
			float r_g = length(dg) / rad;
			float r_b = length(dg + axis_dir * disp) / rad;
			// Soft ringed aperture ghost disc
			vec3 disc = vec3(
				exp(-r_r * r_r * 1.8) * (0.65 + 0.35 * smoothstep(0.4, 0.95, r_r)),
				exp(-r_g * r_g * 1.8) * (0.65 + 0.35 * smoothstep(0.4, 0.95, r_g)),
				exp(-r_b * r_b * 1.8) * (0.65 + 0.35 * smoothstep(0.4, 0.95, r_b))
			);
			float rw = pow(clamp(1.0 - length(g_pos - 0.5) / 0.95, 0.0, 1.0), 1.5);
			ghosts += disc * COATING[k % 4] * (0.12 * rw);
		}
		vec2 h_pos = 1.0 - e_uv;
		float h_rad = length((uv - h_pos) * aspect);
		float h_disp = 0.018 * max(params.ghost_dispersion, 0.25);
		float hr_r = (h_rad - (params.halo_radius * 0.42 + h_disp)) / 0.085;
		float hr_g = (h_rad - params.halo_radius * 0.42) / 0.085;
		float hr_b = (h_rad - (params.halo_radius * 0.42 - h_disp)) / 0.085;
		vec3 halo = vec3(exp(-hr_r * hr_r), exp(-hr_g * hr_g), exp(-hr_b * hr_b)) * 0.14;
		out_col += (ghosts + halo) * e_col;
	}
	return out_col;
}

vec3 eval_starburst(vec2 delta_aspect, int blades, float rot_rad, float intensity, float inv_res_y) {
	float r = length(delta_aspect);
	if (r > 0.88 || intensity <= 0.0) return vec3(0.0);
	int clamped_blades = clamp(blades, 3, 12);
	int spike_count = (clamped_blades % 2 == 0) ? clamped_blades : (clamped_blades * 2);
	float theta = atan(delta_aspect.y, delta_aspect.x) + rot_rad;
	// Exact pixel-antialiased Fraunhofer diffraction needles (N = B even, 2B odd).
	// sin(N * 0.5 * theta) == 0 along all N spike rays; perpendicular distance d_perp = r * |sin(N/2 * theta)| / (N/2).
	float half_n = 0.5 * float(spike_count);
	float d_ang = abs(sin(half_n * theta)) / half_n;
	float d_perp = r * d_ang;
	float width = max(0.0035 + 0.010 * r, 1.25 * inv_res_y);
	float needle = exp(-0.5 * (d_perp / width) * (d_perp / width));
	// Chromatic diffraction scale (red diffracts further than blue: lambda_R / lambda_B)
	vec3 radial = vec3(
		exp(-r * 4.8 / 1.14),
		exp(-r * 4.8),
		exp(-r * 4.8 / 0.86)
	) / (1.0 + 12.0 * r * r);
	vec3 spectral = vec3(
		0.92 + 0.14 * cos(r * 24.0),
		0.92 + 0.14 * cos(r * 24.0 - 2.094395),
		0.92 + 0.14 * cos(r * 24.0 - 4.18879)
	);
	float core = 0.28 * exp(-r * r * 650.0);
	return intensity * (needle * radial * spectral * 1.45 + vec3(core));
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst);
	if (any(greaterThanEqual(p, size))) return;
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec3 c = vec3(0.0);
	if (params.axis == ivec2(0)) {
		if (params.occlusion_enabled != 0u) {
			c = occluded_emitter_ghosts(uv);
		} else {
			c = reflections(uv);
		}
	} else {
		float sum = 0.0;
		for (int i = -2; i <= 2; ++i) {
			float w = exp(-0.5 * float(i * i));
			c += w * texelFetch(src, clamp(p + params.axis * i, ivec2(0), size - 1), 0).rgb;
			sum += w;
		}
		c /= sum;
		if (params.axis.y != 0 && params.starburst_intensity > 0.0 && emitters.count > 0u) {
			uint n = min(emitters.count, 16u);
			vec2 aspect = vec2(params.aspect_ratio, 1.0);
			for (uint i = 0u; i < n; ++i) {
				float vis = (params.occlusion_enabled != 0u) ? texelFetch(flare_vis, ivec2(int(i), 0), 0).r : 1.0;
				if (vis <= 1e-4) continue;
				vec2 e_uv = emitters.pos_uv_z_radius[i].xy;
				vec3 e_col = min(emitters.color_type[i].rgb * params.exposure_scale, vec3(6.0)) * vis;
				c += eval_starburst((uv - e_uv) * aspect, params.aperture_blades, params.blade_rotation_rad, params.starburst_intensity, 1.0 / max(float(size.y), 1.0)) * e_col;
			}
		}
	}
	imageStore(dst, p, vec4(clamp(c, vec3(0.0), vec3(65024.0)), 1.0));
}
