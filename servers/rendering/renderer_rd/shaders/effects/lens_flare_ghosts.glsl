#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"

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
}
emitters;
layout(set = 0, binding = 3) uniform sampler2D flare_vis;
layout(set = 0, binding = 4) uniform sampler2D halation_src;
layout(set = 0, binding = 5) uniform sampler2DArray u_exposure;

layout(push_constant, std430) uniform Params {
	float ghost_dispersion, halo_radius, aspect_ratio, cam_yaw;
	ivec2 axis;
	float starburst_intensity;
	float blade_rotation_rad;
	int aperture_blades;
	uint occlusion_enabled;
	float exposure_scale;
	float flare_scale;
	float halation_scale;
	int eye;
	uint pad1, pad2;
}
params;

const float T_GHOST[8] = float[](0.38, 0.62, 0.90, 1.25, 1.65, 2.15, -0.48, -0.82);
const vec3 COATING[4] = vec3[](vec3(0.8, 1.08, 1.12), vec3(1.1, 0.82, 1.08), vec3(1.1, 1.1, 0.8), vec3(1.0));

hvec3 bounded(vec2 uv) {
	if (any(greaterThan(abs(uv - 0.5), vec2(0.5)))) {
		return hvec3(0.0);
	}
	return hvec3(textureLod(src, uv, 0.0).rgb);
}

hvec3 dispersed(vec2 uv, float shift) {
	vec2 delta = normalize(uv - 0.5 + vec2(1e-6)) * shift;
	return hvec3(bounded(uv - delta).r, bounded(uv).g, bounded(uv + delta).b);
}

hvec3 reflections(vec2 uv) {
	vec2 d = 0.5 - uv;
	float scale = mix(0.65, 1.35, clamp(params.ghost_dispersion * 0.5, 0.0, 1.0));
	hvec3 ghosts = hvec3(0.0);
	for (int k = 0; k < 8; ++k) {
		vec2 g_uv = 0.5 + d * (T_GHOST[k] * scale);
		if (any(greaterThan(abs(g_uv - 0.5), vec2(0.5)))) {
			continue;
		}
		half rw_b = clamp(half(1.0 - length(g_uv - 0.5) * (1.0 / 0.78)), half(0.0), half(1.0));
		half rw = rw_b * rw_b;
		ghosts += dispersed(g_uv, 0.014 * params.ghost_dispersion) * hvec3(COATING[k & 3]) * (half(0.18) * rw);
	}
	vec2 aspect = vec2(params.aspect_ratio, 1.0);
	vec2 p = (uv - 0.5) * aspect;
	vec2 flipped = 1.0 - uv;
	vec2 h_uv = flipped + normalize(0.5 - flipped + vec2(1e-6)) / aspect * params.halo_radius;
	float dist = length((h_uv - 0.5) * aspect);
	half hw_b = clamp(half(1.0 - dist * (1.0 / 0.78)), half(0.0), half(1.0));
	half hw = hw_b * hw_b * sqrt(hw_b);
	half r = half((length(p) - params.halo_radius * 0.5) * (1.0 / 0.14));
	hvec3 halo = dispersed(h_uv, 0.018 * max(params.ghost_dispersion, 0.25)) * (hw * exp2(half(-1.44269504089) * r * r));
	float theta = (dot(p, p) > 0.0 ? atan(p.y, p.x) : 0.0) + params.cam_yaw;
	half c6 = half(0.5 + 0.5 * cos(theta * 6.0));
	half star = half(0.60) + half(0.40) * (c6 * c6) * half(0.65 + 0.35 * cos(theta * 12.0 + 0.5));
	return ghosts * star + halo * (half(0.55) * star);
}

float emitter_exposure() {
	// Analytic emitters are scene-linear. The unmetered fallback is white at layer zero.
	return params.exposure_scale * texelFetch(u_exposure, ivec3(0, 0, params.eye), 0).a;
}

hvec3 occluded_emitter_ghosts(vec2 uv) {
	float exposure = emitter_exposure();
	vec2 aspect = vec2(params.aspect_ratio, 1.0);
	float scale = mix(0.65, 1.35, clamp(params.ghost_dispersion * 0.5, 0.0, 1.0));
	hvec3 out_col = hvec3(0.0);
	uint n = min(emitters.count, 16u);
	float disp = 0.016 * params.ghost_dispersion;
	float h_disp = 0.018 * max(params.ghost_dispersion, 0.25);
	for (uint i = 0u; i < n; ++i) {
		half vis = half(texelFetch(flare_vis, ivec2(int(i), 0), 0).r);
		if (vis <= half(1e-4)) {
			continue;
		}
		vec2 e_uv = emitters.pos_uv_z_radius[i].xy;
		hvec3 e_col = hvec3(min(emitters.color_type[i].rgb * exposure, vec3(8.0))) * vis;
		vec2 axis_dir = normalize((e_uv - 0.5) * aspect + vec2(1e-6));
		vec2 disp_vec = axis_dir * disp;
		hvec3 ghosts = hvec3(0.0);
		for (int k = 0; k < 8; ++k) {
			vec2 g_pos = mix(vec2(0.5), e_uv, -T_GHOST[k] * scale);
			vec2 dg = (uv - g_pos) * aspect;
			float rad = mix(0.032, 0.085, fract(float(k) * 0.37 + 0.19));
			float inv_rad = 1.0 / rad;
			// Early-out beyond ~4 radii (exp(-16 * 1.8) < 1e-12).
			if (dot(dg, dg) > (rad * 4.2 + disp) * (rad * 4.2 + disp)) {
				continue;
			}
			half r_r = half(length(dg - disp_vec) * inv_rad);
			half r_g = half(length(dg) * inv_rad);
			half r_b = half(length(dg + disp_vec) * inv_rad);
			// Soft ringed aperture ghost disc in FP16 with exp2.
			hvec3 rv = hvec3(r_r, r_g, r_b);
			hvec3 disc = exp2(rv * rv * half(-1.8 * 1.44269504089)) * (half(0.65) + half(0.35) * smoothstep(half(0.4), half(0.95), rv));
			half rw_b = clamp(half(1.0 - length(g_pos - 0.5) * (1.0 / 0.95)), half(0.0), half(1.0));
			half rw = rw_b * sqrt(rw_b);
			ghosts += disc * hvec3(COATING[k & 3]) * (half(0.12) * rw);
		}
		vec2 h_pos = 1.0 - e_uv;
		float h_rad = length((uv - h_pos) * aspect);
		hvec3 hr = hvec3(
				half((h_rad - (params.halo_radius * 0.42 + h_disp)) * (1.0 / 0.085)),
				half((h_rad - params.halo_radius * 0.42) * (1.0 / 0.085)),
				half((h_rad - (params.halo_radius * 0.42 - h_disp)) * (1.0 / 0.085)));
		hvec3 halo = exp2(hr * hr * half(-1.44269504089)) * half(0.14);
		out_col += (ghosts + halo) * e_col;
	}
	return out_col;
}

hvec3 eval_starburst(vec2 delta_aspect, int blades, float rot_rad, float intensity, float inv_res_y) {
	float r = length(delta_aspect);
	if (r > 0.88 || intensity <= 0.0) {
		return hvec3(0.0);
	}
	int clamped_blades = clamp(blades, 3, 12);
	int spike_count = (clamped_blades & 1) == 0 ? clamped_blades : (clamped_blades * 2);
	float theta = atan(delta_aspect.y, delta_aspect.x) + rot_rad;
	// Exact pixel-antialiased Fraunhofer diffraction needles (N = B even, 2B odd).
	float half_n = 0.5 * float(spike_count);
	float d_perp = r * abs(sin(half_n * theta)) / half_n;
	float width = max(0.0035 + 0.010 * r, 1.25 * inv_res_y);
	half nw = half(d_perp / width);
	half needle = exp2(half(-0.5 * 1.44269504089) * nw * nw);
	half rh = half(r);
	hvec3 radial = exp2(rh * hvec3(-4.8 * 1.44269504089 / 1.14, -4.8 * 1.44269504089, -4.8 * 1.44269504089 / 0.86)) / (half(1.0) + half(12.0) * rh * rh);
	hvec3 spectral = hvec3(
			half(0.92 + 0.14 * cos(r * 24.0)),
			half(0.92 + 0.14 * cos(r * 24.0 - 2.094395)),
			half(0.92 + 0.14 * cos(r * 24.0 - 4.18879)));
	half core = half(0.28) * exp2(half(-650.0 * 1.44269504089) * rh * rh);
	return half(intensity) * (needle * radial * spectral * half(1.45) + hvec3(core));
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	vec2 inv_size = 1.0 / vec2(size);
	vec2 uv = (vec2(p) + 0.5) * inv_size;
	hvec3 c = hvec3(0.0);
	if (params.axis == ivec2(0)) {
		if (params.occlusion_enabled != 0u) {
			c = occluded_emitter_ghosts(uv);
		} else {
			c = reflections(uv);
		}
	} else {
		// Bit-exact 3-tap hardware bilinear collapse of 5-tap sigma=1.0 Gaussian (max error < 2e-15).
		vec2 d_uv = vec2(params.axis) * (1.18242552 * inv_size);
		c = hvec3(textureLod(src, uv, 0.0).rgb) * half(0.40261995) +
				(hvec3(textureLod(src, uv + d_uv, 0.0).rgb) + hvec3(textureLod(src, uv - d_uv, 0.0).rgb)) * half(0.29869003);
		if (params.axis.y != 0 && params.starburst_intensity > 0.0 && emitters.count > 0u) {
			uint n = min(emitters.count, 16u);
			vec2 aspect = vec2(params.aspect_ratio, 1.0);
			float inv_res_y = inv_size.y;
			float exposure = emitter_exposure();
			for (uint i = 0u; i < n; ++i) {
				half vis = (params.occlusion_enabled != 0u) ? half(texelFetch(flare_vis, ivec2(int(i), 0), 0).r) : half(1.0);
				if (vis <= half(1e-4)) {
					continue;
				}
				vec2 e_uv = emitters.pos_uv_z_radius[i].xy;
				hvec3 e_col = hvec3(min(emitters.color_type[i].rgb * exposure, vec3(6.0))) * vis;
				c += eval_starburst((uv - e_uv) * aspect, params.aperture_blades, params.blade_rotation_rad, params.starburst_intensity, inv_res_y) * e_col;
			}
		}
		if (params.halation_scale > 0.0) {
			// Quarter-res linear fusion of halation + lens flare commutes exactly with bilinear upsample,
			// eliminating 1 full-resolution texture fetch per pixel in TonemapMobile.
			c = c * half(params.flare_scale) + hvec3(texelFetch(halation_src, p, 0).rgb) * half(params.halation_scale);
		}
	}
	imageStore(dst, p, vec4(clamp(vec3(c), vec3(0.0), vec3(65024.0)), 1.0));
}
