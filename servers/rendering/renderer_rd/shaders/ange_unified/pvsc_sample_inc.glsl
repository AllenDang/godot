// Cascaded directional shadows and grounded capsule ambient occlusion.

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
		float cone_radius,
		float taa_frame_count,
		uvec2 atlas_tile, uint cascade) {
	vec2 pos = coord.xy;
	float depth = coord.z;
	vec2 px_size = scene_data_block.data.directional_shadow_pixel_size;

	// Exact cascade tile UV clamp to prevent blocker/PCF taps from bleeding into neighboring splits:
	vec2 tile_min = vec2(0.0);
	vec2 tile_max = vec2(1.0);
	bool sdsm = ange_unified.sdsm_active > 0.5 && split_offsets.y < split_offsets.w - 1e-3;
	if (sdsm) {
		// Packed pixel rectangles stay exact when multiple suns share one atlas.
		vec2 origin = vec2(atlas_tile.x & 65535u, atlas_tile.x >> 16u);
		vec2 size = vec2(atlas_tile.y & 65535u, atlas_tile.y >> 16u);
		tile_min = (origin + vec2(cascade & 1u, cascade >> 1u) * size) * px_size;
		tile_max = tile_min + size * px_size;
	} else if (split_offsets.x < split_offsets.w - 1e-3) {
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

	if (cone_radius <= 0.0) {
		vec2 uv = clamp(pos, tile_min, tile_max);
		bool reconstruct = sdsm && sc_directional_soft_shadow_samples() > 0u;
		float center = 0.0;
		if (!reconstruct) {
			center = texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(uv, depth));
			if (sc_directional_soft_shadow_samples() == 0u || center <= 0.0 || center >= 1.0) {
				return center;
			}
		}

		// Reconstruct the contour only where the hardware PCF footprint straddles it.
		// A separable three-texel box has four phase-dependent weights per axis.
		// Group the two left and two right weights into hardware bilinear lookups.
		vec2 grid = uv / px_size - 0.5;
		vec2 phase = fract(grid);
		vec2 origin = (floor(grid) + 0.5) * px_size;
		vec2 right_weight = 1.0 + phase;
		vec2 lo = clamp(origin - (1.0 - phase) / (2.0 - phase) * px_size, tile_min, tile_max);
		vec2 hi = clamp(origin + (1.0 + phase / right_weight) * px_size, tile_min, tile_max);
		right_weight *= 1.0 / 3.0;
		vec4 taps = vec4(texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(lo, depth)),
				texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(hi.x, lo.y, depth)),
				texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(lo.x, hi.y, depth)),
				texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(hi, depth)));
		float coverage = mix(mix(taps.x, taps.y, right_weight.x), mix(taps.z, taps.w, right_weight.x), right_weight.y);
		if (reconstruct) {
			// Fit the tangent from the four integrated quadrant comparisons. Extra
			// samples follow the silhouette; its cross-edge footprint stays narrow.
			vec2 gradient = vec2(mix(taps.y - taps.x, taps.w - taps.z, right_weight.y),
					mix(taps.z - taps.x, taps.w - taps.y, right_weight.x));
			float gradient_sq = dot(gradient, gradient);
			if (gradient_sq > 0.12 && coverage > 0.08 && coverage < 0.92) {
				vec2 tangent = vec2(-gradient.y, gradient.x) * inversesqrt(gradient_sq);
				vec2 offset = 2.0 * tangent * px_size;
				float a = texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(clamp(uv - offset, tile_min, tile_max), depth));
				float b = texture(sampler2DShadow(shadow_tex, shadow_sampler), vec3(clamp(uv + offset, tile_min, tile_max), depth));
				float strength = 0.35 * smoothstep(0.12, 0.35, gradient_sq) * smoothstep(0.08, 0.22, min(coverage, 1.0 - coverage));
				coverage = mix(coverage, 0.5 * (a + b), strength);
			}
			return smoothstep(0.12, 0.88, coverage);
		}
		float darkest = min(min(taps.x, taps.y), min(taps.z, taps.w));
		float brightest = max(max(taps.x, taps.y), max(taps.z, taps.w));
		// Keep the original coverage where the stencil sees a narrow caster or gap.
		float edge = smoothstep(0.45, 0.85, brightest - darkest);
		float confidence = smoothstep(0.0, 0.18, min(center, 1.0 - center)) * edge;
		return mix(center, smoothstep(0.29, 0.71, coverage), confidence);
	}

	float ang = (ange_shadow_ign(gl_FragCoord.xy, taa_frame_count) - 0.5) * 0.5235988;
	float sa = sin(ang);
	float ca = cos(ang);
	mat2 rot = mat2(vec2(ca, -sa), vec2(sa, ca));

	// uv_scale converts metres to atlas UV, including the cascade tile scale.
	// Limit the angular search footprint to the existing mobile sampling budget.
	vec2 search_uv = min(abs(uv_scale) * max(z_range, 0.0) * cone_radius, px_size * 7.4);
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

	// Fully lit samples skip the filter.
	if (blocker_cnt <= 0.0) {
		return 1.0;
	}

	float blocker_distance = max(blocker_sum / blocker_cnt - depth, 0.0) * z_range;
	vec2 radius_uv = min(abs(uv_scale) * (blocker_distance * cone_radius), px_size * 5.4);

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
	uint cascade;
	if (depth_z < directional_lights.data[i].shadow_split_offsets.x) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 0)
		pssm_coord = directional_lights.data[i].shadow_matrix1 * v;
		cascade_uv_scale = directional_lights.data[i].uv_scale1;
		cascade_z_range = directional_lights.data[i].shadow_z_range.x;
		cascade = 0u;
	} else if (depth_z < directional_lights.data[i].shadow_split_offsets.y) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 1)
		pssm_coord = directional_lights.data[i].shadow_matrix2 * v;
		cascade_uv_scale = directional_lights.data[i].uv_scale2;
		cascade_z_range = directional_lights.data[i].shadow_z_range.y;
		cascade = 1u;
	} else if (depth_z < directional_lights.data[i].shadow_split_offsets.z) {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 2)
		pssm_coord = directional_lights.data[i].shadow_matrix3 * v;
		cascade_uv_scale = directional_lights.data[i].uv_scale3;
		cascade_z_range = directional_lights.data[i].shadow_z_range.z;
		cascade = 2u;
	} else {
		vec4 v = vec4(vertex, 1.0);
		ANGE_PSSM_BIAS(v, 3)
		pssm_coord = directional_lights.data[i].shadow_matrix4 * v;
		cascade_uv_scale = directional_lights.data[i].uv_scale4;
		cascade_z_range = directional_lights.data[i].shadow_z_range.w;
		cascade = 3u;
	}
	pssm_coord /= max(pssm_coord.w, 1e-6);

	// The light buffer stores tan(angular diameter). Filter in terms of emitter radius.
	// At the 90-degree endpoint, tan(pi/2) can round to either sign.
	float diameter = abs(directional_lights.data[i].softshadow_angle);
	float cone_radius = diameter / (1.0 + sqrt(1.0 + diameter * diameter)) * directional_lights.data[i].soft_shadow_scale;

	float shadow = ange_sample_directional_pcss(
			directional_shadow_atlas,
			pssm_coord,
			cascade_uv_scale,
			cascade_z_range,
			directional_lights.data[i].shadow_split_offsets,
			cone_radius,
			taa_frame_count, directional_lights.data[i].atlas_tile, cascade);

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
					cone_radius,
					taa_frame_count, directional_lights.data[i].atlas_tile, cascade + 1u);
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
