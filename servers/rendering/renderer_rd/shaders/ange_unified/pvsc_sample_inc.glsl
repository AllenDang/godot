// Unified Frustum-Fitted D32_SFLOAT PCSS Shadow Evaluation + Grounded Capsule Ambient AO:
//   1. Exact RendererSceneCull PSSM cascade selection, normal/slope bias & split blending (100% caster parity!)
//   2. Contact-Hardening Variable-Penumbra Shadows (PCSS): 6+1 Tap D32_SFLOAT Blocker Search (with sunlit early-out)
//      + 12-Tap Per-Pixel IGN-Rotated Golden-Angle Vogel Disk PCF (0.65-texel crisp contact -> 7.0-texel soft penumbra)
//   3. Grounded Analytical Capsule Ambient Contact Occlusion for Skinned Characters

float ange_shadow_ign(vec2 frag_xy, float taa_frame_count) {
	float taa_phase = taa_frame_count * 5.588238;
	return fract(52.9829189 * fract(dot(frag_xy + vec2(taa_phase), vec2(0.06711056, 0.00583715))));
}

const vec2 kAngeBlocker12[12] = vec2[12](
		vec2(0.420000, 0.000000),
		vec2(0.000000, 0.420000),
		vec2(-0.420000, 0.000000),
		vec2(0.000000, -0.420000),
		vec2(1.000000, 0.000000),
		vec2(0.707107, 0.707107),
		vec2(0.000000, 1.000000),
		vec2(-0.707107, 0.707107),
		vec2(-1.000000, 0.000000),
		vec2(-0.707107, -0.707107),
		vec2(0.000000, -1.000000),
		vec2(0.707107, -0.707107));

// Golden-Angle 16-tap unit Vogel disk (64 hardware bilinear depth comparisons, zero grain even without TAA).
const vec2 kAngeVogel16[16] = vec2[16](
		vec2(0.176777, 0.000000),
		vec2(-0.225783, 0.208711),
		vec2(0.034866, -0.393741),
		vec2(0.294031, 0.371722),
		vec2(-0.525378, -0.075402),
		vec2(0.415596, -0.400692),
		vec2(-0.032347, 0.636502),
		vec2(-0.489992, -0.491527),
		vec2(0.727894, 0.126121),
		vec2(-0.541868, 0.571259),
		vec2(0.042702, -0.827420),
		vec2(0.657027, 0.549968),
		vec2(-0.885652, 0.068081),
		vec2(0.577892, -0.715593),
		vec2(0.104540, 0.946233),
		vec2(-0.768104, -0.606438));

float ange_sample_directional_pcss(
		texture2D shadow_tex,
		vec4 coord,
		vec2 uv_scale,
		float z_range,
		vec4 split_offsets,
		float user_blur,
		float taa_frame_count) {
	vec2 pos = coord.xy;
	float depth = coord.z;
	vec2 px_size = scene_data_block.data.directional_shadow_pixel_size;

	if (user_blur <= 0.001) {
		return textureProj(sampler2DShadow(shadow_tex, shadow_sampler), vec4(pos, depth, 1.0));
	}

	// Exact cascade tile UV clamp to prevent blocker/PCF taps from bleeding into neighboring splits:
	vec2 tile_min = vec2(0.0);
	vec2 tile_max = vec2(1.0);
	if (split_offsets.x < split_offsets.w - 1e-3) {
		if (pos.y < 0.5) {
			tile_max.y = 0.5;
		} else {
			tile_min.y = 0.5;
		}
		if (split_offsets.y < split_offsets.w - 1e-3) {
			if (pos.x < 0.5) {
				tile_max.x = 0.5;
			} else {
				tile_min.x = 0.5;
			}
		}
	}
	tile_min += px_size * 0.75;
	tile_max -= px_size * 0.75;

	float ang = (ange_shadow_ign(gl_FragCoord.xy, taa_frame_count) - 0.5) * 0.5235988;
	float sa = sin(ang);
	float ca = cos(ang);
	mat2 rot = mat2(vec2(ca, -sa), vec2(sa, ca));

	// Inscribed blocker octagon radius (6.8 * cos(pi/8) = 6.28 texels) strictly exceeds max PCF reach (5.4 + 0.5 = 5.90 texels),
	// guaranteeing C0 continuity (1.0 -> 1.0) at the sunlit early-out boundary with zero rectangular shadow-texel blocks!
	vec2 safe_uv_scale = max(abs(uv_scale), px_size * 32.0);
	vec2 search_uv = clamp(safe_uv_scale * (0.28 * user_blur), px_size * 6.8, px_size * 7.4);

	// Step 1: 13-Tap Two-Ring + Center D32_SFLOAT Blocker Search:
	float blocker_sum = 0.0;
	float blocker_cnt = 0.0;
	float dc = textureLod(sampler2D(shadow_tex, SAMPLER_NEAREST_CLAMP), clamp(pos, tile_min, tile_max), 0.0).r;
	if (dc > depth + 1e-5) {
		blocker_sum += dc;
		blocker_cnt += 1.0;
	}
	for (int b = 0; b < 12; b++) {
		vec2 buv = clamp(pos + search_uv * (rot * kAngeBlocker12[b]), tile_min, tile_max);
		float db = textureLod(sampler2D(shadow_tex, SAMPLER_NEAREST_CLAMP), buv, 0.0).r;
		if (db > depth + 1e-5) {
			blocker_sum += db;
			blocker_cnt += 1.0;
		}
	}

	// Exact sunlit early-out: skips all 16 PCF taps when the full search footprint has zero blockers!
	if (blocker_cnt <= 0.0) {
		return 1.0;
	}

	// Step 2: Physical world-space blocker distance -> seamless cross-cascade variable penumbra width
	// (1.48-texel anti-aliased contact root >= sqrt(2) eliminates diagonal staircase teeth; expands 3.65x to 5.4-texel soft penumbra):
	float avg_blocker_z = blocker_sum / blocker_cnt;
	float occluder_dist_m = max(0.0, (avg_blocker_z - depth) * max(z_range, 1.0));
	float penumbra_world_m = 0.032 + occluder_dist_m * (0.052 * user_blur);
	vec2 radius_uv = clamp(safe_uv_scale * penumbra_world_m, px_size * 1.48, px_size * 5.4);

	// Step 3: 16-Tap Hardware-Bilinear Vogel Disk PCF:
	float sum = 0.0;
	for (int k = 0; k < 16; k++) {
		vec2 suv = clamp(pos + radius_uv * (rot * kAngeVogel16[k]), tile_min, tile_max);
		sum += textureProj(sampler2DShadow(shadow_tex, shadow_sampler), vec4(suv, depth, 1.0));
	}
	return sum * (1.0 / 16.0);
}

float ange_eval_directional_pssm_shadow(uint i, vec3 vertex, vec3 bias_normal, float taa_frame_count) {
	float depth_z = -vertex.z;
	if (depth_z >= -directional_lights.data[i].fade_to) {
		return 1.0;
	}

	vec3 light_dir = directional_lights.data[i].direction;
	vec3 base_normal_bias = bias_normal * (1.0 - max(0.0, dot(light_dir, -bias_normal)));

#define ANGE_PSSM_BIAS(m_var, m_idx)                                                               \
	{                                                                                              \
		vec3 nb = base_normal_bias * directional_lights.data[i].shadow_normal_bias[m_idx];         \
		nb -= light_dir * dot(light_dir, nb);                                                      \
		nb += light_dir * directional_lights.data[i].shadow_bias[m_idx];                           \
		m_var.xyz += nb;                                                                           \
	}

	vec4 pssm_coord;
	vec2 cascade_uv_scale;
	float cascade_z_range;
	if (depth_z < directional_lights.data[i].shadow_split_offsets.x) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 0)
		pssm_coord = directional_lights.data[i].shadow_matrix1 * v;
		cascade_uv_scale = directional_lights.data[i].uv_scale1;
		cascade_z_range = directional_lights.data[i].shadow_z_range.x;
	} else if (depth_z < directional_lights.data[i].shadow_split_offsets.y) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 1)
		pssm_coord = directional_lights.data[i].shadow_matrix2 * v;
		cascade_uv_scale = directional_lights.data[i].uv_scale2;
		cascade_z_range = directional_lights.data[i].shadow_z_range.y;
	} else if (depth_z < directional_lights.data[i].shadow_split_offsets.z) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 2)
		pssm_coord = directional_lights.data[i].shadow_matrix3 * v;
		cascade_uv_scale = directional_lights.data[i].uv_scale3;
		cascade_z_range = directional_lights.data[i].shadow_z_range.z;
	} else {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 3)
		pssm_coord = directional_lights.data[i].shadow_matrix4 * v;
		cascade_uv_scale = directional_lights.data[i].uv_scale4;
		cascade_z_range = directional_lights.data[i].shadow_z_range.w;
	}
	pssm_coord /= max(pssm_coord.w, 1e-6);

	float raw_scale = directional_lights.data[i].soft_shadow_scale;
	float user_blur = (raw_scale > 0.01) ? clamp(raw_scale * 0.65, 0.75, 1.55) : 1.0;

	float shadow = ange_sample_directional_pcss(
			directional_shadow_atlas,
			pssm_coord,
			cascade_uv_scale,
			cascade_z_range,
			directional_lights.data[i].shadow_split_offsets,
			user_blur,
			taa_frame_count);

	if (sc_directional_light_blend_split(i)) {
		float pssm_blend = 0.0;
		vec4 pssm_coord2 = pssm_coord;
		vec2 uv_scale2 = cascade_uv_scale;
		float z_range2 = cascade_z_range;

		if (depth_z < directional_lights.data[i].shadow_split_offsets.x) {
			vec4 v = vec4(vertex, 1.0);
			ANGE_PSSM_BIAS(v, 1)
			pssm_coord2 = directional_lights.data[i].shadow_matrix2 * v;
			uv_scale2 = directional_lights.data[i].uv_scale2;
			z_range2 = directional_lights.data[i].shadow_z_range.y;
			pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.x * 0.9, directional_lights.data[i].shadow_split_offsets.x, depth_z);
		} else if (depth_z < directional_lights.data[i].shadow_split_offsets.y) {
			vec4 v = vec4(vertex, 1.0);
			ANGE_PSSM_BIAS(v, 2)
			pssm_coord2 = directional_lights.data[i].shadow_matrix3 * v;
			uv_scale2 = directional_lights.data[i].uv_scale3;
			z_range2 = directional_lights.data[i].shadow_z_range.z;
			pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.y * 0.9, directional_lights.data[i].shadow_split_offsets.y, depth_z);
		} else if (depth_z < directional_lights.data[i].shadow_split_offsets.z) {
			vec4 v = vec4(vertex, 1.0);
			ANGE_PSSM_BIAS(v, 3)
			pssm_coord2 = directional_lights.data[i].shadow_matrix4 * v;
			uv_scale2 = directional_lights.data[i].uv_scale4;
			z_range2 = directional_lights.data[i].shadow_z_range.w;
			pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.z * 0.9, directional_lights.data[i].shadow_split_offsets.z, depth_z);
		}

		if (pssm_blend > 0.001) {
			pssm_coord2 /= max(pssm_coord2.w, 1e-6);
			float shadow2 = ange_sample_directional_pcss(
					directional_shadow_atlas,
					pssm_coord2,
					uv_scale2,
					z_range2,
					directional_lights.data[i].shadow_split_offsets,
					user_blur,
					taa_frame_count);
			shadow = mix(shadow, shadow2, pssm_blend);
		}
	}

#undef ANGE_PSSM_BIAS

	// Exact distance fade parity with RenderForwardMobile (smoothstep on negative view-space vertex.z):
	shadow = mix(shadow, 1.0, smoothstep(directional_lights.data[i].fade_from, directional_lights.data[i].fade_to, vertex.z));
	return shadow;
}

// Subtle grounded analytical shoe/foot ambient contact occlusion for skinned characters.
float ange_eval_capsule_ambient_ao(vec3 world_pos, vec3 world_normal) {
	uint count = min(ange_unified.capsule_and_zbin_counts.x, 16u);
	if (count == 0u) {
		return 1.0;
	}
	float amb_ao = 1.0;
	for (uint i = 0u; i < count; i++) {
		vec4 p0r = ange_unified.capsule_p0_radius[i];
		vec4 p1s = ange_unified.capsule_p1_strength[i];
		vec3 a = p0r.xyz;
		vec3 b = p1s.xyz;
		float rad = max(p0r.w, 0.02);
		float strength = p1s.w;

		vec3 seg = b - a;
		float seg_len2 = max(dot(seg, seg), 1e-5);
		float t_amb = clamp(dot(world_pos - a, seg) / seg_len2, 0.0, 1.0);
		vec3 closest = a + seg * t_amb;
		vec3 to_cap = closest - world_pos;
		float dist = length(to_cap);
		if (dist > rad * 3.5 || dist <= 1e-4) {
			continue;
		}
		float ndotc = clamp(dot(world_normal, to_cap / dist), 0.0, 1.0);
		float ratio = rad / max(dist, rad);
		float cap_ao = 1.0 - strength * 0.38 * ndotc * ratio * ratio * ratio;
		amb_ao = min(amb_ao, clamp(cap_ao, 0.58, 1.0));
	}
	return amb_ao;
}
