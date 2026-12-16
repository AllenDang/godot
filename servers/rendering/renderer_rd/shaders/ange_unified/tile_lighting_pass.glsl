#[vertex]

#version 450

#VERSION_DEFINES

#define ANGE_TILE_LIGHTING_PASS

#include "../half_inc.glsl"
#include "scene_ange_unified_inc.glsl"

void main() {
	vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : require

#define ANGE_TILE_LIGHTING_PASS

#include "../half_inc.glsl"
#include "scene_ange_unified_inc.glsl"

#define scene_data scene_data_block.data

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
#define projection_matrix scene_data.projection_matrix_view[ViewIndex]
#define inv_projection_matrix scene_data.inv_projection_matrix_view[ViewIndex]
#else
#define ViewIndex 0
#define projection_matrix scene_data.projection_matrix
#define inv_projection_matrix scene_data.inv_projection_matrix
#endif

#if defined(TILE_PASS_FOG)
#define TILE_DO_FOG_FULL 1
#elif defined(TILE_PASS_INDIRECT)
#define TILE_DO_INDIRECT 1
#ifndef ANGE_DUAL_SRC_TILE_FOG
#define TILE_DO_FOG_FULL 1
#endif
#elif defined(TILE_PASS_DIR)
#define TILE_DO_DIR 1
#ifndef ANGE_DUAL_SRC_TILE_FOG
#define TILE_DO_FOG_T_ONLY 1
#endif
#elif defined(TILE_PASS_LOCAL)
#define TILE_DO_LOCAL 1
#ifndef ANGE_DUAL_SRC_TILE_FOG
#define TILE_DO_FOG_T_ONLY 1
#endif
#else
#define TILE_DO_DIR 1
#define TILE_DO_LOCAL 1
#define TILE_DO_INDIRECT 1
#define TILE_DO_FOG_FULL 1
#endif

#if defined(TILE_DO_LOCAL) && defined(TILE_AREA_LIGHTS)
#include "../area_lights_inc.glsl"
#endif
#if !defined(TILE_NATIVE_FOG) || (!defined(TILE_DO_FOG_FULL) && !defined(TILE_DO_FOG_T_ONLY))
#define SKY_RADIANCE_SAMPLE_ONLY
#endif
#include "../environment/mobile_fog_transport_inc.glsl"
#undef SKY_RADIANCE_SAMPLE_ONLY
#if defined(TILE_VOLUMETRIC_FOG) && (defined(TILE_DO_FOG_FULL) || defined(TILE_DO_FOG_T_ONLY))
#ifdef TILE_DO_FOG_T_ONLY
#define NATIVE_NEAR_FOG_TRANSMITTANCE_ONLY
#endif
#include "native_local_fog_inc.glsl"
#undef NATIVE_NEAR_FOG_TRANSMITTANCE_ONLY
#endif
#ifndef TILE_PASS_FOG
#include "gi_sample_inc.glsl"
#ifdef TILE_DO_INDIRECT
#include "local_reflection_inc.glsl"
#endif
#include "pvsc_sample_inc.glsl"
#endif

layout(early_fragment_tests) in;

vec3 ange_inv_view_point(const vec3 p) {
	vec4 r0 = scene_data.inv_view_matrix[0];
	vec4 r1 = scene_data.inv_view_matrix[1];
	vec4 r2 = scene_data.inv_view_matrix[2];
	return vec3(dot(r0.xyz, p) + r0.w, dot(r1.xyz, p) + r1.w, dot(r2.xyz, p) + r2.w);
}

vec3 ange_inv_view_dir(const vec3 d) {
	return vec3(
			dot(scene_data.inv_view_matrix[0].xyz, d),
			dot(scene_data.inv_view_matrix[1].xyz, d),
			dot(scene_data.inv_view_matrix[2].xyz, d));
}

vec3 ange_view_dir(const vec3 d) {
	return vec3(
			dot(scene_data.view_matrix[0].xyz, d),
			dot(scene_data.view_matrix[1].xyz, d),
			dot(scene_data.view_matrix[2].xyz, d));
}

layout(push_constant, std430) uniform TileReflectionParams {
	uint probe_count;
	uint receiver_masks[8];
}
tile_lighting;

#ifndef TILE_PASS_FOG
layout(input_attachment_index = 0, set = 2, binding = 0) uniform subpassInput gbuf0_in;
layout(input_attachment_index = 1, set = 2, binding = 1) uniform subpassInput gbuf1_in;
#endif
layout(input_attachment_index = 2, set = 2, binding = 2) uniform subpassInput gbuf2_in;
layout(input_attachment_index = 3, set = 2, binding = 3) uniform subpassInput gbuf_depth_in;

#ifdef TILE_PASS_FOG
layout(location = 0, index = 0) out vec4 frag_lighting;
layout(location = 0, index = 1) out vec4 frag_transmittance;
#else
layout(location = 0) out vec4 frag_lighting;
#endif

float ange_d_ggx(const float ndoth, const float alpha) {
	float a = ndoth * alpha;
	float denom = max(1.0 - ndoth * ndoth + a * a, 1e-6);
	float k = alpha / denom;
	return min(k * k * (1.0 / M_PI), 65000.0);
}

float ange_v_ggx_hammon(const float ndotl, const float ndotv, const float alpha) {
	return clamp(0.5 / max(mix(2.0 * ndotl * ndotv, ndotl + ndotv, alpha), 1e-4), 0.0, 65000.0);
}

float ange_schlick5(const float u) {
	float m = clamp(1.0 - u, 0.0, 1.0);
	float m2 = m * m;
	return m2 * m2 * m;
}

#ifdef TILE_DO_LOCAL
float ange_omni_attenuation_sq(const float dist_sq, const float dist, const float inv_range, const float decay) {
	float nd2 = dist_sq * (inv_range * inv_range);
	float nd = max(1.0 - nd2 * nd2, 0.0);
	nd *= nd;
	float falloff = (decay == 2.0) ? (1.0 / max(dist_sq, 1e-8)) : pow(max(dist, 0.0001), -decay);
	return nd * falloff;
}

float ange_omni_attenuation(const float dist, const float inv_range, const float decay) {
	return ange_omni_attenuation_sq(dist * dist, dist, inv_range, decay);
}

// Reversed-Z depth is affine in projected UV on a planar receiver. Project its
// geometric normal into the two transverse axes of the square spotlight frustum.
vec2 ange_spot_depth_gradient(const uint idx, const vec3 normal, const vec3 receiver_from_light, const float distance_to_light, const float cone_cos) {
	mat4 projection = spot_lights.data[idx].shadow_matrix;
	vec3 pn_xyw = vec3(
			projection[0].x * normal.x + projection[1].x * normal.y + projection[2].x * normal.z,
			projection[0].y * normal.x + projection[1].y * normal.y + projection[2].y * normal.z,
			projection[0].w * normal.x + projection[1].w * normal.y + projection[2].w * normal.z);
	vec3 lpos = spot_lights.data[idx].position;
	float clip_z_at_light = projection[0].z * lpos.x + projection[1].z * lpos.y + projection[2].z * lpos.z + projection[3].z + spot_lights.data[idx].shadow_bias;
	float cos_sq = max(cone_cos * cone_cos, 1e-4);
	float inv_focal_sq = 4.0 * (1.0 - cos_sq) / cos_sq;
	float plane_distance = dot(normal, receiver_from_light);
	// At grazing incidence the projected plane becomes singular. The distance
	// floor bounds correction for thin silhouettes and light positions on a plane.
	float min_distance = max(distance_to_light * 0.02, 1e-5);
	float inv_distance = (plane_distance < 0.0 ? -1.0 : 1.0) / max(abs(plane_distance), min_distance);
	return (pn_xyw.xy - 0.5 * pn_xyw.zz) * (clip_z_at_light * inv_focal_sq * inv_distance) / spot_lights.data[idx].atlas_rect.zw;
}

void ange_ensure_local_ign(const uint samples, inout bool have_local_ign, inout float sr, inout float cr) {
	if (samples != 0u && !have_local_ign) {
		float angle = ange_shadow_ign(gl_FragCoord.xy, scene_data.taa_frame_count) * (2.0 * M_PI);
		sr = sin(angle);
		cr = cos(angle);
		have_local_ign = true;
	}
}

float ange_sample_local_pcf(texture2D shadow_tex, const vec2 filter_scale, const vec3 coord, const vec2 depth_gradient, const vec4 rect, const float sr, const float cr) {
	vec2 texel = scene_data.shadow_atlas_pixel_size;
	vec2 lower = rect.xy + 0.5 * texel;
	vec2 upper = rect.xy + rect.zw - 0.5 * texel;
	// Hardware comparison filters adjacent texel centers with one reference.
	float depth = coord.z + dot(abs(depth_gradient), texel);
	uint samples = sc_soft_shadow_samples();
	if (samples == 0u) {
		vec2 uv = clamp(coord.xy, lower, upper);
		return texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(uv, depth + dot(uv - coord.xy, depth_gradient)));
	}
	mat2 rot_scaled = mat2(vec2(cr, -sr) * filter_scale, vec2(sr, cr) * filter_scale);
	float sum = 0.0;
	for (uint i = 0u; i < samples; i++) {
		vec2 uv = clamp(coord.xy + rot_scaled * scene_data.soft_shadow_kernel[i].xy, lower, upper);
		sum += texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(uv, depth + dot(uv - coord.xy, depth_gradient)));
	}
	return sum / float(samples);
}

float ange_sample_omni_dp_pcf(texture2D shadow_tex, const float blur_scale, const vec2 coord, const vec4 uv_rect, const vec2 flip_offset, const float depth, const float sr, const float cr) {
	uint samples = sc_soft_shadow_samples();
	if (samples == 0u) {
		vec2 pos = uv_rect.xy + (coord * 0.5 + 0.5) * uv_rect.zw;
		return texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(pos, depth));
	}
	vec2 ofs_scale = blur_scale * 2.0 * scene_data.shadow_atlas_pixel_size / max(uv_rect.zw, vec2(1e-5));
	mat2 rot_scaled = mat2(vec2(cr, -sr) * ofs_scale, vec2(sr, cr) * ofs_scale);
	float sum = 0.0;
	for (uint i = 0u; i < samples; i++) {
		vec2 sc = coord + rot_scaled * scene_data.soft_shadow_kernel[i].xy;
		float len2 = dot(sc, sc);
		bool flip = len2 > 1.0;
		if (flip) {
			sc *= (2.0 * inversesqrt(len2) - 1.0);
		}
		sc = uv_rect.xy + (sc * 0.5 + 0.5) * uv_rect.zw;
		if (flip) {
			sc += flip_offset;
		}
		sum += texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(sc, depth));
	}
	return sum / float(samples);
}

#include "local_light_sampling_inc.glsl"
#endif

#ifdef TILE_DO_DIR
// 6-Step Micro-Range Screen-Space Contact Shadows (SSCS):
// Seals <4.5cm shadow-map normal-bias Peter-Panning gaps at object bases without casting staircase bands!
float ange_eval_screen_contact_shadow(const vec4 prev_clip_pos, const vec3 world_geo_n, const vec4 clip_dir, const float view_dist, const float frame_cnt, float facing) {
	if ((tile_view_features & TILE_CONTACT_SHADOWS) == 0u || ange_lighting_disabled(ANGE_NO_CONTACT_SHADOW) || ange_unified.gi_sky_ambient_ground.w <= 0.5 || view_dist >= 45.0 || facing <= 0.05 || abs(projection_matrix[2][3]) < 0.5) {
		return 1.0;
	}
	float dist_fade = 1.0 - smoothstep(35.0, 45.0, view_dist);
	float jitter = ange_shadow_ign(gl_FragCoord.xy + vec2(17.0, 31.0), frame_cnt);
	const float t_min = 0.008;
	float t_max = mix(0.06, 0.42, smoothstep(2.0, 35.0, view_dist));
	float normal_bias = 0.12 * t_max + view_dist * 0.0025;
	dist_fade *= smoothstep(0.05, 0.32, facing);
	float t_span = t_max - t_min;
	float t_step = t_span * (1.0 / 6.0);
	// Reuse shared prev_clip_pos and CPU-precomputed primary_sun_prev_clip_dir (1 mat4*vec4 instead of 2).
	vec4 clip_origin = prev_clip_pos + (ange_unified.prev_view_proj * vec4(world_geo_n, 0.0)) * normal_bias;
	vec4 step_clip = clip_dir * t_step;
	float proj32 = projection_matrix[3][2];
	float proj22 = projection_matrix[2][2];
	float min_thick_base = 0.105 * t_max;
	float max_thick = t_max * 0.82;
	float max_thick_lo = max_thick * 0.55;

	float hit_occ = 0.0;
	float frac_t = jitter * (1.0 / 6.0);
	vec4 pclip = clip_origin + clip_dir * (t_min + t_span * frac_t);
	for (int s = 0; s < 6; s++) {
		float max_atten = 1.0 - frac_t * 0.55;
		if (hit_occ >= max_atten || pclip.w <= 0.05) {
			break;
		}
		float inv_w = 1.0 / pclip.w;
		vec2 suv = (pclip.xy * inv_w) * 0.5 + 0.5;
		if (any(lessThan(suv, vec2(0.003))) || any(greaterThan(suv, vec2(0.997)))) {
			break;
		}
		float scene_ndc_z = textureLod(sampler2D(prev_depth_pyramid, SAMPLER_NEAREST_CLAMP), suv, 0.0).r;
		if (scene_ndc_z > 1e-6 && scene_ndc_z > pclip.z * inv_w) {
			float scene_lin_z = proj32 / max(scene_ndc_z + proj22, 1e-6);
			float occ_thickness = pclip.w - scene_lin_z;
			float min_thick = min_thick_base + pclip.w * 0.0035;
			if (occ_thickness > min_thick && occ_thickness < max_thick) {
				float atten = max_atten * (1.0 - smoothstep(max_thick_lo, max_thick, occ_thickness));
				hit_occ = max(hit_occ, atten * smoothstep(min_thick, min_thick * 1.5, occ_thickness));
			}
		}
		frac_t += (1.0 / 6.0);
		pclip += step_clip;
	}
	return 1.0 - clamp(hit_occ * dist_fade * 0.72, 0.0, 0.72);
}
#endif

#if defined(TILE_DO_DIR) || defined(TILE_DO_LOCAL)

void ange_eval_direct_brdf(
		const vec3 N,
		const vec3 V,
		const vec3 L,
		const float size_A,
		const vec3 light_radiance,
		const float attenuation,
		const float specular_amount,
		const uint shading_model,
		const vec3 albedo,
		const float roughness,
		const float r_clamped,
		const float alpha,
		const float metallic,
		const vec3 f0,
		const float f90,
		const float ndotv,
		const float fdv_s5,
		inout vec2 r_kc_ev_clamped,
		inout bool r_have_kc_ev,
		inout vec3 r_kc_prefactor,
		inout bool r_have_kc_prefactor,
		const float param_b,
		const float param_g,
		const float param_b2,
		inout vec3 r_diffuse,
		inout vec3 r_specular) {
	if (attenuation <= 1e-5) {
		return;
	}

	float raw_ndotl = min(size_A + dot(N, L), 1.0);

	// Safe half-vector (never NaN even when V + L == 0):
	vec3 h_sum = V + L;
	float h_len = length(h_sum);
	vec3 H = (h_len > 1e-5) ? (h_sum / h_len) : N;
	float ldoth = clamp(size_A + dot(L, H), 0.0, 1.0);
	float ndoth = clamp(size_A + dot(N, H), 0.0, 1.0);

	float cc_atten = 1.0;

#ifdef TILE_EXTENDED_SHADING
	const bool has_foliage = (tile_view_features & TILE_HAS_FOLIAGE) != 0u;
	const bool has_clearcoat = (tile_view_features & TILE_HAS_CLEARCOAT) != 0u;
	const bool has_character = (tile_view_features & TILE_HAS_CHARACTER) != 0u;

	// 1. Character Rim & Pre-Integrated Soft Wrap Subsurface Scattering:
	if (has_character && shading_model == ANGE_SHADING_CHARACTER) {
		float rim_strength = param_g;
		float sss_or_tint = param_b2;
		if (rim_strength > 0.001) {
			float rim_term = pow(max(1e-4, 1.0 - ndotv), max(0.5, (1.0 - roughness) * 10.0));
			r_diffuse += rim_term * rim_strength * mix(vec3(1.0), albedo, sss_or_tint) * light_radiance * attenuation;
		}
		// Warm skin / character wrap terminator softening:
		float wrap = 0.28 * max(sss_or_tint, 0.35);
		float wrap_nl = clamp((raw_ndotl + wrap) / ((1.0 + wrap) * (1.0 + wrap)), 0.0, 1.0);
		float core_nl = max(raw_ndotl, 0.0);
		vec3 warm_bleed = vec3(1.0, 0.42, 0.24) * max(wrap_nl - core_nl, 0.0) * 1.35;
		r_diffuse += light_radiance * (vec3(core_nl) + warm_bleed) * (1.0 / M_PI) * attenuation * (1.0 - metallic);
	} else {
		float ndotl = max(raw_ndotl, 0.0);

		// 2. Dual-Lobe ClearCoat (Wet Terrain / Puddles / Rock Glaze / Car Paint):
		if (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && param_b > 0.001) {
			float clearcoat = param_b;
			float cc_rough = mix(0.04, 0.32, param_g);
			float cc_alpha = cc_rough * cc_rough;
			float Dr = ange_d_ggx(ndoth, cc_alpha);
			float Gr = clamp(0.25 / (ldoth * ldoth + 1e-4), 0.0, 64.0);
			float Fr = mix(0.04, 1.0, ange_schlick5(ldoth)) * clearcoat;
			cc_atten = 1.0 - Fr;
			r_specular += (Dr * Gr * Fr * ndotl) * light_radiance * attenuation * specular_amount;
		}

		// 3. Disney Burley Diffuse + Two-Sided Foliage Backlit Translucency:
		if (metallic < 0.999) {
			float fd90_m1 = 2.0 * ldoth * ldoth * roughness - 0.5;
			float fdv = 1.0 + fd90_m1 * fdv_s5;
			float fdl = 1.0 + fd90_m1 * ange_schlick5(ndotl);
			float diff_brdf_nl = (1.0 / M_PI) * fdv * fdl * ndotl;
			r_diffuse += light_radiance * diff_brdf_nl * attenuation * cc_atten;

			if (has_foliage && shading_model == ANGE_SHADING_TWO_SIDED_FOLIAGE && param_b > 0.001) {
				// Forward-scattered Mie phase boost when looking toward the sun through leaves/grass:
				float back_nl = clamp(dot(-N, L), 0.0, 1.0);
				float vml = clamp(dot(V, -L), 0.0, 1.0);
				float view_sun_phase = 0.45 + 1.35 * (vml * vml * vml);
				vec3 a_cl = max(albedo, vec3(0.02));
				vec3 leaf_tint = sqrt(a_cl * sqrt(a_cl)) * param_b;
				r_diffuse += light_radiance * leaf_tint * ((0.25 + 0.75 * back_nl) * view_sun_phase * (1.0 / M_PI)) * attenuation;
			}
		}
	}
#else
	{
		float ndotl = max(raw_ndotl, 0.0);
		if (metallic < 0.999) {
			float fd90_m1 = 2.0 * ldoth * ldoth * roughness - 0.5;
			float fdv = 1.0 + fd90_m1 * fdv_s5;
			float fdl = 1.0 + fd90_m1 * ange_schlick5(ndotl);
			float diff_brdf_nl = (1.0 / M_PI) * fdv * fdl * ndotl;
			r_diffuse += light_radiance * diff_brdf_nl * attenuation;
		}
	}
#endif

	// 4. Shared Single-Scatter + Kulla-Conty Multi-Scatter GGX Specular (all shading models):
	float ndotl_spec = max(raw_ndotl, 0.0);
	if (ndotl_spec > 0.0 && specular_amount > 0.001) {
		float D = ange_d_ggx(ndoth, alpha);
		float G = ange_v_ggx_hammon(ndotl_spec, ndotv, alpha);
		vec3 F = f0 + (f90 - f0) * ange_schlick5(ldoth);
		vec3 spec_single = D * G * F;
		if (!r_have_kc_prefactor) {
			if (!r_have_kc_ev) {
				r_kc_ev_clamped = textureLod(sampler2D(kulla_conty_lut, SAMPLER_LINEAR_CLAMP), vec2(clamp(ndotv, 0.01, 0.99), clamp(r_clamped, 0.01, 0.99)), 0.0).rg;
				r_have_kc_ev = true;
			}
			float e_avg_px = max(r_kc_ev_clamped.g, 0.02);
			vec3 f_avg_px = f0 + (vec3(1.0) - f0) * (1.0 / 21.0);
			r_kc_prefactor = ((f_avg_px * f_avg_px * e_avg_px) / max(vec3(1.0) - f_avg_px * (1.0 - e_avg_px), vec3(1e-4))) *
					((1.0 - r_kc_ev_clamped.r) / max(3.14159265 * (1.0 - e_avg_px), 1e-4));
			r_have_kc_prefactor = true;
		}
		vec3 spec_multi = vec3(0.0);
		if (max(r_kc_prefactor.r, max(r_kc_prefactor.g, r_kc_prefactor.b)) > 1e-5) {
			float e_l = textureLod(sampler2D(kulla_conty_lut, SAMPLER_LINEAR_CLAMP), vec2(clamp(ndotl_spec, 0.01, 0.99), clamp(r_clamped, 0.01, 0.99)), 0.0).r;
			spec_multi = r_kc_prefactor * (1.0 - e_l);
		}
		r_specular += (spec_single + spec_multi) * ndotl_spec * light_radiance * attenuation * cc_atten * specular_amount;
	}
}
#endif

#ifdef TILE_DO_FOG_FULL
vec4 ange_legacy_fog_process(const vec3 vertex) {
	vec3 fog_color = scene_data.fog_light_color;
	if (sc_use_fog_aerial_perspective()) {
		vec3 cube_view = scene_data.radiance_inverse_xform * vertex;
		float mip_level = mix(1.0 / MAX_ROUGHNESS_LOD, 1.0, 1.0 - (abs(vertex.z) - scene_data.z_near) / max(scene_data.z_far - scene_data.z_near, 1e-3));
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		float roughness_lod;
		float blend = modf(mip_level * MAX_ROUGHNESS_LOD, roughness_lod);
		vec3 sky_a = sample_sky_radiance(cube_view, roughness_lod, 0.0).rgb;
		vec3 sky_b = sample_sky_radiance(cube_view, min(roughness_lod + 1.0, MAX_ROUGHNESS_LOD), 0.0).rgb;
		fog_color = mix(fog_color, mix(sky_a, sky_b, blend), scene_data.fog_aerial_perspective);
#else
		fog_color = mix(fog_color, sample_sky_radiance(cube_view, 0.0, mip_level * MAX_ROUGHNESS_LOD).rgb, scene_data.fog_aerial_perspective);
#endif
	}
	if (sc_use_fog_sun_scatter()) {
		vec3 vdir = normalize(vertex);
		uint dcount = sc_directional_lights(scene_data.directional_light_count);
		for (uint i = 0u; i < dcount; i++) {
			vec3 lcol = directional_lights.data[i].color * directional_lights.data[i].energy;
			float sd = max(dot(vdir, directional_lights.data[i].direction), 0.0);
			float sd2 = sd * sd;
			float sd4 = sd2 * sd2;
			fog_color += lcol * (sd4 * sd4) * scene_data.fog_sun_scatter;
		}
	}
	float fog_amount = 0.0;
	float vlen = length(vertex);
	if (sc_use_depth_fog()) {
		float fz = smoothstep(scene_data.fog_depth_begin, scene_data.fog_depth_end, vlen);
		fog_amount = pow(fz, scene_data.fog_depth_curve) * scene_data.fog_density;
	} else {
		fog_amount = 1.0 - exp(min(0.0, -vlen * scene_data.fog_density));
	}
	if (sc_use_fog_height_density()) {
		float y = dot(scene_data.inv_view_matrix[1].xyz, vertex) + scene_data.inv_view_matrix[1].w;
		float vfog = 1.0 - exp(min(0.0, (y - scene_data.fog_height) * scene_data.fog_height_density));
		fog_amount = max(vfog, fog_amount);
	}
	return vec4(fog_color, clamp(fog_amount, 0.0, 1.0));
}
#elif defined(TILE_DO_FOG_T_ONLY)
float ange_legacy_fog_amount(const vec3 vertex) {
	float fog_amount = 0.0;
	float vlen = length(vertex);
	if (sc_use_depth_fog()) {
		float fz = smoothstep(scene_data.fog_depth_begin, scene_data.fog_depth_end, vlen);
		fog_amount = pow(fz, scene_data.fog_depth_curve) * scene_data.fog_density;
	} else {
		fog_amount = 1.0 - exp(min(0.0, -vlen * scene_data.fog_density));
	}
	if (sc_use_fog_height_density()) {
		float y = dot(scene_data.inv_view_matrix[1].xyz, vertex) + scene_data.inv_view_matrix[1].w;
		float vfog = 1.0 - exp(min(0.0, (y - scene_data.fog_height) * scene_data.fog_height_density));
		fog_amount = max(vfog, fog_amount);
	}
	return clamp(fog_amount, 0.0, 1.0);
}

vec3 tile_eval_fog_transmittance(const vec3 vertex, const vec3 view_origin, const vec3 view_ray_dir, const float view_ray_len, const uint flags) {
	if ((flags & ANGE_GBUF_FLAG_FOG_DISABLED) != 0u) {
		return vec3(1.0);
	}
	vec3 fog_T = vec3(1.0);
#ifdef TILE_NATIVE_FOG
	bool use_native_hfog = false;
	float legacy_a = 0.0;
#ifdef TILE_VOLUMETRIC_FOG
	if ((tile_view_features & TILE_NEAR_VOLUMETRIC) != 0u && scene_data.height_fog.control.w > 0.0) {
		use_native_hfog = true;
		fog_T = scene_data.height_fog_view.x > 0.0
				? native_near_fog_transmittance(vertex)
				: native_near_fog_transmittance_ray(gl_FragCoord.xy * scene_data.screen_pixel_size, view_origin, view_ray_dir, view_ray_len);
		if (scene_data.height_fog.options.z == 0.0 && !sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
			legacy_a = ange_legacy_fog_amount(vertex);
			fog_T *= (1.0 - legacy_a);
		}
	} else
#endif
	if ((tile_view_features & TILE_NATIVE_HEIGHT_FOG) != 0u && scene_data.height_fog.options.z > 0.0) {
		use_native_hfog = true;
		fog_T = vec3(scene_data.height_fog_view.x > 0.0
				? native_height_fog_transmittance(vertex)
				: native_height_fog_transmittance_ray(view_origin, view_ray_dir, view_ray_len));
	} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		legacy_a = ange_legacy_fog_amount(vertex);
	}
	if ((tile_view_features & TILE_AERIAL_PERSPECTIVE) != 0u && native_ap_enabled()) {
		vec3 ap_T = (scene_data.height_fog_view.x > 0.0
				? native_ap_process(vertex)
				: native_ap_process_ray(gl_FragCoord.xy * scene_data.screen_pixel_size, view_ray_len)).transmittance;
		if (!use_native_hfog) {
			fog_T = vec3(1.0 - legacy_a);
		}
		fog_T *= ap_T;
		use_native_hfog = true;
	}
	if (!use_native_hfog && legacy_a > 0.0) {
		fog_T = vec3(1.0 - legacy_a);
	}
#else
	if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		float legacy_a = ange_legacy_fog_amount(vertex);
		if (legacy_a > 0.0) {
			fog_T = vec3(1.0 - legacy_a);
		}
	}
#endif
	return fog_T;
}
#endif

#ifdef TILE_PASS_FOG
void main() {
	vec4 g2 = subpassLoad(gbuf2_in);
	uint flags = uint(floor(g2.a * 255.0 + 0.5));
	if ((flags & (ANGE_GBUF_FLAG_VALID | ANGE_GBUF_FLAG_FOG_DISABLED)) != ANGE_GBUF_FLAG_VALID) {
		frag_lighting = vec4(0.0);
		frag_transmittance = vec4(1.0);
		return;
	}
	float raw_depth = subpassLoad(gbuf_depth_in).r;
	if (raw_depth <= 1e-7) {
		frag_lighting = vec4(0.0);
		frag_transmittance = vec4(1.0);
		return;
	}
	vec2 ndc_xy = gl_FragCoord.xy * (2.0 * scene_data.screen_pixel_size) - 1.0;
	vec4 p_view_h = inv_projection_matrix[2] * raw_depth + inv_projection_matrix[3];
	p_view_h.xy += vec2(inv_projection_matrix[0].x, inv_projection_matrix[1].y) * ndc_xy;
	vec3 vertex = p_view_h.xyz / max(p_view_h.w, 1e-6);
#ifdef USE_MULTIVIEW
	vec3 view_origin = scene_data.eye_offset[ViewIndex].xyz;
#else
	vec3 view_origin = vec3(0.0);
#endif
	vec3 view_seg = vertex - view_origin;
	float view_ray_len2 = dot(view_seg, view_seg);
	float view_ray_inv = inversesqrt(max(view_ray_len2, 1e-20));
	float view_ray_len = view_ray_len2 * view_ray_inv;
	vec3 view_ray_dir = view_seg * view_ray_inv;
	float inv_lum = 1.0 / float(sc_luminance_multiplier());
#ifdef TILE_NATIVE_FOG
	AirSegment native_hfog = air_identity();
	bool use_native_hfog = false;
	vec4 legacy_fog = vec4(0.0);
#ifdef TILE_VOLUMETRIC_FOG
	if ((tile_view_features & TILE_NEAR_VOLUMETRIC) != 0u && scene_data.height_fog.control.w > 0.0) {
		use_native_hfog = true;
		native_hfog = scene_data.height_fog_view.x > 0.0
				? native_near_fog(vertex)
				: native_near_fog_ray(gl_FragCoord.xy * scene_data.screen_pixel_size, view_origin, view_ray_dir, view_ray_len, -vertex.z);
		if (scene_data.height_fog.options.z == 0.0 && !sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
			legacy_fog = ange_legacy_fog_process(vertex);
			native_hfog = air_compose(native_hfog, air_from_fog(vec4(legacy_fog.rgb * legacy_fog.a /
					max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - legacy_fog.a)));
		}
	} else
#endif
	if ((tile_view_features & TILE_NATIVE_HEIGHT_FOG) != 0u && scene_data.height_fog.options.z > 0.0) {
		use_native_hfog = true;
		native_hfog = air_from_fog(scene_data.height_fog_view.x > 0.0
				? native_height_fog_process(vertex)
				: native_height_fog_process_ray(view_origin, view_ray_dir, view_ray_len));
	} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		legacy_fog = ange_legacy_fog_process(vertex);
	}
	if ((tile_view_features & TILE_AERIAL_PERSPECTIVE) != 0u && native_ap_enabled()) {
		AirSegment ap = scene_data.height_fog_view.x > 0.0
				? native_ap_process(vertex)
				: native_ap_process_ray(gl_FragCoord.xy * scene_data.screen_pixel_size, view_ray_len);
		if (!use_native_hfog) {
			native_hfog = air_from_fog(vec4(legacy_fog.rgb * legacy_fog.a / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - legacy_fog.a));
		}
		native_hfog = air_compose(native_hfog, ap);
		if (scene_data.aerial_perspective.z > 0.0) {
			native_hfog = ap;
		}
		use_native_hfog = true;
	}
	if (use_native_hfog) {
		float air_debug = scene_data.aerial_perspective.z > 0.0 ? scene_data.aerial_perspective.z : scene_data.height_fog.options.y;
		if (air_debug == 1.0) {
			frag_lighting = vec4(clamp(vec3(native_hfog.transmittance) * inv_lum, vec3(0.0), vec3(65000.0)), 0.0);
			frag_transmittance = vec4(0.0);
		} else if (air_debug == 2.0) {
			frag_lighting = vec4(clamp(native_hfog.inscatter * inv_lum, vec3(0.0), vec3(65000.0)), 0.0);
			frag_transmittance = vec4(0.0);
		} else {
			vec3 fog_L = native_hfog.inscatter * scene_data.emissive_exposure_normalization * inv_lum;
			frag_lighting = vec4(clamp(fog_L, vec3(0.0), vec3(65000.0)), 0.0);
			frag_transmittance = vec4(clamp(native_hfog.transmittance, vec3(0.0), vec3(1.0)), 1.0);
		}
		return;
	} else if (legacy_fog.a > 0.0) {
		frag_lighting = vec4(clamp(legacy_fog.rgb * legacy_fog.a * inv_lum, vec3(0.0), vec3(65000.0)), 0.0);
		frag_transmittance = vec4(vec3(1.0 - legacy_fog.a), 1.0);
		return;
	}
#else
	if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		vec4 legacy_fog = ange_legacy_fog_process(vertex);
		if (legacy_fog.a > 0.0) {
			frag_lighting = vec4(clamp(legacy_fog.rgb * legacy_fog.a * inv_lum, vec3(0.0), vec3(65000.0)), 0.0);
			frag_transmittance = vec4(vec3(1.0 - legacy_fog.a), 1.0);
			return;
		}
	}
#endif
	frag_lighting = vec4(0.0);
	frag_transmittance = vec4(1.0);
}
#else
void main() {
#ifdef TILE_PASS_LOCAL
	// 16x16 light tiles are always 2x2-quad-uniform: skip empty tiles before any G-Buffer load or dFdx/dFdy!
	uint zbin_count = ange_unified.capsule_and_zbin_counts.w;
	if (zbin_count == 0u || (sc_omni_lights(1u) | sc_spot_lights(1u) | sc_area_lights(1u)) == 0u) {
		frag_lighting = vec4(0.0);
		return;
	}
	uint tile_cols = max(ange_unified.capsule_and_zbin_counts.y, 1u);
	uint tile_rows = max(ange_unified.capsule_and_zbin_counts.z, 1u);
	uvec2 tile_xy = min(uvec2(gl_FragCoord.xy * ange_unified.zbin_depth_params.z), uvec2(tile_cols - 1u, tile_rows - 1u));
	uint tile_base = 256u + (tile_xy.y * tile_cols + tile_xy.x) * 4u;
	bool single_word = zbin_count <= 32u;
	uint tile_mask0 = single_word ? zbin_grid.data[tile_base] : 1u;
	if (tile_mask0 == 0u) {
		frag_lighting = vec4(0.0);
		return;
	}
#endif

	vec4 g2 = subpassLoad(gbuf2_in);
	uint flags = uint(floor(g2.a * 255.0 + 0.5));
	float raw_depth = subpassLoad(gbuf_depth_in).r;
#if !defined(TILE_DO_DIR) && !defined(TILE_DO_LOCAL)
	if ((flags & ANGE_GBUF_FLAG_VALID) == 0u) {
		if ((tile_view_features & TILE_SKIP_EMPTY_BLEND) != 0u) {
			discard;
		}
		frag_lighting = vec4(0.0);
		return;
	}
	if (raw_depth <= 1e-7) {
		frag_lighting = vec4(0.0);
		return;
	}
#endif
	// Columns 0 and 1 of inv_projection_matrix have only diagonal [0].x and [1].y non-zero
	// (even with TAA jitter or asymmetric VR frusta), saving 10 FMAs vs full mat4 * vec4.
	vec2 ndc_xy = gl_FragCoord.xy * (2.0 * scene_data.screen_pixel_size) - 1.0;
	vec4 p_view_h = inv_projection_matrix[2] * raw_depth + inv_projection_matrix[3];
	p_view_h.xy += vec2(inv_projection_matrix[0].x, inv_projection_matrix[1].y) * ndc_xy;
	vec3 vertex = p_view_h.xyz / max(p_view_h.w, 1e-6);
#if defined(TILE_DO_DIR) || defined(TILE_DO_LOCAL)
#ifdef TILE_PASS_LOCAL
	bool need_derivatives = (sc_spot_lights(1u) | sc_area_lights(1u) | uint(sc_use_light_projector())) != 0u;
#else
	const bool need_derivatives = true;
#endif
	// Only view specialization and quad-uniform tile rejection precede derivatives.
	vec3 dv_dx = vec3(0.0);
	vec3 dv_dy = vec3(0.0);
	if (need_derivatives) {
		dv_dx = dFdx(vertex);
		dv_dy = dFdy(vertex);
	}
	if ((flags & ANGE_GBUF_FLAG_VALID) == 0u) {
		// A receiver with no lighting contribution preserves the HDR destination.
		if ((tile_view_features & TILE_SKIP_EMPTY_BLEND) != 0u) {
			discard;
		}
		frag_lighting = vec4(0.0);
		return;
	}

	if (raw_depth <= 1e-7) {
		frag_lighting = vec4(0.0);
		return;
	}
#endif

#ifdef TILE_PASS_LOCAL
	float view_dist = max(-vertex.z, 0.05);
	int z_slice = clamp(int(floor(log2(view_dist) * ange_unified.zbin_depth_params.x + ange_unified.zbin_depth_params.y)), 0, 63);
	uint min_slot = zbin_grid.data[128u + uint(z_slice) * 2u + 0u];
	uint max_slot = zbin_grid.data[128u + uint(z_slice) * 2u + 1u];
	if (min_slot > max_slot || min_slot >= 128u) {
		frag_lighting = vec4(0.0);
		return;
	}
	uint w0 = min_slot >> 5u;
	uint w1 = min(max_slot, 127u) >> 5u;
	uint active_mask0 = 0u;
	if (single_word) {
		active_mask0 = tile_mask0 & (~0u << (min_slot & 31u));
		uint top_bit = min(max_slot, 31u);
		if (top_bit < 31u) {
			active_mask0 &= ((1u << (top_bit + 1u)) - 1u);
		}
		if (active_mask0 == 0u) {
			frag_lighting = vec4(0.0);
			return;
		}
	}
#endif

	vec4 g0 = subpassLoad(gbuf0_in);
	vec4 g1 = subpassLoad(gbuf1_in);

	vec3 albedo = g0.rgb;
	float roughness = clamp(g0.a, 0.0, 1.0);
	vec3 N = ange_oct_unpack_normal(g1.rg);
#ifdef TILE_EXTENDED_SHADING
	const bool has_foliage = (tile_view_features & TILE_HAS_FOLIAGE) != 0u;
	const bool has_clearcoat = (tile_view_features & TILE_HAS_CLEARCOAT) != 0u;
	const bool has_character = (tile_view_features & TILE_HAS_CHARACTER) != 0u;
	const bool has_any_extended = has_foliage || has_clearcoat || has_character;
	uint shading_model = has_any_extended ? uint(floor(g1.a * 3.0 + 0.5)) : ANGE_SHADING_STANDARD_PBR;

	float mat_ao = g2.r;
	float metallic = 0.0;
	float specular = 0.5;
	float ao_light_affect = 0.0;

	if (shading_model == ANGE_SHADING_STANDARD_PBR) {
		metallic = g1.b;
		specular = g2.g;
		ao_light_affect = g2.b;
	} else if (has_foliage && shading_model == ANGE_SHADING_TWO_SIDED_FOLIAGE) {
		metallic = 0.0;
		ao_light_affect = g2.g;
		specular = g2.b;
	} else if (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT) {
		uint coat = uint(round(g1.b * 1023.0));
		uint base = uint(round(g2.b * 255.0));
		metallic = g2.g;
		float s = float(base & 15u);
		specular = s <= 8.0 ? s / 16.0 : 0.5 + (s - 8.0) / 14.0;
		ao_light_affect = float(base >> 4u) / 15.0;
		g1.b = float(coat & 31u) / 31.0;
		g2.g = float(coat >> 5u) / 31.0;
	} else if (has_character) {
		metallic = g1.b;
		specular = 0.5;
	} else {
		metallic = g1.b;
		specular = g2.g;
		ao_light_affect = g2.b;
	}
#else
	const bool has_foliage = false;
	const bool has_clearcoat = false;
	const bool has_character = false;
	uint shading_model = ANGE_SHADING_STANDARD_PBR;
	float mat_ao = g2.r;
	float metallic = g1.b;
	float specular = g2.g;
	float ao_light_affect = g2.b;
#endif

#ifdef USE_MULTIVIEW
	vec3 view_origin = scene_data.eye_offset[ViewIndex].xyz;
#else
	vec3 view_origin = vec3(0.0);
#endif
	vec3 view_seg = vertex - view_origin;
	float view_ray_len2 = dot(view_seg, view_seg);
	float view_ray_inv = inversesqrt(max(view_ray_len2, 1e-20));
	float view_ray_len = view_ray_len2 * view_ray_inv;
	vec3 view_ray_dir = view_seg * view_ray_inv;
	vec3 V = projection_matrix[3][3] > 0.5 ? vec3(0, 0, 1) : -view_ray_dir;
#ifndef TILE_PASS_LOCAL
	float view_dist = max(-vertex.z, 0.05);
#endif

#if defined(TILE_DO_DIR) || defined(TILE_DO_LOCAL)
	// Reconstruct unperturbed geometric triangle normal from R32_SFLOAT view-space position derivatives
	// (falling back to N at silhouettes) for shadow normal-bias parity with Forward rendering.
	// Skip cross/inversesqrt when shadows & contact shadows cannot execute on this pixel.
	vec3 geo_N = N;
#ifndef TILE_PASS_LOCAL
	uint zbin_count = ange_unified.capsule_and_zbin_counts.w;
#endif
	if (need_derivatives && (flags & ANGE_GBUF_FLAG_SHADOWS_DISABLED) == 0u
#ifdef TILE_DO_DIR
			&& ((tile_view_features & (TILE_DIRECTIONAL_SHADOWS | TILE_CONTACT_SHADOWS)) != 0u
#ifdef TILE_DO_LOCAL
					|| zbin_count > 0u
#endif
			)
#endif
	) {
		vec3 geo_raw = cross(dv_dx, dv_dy);
		float geo_len2 = dot(geo_raw, geo_raw);
		float max_deriv2 = max(dot(dv_dx, dv_dx), dot(dv_dy, dv_dy));
		if (geo_len2 > 1e-12 && max_deriv2 < 0.025 * view_dist * view_dist) {
			geo_N = geo_raw * inversesqrt(geo_len2);
			if (dot(geo_N, N) < 0.0) {
				geo_N = -geo_N;
			}
		}
	}
#endif

	float dielectric_f0 = 0.16 * specular * specular;
	vec3 f0 = mix(vec3(dielectric_f0), albedo, vec3(metallic));
#ifdef TILE_EXTENDED_SHADING
	if (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && g1.b > 0.001) {
		vec3 f0_cc = clamp(f0 * (f0 * (0.941892 - 0.263008 * f0) + 0.346479) - 0.0285998, vec3(0.0), vec3(1.0));
		f0 = mix(f0, f0_cc, g1.b);
	}
#endif

	// Hoist light-independent view BRDF terms once per pixel; compute Kulla-Conty lazily on first lit specular.
	float ndotv_raw = dot(N, V);
	float ndotv_px = clamp(ndotv_raw, 0.0, 1.0);
	vec3 world_pos = vec3(0.0);
	bool have_world_pos = false;
	vec4 prev_clip_pos = vec4(0.0);
	bool have_prev_clip = false;
#if defined(TILE_DO_DIR) || defined(TILE_DO_LOCAL)
	vec3 diffuse_light = vec3(0.0);
	vec3 direct_specular_light = vec3(0.0);
	float ndotv_brdf = max(ndotv_raw, 1e-4);
	float fdv_s5_px = ange_schlick5(ndotv_brdf);
	float r_clamped_px = max(roughness, 0.045);
	float alpha_px = r_clamped_px * r_clamped_px;
	float f90_px = clamp(dot(f0, vec3(50.0 * 0.33)), metallic, 1.0);
	vec2 kc_ev_clamped = vec2(1.0);
	bool have_kc_ev = false;
	vec3 kc_prefactor_px = vec3(0.0);
	bool have_kc_prefactor = false;
	uint receiver_mask = tile_lighting.receiver_masks[flags >> 5u];
#endif

#ifdef TILE_DO_DIR
	// 1. Directional Lights + D32_SFLOAT 2048^2 PCSS Variable-Penumbra Shadows + Screen-Space Contact Shadows:
	uint dir_count = sc_directional_lights(scene_data.directional_light_count);
	for (uint i = 0u; i < dir_count; i++) {
		if ((directional_lights.data[i].mask & receiver_mask) == 0u) {
			continue;
		}
		// DirectionalLightData.direction is pre-normalized in LightStorage::update_light_buffers.
		vec3 L = directional_lights.data[i].direction;
		float size_A = sc_use_light_soft_shadows() ? clamp(directional_lights.data[i].size, 0.0, 1.0) : 0.0;
		// These two BRDFs have zero response outside the finite light's hemisphere.
		// Characters and two-sided materials also receive wrapped or transmitted light.
		if ((!(has_foliage || has_character) || shading_model == ANGE_SHADING_STANDARD_PBR || shading_model == ANGE_SHADING_CLEARCOAT) && dot(N, L) + size_A <= 0.0) {
			continue;
		}
		float shadow = 1.0;
		if ((tile_view_features & TILE_DIRECTIONAL_SHADOWS) != 0u && (flags & ANGE_GBUF_FLAG_SHADOWS_DISABLED) == 0u && directional_lights.data[i].shadow_opacity > 0.001) {
			float s_pssm = ange_eval_directional_pssm_shadow(i, vertex, geo_N, scene_data.taa_frame_count);
			if ((tile_view_features & TILE_CONTACT_SHADOWS) != 0u && view_dist < 45.0 && s_pssm > 0.02 && (!has_foliage || shading_model != ANGE_SHADING_TWO_SIDED_FOLIAGE) && dot(geo_N, L) > 0.02) {
				if (!have_world_pos) {
					world_pos = ange_inv_view_point(vertex);
					have_world_pos = true;
				}
				if (!have_prev_clip) {
					prev_clip_pos = ange_unified.prev_view_proj * vec4(world_pos, 1.0);
					have_prev_clip = true;
				}
				// inv_view_matrix 3x3 is orthonormalized in RendererSceneCull; inputs are unit vectors.
				vec3 cs_world_geo_N = ange_inv_view_dir(geo_N);
				vec4 cs_clip_dir = (i == 0u) ? ange_unified.primary_sun_prev_clip_dir : (ange_unified.prev_view_proj * vec4(ange_inv_view_dir(L), 0.0));
				s_pssm *= ange_eval_screen_contact_shadow(prev_clip_pos, cs_world_geo_N, cs_clip_dir, view_dist, scene_data.taa_frame_count, dot(geo_N, V));
			}
			shadow = mix(1.0, s_pssm, directional_lights.data[i].shadow_opacity);
		}
		if (i == 0u && shadow > 1e-5 && (tile_view_features & TILE_CLOUD_SHADOW) != 0u) {
			if (!have_world_pos) {
				world_pos = ange_inv_view_point(vertex);
				have_world_pos = true;
			}
			shadow *= sample_unified_cloud_transmittance(world_pos, ange_inv_view_dir(L));
		}

		if (shadow > 1e-5) {
			vec3 l_rad = directional_lights.data[i].color * directional_lights.data[i].energy;
			ange_eval_direct_brdf(
					N, V, L, size_A, l_rad, shadow, directional_lights.data[i].specular,
					shading_model, albedo, roughness, r_clamped_px, alpha_px, metallic, f0, f90_px,
					ndotv_brdf, fdv_s5_px, kc_ev_clamped, have_kc_ev, kc_prefactor_px, have_kc_prefactor, g1.b, g2.g, g2.b,
					diffuse_light, direct_specular_light);
		}
	}
#endif

#ifdef TILE_DO_LOCAL
	// 2. Z-Binned Unlimited Local Lights (Omni, Spot, Area LTC):
	bool have_local_ign = false;
	float local_ign_sr = 0.0;
	float local_ign_cr = 1.0;
#ifdef TILE_PASS_LOCAL
	{
		{
			{
				[[dont_unroll]] for (uint w = w0; w <= w1; w++) {
					uint mask = (single_word && w == 0u) ? active_mask0 : zbin_grid.data[tile_base + w];
					if (!single_word) {
						if (w == w0) {
							mask &= (~0u << (min_slot & 31u));
						}
						if (w == w1) {
							uint top_bit = max_slot & 31u;
							if (top_bit < 31u) {
								mask &= ((1u << (top_bit + 1u)) - 1u);
							}
						}
					}
#else
	if (zbin_count > 0u && (sc_omni_lights(1u) | sc_spot_lights(1u) | sc_area_lights(1u)) != 0u) {
		uint tile_cols = max(ange_unified.capsule_and_zbin_counts.y, 1u);
		uint tile_rows = max(ange_unified.capsule_and_zbin_counts.z, 1u);
		uvec2 tile_xy = min(uvec2(gl_FragCoord.xy * ange_unified.zbin_depth_params.z), uvec2(tile_cols - 1u, tile_rows - 1u));
		uint tile_base = 256u + (tile_xy.y * tile_cols + tile_xy.x) * 4u;

		// For <=32 local lights (the common mobile case), one tile-coherent word0 load lets empty tiles skip log2(view_dist) + Z-bin loads.
		bool single_word = zbin_count <= 32u;
		uint tile_mask0 = single_word ? zbin_grid.data[tile_base] : 1u;
		if (tile_mask0 != 0u) {
			int z_slice = clamp(int(floor(log2(view_dist) * ange_unified.zbin_depth_params.x + ange_unified.zbin_depth_params.y)), 0, 63);
			uint min_slot = zbin_grid.data[128u + uint(z_slice) * 2u + 0u];
			uint max_slot = zbin_grid.data[128u + uint(z_slice) * 2u + 1u];

			if (min_slot <= max_slot && min_slot < 128u) {
				uint w0 = min_slot >> 5u;
				uint w1 = min(max_slot, 127u) >> 5u;
				[[dont_unroll]] for (uint w = w0; w <= w1; w++) {
					uint mask = (single_word && w == 0u) ? tile_mask0 : zbin_grid.data[tile_base + w];
					if (w == w0) {
						mask &= (~0u << (min_slot & 31u));
					}
					if (w == w1) {
						uint top_bit = max_slot & 31u;
						if (top_bit < 31u) {
							mask &= ((1u << (top_bit + 1u)) - 1u);
						}
					}
#endif
					while (mask != 0u) {
						int bit_idx = findLSB(mask);
						mask &= (mask - 1u);
						uint slot = (w << 5u) + uint(bit_idx);
						uint packed = zbin_grid.data[slot];
						uint ltype = packed >> 30u;
						uint idx = packed & 0x3FFFFFFFu;

						// Share one punctual BRDF call site across Omni & Spot to eliminate a duplicate ~350-inst inlined copy.
						bool eval_punctual = false;
						vec3 p_ldir = vec3(0.0);
						float p_sz = 0.0;
						vec3 p_radiance = vec3(0.0);
						float p_att_shadow = 0.0;
						float p_spec_amount = 0.0;

						if (sc_omni_lights(1u) != 0u && ltype == 0u) {
							if ((omni_lights.data[idx].mask & receiver_mask) == 0u) {
								continue;
							}
							// Omni Light — reject out-of-range and backfacing pixels before sqrt/pow.
							vec3 rel = omni_lights.data[idx].position - vertex;
							float dist_sq = dot(rel, rel);
							float inv_r = omni_lights.data[idx].inv_radius;
							if (dist_sq * (inv_r * inv_r) >= 1.0 || dist_sq <= 1e-8) {
								continue;
							}
							bool one_sided = !(has_foliage || has_character) || shading_model == ANGE_SHADING_STANDARD_PBR || shading_model == ANGE_SHADING_CLEARCOAT;
							bool has_soft_size = sc_use_light_soft_shadows() && omni_lights.data[idx].size > 0.0;
							if (one_sided && !has_soft_size && dot(N, rel) <= 0.0) {
								continue;
							}
							float inv_dist = inversesqrt(dist_sq);
							float dist = dist_sq * inv_dist;
							float att = ange_omni_attenuation_sq(dist_sq, dist, inv_r, omni_lights.data[idx].attenuation);
							if (att > 1e-4) {
								vec3 ldir = rel * inv_dist;
								float sz = 0.0;
								if (has_soft_size) {
									float t = omni_lights.data[idx].size / max(0.001, dist);
									sz = max(1.0 - inversesqrt(1.0 + t * t), 0.0);
									if (one_sided && dot(N, ldir) + sz <= 0.0) {
										continue;
									}
								}
								float shadow = 1.0;
								if ((flags & ANGE_GBUF_FLAG_SHADOWS_DISABLED) == 0u && omni_lights.data[idx].shadow_opacity > 0.001) {
									vec2 texel_sz = scene_data.shadow_atlas_pixel_size;
									vec4 uv_rect = omni_lights.data[idx].atlas_rect;
									uv_rect.xy += texel_sz;
									uv_rect.zw -= texel_sz * 2.0;
									vec2 flip_ofs = omni_lights.data[idx].direction.xy;
									mat3 shadow_rot = mat3(omni_lights.data[idx].shadow_matrix);
									vec3 local_v = shadow_rot * (-rel);
									float slen2 = dot(local_v, local_v);
									float inv_slen = inversesqrt(max(slen2, 1e-10));
									float slen = slen2 * inv_slen;
									vec3 sdir = local_v * inv_slen;
									vec3 local_n = shadow_rot * N;
									vec3 nbias = local_n * omni_lights.data[idx].shadow_normal_bias * (1.0 - abs(dot(local_n, sdir)));
									vec3 ssample = normalize(sdir + nbias);
									if (ssample.z >= 0.0) {
										uv_rect.xy += flip_ofs;
										flip_ofs *= -1.0;
									}
									ssample.z = 1.0 + abs(ssample.z);
									vec2 pos = ssample.xy / ssample.z;
									float sdepth = 1.0 - (slen - omni_lights.data[idx].shadow_bias) * omni_lights.data[idx].inv_radius;
									ange_ensure_local_ign(sc_soft_shadow_samples(), have_local_ign, local_ign_sr, local_ign_cr);
									shadow = mix(1.0, ange_sample_omni_dp_pcf(shadow_atlas, omni_lights.data[idx].soft_shadow_scale / ssample.z, pos, uv_rect, flip_ofs, sdepth, local_ign_sr, local_ign_cr), omni_lights.data[idx].shadow_opacity);
								}
								float att_shadow = att * shadow;
								if (att_shadow > 1e-5) {
									vec3 radiance = omni_lights.data[idx].color;
									if (sc_use_light_projector() && omni_lights.data[idx].projector_rect != vec4(0.0)) {
										radiance *= sample_omni_projector(idx, vertex, dv_dx, dv_dy);
									}
									eval_punctual = true;
									p_ldir = ldir;
									p_sz = sz;
									p_radiance = radiance;
									p_att_shadow = att_shadow;
									p_spec_amount = omni_lights.data[idx].specular_amount;
								}
							}
						} else if (sc_spot_lights(1u) != 0u && ltype == 1u) {
							if ((spot_lights.data[idx].mask & receiver_mask) == 0u) {
								continue;
							}
							// Spot Light — reject range^2, backface, and outer cone before pow().
							vec3 rel = spot_lights.data[idx].position - vertex;
							float dist_sq = dot(rel, rel);
							float inv_r = spot_lights.data[idx].inv_radius;
							if (dist_sq * (inv_r * inv_r) >= 1.0 || dist_sq <= 1e-8) {
								continue;
							}
							bool one_sided = !(has_foliage || has_character) || shading_model == ANGE_SHADING_STANDARD_PBR || shading_model == ANGE_SHADING_CLEARCOAT;
							bool has_soft_size = sc_use_light_soft_shadows() && spot_lights.data[idx].size > 0.0;
							if (one_sided && !has_soft_size && dot(N, rel) <= 0.0) {
								continue;
							}
							float inv_dist = inversesqrt(dist_sq);
							vec3 ldir = rel * inv_dist;
							float cone_angle = spot_lights.data[idx].cone_angle;
							float cos_angle = dot(-ldir, spot_lights.data[idx].direction);
							if (cos_angle <= cone_angle) {
								continue;
							}
							float dist = dist_sq * inv_dist;
							float sz = 0.0;
							if (has_soft_size) {
								float t = spot_lights.data[idx].size / max(0.001, dist);
								sz = max(1.0 - inversesqrt(1.0 + t * t), 0.0);
								if (one_sided && dot(N, ldir) + sz <= 0.0) {
									continue;
								}
							}
							float att = ange_omni_attenuation_sq(dist_sq, dist, inv_r, spot_lights.data[idx].attenuation);
							float srim = max(1e-4, (1.0 - cos_angle) / max(1.0 - cone_angle, 1e-4));
							att *= 1.0 - pow(srim, spot_lights.data[idx].cone_attenuation);
							if (att > 1e-4) {
								float shadow = 1.0;
								if ((flags & ANGE_GBUF_FLAG_SHADOWS_DISABLED) == 0u && spot_lights.data[idx].shadow_opacity > 0.001) {
									vec3 nbias = geo_N * dist * spot_lights.data[idx].shadow_normal_bias * (1.0 - abs(dot(geo_N, ldir)));
									vec4 splane = spot_lights.data[idx].shadow_matrix * vec4(vertex + nbias, 1.0);
									splane.z += spot_lights.data[idx].shadow_bias;
									splane /= max(splane.w, 1e-6);
									vec3 suv = vec3(splane.xy * spot_lights.data[idx].atlas_rect.zw + spot_lights.data[idx].atlas_rect.xy, splane.z);
									vec2 depth_gradient = ange_spot_depth_gradient(idx, geo_N, nbias - rel, dist, cone_angle);
									ange_ensure_local_ign(sc_soft_shadow_samples(), have_local_ign, local_ign_sr, local_ign_cr);
									shadow = mix(1.0, ange_sample_local_pcf(shadow_atlas, spot_lights.data[idx].soft_shadow_scale * scene_data.shadow_atlas_pixel_size, suv, depth_gradient, spot_lights.data[idx].atlas_rect, local_ign_sr, local_ign_cr), spot_lights.data[idx].shadow_opacity);
								}
								float att_shadow = att * shadow;
								if (att_shadow > 1e-5) {
									vec3 radiance = spot_lights.data[idx].color;
									if (sc_use_light_projector() && spot_lights.data[idx].projector_rect != vec4(0.0)) {
										radiance *= sample_spot_projector(idx, vertex, dv_dx, dv_dy);
									}
									eval_punctual = true;
									p_ldir = ldir;
									p_sz = sz;
									p_radiance = radiance;
									p_att_shadow = att_shadow;
									p_spec_amount = spot_lights.data[idx].specular_amount;
								}
							}
#ifdef TILE_AREA_LIGHTS
						} else if (sc_area_lights(1u) != 0u && ltype == 2u) {
							if ((area_lights.data[idx].mask & receiver_mask) == 0u) {
								continue;
							}
							// Area Light (LTC)
							vec3 aw = area_lights.data[idx].area_width;
							vec3 ah = area_lights.data[idx].area_height;
							if (dot(aw, aw) > 1e-6 && dot(ah, ah) > 1e-6 && dot(area_lights.data[idx].direction, vertex - area_lights.data[idx].position) > 0.0) {
								float a_half = length(aw) * 0.5;
								float b_half = length(ah) * 0.5;
								vec3 l2v = vertex - area_lights.data[idx].position;
								vec3 p_loc = vec3(dot(l2v, normalize(aw)), dot(l2v, normalize(ah)), dot(l2v, -area_lights.data[idx].direction));
								vec3 cp = vec3(clamp(p_loc.x, -a_half, a_half), clamp(p_loc.y, -b_half, b_half), 0.0);
								float adist = length(cp - p_loc);
								float att_raw = ange_omni_attenuation(adist, area_lights.data[idx].inv_radius, area_lights.data[idx].attenuation);
								float att_ltc = att_raw * adist * adist;
								if (att_raw > 1e-4) {
									if (sc_tile_area_shadows() && (flags & ANGE_GBUF_FLAG_SHADOWS_DISABLED) == 0u && area_lights.data[idx].shadow_opacity > 0.001) {
										ange_ensure_local_ign(sc_soft_shadow_samples() | sc_penumbra_shadow_samples(), have_local_ign, local_ign_sr, local_ign_cr);
										att_ltc *= ange_area_shadow(idx, vertex, geo_N, local_ign_sr, local_ign_cr);
									}
									vec3 pts[4];
									vec3 hw = aw * 0.5;
									vec3 hh = ah * 0.5;
									pts[0] = area_lights.data[idx].position - hw - hh - vertex;
									pts[1] = area_lights.data[idx].position + hw - hh - vertex;
									pts[2] = area_lights.data[idx].position + hw + hh - vertex;
									pts[3] = area_lights.data[idx].position - hw + hh - vertex;
									float ltc_diff = 0.0;
									vec3 ltc_diff_tex = vec3(1.0);
									float ltc_spec = 0.0;
									vec3 ltc_spec_tex = vec3(1.0);
									vec2 ltc_fres = vec2(0.0);
									vec4 area_rect = (tile_view_features & TILE_AREA_TEXTURE) != 0u ? area_lights.data[idx].projector_rect : vec4(0.0);
									float max_mip = area_lights.data[idx].cone_angle;
									vec3 radiance = area_lights.data[idx].color * att_ltc;
									vec3 area_specular = vec3(0.0);
									float base_transmission = 1.0;
#ifdef TILE_EXTENDED_SHADING
									uint lobe_count = has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && g1.b > 0.0 ? 2u : 1u;
									// Evaluate both GGX lobes at the same call site to keep the tile shader small.
									[[dont_unroll]] for (uint lobe = 0u; lobe < lobe_count; lobe++) {
										float lobe_roughness = lobe == 0u ? max(roughness, 0.045) : sqrt(mix(0.001, 0.1, g2.g));
										ltc_evaluate_specular(N, V, lobe_roughness, pts, area_rect, max_mip, area_light_atlas, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP, SAMPLER_LINEAR_CLAMP, ltc_lut1, ltc_lut2, ltc_spec, ltc_fres, ltc_spec_tex);
										if (lobe == 0u) {
											area_specular = ltc_spec * ltc_spec_tex * (f0 * max(ltc_fres.x, 0.0) + (f90_px - f0) * max(ltc_fres.y, 0.0));
										} else {
											float fresnel = clamp(dot(vec2(0.04, 0.96), max(ltc_fres, vec2(0.0))) * g1.b, 0.0, 1.0);
											base_transmission = 1.0 - fresnel;
											area_specular = mix(area_specular, ltc_spec * ltc_spec_tex, fresnel);
										}
									}
#else
									ltc_evaluate_specular(N, V, max(roughness, 0.045), pts, area_rect, max_mip, area_light_atlas, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP, SAMPLER_LINEAR_CLAMP, ltc_lut1, ltc_lut2, ltc_spec, ltc_fres, ltc_spec_tex);
									area_specular = ltc_spec * ltc_spec_tex * (f0 * max(ltc_fres.x, 0.0) + (f90_px - f0) * max(ltc_fres.y, 0.0));
#endif
									ltc_evaluate(N, V, mat3(1.0), pts, area_rect, max_mip, area_light_atlas, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP, ltc_diff, ltc_diff_tex);
									// The final diffuse composite applies (1 - metallic) once for every light type.
									diffuse_light += ltc_diff * ltc_diff_tex * radiance * base_transmission;
									direct_specular_light += area_specular * radiance * area_lights.data[idx].specular_amount;
								}
							}
#endif
						}
						if ((sc_omni_lights(1u) | sc_spot_lights(1u)) != 0u && eval_punctual) {
							ange_eval_direct_brdf(
									N, V, p_ldir, p_sz, p_radiance, p_att_shadow, p_spec_amount,
									shading_model, albedo, roughness, r_clamped_px, alpha_px, metallic, f0, f90_px,
									ndotv_brdf, fdv_s5_px, kc_ev_clamped, have_kc_ev, kc_prefactor_px, have_kc_prefactor, g1.b, g2.g, g2.b,
									diffuse_light, direct_specular_light);
						}
					}
				}
			}
		}
	}
#endif

#if defined(TILE_DO_DIR) || defined(TILE_DO_LOCAL)
	// Fold direct diffuse & specular into one vector before GI/fog to shrink live register footprint.
	vec3 direct_lit = diffuse_light * albedo * (1.0 - metallic) + direct_specular_light;
#endif

#if !defined(TILE_DO_INDIRECT)
	// Split direct pass (TILE_PASS_DIR / TILE_PASS_LOCAL): zero-lit or shadowed pixels skip AO (& optional fog_T) completely.
	if (all(lessThanEqual(direct_lit, vec3(0.0)))) {
		frag_lighting = vec4(0.0);
		return;
	}
	float direct_ao = 1.0;
	if (ao_light_affect > 1e-4) {
		float cap_ao = 1.0;
		if ((tile_view_features & TILE_CAPSULE_AO) != 0u) {
			if (!have_world_pos) {
				world_pos = ange_inv_view_point(vertex);
				have_world_pos = true;
			}
			cap_ao = ange_eval_capsule_ambient_ao(world_pos, ange_inv_view_dir(N));
		}
		float combined_ao = mat_ao * cap_ao;
		if ((flags & ANGE_GBUF_FLAG_AMBIENT_DISABLED) == 0u) {
			float screen_ao = 1.0;
			if (ange_screen_gi_enabled()) {
				if (!have_world_pos) {
					world_pos = ange_inv_view_point(vertex);
					have_world_pos = true;
				}
				if (!have_prev_clip) {
					prev_clip_pos = ange_unified.prev_view_proj * vec4(world_pos, 1.0);
					have_prev_clip = true;
				}
				screen_ao = ange_sample_screen_ao_only_clip(world_pos, prev_clip_pos);
			}
			combined_ao = clamp(mat_ao * screen_ao * cap_ao, 0.04, 1.0);
		}
		direct_ao = mix(1.0, combined_ao, ao_light_affect);
	}
#ifdef TILE_DO_FOG_T_ONLY
	vec3 fog_T = tile_eval_fog_transmittance(vertex, view_origin, view_ray_dir, view_ray_len, flags);
	vec3 out_rgb = (direct_lit * direct_ao / float(sc_luminance_multiplier())) * fog_T;
#else
	vec3 out_rgb = (direct_lit * direct_ao) / float(sc_luminance_multiplier());
#endif
	frag_lighting = vec4(clamp(out_rgb, vec3(0.0), vec3(65000.0)), 0.0);
}
#else
	vec3 ambient_light = vec3(0.0);
	vec3 indirect_specular_light = vec3(0.0);

	// 3. Zero-Bake Real-Time Hybrid GI + Multi-Bounce Colored AO + Sky/Probe Specular IBL:
	vec3 world_normal = vec3(0.0, 1.0, 0.0);
	bool need_world_space = (flags & ANGE_GBUF_FLAG_AMBIENT_DISABLED) == 0u || (tile_view_features & TILE_CAPSULE_AO) != 0u;
	if (need_world_space) {
		if (!have_world_pos) {
			world_pos = ange_inv_view_point(vertex);
		}
		world_normal = ange_inv_view_dir(N);
	}
	float capsule_ambient_ao = (tile_view_features & TILE_CAPSULE_AO) != 0u ? ange_eval_capsule_ambient_ao(world_pos, world_normal) : 1.0;
	float combined_ao = mat_ao * capsule_ambient_ao;
	if ((flags & ANGE_GBUF_FLAG_AMBIENT_DISABLED) == 0u) {
		vec3 gi_diffuse_irr = vec3(0.0);
		vec3 world_bent_n = world_normal;
		float sky_vis = 1.0;
		vec4 aperture, rough_surface;
		vec3 colored_ao;
		ange_evaluate_hybrid_gi_clip(
				world_pos,
				have_prev_clip,
				prev_clip_pos,
				world_normal,
				mat_ao,
				capsule_ambient_ao,
				albedo,
				gi_diffuse_irr,
				world_bent_n,
				sky_vis,
				combined_ao,
				aperture, rough_surface, colored_ao);

		// Combine ANGE's sky octmap + sculptural hemisphere shaping along GI bent-normal with real-time multi-bounce GI:
		vec3 base_env_amb = vec3(0.0);
		if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) && sc_scene_use_ambient_cubemap()) {
			float sky_mix = scene_data.ambient_color_sky_mix;
			vec3 flat_amb = vec3(0.0);
			if (sky_mix < 1.0 - 1e-4) {
				float bent_hemi = clamp(world_bent_n.y * 0.5 + 0.5, 0.0, 1.0);
				flat_amb = scene_data.ambient_light_color_energy.rgb * mix(vec3(0.80, 0.76, 0.72), vec3(1.03, 1.04, 1.06), bent_hemi);
			}
			if (sky_mix > 1e-4) {
				vec3 bent_view_n = ange_view_dir(world_bent_n);
				vec3 amb_dir = scene_data.radiance_inverse_xform * bent_view_n;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
				vec3 oct_amb = sample_sky_radiance(amb_dir, MAX_ROUGHNESS_LOD, 0.0).rgb;
#else
				vec3 oct_amb = sample_sky_radiance(amb_dir, 0.0, MAX_ROUGHNESS_LOD).rgb;
#endif
				oct_amb *= scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a;
				base_env_amb = (sky_mix >= 1.0 - 1e-4) ? oct_amb : mix(flat_amb, oct_amb, sky_mix);
			} else {
				base_env_amb = flat_amb;
			}
			gi_diffuse_irr += ange_sky_irradiance(base_env_amb, sky_vis, aperture) * colored_ao;
		} else if (!ange_world_gi_enabled() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
			base_env_amb = scene_data.ambient_light_color_energy.rgb;
			gi_diffuse_irr += ange_sky_irradiance(base_env_amb, sky_vis, aperture) * colored_ao;
		}
		ambient_light = gi_diffuse_irr * albedo * (1.0 - metallic);

		// Resolve local coverage before fetching sky radiance.
		bool has_base_spec = (specular > 0.0 || metallic > 0.0);
#ifdef TILE_EXTENDED_SHADING
		bool has_coat_spec = (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && g1.b > 0.001);
#else
		const bool has_coat_spec = false;
#endif
		vec3 raw_ref_vec = vec3(0.0);
		bool use_specular_occlusion = (flags & ANGE_GBUF_FLAG_SPECULAR_OCCLUSION_DISABLED) == 0u;
		vec3 world_ref_vec = vec3(0.0, 1.0, 0.0);
		uint count = 0u;
		float ndotv = ndotv_px;
		float material_visibility = use_specular_occlusion ? mat_ao : 1.0;
		if (has_base_spec || has_coat_spec) {
			raw_ref_vec = reflect(-V, N);
			if ((tile_view_features & TILE_WORLD_REFLECTIONS) != 0u || use_specular_occlusion) {
				world_ref_vec = ange_inv_view_dir(raw_ref_vec);
			}
			count = sc_reflection_probes(min(tile_lighting.probe_count, 8u));
		}

		if (has_base_spec) {
			vec3 ref_vec = normalize(mix(raw_ref_vec, N, roughness * roughness));
			float horizon = min(1.0 + dot(ref_vec, N), 1.0);

			vec4 local_reflection = vec4(0.0);
			float ibl_lod = sqrt(roughness) * MAX_ROUGHNESS_LOD;
			for (uint i = 0u; i < count && local_reflection.a < 1.0; i++) {
				ange_accumulate_reflection(tile_lighting.probe_count - 1u - i, vertex, ref_vec, ibl_lod, local_reflection);
			}
			if (local_reflection.a > 0.0 && use_specular_occlusion) {
				local_reflection.rgb *= ange_contact_specular_occlusion(ndotv, combined_ao, roughness);
			}
#ifdef TILE_WORLD_REFLECTIONS_ENABLED
			if ((tile_view_features & TILE_WORLD_REFLECTIONS) != 0u) {
				ange_reflect_world(world_pos, world_normal, world_ref_vec, roughness, max(f0.r, max(f0.g, f0.b)), material_visibility, rough_surface, local_reflection);
			}
#endif
			if (local_reflection.a < 1.0) {
				if (sc_scene_use_reflection_cubemap()) {
					vec3 sky_ref = scene_data.radiance_inverse_xform * ref_vec;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
					float lod_i;
					float blend = modf(ibl_lod, lod_i);
					vec3 sa = sample_sky_radiance(sky_ref, lod_i, 0.0).rgb;
					if (blend > 0.0) {
						vec3 sb = sample_sky_radiance(sky_ref, min(lod_i + 1.0, MAX_ROUGHNESS_LOD), 0.0).rgb;
						indirect_specular_light = mix(sa, sb, blend);
					} else {
						indirect_specular_light = sa;
					}
#else
					indirect_specular_light = sample_sky_radiance(sky_ref, 0.0, ibl_lod).rgb;
#endif
					indirect_specular_light *= scene_data.IBL_exposure_normalization * (horizon * horizon) * scene_data.ambient_light_color_energy.a;
				} else {
					indirect_specular_light = ange_unified.flat_reflection.rgb * (horizon * horizon);
				}
			}

			// Lazarov env BRDF + Kulla-Conty IBL multi-scattering + Bent-Normal Specular Cone Occlusion:
			const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
			const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
			vec4 r_env = roughness * c0 + c1;
			float a004 = min(r_env.x * r_env.x, exp2(-9.28 * ndotv)) * r_env.x + r_env.y;
			vec2 env_ab = vec2(-1.04, 1.04) * a004 + r_env.zw;
			vec3 single_ibl_brdf = env_ab.x * f0 + env_ab.y * clamp(50.0 * f0.g, metallic, 1.0);
#if defined(TILE_DO_DIR) || defined(TILE_DO_LOCAL)
			vec2 kc_ev = (roughness >= 0.045 && have_kc_ev)
					? kc_ev_clamped
					: textureLod(sampler2D(kulla_conty_lut, SAMPLER_LINEAR_CLAMP), vec2(clamp(ndotv, 0.01, 0.99), clamp(roughness, 0.01, 0.99)), 0.0).rg;
#else
			vec2 kc_ev = textureLod(sampler2D(kulla_conty_lut, SAMPLER_LINEAR_CLAMP), vec2(clamp(ndotv, 0.01, 0.99), clamp(roughness, 0.01, 0.99)), 0.0).rg;
#endif
			vec3 multi_ibl_boost = f0 * max(1.0 - kc_ev.r, 0.0) * 0.65;

			if (use_specular_occlusion) {
				float spec_occ = ange_compute_specular_occlusion(ndotv, combined_ao, roughness, world_ref_vec, world_bent_n, sky_vis, ange_unified.gi_params0.w);
				indirect_specular_light *= spec_occ;
			}

			indirect_specular_light = (indirect_specular_light * (1.0 - local_reflection.a) + local_reflection.rgb * (horizon * horizon)) * (single_ibl_brdf + multi_ibl_boost);
		}

#ifdef TILE_EXTENDED_SHADING
		// Clearcoat IBL top layer:
		if (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && g1.b > 0.001) {
			float cc_f = mix(0.04, 1.0, ange_schlick5(ndotv)) * g1.b;
			ambient_light *= (1.0 - cc_f);
			indirect_specular_light *= (1.0 - cc_f);
			vec3 cc_direction = raw_ref_vec;
			float cc_roughness = mix(0.001, 0.1, g2.g);
			float cc_lod = sqrt(cc_roughness) * MAX_ROUGHNESS_LOD;
			vec4 local_coat = vec4(0.0);
			for (uint i = 0u; i < count && local_coat.a < 1.0; i++) {
				ange_accumulate_reflection(tile_lighting.probe_count - 1u - i, vertex, cc_direction, cc_lod, local_coat);
			}
			if (local_coat.a > 0.0 && use_specular_occlusion) {
				local_coat.rgb *= ange_contact_specular_occlusion(ndotv, combined_ao, cc_roughness);
			}
#ifdef TILE_WORLD_REFLECTIONS_ENABLED
			if ((tile_view_features & TILE_WORLD_REFLECTIONS) != 0u) {
				ange_reflect_world(world_pos, world_normal, world_ref_vec, cc_roughness, cc_f, material_visibility, vec4(0.0), local_coat);
			}
#endif
			indirect_specular_light += local_coat.rgb * cc_f;
			if (local_coat.a < 1.0 && sc_scene_use_reflection_cubemap()) {
				vec3 cc_ref = scene_data.radiance_inverse_xform * cc_direction;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
				vec3 cc_ibl = sample_sky_radiance(cc_ref, floor(cc_lod), 0.0).rgb;
#else
				vec3 cc_ibl = sample_sky_radiance(cc_ref, 0.0, cc_lod).rgb;
#endif
				indirect_specular_light += cc_ibl * scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a * (cc_f * (1.0 - local_coat.a));
			} else if (!sc_scene_use_reflection_cubemap()) {
				indirect_specular_light += ange_unified.flat_reflection.rgb * (cc_f * (1.0 - local_coat.a));
			}
		}
#endif
	}

	// Direct-light AO (preserves self-occlusion inside deep tree canopies & rock crevices!):
#if defined(TILE_DO_DIR) || defined(TILE_DO_LOCAL)
	float direct_ao = mix(1.0, combined_ao, ao_light_affect);
	vec3 lit_radiance = ambient_light + direct_lit * direct_ao + indirect_specular_light;
#else
	vec3 lit_radiance = ambient_light + indirect_specular_light;
#endif

	// 4. Unified Single-Pass Height Fog & Aerial Perspective Transport:
	vec3 out_rgb = lit_radiance / float(sc_luminance_multiplier());
#ifdef TILE_DO_FOG_FULL
	if ((flags & ANGE_GBUF_FLAG_FOG_DISABLED) == 0u) {
#ifdef TILE_NATIVE_FOG
		AirSegment native_hfog = air_identity();
		bool use_native_hfog = false;
		vec4 legacy_fog = vec4(0.0);

#ifdef TILE_VOLUMETRIC_FOG
		if ((tile_view_features & TILE_NEAR_VOLUMETRIC) != 0u && scene_data.height_fog.control.w > 0.0) {
			use_native_hfog = true;
			native_hfog = scene_data.height_fog_view.x > 0.0
					? native_near_fog(vertex)
					: native_near_fog_ray(gl_FragCoord.xy * scene_data.screen_pixel_size, view_origin, view_ray_dir, view_ray_len, -vertex.z);
			if (scene_data.height_fog.options.z == 0.0 && !sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
				legacy_fog = ange_legacy_fog_process(vertex);
				native_hfog = air_compose(native_hfog, air_from_fog(vec4(legacy_fog.rgb * legacy_fog.a /
						max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - legacy_fog.a)));
			}
		} else
#endif
		if ((tile_view_features & TILE_NATIVE_HEIGHT_FOG) != 0u && scene_data.height_fog.options.z > 0.0) {
			use_native_hfog = true;
			native_hfog = air_from_fog(scene_data.height_fog_view.x > 0.0
					? native_height_fog_process(vertex)
					: native_height_fog_process_ray(view_origin, view_ray_dir, view_ray_len));
		} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
			legacy_fog = ange_legacy_fog_process(vertex);
		}

		if ((tile_view_features & TILE_AERIAL_PERSPECTIVE) != 0u && native_ap_enabled()) {
			AirSegment ap = scene_data.height_fog_view.x > 0.0
					? native_ap_process(vertex)
					: native_ap_process_ray(gl_FragCoord.xy * scene_data.screen_pixel_size, view_ray_len);
			if (!use_native_hfog) {
				native_hfog = air_from_fog(vec4(legacy_fog.rgb * legacy_fog.a / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - legacy_fog.a));
			}
			native_hfog = air_compose(native_hfog, ap);
			if (scene_data.aerial_perspective.z > 0.0) {
				native_hfog = ap;
			}
			use_native_hfog = true;
		}

		if (use_native_hfog) {
			vec3 fog_L = native_hfog.inscatter * scene_data.emissive_exposure_normalization / float(sc_luminance_multiplier());
			out_rgb = out_rgb * native_hfog.transmittance + fog_L;
			float air_debug = scene_data.aerial_perspective.z > 0.0 ? scene_data.aerial_perspective.z : scene_data.height_fog.options.y;
			if (air_debug == 1.0) {
				out_rgb = vec3(native_hfog.transmittance) / float(sc_luminance_multiplier());
			} else if (air_debug == 2.0) {
				out_rgb = native_hfog.inscatter / float(sc_luminance_multiplier());
			}
		} else if (legacy_fog.a > 0.0) {
			out_rgb = (lit_radiance * (1.0 - legacy_fog.a) + legacy_fog.rgb * legacy_fog.a) / float(sc_luminance_multiplier());
		}
#else
		if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
			vec4 legacy_fog = ange_legacy_fog_process(vertex);
			if (legacy_fog.a > 0.0) {
				out_rgb = (lit_radiance * (1.0 - legacy_fog.a) + legacy_fog.rgb * legacy_fog.a) / float(sc_luminance_multiplier());
			}
		}
#endif
	}
#endif

	frag_lighting = vec4(clamp(out_rgb, vec3(0.0), vec3(65000.0)), 0.0);
}
#endif
#endif
