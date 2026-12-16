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

#ifdef TILE_AREA_LIGHTS
#include "../area_lights_inc.glsl"
#endif
#ifndef TILE_NATIVE_FOG
#define SKY_RADIANCE_SAMPLE_ONLY
#endif
#include "../environment/mobile_fog_transport_inc.glsl"
#undef SKY_RADIANCE_SAMPLE_ONLY
#include "gi_sample_inc.glsl"
#include "local_reflection_inc.glsl"
#include "pvsc_sample_inc.glsl"

layout(early_fragment_tests) in;

vec3 ange_inv_view_point(vec3 p) {
	vec4 r0 = scene_data.inv_view_matrix[0];
	vec4 r1 = scene_data.inv_view_matrix[1];
	vec4 r2 = scene_data.inv_view_matrix[2];
	return vec3(dot(r0.xyz, p) + r0.w, dot(r1.xyz, p) + r1.w, dot(r2.xyz, p) + r2.w);
}

vec3 ange_inv_view_dir(vec3 d) {
	return vec3(
			dot(scene_data.inv_view_matrix[0].xyz, d),
			dot(scene_data.inv_view_matrix[1].xyz, d),
			dot(scene_data.inv_view_matrix[2].xyz, d));
}

vec3 ange_view_dir(vec3 d) {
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

layout(input_attachment_index = 0, set = 2, binding = 0) uniform subpassInput gbuf0_in;
layout(input_attachment_index = 1, set = 2, binding = 1) uniform subpassInput gbuf1_in;
layout(input_attachment_index = 2, set = 2, binding = 2) uniform subpassInput gbuf2_in;
layout(input_attachment_index = 3, set = 2, binding = 3) uniform subpassInput gbuf_depth_in;

layout(location = 0) out vec4 frag_lighting;

float ange_d_ggx(float ndoth, float alpha) {
	float a = ndoth * alpha;
	float denom = max(1.0 - ndoth * ndoth + a * a, 1e-6);
	float k = alpha / denom;
	return min(k * k * (1.0 / M_PI), 65000.0);
}

float ange_v_ggx_hammon(float ndotl, float ndotv, float alpha) {
	return clamp(0.5 / max(mix(2.0 * ndotl * ndotv, ndotl + ndotv, alpha), 1e-4), 0.0, 65000.0);
}

half ange_schlick5_h(half u) {
	half m = clamp(half(1.0) - u, half(0.0), half(1.0));
	half m2 = m * m;
	return m2 * m2 * m;
}

float ange_omni_attenuation_sq(float dist_sq, float dist, float inv_range, float decay) {
	float nd2 = dist_sq * (inv_range * inv_range);
	float nd = max(1.0 - nd2 * nd2, 0.0);
	nd *= nd;
	float falloff = (decay == 2.0) ? (1.0 / max(dist_sq, 1e-8)) : pow(max(dist, 0.0001), -decay);
	return nd * falloff;
}

float ange_omni_attenuation(float dist, float inv_range, float decay) {
	return ange_omni_attenuation_sq(dist * dist, dist, inv_range, decay);
}

// Reversed-Z depth is affine in projected UV on a planar receiver. Project its
// geometric normal into the two transverse axes of the square spotlight frustum.
vec2 ange_spot_depth_gradient(uint idx, vec3 normal, vec3 receiver_from_light, float distance_to_light, float cone_cos) {
	mat4 projection = spot_lights.data[idx].shadow_matrix;
	vec4 projected_normal = projection * vec4(normal, 0.0);
	float clip_z_at_light = (projection * vec4(spot_lights.data[idx].position, 1.0)).z + spot_lights.data[idx].shadow_bias;
	float cos_sq = max(cone_cos * cone_cos, 1e-4);
	float inv_focal_sq = 4.0 * (1.0 - cos_sq) / cos_sq;
	float plane_distance = dot(normal, receiver_from_light);
	// At grazing incidence the projected plane becomes singular. The distance
	// floor bounds correction for thin silhouettes and light positions on a plane.
	float min_distance = max(distance_to_light * 0.02, 1e-5);
	float inv_distance = (plane_distance < 0.0 ? -1.0 : 1.0) / max(abs(plane_distance), min_distance);
	return (projected_normal.xy - 0.5 * projected_normal.ww) * (clip_z_at_light * inv_focal_sq * inv_distance) / spot_lights.data[idx].atlas_rect.zw;
}

float ange_sample_local_pcf(texture2D shadow_tex, vec2 filter_scale, vec3 coord, vec2 depth_gradient, vec4 rect, float frame_cnt) {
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
	float r = ange_shadow_ign(gl_FragCoord.xy, frame_cnt) * (2.0 * M_PI);
	float sr = sin(r);
	float cr = cos(r);
	mat2 rot_scaled = mat2(vec2(cr, -sr) * filter_scale, vec2(sr, cr) * filter_scale);
	float sum = 0.0;
	for (uint i = 0u; i < samples; i++) {
		vec2 uv = clamp(coord.xy + rot_scaled * scene_data.soft_shadow_kernel[i].xy, lower, upper);
		sum += texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(uv, depth + dot(uv - coord.xy, depth_gradient)));
	}
	return sum / float(samples);
}

float ange_sample_omni_dp_pcf(texture2D shadow_tex, float blur_scale, vec2 coord, vec4 uv_rect, vec2 flip_offset, float depth, float frame_cnt) {
	uint samples = sc_soft_shadow_samples();
	if (samples == 0u) {
		vec2 pos = uv_rect.xy + (coord * 0.5 + 0.5) * uv_rect.zw;
		return texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(pos, depth));
	}
	float r = fract(52.9829189 * fract(dot(gl_FragCoord.xy + vec2(frame_cnt * 5.588238), vec2(0.06711056, 0.00583715)))) * (2.0 * M_PI);
	float sr = sin(r);
	float cr = cos(r);
	vec2 ofs_scale = blur_scale * 2.0 * scene_data.shadow_atlas_pixel_size / max(uv_rect.zw, vec2(1e-5));
	mat2 rot_scaled = mat2(vec2(cr, -sr) * ofs_scale, vec2(sr, cr) * ofs_scale);
	float sum = 0.0;
	for (uint i = 0u; i < samples; i++) {
		vec2 sc = coord + rot_scaled * scene_data.soft_shadow_kernel[i].xy;
		float len2 = dot(sc, sc);
		bool flip = len2 > 1.0;
		if (flip) {
			sc *= (2.0 / sqrt(len2) - 1.0);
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

// 6-Step Micro-Range Screen-Space Contact Shadows (SSCS):
// Seals <4.5cm shadow-map normal-bias Peter-Panning gaps at object bases without casting staircase bands!
float ange_eval_screen_contact_shadow(vec4 prev_clip_pos, vec3 world_geo_n, vec4 clip_dir, float view_dist, float frame_cnt) {
	if ((tile_view_features & TILE_CONTACT_SHADOWS) == 0u || ange_lighting_disabled(ANGE_NO_CONTACT_SHADOW) || ange_unified.gi_sky_ambient_ground.w <= 0.5 || view_dist >= 20.0 || abs(projection_matrix[2][3]) < 0.5) {
		return 1.0;
	}
	float dist_fade = 1.0 - smoothstep(12.0, 20.0, view_dist);
	float jitter = ange_shadow_ign(gl_FragCoord.xy + vec2(17.0, 31.0), frame_cnt);
	float normal_bias = max(0.008, view_dist * 0.0025);
	const float t_min = 0.008;
	const float t_max = 0.046;
	const float t_span = t_max - t_min;
	// Reuse shared prev_clip_pos and CPU-precomputed primary_sun_prev_clip_dir (1 mat4*vec4 instead of 2).
	vec4 clip_origin = prev_clip_pos + (ange_unified.prev_view_proj * vec4(world_geo_n, 0.0)) * normal_bias;
	float proj32 = projection_matrix[3][2];
	float proj22 = projection_matrix[2][2];

	float hit_occ = 0.0;
	for (int s = 0; s < 6; s++) {
		float frac_t = (float(s) + jitter) * (1.0 / 6.0);
		if (hit_occ >= 1.0 - frac_t * 0.55) {
			break;
		}
		float t = t_min + t_span * frac_t;
		vec4 pclip = clip_origin + clip_dir * t;
		if (pclip.w <= 0.05) {
			break;
		}
		float inv_w = 1.0 / pclip.w;
		vec2 suv = (pclip.xy * inv_w) * 0.5 + 0.5;
		if (any(lessThan(suv, vec2(0.003))) || any(greaterThan(suv, vec2(0.997)))) {
			break;
		}
		float scene_ndc_z = textureLod(sampler2D(prev_depth_pyramid, SAMPLER_NEAREST_CLAMP), suv, 0.0).r;
		if (scene_ndc_z <= 1e-6 || scene_ndc_z <= pclip.z * inv_w) {
			continue;
		}
		float scene_lin_z = proj32 / max(scene_ndc_z + proj22, 1e-6);
		float occ_thickness = pclip.w - scene_lin_z;
		float min_thick = max(0.007, pclip.w * 0.0035);
		const float max_thick = 0.042;
		if (occ_thickness > min_thick && occ_thickness < max_thick) {
			float atten = (1.0 - frac_t * 0.55) * (1.0 - smoothstep(max_thick * 0.55, max_thick, occ_thickness));
			hit_occ = max(hit_occ, atten);
		}
	}
	return 1.0 - clamp(hit_occ * dist_fade * 0.72, 0.0, 0.72);
}

void ange_eval_direct_brdf(
		vec3 N,
		vec3 V,
		vec3 L,
		float size_A,
		hvec3 light_radiance,
		half attenuation,
		half specular_amount,
		uint shading_model,
		hvec3 albedo,
		half roughness,
		half r_clamped,
		half alpha,
		half metallic,
		hvec3 f0,
		half f90,
		half ndotv,
		half fdv_s5,
		inout hvec2 r_kc_ev_clamped,
		inout bool r_have_kc_ev,
		inout hvec3 r_kc_prefactor,
		inout bool r_have_kc_prefactor,
		half param_b,
		half param_g,
		half param_b2,
		inout hvec3 r_diffuse,
		inout hvec3 r_specular) {
	if (attenuation <= half(1e-4)) {
		return;
	}

	float raw_ndotl = min(size_A + dot(N, L), 1.0);
	half ndotl = half(max(raw_ndotl, 0.0));

	// Safe half-vector (computed only when front-lit; keep ndoth FP32 to avoid GGX highlight banding).
	vec3 H = N;
	half ldoth = half(0.0);
	float ndoth = 0.0;
	if (ndotl > half(0.0)) {
		vec3 h_sum = V + L;
		float h_len2 = dot(h_sum, h_sum);
		H = (h_len2 > 1e-10) ? (h_sum * inversesqrt(h_len2)) : N;
		ldoth = half(clamp(size_A + dot(L, H), 0.0, 1.0));
		ndoth = clamp(size_A + dot(N, H), 0.0, 1.0);
	}

	hvec3 l_rad_att = min(light_radiance * attenuation, hvec3(65000.0));
	half cc_atten = half(1.0);

#ifdef TILE_EXTENDED_SHADING
	const bool has_foliage = (tile_view_features & TILE_HAS_FOLIAGE) != 0u;
	const bool has_clearcoat = (tile_view_features & TILE_HAS_CLEARCOAT) != 0u;
	const bool has_character = (tile_view_features & TILE_HAS_CHARACTER) != 0u;

	// 1. Character Rim & Pre-Integrated Soft Wrap Subsurface Scattering:
	if (has_character && shading_model == ANGE_SHADING_CHARACTER) {
		half rim_strength = param_g;
		half sss_or_tint = param_b2;
		if (rim_strength > half(0.001)) {
			half rim_term = half(pow(max(1e-4, 1.0 - float(ndotv)), max(0.5, (1.0 - float(roughness)) * 10.0)));
			r_diffuse += (rim_term * rim_strength) * mix(hvec3(1.0), albedo, sss_or_tint) * l_rad_att;
		}
		// Warm skin / character wrap terminator softening:
		half wrap = half(0.28) * max(sss_or_tint, half(0.35));
		half wrap_d = half(1.0) + wrap;
		half wrap_nl = clamp((half(raw_ndotl) + wrap) / (wrap_d * wrap_d), half(0.0), half(1.0));
		hvec3 warm_bleed = hvec3(1.0, 0.42, 0.24) * (max(wrap_nl - ndotl, half(0.0)) * half(1.35));
		r_diffuse += l_rad_att * (hvec3(ndotl) + warm_bleed) * (half(1.0 / M_PI) * (half(1.0) - metallic));
	} else {
		// 2. Dual-Lobe ClearCoat (Wet Terrain / Puddles / Rock Glaze / Car Paint):
		if (ndotl > half(0.0) && has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && param_b > half(0.001)) {
			half clearcoat = param_b;
			float cc_rough = mix(0.04, 0.32, float(param_g));
			float cc_alpha = cc_rough * cc_rough;
			float Dr = ange_d_ggx(ndoth, cc_alpha);
			float Gr = clamp(0.25 / (float(ldoth) * float(ldoth) + 1e-4), 0.0, 64.0);
			half Fr = mix(half(0.04), half(1.0), ange_schlick5_h(ldoth)) * clearcoat;
			cc_atten = half(1.0) - Fr;
			half cc_term = half(min(Dr * Gr * float(Fr) * float(ndotl), 65000.0));
			r_specular = min(r_specular + cc_term * l_rad_att * specular_amount, hvec3(65000.0));
		}

		// 3. Disney Burley Diffuse + Two-Sided Foliage Backlit Translucency:
		if (metallic < half(0.999)) {
			if (ndotl > half(0.0)) {
				half fd90_m1 = half(2.0) * ldoth * ldoth * roughness - half(0.5);
				half fdv = half(1.0) + fd90_m1 * fdv_s5;
				half fdl = half(1.0) + fd90_m1 * ange_schlick5_h(ndotl);
				half diff_brdf_nl = half(1.0 / M_PI) * fdv * fdl * ndotl;
				r_diffuse += l_rad_att * (diff_brdf_nl * cc_atten);
			}

			if (has_foliage && shading_model == ANGE_SHADING_TWO_SIDED_FOLIAGE && param_b > half(0.001)) {
				// Forward-scattered Mie phase boost when looking toward the sun through leaves/grass:
				half back_nl = half(clamp(dot(-N, L), 0.0, 1.0));
				half vml = half(clamp(dot(V, -L), 0.0, 1.0));
				half view_sun_phase = half(0.45) + half(1.35) * (vml * vml * vml);
				hvec3 a_cl = max(albedo, hvec3(0.02));
				hvec3 leaf_tint = sqrt(a_cl * sqrt(a_cl)) * param_b;
				r_diffuse += l_rad_att * leaf_tint * ((half(0.25) + half(0.75) * back_nl) * view_sun_phase * half(1.0 / M_PI));
			}
		}
	}
#else
	if (ndotl > half(0.0) && metallic < half(0.999)) {
		half fd90_m1 = half(2.0) * ldoth * ldoth * roughness - half(0.5);
		half fdv = half(1.0) + fd90_m1 * fdv_s5;
		half fdl = half(1.0) + fd90_m1 * ange_schlick5_h(ndotl);
		half diff_brdf_nl = half(1.0 / M_PI) * fdv * fdl * ndotl;
		r_diffuse += l_rad_att * diff_brdf_nl;
	}
#endif

	// 4. Shared Single-Scatter + Kulla-Conty Multi-Scatter GGX Specular (all shading models):
	if (ndotl > half(0.0) && specular_amount > half(0.001)) {
		float D = ange_d_ggx(ndoth, float(alpha));
		float G = ange_v_ggx_hammon(float(ndotl), float(ndotv), float(alpha));
		half dg_nl = half(min(D * G * float(ndotl), 65000.0));
		hvec3 F = f0 + (hvec3(f90) - f0) * ange_schlick5_h(ldoth);
		hvec3 spec_single_nl = min(hvec3(dg_nl) * F, hvec3(65000.0));
		if (!r_have_kc_prefactor) {
			if (!r_have_kc_ev) {
				r_kc_ev_clamped = hvec2(textureLod(sampler2D(kulla_conty_lut, SAMPLER_LINEAR_CLAMP), vec2(clamp(float(ndotv), 0.01, 0.99), clamp(float(r_clamped), 0.01, 0.99)), 0.0).rg);
				r_have_kc_ev = true;
			}
			half e_avg_px = max(r_kc_ev_clamped.g, half(0.02));
			hvec3 f_avg_px = f0 + (hvec3(1.0) - f0) * half(1.0 / 21.0);
			r_kc_prefactor = ((f_avg_px * f_avg_px * e_avg_px) / max(hvec3(1.0) - f_avg_px * (half(1.0) - e_avg_px), hvec3(1e-3))) *
					((half(1.0) - r_kc_ev_clamped.r) / max(half(3.14159265) * (half(1.0) - e_avg_px), half(1e-3)));
			r_have_kc_prefactor = true;
		}
		hvec3 spec_multi_nl = hvec3(0.0);
		if (max(r_kc_prefactor.r, max(r_kc_prefactor.g, r_kc_prefactor.b)) > half(1e-4)) {
			half e_l = half(textureLod(sampler2D(kulla_conty_lut, SAMPLER_LINEAR_CLAMP), vec2(clamp(float(ndotl), 0.01, 0.99), clamp(float(r_clamped), 0.01, 0.99)), 0.0).r);
			spec_multi_nl = r_kc_prefactor * ((half(1.0) - e_l) * ndotl);
		}
		r_specular = min(r_specular + (spec_single_nl + spec_multi_nl) * l_rad_att * (cc_atten * specular_amount), hvec3(65000.0));
	}
}

vec4 ange_legacy_fog_process(vec3 vertex) {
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

#include "camera_water_inc.glsl"
#include "water_receiver_inc.glsl"
void main() {
	vec4 g2 = subpassLoad(gbuf2_in);
	uint flags = uint(floor(g2.a * 255.0 + 0.5));
	float raw_depth = subpassLoad(gbuf_depth_in).r;
	// Columns 0 and 1 of inv_projection_matrix have only diagonal [0].x and [1].y non-zero
	// (even with TAA jitter or asymmetric VR frusta), saving 10 FMAs vs full mat4 * vec4.
	vec2 ndc_xy = gl_FragCoord.xy * (2.0 * scene_data.screen_pixel_size) - 1.0;
	vec4 p_view_h = inv_projection_matrix[2] * raw_depth + inv_projection_matrix[3];
	p_view_h.xy += vec2(inv_projection_matrix[0].x, inv_projection_matrix[1].y) * ndc_xy;
	vec3 vertex = p_view_h.xyz / max(p_view_h.w, 1e-6);
	// Evaluate derivatives across the whole quad before covered Flora lanes return.
	vec3 dv_dx = dFdx(vertex);
	vec3 dv_dy = dFdy(vertex);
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

	hvec4 g0 = hvec4(subpassLoad(gbuf0_in));
	vec4 g1_raw = subpassLoad(gbuf1_in);
	hvec4 g1 = hvec4(g1_raw);
	hvec4 g2_h = hvec4(g2);

	hvec3 albedo = g0.rgb;
	half roughness = clamp(g0.a, half(0.0), half(1.0));
	vec3 N = ange_oct_unpack_normal(g1_raw.rg);
#ifdef TILE_EXTENDED_SHADING
	const bool has_foliage = (tile_view_features & TILE_HAS_FOLIAGE) != 0u;
	const bool has_clearcoat = (tile_view_features & TILE_HAS_CLEARCOAT) != 0u;
	const bool has_character = (tile_view_features & TILE_HAS_CHARACTER) != 0u;
	const bool has_any_extended = has_foliage || has_clearcoat || has_character;
	uint shading_model = has_any_extended ? uint(floor(g1_raw.a * 3.0 + 0.5)) : ANGE_SHADING_STANDARD_PBR;

	half mat_ao = g2_h.r;
	half metallic = half(0.0);
	half specular = half(0.5);
	half ao_light_affect = half(0.0);

	if (shading_model == ANGE_SHADING_STANDARD_PBR) {
		metallic = g1.b;
		specular = g2_h.g;
		ao_light_affect = g2_h.b;
	} else if (has_foliage && shading_model == ANGE_SHADING_TWO_SIDED_FOLIAGE) {
		metallic = half(0.0);
		ao_light_affect = g2_h.g;
		specular = g2_h.b;
	} else if (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT) {
		uint coat = uint(round(g1_raw.b * 1023.0));
		uint base = uint(round(g2.b * 255.0));
		metallic = g2_h.g;
		float s = float(base & 15u);
		specular = half(s <= 8.0 ? s / 16.0 : 0.5 + (s - 8.0) / 14.0);
		ao_light_affect = half(float(base >> 4u) / 15.0);
		g1.b = half(float(coat & 31u) / 31.0);
		g2_h.g = half(float(coat >> 5u) / 31.0);
	} else if (has_character) {
		metallic = g1.b;
		specular = half(0.5);
	} else {
		metallic = g1.b;
		specular = g2_h.g;
		ao_light_affect = g2_h.b;
	}
#else
	const bool has_foliage = false;
	const bool has_clearcoat = false;
	const bool has_character = false;
	uint shading_model = ANGE_SHADING_STANDARD_PBR;
	half mat_ao = g2_h.r;
	half metallic = g1.b;
	half specular = g2_h.g;
	half ao_light_affect = g2_h.b;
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
	float view_dist = max(-vertex.z, 0.05);

	// Reconstruct unperturbed geometric triangle normal from R32_SFLOAT view-space position derivatives
	// (falling back to N at silhouettes) for shadow normal-bias parity with Forward rendering.
	// Skip cross/inversesqrt when shadows & contact shadows cannot execute on this pixel.
	vec3 geo_N = N;
	uint zbin_count = ange_unified.capsule_and_zbin_counts.w;
	if ((flags & ANGE_GBUF_FLAG_SHADOWS_DISABLED) == 0u &&
			((tile_view_features & (TILE_DIRECTIONAL_SHADOWS | TILE_CONTACT_SHADOWS)) != 0u || zbin_count > 0u)) {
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

	vec3 world_pos = vec3(0.0);
	bool have_world_pos = false;
	half dielectric_f0 = half(0.16) * specular * specular;
	hvec3 f0 = mix(hvec3(dielectric_f0), albedo, hvec3(metallic));
#ifdef TILE_EXTENDED_SHADING
	if (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && g1.b > half(0.001)) {
		hvec3 f0_cc = clamp(f0 * (f0 * (half(0.941892) - half(0.263008) * f0) + half(0.346479)) - half(0.0285998), hvec3(0.0), hvec3(1.0));
		f0 = mix(f0, f0_cc, g1.b);
	}
#endif

	hvec3 diffuse_light = hvec3(0.0);
	hvec3 direct_specular_light = hvec3(0.0);
	hvec3 ambient_light = hvec3(0.0);
	hvec3 indirect_specular_light = hvec3(0.0);

	// Hoist light-independent view BRDF terms once per pixel; compute Kulla-Conty lazily on first lit specular.
	float ndotv_raw = dot(N, V);
	half ndotv_px = half(clamp(ndotv_raw, 0.0, 1.0));
	half ndotv_brdf = half(max(ndotv_raw, 1e-4));
	half fdv_s5_px = ange_schlick5_h(ndotv_brdf);
	half r_clamped_px = max(roughness, half(0.045));
	half alpha_px = r_clamped_px * r_clamped_px;
	half f90_px = clamp(dot(f0, hvec3(50.0 * 0.33)), metallic, half(1.0));
	hvec2 kc_ev_clamped = hvec2(1.0);
	bool have_kc_ev = false;
	hvec3 kc_prefactor_px = hvec3(0.0);
	bool have_kc_prefactor = false;

	// 1. Directional Lights + D32_SFLOAT 2048^2 PCSS Variable-Penumbra Shadows + Screen-Space Contact Shadows:
	vec4 prev_clip_pos = vec4(0.0);
	bool have_prev_clip = false;
	uint dir_count = sc_directional_lights(scene_data.directional_light_count);
	uint receiver_mask = tile_lighting.receiver_masks[flags >> 5u];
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
			if ((tile_view_features & TILE_CONTACT_SHADOWS) != 0u && view_dist < 20.0 && s_pssm > 0.02 && (!has_foliage || shading_model != ANGE_SHADING_TWO_SIDED_FOLIAGE) && dot(geo_N, L) > 0.02) {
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
				s_pssm *= ange_eval_screen_contact_shadow(prev_clip_pos, cs_world_geo_N, cs_clip_dir, view_dist, scene_data.taa_frame_count);
			}
			shadow = mix(1.0, s_pssm, directional_lights.data[i].shadow_opacity);
		}

		if (shadow > 1e-5) {
			vec3 l_rad = directional_lights.data[i].color * directional_lights.data[i].energy;
			if ((tile_view_features & TILE_WATER_RECEIVER) != 0u && i == 0u && ange_unified.water_caustic_params.x > 0.0) {
				if (!have_world_pos) {
					world_pos = ange_inv_view_point(vertex);
					have_world_pos = true;
				}
				float wy = water_receiver_surface_y_above(world_pos);
				if (wy > -1e4 && wy - world_pos.y > 0.08) {
					l_rad *= water_receiver_sun(world_pos, wy, ange_inv_view_dir(L));
				}
			}
			ange_eval_direct_brdf(
					N, V, L, size_A, hvec3(min(l_rad, vec3(65000.0))), half(shadow), half(directional_lights.data[i].specular),
					shading_model, albedo, roughness, r_clamped_px, alpha_px, metallic, f0, f90_px,
					ndotv_brdf, fdv_s5_px, kc_ev_clamped, have_kc_ev, kc_prefactor_px, have_kc_prefactor, g1.b, g2_h.g, g2_h.b,
					diffuse_light, direct_specular_light);
		}
	}

	// 2. Z-Binned Unlimited Local Lights (Omni, Spot, Area LTC):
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
									vec3 local_v = (omni_lights.data[idx].shadow_matrix * vec4(vertex, 1.0)).xyz;
									float slen = max(length(local_v), 1e-5);
									vec3 sdir = local_v / slen;
									vec3 local_n = normalize(mat3(omni_lights.data[idx].shadow_matrix) * N);
									vec3 nbias = local_n * omni_lights.data[idx].shadow_normal_bias * (1.0 - abs(dot(local_n, sdir)));
									vec3 ssample = normalize(sdir + nbias);
									if (ssample.z >= 0.0) {
										uv_rect.xy += flip_ofs;
										flip_ofs *= -1.0;
									}
									ssample.z = 1.0 + abs(ssample.z);
									vec2 pos = ssample.xy / ssample.z;
									float sdepth = 1.0 - (slen - omni_lights.data[idx].shadow_bias) * omni_lights.data[idx].inv_radius;
									shadow = mix(1.0, ange_sample_omni_dp_pcf(shadow_atlas, omni_lights.data[idx].soft_shadow_scale / ssample.z, pos, uv_rect, flip_ofs, sdepth, scene_data.taa_frame_count), omni_lights.data[idx].shadow_opacity);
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
									shadow = mix(1.0, ange_sample_local_pcf(shadow_atlas, spot_lights.data[idx].soft_shadow_scale * scene_data.shadow_atlas_pixel_size, suv, depth_gradient, spot_lights.data[idx].atlas_rect, scene_data.taa_frame_count), spot_lights.data[idx].shadow_opacity);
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
										att_ltc *= ange_area_shadow(idx, vertex, geo_N);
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
									uint lobe_count = has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && g1.b > half(0.0) ? 2u : 1u;
									// Evaluate both GGX lobes at the same call site to keep the tile shader small.
									[[dont_unroll]] for (uint lobe = 0u; lobe < lobe_count; lobe++) {
										float lobe_roughness = lobe == 0u ? max(float(roughness), 0.045) : sqrt(mix(0.001, 0.1, float(g2_h.g)));
										ltc_evaluate_specular(N, V, lobe_roughness, pts, area_rect, max_mip, area_light_atlas, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP, SAMPLER_LINEAR_CLAMP, ltc_lut1, ltc_lut2, ltc_spec, ltc_fres, ltc_spec_tex);
										if (lobe == 0u) {
											area_specular = ltc_spec * ltc_spec_tex * (vec3(f0) * max(ltc_fres.x, 0.0) + (float(f90_px) - vec3(f0)) * max(ltc_fres.y, 0.0));
										} else {
											float fresnel = clamp(dot(vec2(0.04, 0.96), max(ltc_fres, vec2(0.0))) * float(g1.b), 0.0, 1.0);
											base_transmission = 1.0 - fresnel;
											area_specular = mix(area_specular, ltc_spec * ltc_spec_tex, fresnel);
										}
									}
#else
									ltc_evaluate_specular(N, V, max(float(roughness), 0.045), pts, area_rect, max_mip, area_light_atlas, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP, SAMPLER_LINEAR_CLAMP, ltc_lut1, ltc_lut2, ltc_spec, ltc_fres, ltc_spec_tex);
									area_specular = ltc_spec * ltc_spec_tex * (vec3(f0) * max(ltc_fres.x, 0.0) + (float(f90_px) - vec3(f0)) * max(ltc_fres.y, 0.0));
#endif
									ltc_evaluate(N, V, mat3(1.0), pts, area_rect, max_mip, area_light_atlas, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP, ltc_diff, ltc_diff_tex);
									// The final diffuse composite applies (1 - metallic) once for every light type.
									diffuse_light = min(diffuse_light + hvec3(min(ltc_diff * ltc_diff_tex * radiance * base_transmission, vec3(65000.0))), hvec3(65000.0));
									direct_specular_light = min(direct_specular_light + hvec3(min(area_specular * radiance * area_lights.data[idx].specular_amount, vec3(65000.0))), hvec3(65000.0));
								}
							}
#endif
						}
						if ((sc_omni_lights(1u) | sc_spot_lights(1u)) != 0u && eval_punctual) {
							ange_eval_direct_brdf(
									N, V, p_ldir, p_sz, hvec3(min(p_radiance, vec3(65000.0))), half(p_att_shadow), half(p_spec_amount),
									shading_model, albedo, roughness, r_clamped_px, alpha_px, metallic, f0, f90_px,
									ndotv_brdf, fdv_s5_px, kc_ev_clamped, have_kc_ev, kc_prefactor_px, have_kc_prefactor, g1.b, g2_h.g, g2_h.b,
									diffuse_light, direct_specular_light);
						}
					}
				}
			}
		}
	}

	// Fold direct diffuse & specular into one vector before GI to shrink live register footprint.
	hvec3 direct_lit = min(diffuse_light * albedo * (half(1.0) - metallic) + direct_specular_light, hvec3(65000.0));

	// 3. Zero-Bake Real-Time Hybrid GI + Multi-Bounce Colored AO + Sky/Probe Specular IBL:
	vec3 world_normal = vec3(0.0, 1.0, 0.0);
	bool need_world_space = (flags & ANGE_GBUF_FLAG_AMBIENT_DISABLED) == 0u || (tile_view_features & TILE_CAPSULE_AO) != 0u;
	if (need_world_space) {
		if (!have_world_pos) {
			world_pos = ange_inv_view_point(vertex);
		}
		world_normal = ange_inv_view_dir(N);
	}
	half capsule_ambient_ao = (tile_view_features & TILE_CAPSULE_AO) != 0u ? half(ange_eval_capsule_ambient_ao(world_pos, world_normal)) : half(1.0);
	half combined_ao = mat_ao * capsule_ambient_ao;
	if ((flags & ANGE_GBUF_FLAG_AMBIENT_DISABLED) == 0u) {
		vec3 gi_diffuse_irr = vec3(0.0);
		vec3 world_bent_n = world_normal;
		float sky_vis = 1.0;
		vec4 aperture, rough_surface;
		vec3 colored_ao;
		float combined_ao_f = float(combined_ao);
		ange_evaluate_hybrid_gi_clip(
				world_pos,
				have_prev_clip,
				prev_clip_pos,
				world_normal,
				float(mat_ao),
				float(capsule_ambient_ao),
				vec3(albedo),
				gi_diffuse_irr,
				world_bent_n,
				sky_vis,
				combined_ao_f,
				aperture, rough_surface, colored_ao);
		combined_ao = half(combined_ao_f);

		// Combine ANGE's sky octmap + sculptural hemisphere shaping along GI bent-normal with real-time multi-bounce GI:
		hvec3 base_env_amb = hvec3(0.0);
		if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) && sc_scene_use_ambient_cubemap()) {
			half sky_mix = half(scene_data.ambient_color_sky_mix);
			hvec3 flat_amb = hvec3(0.0);
			if (sky_mix < half(0.999)) {
				half bent_hemi = half(clamp(world_bent_n.y * 0.5 + 0.5, 0.0, 1.0));
				flat_amb = hvec3(scene_data.ambient_light_color_energy.rgb) * mix(hvec3(0.80, 0.76, 0.72), hvec3(1.03, 1.04, 1.06), bent_hemi);
			}
			if (sky_mix > half(1e-4)) {
				vec3 bent_view_n = ange_view_dir(world_bent_n);
				vec3 amb_dir = scene_data.radiance_inverse_xform * bent_view_n;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
				hvec3 oct_amb = hvec3(sample_sky_radiance(amb_dir, MAX_ROUGHNESS_LOD, 0.0).rgb);
#else
				hvec3 oct_amb = hvec3(sample_sky_radiance(amb_dir, 0.0, MAX_ROUGHNESS_LOD).rgb);
#endif
				oct_amb *= half(scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a);
				base_env_amb = (sky_mix >= half(0.999)) ? oct_amb : mix(flat_amb, oct_amb, sky_mix);
			} else {
				base_env_amb = flat_amb;
			}
			gi_diffuse_irr += ange_sky_irradiance(vec3(base_env_amb), sky_vis, aperture) * colored_ao;
		} else if (!ange_world_gi_enabled() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
			base_env_amb = hvec3(scene_data.ambient_light_color_energy.rgb);
			gi_diffuse_irr += ange_sky_irradiance(vec3(base_env_amb), sky_vis, aperture) * colored_ao;
		}
		ambient_light = min(hvec3(min(gi_diffuse_irr, vec3(65000.0))) * albedo * (half(1.0) - metallic), hvec3(65000.0));

		// Resolve local coverage before fetching sky radiance.
		bool has_base_spec = (specular > half(0.0) || metallic > half(0.0));
#ifdef TILE_EXTENDED_SHADING
		bool has_coat_spec = (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && g1.b > half(0.001));
#else
		const bool has_coat_spec = false;
#endif
		vec3 raw_ref_vec = vec3(0.0);
		bool use_specular_occlusion = (flags & ANGE_GBUF_FLAG_SPECULAR_OCCLUSION_DISABLED) == 0u;
		vec3 world_ref_vec = vec3(0.0, 1.0, 0.0);
		uint count = 0u;
		half ndotv = ndotv_px;
		float material_visibility = use_specular_occlusion ? float(mat_ao) : 1.0;
		if (has_base_spec || has_coat_spec) {
			raw_ref_vec = reflect(-V, N);
			if ((tile_view_features & TILE_WORLD_REFLECTIONS) != 0u || use_specular_occlusion) {
				world_ref_vec = ange_inv_view_dir(raw_ref_vec);
			}
			count = sc_reflection_probes(min(tile_lighting.probe_count, 8u));
		}

		if (has_base_spec) {
			vec3 ref_vec = normalize(mix(raw_ref_vec, N, float(roughness * roughness)));
			half horizon = half(min(1.0 + dot(ref_vec, N), 1.0));
			half horizon2 = horizon * horizon;

			vec4 local_reflection = vec4(0.0);
			float ibl_lod = sqrt(float(roughness)) * MAX_ROUGHNESS_LOD;
			for (uint i = 0u; i < count && local_reflection.a < 1.0; i++) {
				ange_accumulate_reflection(tile_lighting.probe_count - 1u - i, vertex, ref_vec, ibl_lod, local_reflection);
			}
			if (local_reflection.a > 0.0 && use_specular_occlusion) {
				local_reflection.rgb *= ange_contact_specular_occlusion(float(ndotv), float(combined_ao), float(roughness));
			}
#ifdef TILE_WORLD_REFLECTIONS_ENABLED
			if ((tile_view_features & TILE_WORLD_REFLECTIONS) != 0u) {
				float base_f0 = float(max(f0.r, max(f0.g, f0.b)));
				ange_reflect_world(world_pos, world_normal, world_ref_vec, float(roughness), base_f0, mix(base_f0, 1.0, float(fdv_s5_px)), material_visibility, rough_surface, local_reflection);
			}
#endif
			if (local_reflection.a < 1.0) {
				if (sc_scene_use_reflection_cubemap()) {
					vec3 sky_ref = scene_data.radiance_inverse_xform * ref_vec;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
					float lod_i;
					float blend = modf(ibl_lod, lod_i);
					indirect_specular_light = hvec3(sample_sky_radiance_pair(sky_ref, lod_i, min(lod_i + 1.0, MAX_ROUGHNESS_LOD), blend, 0.0));
#else
					indirect_specular_light = hvec3(sample_sky_radiance(sky_ref, 0.0, ibl_lod).rgb);
#endif
					indirect_specular_light *= half(scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a) * horizon2;
				} else {
					indirect_specular_light = hvec3(ange_unified.flat_reflection.rgb) * horizon2;
				}
			}

			// Lazarov env BRDF + Kulla-Conty IBL multi-scattering + Bent-Normal Specular Cone Occlusion:
			const hvec4 c0 = hvec4(-1.0, -0.0275, -0.572, 0.022);
			const hvec4 c1 = hvec4(1.0, 0.0425, 1.04, -0.04);
			hvec4 r_env = roughness * c0 + c1;
			half a004 = min(r_env.x * r_env.x, half(exp2(-9.28 * float(ndotv)))) * r_env.x + r_env.y;
			hvec2 env_ab = hvec2(-1.04, 1.04) * a004 + r_env.zw;
			hvec3 single_ibl_brdf = env_ab.x * f0 + env_ab.y * clamp(half(50.0) * f0.g, metallic, half(1.0));
			hvec2 kc_ev = (roughness >= half(0.045) && have_kc_ev)
					? kc_ev_clamped
					: hvec2(textureLod(sampler2D(kulla_conty_lut, SAMPLER_LINEAR_CLAMP), vec2(clamp(float(ndotv), 0.01, 0.99), clamp(float(roughness), 0.01, 0.99)), 0.0).rg);
			hvec3 multi_ibl_boost = f0 * (max(half(1.0) - kc_ev.r, half(0.0)) * half(0.65));

			if (use_specular_occlusion && local_reflection.a < 1.0) {
				half spec_occ = half(ange_compute_specular_occlusion(float(ndotv), float(combined_ao), float(roughness), world_ref_vec, world_bent_n, sky_vis, ange_unified.gi_params0.w));
				indirect_specular_light *= spec_occ;
			}

			indirect_specular_light = (indirect_specular_light * half(1.0 - local_reflection.a) + hvec3(local_reflection.rgb) * horizon2) * (single_ibl_brdf + multi_ibl_boost);
		}

#ifdef TILE_EXTENDED_SHADING
		// Clearcoat IBL top layer:
		if (has_clearcoat && shading_model == ANGE_SHADING_CLEARCOAT && g1.b > half(0.001)) {
			half cc_f = mix(half(0.04), half(1.0), ange_schlick5_h(ndotv)) * g1.b;
			half cc_inv = half(1.0) - cc_f;
			ambient_light *= cc_inv;
			indirect_specular_light *= cc_inv;
			vec3 cc_direction = raw_ref_vec;
			float cc_roughness = mix(0.001, 0.1, float(g2_h.g));
			float cc_lod = sqrt(cc_roughness) * MAX_ROUGHNESS_LOD;
			vec4 local_coat = vec4(0.0);
			for (uint i = 0u; i < count && local_coat.a < 1.0; i++) {
				ange_accumulate_reflection(tile_lighting.probe_count - 1u - i, vertex, cc_direction, cc_lod, local_coat);
			}
			if (local_coat.a > 0.0 && use_specular_occlusion) {
				local_coat.rgb *= ange_contact_specular_occlusion(float(ndotv), float(combined_ao), cc_roughness);
			}
#ifdef TILE_WORLD_REFLECTIONS_ENABLED
			if ((tile_view_features & TILE_WORLD_REFLECTIONS) != 0u) {
				ange_reflect_world(world_pos, world_normal, world_ref_vec, cc_roughness, 0.04 * float(g1.b), float(cc_f), material_visibility, vec4(0.0), local_coat);
			}
#endif
			indirect_specular_light += hvec3(local_coat.rgb) * cc_f;
			if (local_coat.a < 1.0 && sc_scene_use_reflection_cubemap()) {
				vec3 cc_ref = scene_data.radiance_inverse_xform * cc_direction;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
				hvec3 cc_ibl = hvec3(sample_sky_radiance(cc_ref, floor(cc_lod), 0.0).rgb);
#else
				hvec3 cc_ibl = hvec3(sample_sky_radiance(cc_ref, 0.0, cc_lod).rgb);
#endif
				indirect_specular_light += cc_ibl * half(scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a) * (cc_f * half(1.0 - local_coat.a));
			} else if (!sc_scene_use_reflection_cubemap()) {
				indirect_specular_light += hvec3(ange_unified.flat_reflection.rgb) * (cc_f * half(1.0 - local_coat.a));
			}
		}
#endif
	}

	// Direct-light AO (preserves self-occlusion inside deep tree canopies & rock crevices!):
	half direct_ao = mix(half(1.0), combined_ao, ao_light_affect);
	vec3 lit_radiance = vec3(min(ambient_light + direct_lit * direct_ao + indirect_specular_light, hvec3(65000.0)));

	// 4. Unified Single-Pass Height Fog & Aerial Perspective Transport:
	// Compute draw-call uniform waterline bounds once (replaces 3x redundant 32-sample UBO scans per pixel).
	vec2 wl_bounds = vec2(1.0);
	bool full_underwater = false;
	if ((tile_view_features & TILE_CAMERA_WATER) != 0u && ange_unified.water_extinction.w != 0.0) {
		wl_bounds = water_view_distance_bounds(ange_unified.waterline, ange_unified.water_near_profile, ange_unified.water_profile_control.x);
		full_underwater = water_view_fully_submerged_bounds(wl_bounds);
	}
	vec3 out_rgb = lit_radiance / float(sc_luminance_multiplier());
	if ((flags & ANGE_GBUF_FLAG_FOG_DISABLED) == 0u && !full_underwater) {
#ifdef TILE_NATIVE_FOG
		vec4 native_hfog = vec4(0.0, 0.0, 0.0, 1.0);
		bool use_native_hfog = false;
		vec4 legacy_fog = vec4(0.0);

		if ((tile_view_features & TILE_NATIVE_HEIGHT_FOG) != 0u && scene_data.height_fog.options.z > 0.0) {
			use_native_hfog = true;
			native_hfog = scene_data.height_fog_view.x > 0.0
					? native_height_fog_process(vertex)
					: native_height_fog_process_ray(view_origin, view_ray_dir, view_ray_len);
		} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
			legacy_fog = ange_legacy_fog_process(vertex);
		}

		if ((tile_view_features & TILE_AERIAL_PERSPECTIVE) != 0u && native_ap_enabled()) {
			vec4 ap = scene_data.height_fog_view.x > 0.0
					? native_ap_process(vertex)
					: native_ap_process_ray(gl_FragCoord.xy * scene_data.screen_pixel_size, view_ray_len);
			if (!use_native_hfog) {
				native_hfog = vec4(legacy_fog.rgb * legacy_fog.a / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - legacy_fog.a);
			}
			native_hfog = vec4(native_hfog.rgb + native_hfog.a * ap.rgb, native_hfog.a * clamp(ap.a, 0.0, 1.0));
			if (scene_data.aerial_perspective.z > 0.0) {
				native_hfog = ap;
			}
			use_native_hfog = true;
		}

		if (use_native_hfog) {
			vec3 fog_L = native_hfog.rgb * scene_data.emissive_exposure_normalization / float(sc_luminance_multiplier());
			out_rgb = out_rgb * native_hfog.a + fog_L;
			float air_debug = scene_data.aerial_perspective.z > 0.0 ? scene_data.aerial_perspective.z : scene_data.height_fog.options.y;
			if (air_debug == 1.0) {
				out_rgb = vec3(native_hfog.a) / float(sc_luminance_multiplier());
			} else if (air_debug == 2.0) {
				out_rgb = native_hfog.rgb / float(sc_luminance_multiplier());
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

	if ((tile_view_features & TILE_CAMERA_WATER) != 0u) {
		if (ange_unified.water_extinction.w != 0.) {
			CameraWaterTransport w = camera_water_transport_ray_submerged(vertex, view_ray_dir, view_ray_len, (flags & ANGE_GBUF_FLAG_FOG_DISABLED) == 0u, full_underwater);
			if (full_underwater) {
				out_rgb = camera_water_color(lit_radiance, w) / float(sc_luminance_multiplier());
			} else if (w.coverage > 0.0) {
				vec3 wet_rgb = camera_water_color(lit_radiance, w) / float(sc_luminance_multiplier());
				out_rgb = mix(out_rgb, wet_rgb, w.coverage);
			}
			out_rgb = camera_water_lens_with_d_bounds(out_rgb, w.water_d, wl_bounds);
		} else {
			out_rgb = camera_water_lens(out_rgb);
		}
	}
	frag_lighting = vec4(clamp(out_rgb, vec3(0.0), vec3(65000.0)), 0.0);
}
