// Unified Frustum-Fitted D32_SFLOAT PSSM Shadow Evaluation + Grounded Capsule Ambient AO:
//   1. Exact RendererSceneCull PSSM cascade selection, normal/slope bias & split blending (100% caster parity!)
//   2. 12-Tap Per-Pixel IGN-Rotated Golden-Angle Vogel Disk Hardware Bilinear PCF on >=2048x2048 D32_SFLOAT Atlas
//   3. Grounded Analytical Capsule Ambient Contact Occlusion for Skinned Characters

float ange_shadow_ign(vec2 frag_xy, float taa_frame_count) {
	float taa_phase = taa_frame_count * 5.588238;
	return fract(52.9829189 * fract(dot(frag_xy + vec2(taa_phase), vec2(0.06711056, 0.00583715))));
}

// Golden-Angle 12-tap unit Vogel disk (isotropic coverage, temporally converges to 96 taps under MobileTAAU).
const vec2 kAngeVogel12[12] = vec2[12](
		vec2(0.204124, 0.000000),
		vec2(-0.260711, 0.240999),
		vec2(0.040260, -0.454653),
		vec2(0.339518, 0.429228),
		vec2(-0.606654, -0.087067),
		vec2(0.479889, -0.462679),
		vec2(-0.037351, 0.734969),
		vec2(-0.565794, -0.567566),
		vec2(0.840499, 0.145632),
		vec2(-0.625695, 0.659633),
		vec2(0.049308, -0.955422),
		vec2(0.758669, 0.635048));

float ange_sample_directional_vogel12(texture2D shadow_tex, vec2 radius_uv, vec4 coord, float taa_frame_count) {
	vec2 pos = coord.xy;
	float depth = coord.z;
	if (dot(radius_uv, radius_uv) <= 1e-12) {
		return textureProj(sampler2DShadow(shadow_tex, shadow_sampler), vec4(pos, depth, 1.0));
	}

	float ang = ange_shadow_ign(gl_FragCoord.xy, taa_frame_count) * (2.0 * 3.14159265);
	float sa = sin(ang);
	float ca = cos(ang);
	mat2 rot = mat2(vec2(ca, -sa), vec2(sa, ca));

	float sum = 0.0;
	for (int k = 0; k < 12; k++) {
		vec2 ofs = radius_uv * (rot * kAngeVogel12[k]);
		sum += textureProj(sampler2DShadow(shadow_tex, shadow_sampler), vec4(pos + ofs, depth, 1.0));
	}
	return sum * (1.0 / 12.0);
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
	float blur_factor;
	if (depth_z < directional_lights.data[i].shadow_split_offsets.x) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 0)
		pssm_coord = directional_lights.data[i].shadow_matrix1 * v;
		blur_factor = 1.0;
	} else if (depth_z < directional_lights.data[i].shadow_split_offsets.y) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 1)
		pssm_coord = directional_lights.data[i].shadow_matrix2 * v;
		blur_factor = directional_lights.data[i].shadow_split_offsets.x / max(directional_lights.data[i].shadow_split_offsets.y, 1e-4);
	} else if (depth_z < directional_lights.data[i].shadow_split_offsets.z) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 2)
		pssm_coord = directional_lights.data[i].shadow_matrix3 * v;
		blur_factor = directional_lights.data[i].shadow_split_offsets.x / max(directional_lights.data[i].shadow_split_offsets.z, 1e-4);
	} else {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 3)
		pssm_coord = directional_lights.data[i].shadow_matrix4 * v;
		blur_factor = directional_lights.data[i].shadow_split_offsets.x / max(directional_lights.data[i].shadow_split_offsets.w, 1e-4);
	}
	pssm_coord /= max(pssm_coord.w, 1e-6);

	bool blend_split = sc_directional_light_blend_split(i);
	float blend_split_weight = blend_split ? 1.0 : 0.0;
	float raw_scale = directional_lights.data[i].soft_shadow_scale;
	float eff_texel_radius = (raw_scale <= 0.001) ? 0.0 : clamp(max(raw_scale, 1.85), 1.25, 4.0);
	vec2 base_px = scene_data_block.data.directional_shadow_pixel_size * eff_texel_radius;

	float shadow = ange_sample_directional_vogel12(
			directional_shadow_atlas,
			base_px * (blur_factor + (1.0 - blur_factor) * blend_split_weight),
			pssm_coord,
			taa_frame_count);

	if (blend_split) {
		float pssm_blend = 0.0;
		float blur_factor2 = 1.0;
		vec4 pssm_coord2 = pssm_coord;

		if (depth_z < directional_lights.data[i].shadow_split_offsets.x) {
			vec4 v = vec4(vertex, 1.0);
			ANGE_PSSM_BIAS(v, 1)
			pssm_coord2 = directional_lights.data[i].shadow_matrix2 * v;
			pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.x * 0.9, directional_lights.data[i].shadow_split_offsets.x, depth_z);
			blur_factor2 = directional_lights.data[i].shadow_split_offsets.x / max(directional_lights.data[i].shadow_split_offsets.y, 1e-4);
		} else if (depth_z < directional_lights.data[i].shadow_split_offsets.y) {
			vec4 v = vec4(vertex, 1.0);
			ANGE_PSSM_BIAS(v, 2)
			pssm_coord2 = directional_lights.data[i].shadow_matrix3 * v;
			pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.y * 0.9, directional_lights.data[i].shadow_split_offsets.y, depth_z);
			blur_factor2 = directional_lights.data[i].shadow_split_offsets.x / max(directional_lights.data[i].shadow_split_offsets.z, 1e-4);
		} else if (depth_z < directional_lights.data[i].shadow_split_offsets.z) {
			vec4 v = vec4(vertex, 1.0);
			ANGE_PSSM_BIAS(v, 3)
			pssm_coord2 = directional_lights.data[i].shadow_matrix4 * v;
			pssm_blend = smoothstep(directional_lights.data[i].shadow_split_offsets.z * 0.9, directional_lights.data[i].shadow_split_offsets.z, depth_z);
			blur_factor2 = directional_lights.data[i].shadow_split_offsets.x / max(directional_lights.data[i].shadow_split_offsets.w, 1e-4);
		}

		if (pssm_blend > 0.001) {
			pssm_coord2 /= max(pssm_coord2.w, 1e-6);
			float shadow2 = ange_sample_directional_vogel12(
					directional_shadow_atlas,
					base_px * (blur_factor2 + (1.0 - blur_factor2) * blend_split_weight),
					pssm_coord2,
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
