// Apply each completed map's capture orientation before octahedral encoding.
// Layer, derivative LOD and border semantics remain identical to native sampling.
vec4 sample_sky_radiance(vec3 direction, float layer, float lod) {
	vec2 border = vec2(scene_data_block.data.radiance_border_size, 1.0 - 2.0 * scene_data_block.data.radiance_border_size);
#ifdef ANGE_TILE_LIGHTING_PASS
	if ((tile_view_features & TILE_SKY_CAPTURE_BLEND) == 0u) {
		vec2 old_uv = vec3_to_oct_with_border(direction, border);
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		return textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer), lod);
#else
		return textureLod(sampler2D(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), old_uv, lod);
#endif
	}
#elif defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS)
	if (sc_sky_capture_simple()) {
		float inv_l1 = 1.0 / (abs(direction.x) + abs(direction.y) + abs(direction.z));
		vec2 oct_e = direction.xy * inv_l1;
		oct_e = (direction.z >= 0.0) ? oct_e : oct_wrap(oct_e);
		vec2 old_uv = fma(oct_e, vec2(0.5 - scene_data_block.data.radiance_border_size), vec2(0.5));
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		return textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer), lod);
#else
		return textureLod(sampler2D(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), old_uv, lod);
#endif
	}
#endif
	uint fogged_maps = uint(scene_data_block.data.sky_capture_data.w);
	vec3 old_direction = (fogged_maps & 1u) != 0u ? scene_data_block.data.sky_capture_old_xform * direction : direction;
	vec2 old_uv = vec3_to_oct_with_border(old_direction, border);
#ifdef USE_RADIANCE_OCTMAP_ARRAY
	vec4 old_sample = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer), lod);
#else
	vec4 old_sample = textureLod(sampler2D(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), old_uv, lod);
#endif
	if (scene_data_block.data.sky_capture_data.x == 0.0) {
		return old_sample;
	}
	vec3 old_rgb = scene_data_block.data.sky_capture_data.z > 0.0 ? old_sample.rgb : scene_data_block.data.sky_capture_fallback.rgb;
	vec3 result = old_rgb;
	if (scene_data_block.data.sky_capture_data.y > 0.0) {
		vec3 next_direction = (fogged_maps & 2u) != 0u ? scene_data_block.data.sky_capture_next_xform * direction : direction;
		vec2 next_uv = vec3_to_oct_with_border(next_direction, border);
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		vec3 next_rgb = textureLod(sampler2DArray(radiance_octmap_next, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(next_uv, layer), lod).rgb;
#else
		vec3 next_rgb = textureLod(sampler2D(radiance_octmap_next, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), next_uv, lod).rgb;
#endif
		result = mix(old_rgb, next_rgb, scene_data_block.data.sky_capture_data.y);
	}
	return vec4(result, 1.0);
}

#ifdef USE_RADIANCE_OCTMAP_ARRAY
// Share capture-orientation transform and octahedral border projection across two
// adjacent roughness array layers, skipping the second fetch when blend == 0.
vec3 sample_sky_radiance_pair(vec3 direction, float layer_a, float layer_b, float blend, float lod) {
	vec2 border = vec2(scene_data_block.data.radiance_border_size, 1.0 - 2.0 * scene_data_block.data.radiance_border_size);
	bool need_b = blend > 0.0 && layer_b != layer_a;
#ifdef ANGE_TILE_LIGHTING_PASS
	if ((tile_view_features & TILE_SKY_CAPTURE_BLEND) == 0u) {
		vec2 old_uv = vec3_to_oct_with_border(direction, border);
		vec3 sa = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_a), lod).rgb;
		if (!need_b) {
			return sa;
		}
		vec3 sb = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_b), lod).rgb;
		return mix(sa, sb, blend);
	}
#elif defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS)
	if (sc_sky_capture_simple()) {
		float inv_l1 = 1.0 / (abs(direction.x) + abs(direction.y) + abs(direction.z));
		vec2 oct_e = direction.xy * inv_l1;
		oct_e = (direction.z >= 0.0) ? oct_e : oct_wrap(oct_e);
		vec2 old_uv = fma(oct_e, vec2(0.5 - scene_data_block.data.radiance_border_size), vec2(0.5));
		vec3 sa = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_a), lod).rgb;
		if (!need_b) {
			return sa;
		}
		vec3 sb = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_b), lod).rgb;
		return mix(sa, sb, blend);
	}
#endif
	uint fogged_maps = uint(scene_data_block.data.sky_capture_data.w);
	vec3 old_direction = (fogged_maps & 1u) != 0u ? scene_data_block.data.sky_capture_old_xform * direction : direction;
	vec2 old_uv = vec3_to_oct_with_border(old_direction, border);
	vec3 old_rgb = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_a), lod).rgb;
	if (need_b) {
		vec3 old_b = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_b), lod).rgb;
		old_rgb = mix(old_rgb, old_b, blend);
	}
	if (scene_data_block.data.sky_capture_data.x == 0.0) {
		return old_rgb;
	}
	vec3 base_rgb = scene_data_block.data.sky_capture_data.z > 0.0 ? old_rgb : scene_data_block.data.sky_capture_fallback.rgb;
	if (scene_data_block.data.sky_capture_data.y > 0.0) {
		vec3 next_direction = (fogged_maps & 2u) != 0u ? scene_data_block.data.sky_capture_next_xform * direction : direction;
		vec2 next_uv = vec3_to_oct_with_border(next_direction, border);
		vec3 next_rgb = textureLod(sampler2DArray(radiance_octmap_next, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(next_uv, layer_a), lod).rgb;
		if (need_b) {
			vec3 next_b = textureLod(sampler2DArray(radiance_octmap_next, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(next_uv, layer_b), lod).rgb;
			next_rgb = mix(next_rgb, next_b, blend);
		}
		return mix(base_rgb, next_rgb, scene_data_block.data.sky_capture_data.y);
	}
	return base_rgb;
}
#endif

#ifndef SKY_RADIANCE_SAMPLE_ONLY
bool native_ap_enabled() {
#ifdef USE_MULTIVIEW
	return scene_data.aerial_perspective[ViewIndex] > 0.0;
#else
	return scene_data.aerial_perspective.x > 0.0;
#endif
}
vec4 native_ap_process_ray(vec2 uv, float distance) {
	if (distance <= 100.0) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	// Sqrt locates the quadratic slice interval. Interpolate transport by
	// actual path distance inside it, not sqrt(distance): the latter biases
	// near-field radiance even when both cumulative slice integrals are exact.
	float depth = clamp(distance, 100.0, 96000.0);
	float u = (depth - 100.0) * (225.0 / 95900.0);
	float slice = min(floor(sqrt(u)), 14.0);
	float weight = clamp((u - slice * slice) / (2.0 * slice + 1.0), 0.0, 1.0);
	vec3 coord = vec3(clamp(uv, vec2(0.5 / 32.0), vec2(31.5 / 32.0)), (0.5 + slice + weight) / 16.0);
#ifdef USE_MULTIVIEW
	if (ViewIndex == 1) {
		return textureLod(sampler3D(aerial_perspective_volume_eye1, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), coord, 0.0);
	}
#endif
	return textureLod(sampler3D(aerial_perspective_volume, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), coord, 0.0);
}

vec4 native_ap_process(vec3 vertex) {
	vec3 origin_view = vec3(0.0);
#ifdef USE_MULTIVIEW
	origin_view = scene_data.eye_offset[ViewIndex].xyz;
#endif
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	if (!sc_camera_perspective() && scene_data.height_fog_view.x > 0.0) {
#else
	if (scene_data.height_fog_view.x > 0.0) {
#endif
		vec2 ndc = uv * 2.0 - 1.0;
		vec4 a = inv_projection_matrix * vec4(ndc, 1.0, 1.0);
		vec4 b = inv_projection_matrix * vec4(ndc, 0.5, 1.0);
		vec3 near_p = a.xyz / a.w;
		vec3 ray = b.xyz / b.w - near_p;
		origin_view += near_p - ray * (near_p.z / ray.z);
	}
	return native_ap_process_ray(uv, length(vertex - origin_view));
}

vec4 native_height_fog_process_ray(vec3 origin_view, vec3 view_ray, float distance_to_surface) {
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER) && !defined(USE_MULTIVIEW)
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
	if (sc_hf_direct() && sc_camera_perspective() && sc_skip_sharp_world_reflection()) {
#else
	if (sc_hf_direct() && sc_camera_perspective()) {
#endif
		float hf_start = scene_data.height_fog.density.w;
		if (distance_to_surface <= hf_start) {
			return vec4(0.0, 0.0, 0.0, 1.0);
		}
		float hf_rem = distance_to_surface - hf_start;
		float hf_ry = dot(scene_data.inv_view_matrix[1].xyz, view_ray);
		float hf_oy = scene_data.inv_view_matrix[1].w;
		float hf_falloff = scene_data.height_fog.density.y;
		float hf_sy = hf_oy + hf_ry * hf_start;
		float hf_ey = hf_oy + hf_ry * distance_to_surface;
		float hf_neg = -hf_falloff * (min(hf_sy, hf_ey) - scene_data.height_fog.density.z);
		float hf_x = hf_falloff * abs(hf_ry) * hf_rem;
		float hf_phi = (hf_x < 0.001)
				? (1.0 - hf_x * (0.5 - hf_x * (1.0 / 6.0 - hf_x * (1.0 / 24.0))))
				: ((1.0 - exp2(-hf_x * 1.44269504089)) / hf_x);
		float hf_tau2 = (scene_data.height_fog.density.x * 1.44269504089) * exp2(hf_neg * 1.44269504089) * hf_rem * hf_phi;
		float hf_trans = max(exp2(-hf_tau2), 1.0 - scene_data.height_fog.control.x);
		vec3 hf_scat = scene_data.height_fog.source.rgb * (1.0 - hf_trans);
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
		if (any(greaterThan(scene_data.height_fog.color0.rgb, vec3(0.0)))) {
#else
		if (sc_hf_has_dir0()) {
#endif
			float hf_ds = scene_data.height_fog.control.y;
			if (hf_rem > hf_ds) {
				vec3 hf_ray = vec3(dot(scene_data.inv_view_matrix[0].xyz, view_ray), hf_ry, dot(scene_data.inv_view_matrix[2].xyz, view_ray));
				float hf_d0 = dot(hf_ray, scene_data.height_fog.direction0.xyz);
				if (hf_d0 > 0.0) {
					float hf_df = 1.0 - hf_ds / hf_rem;
					float hf_dir_op = 1.0 - exp2(-hf_tau2 * hf_df);
					float hf_lobe;
					if (sc_hf_exp4()) {
						float hf_d02 = hf_d0 * hf_d0;
						hf_lobe = hf_d02 * hf_d02;
					} else {
						hf_lobe = pow(hf_d0, scene_data.height_fog.control.z);
					}
					hf_scat += scene_data.height_fog.color0.rgb * (hf_lobe * hf_dir_op * (1.0 / (4.0 * 3.141592653589793)));
				} else if (!sc_hf_exp4() && scene_data.height_fog.control.z <= 0.0) {
					float hf_df = 1.0 - hf_ds / hf_rem;
					float hf_dir_op = 1.0 - exp2(-hf_tau2 * hf_df);
					hf_scat += scene_data.height_fog.color0.rgb * (hf_dir_op * (1.0 / (4.0 * 3.141592653589793)));
				}
			}
		}
		return vec4(hf_scat, hf_trans);
	}
#endif
	if (scene_data.height_fog.control.w == 0.0 || scene_data.height_fog.control.x == 0.0 || scene_data.height_fog.density.x <= 0.0 || distance_to_surface <= scene_data.height_fog.density.w) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	// Row-major 3x4 inv_view_matrix -> world_dir = (dot(row0, v), dot(row1, v), dot(row2, v)).
	vec3 ray = vec3(
			dot(scene_data.inv_view_matrix[0].xyz, view_ray),
			dot(scene_data.inv_view_matrix[1].xyz, view_ray),
			dot(scene_data.inv_view_matrix[2].xyz, view_ray));
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER)
	if (!sc_sky_capture_simple()) {
		ray = normalize(ray);
	}
#else
	ray = normalize(ray);
#endif
	vec3 origin = vec3(
			dot(scene_data.inv_view_matrix[0], vec4(origin_view, 1.0)),
			dot(scene_data.inv_view_matrix[1], vec4(origin_view, 1.0)),
			dot(scene_data.inv_view_matrix[2], vec4(origin_view, 1.0)));
	float tau;
	float log_tau;
	bool direct_tau = height_fog_eval_tau(scene_data.height_fog, origin, ray, distance_to_surface, false, tau, log_tau);
	float raw_transmittance = exp2(-tau * 1.44269504089);
	float transmittance = max(raw_transmittance, 1.0 - scene_data.height_fog.control.x);
	if (raw_transmittance >= 1.0 - 1e-6) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER) && !defined(ANGE_FORWARD_WORLD_REFLECTIONS)
	bool capture_ready = sc_hf_has_capture() && scene_data.height_fog_view.y == 0.0 && scene_data.height_fog_view.z > 0.0;
#else
	bool capture_ready = scene_data.height_fog_view.y == 0.0 && scene_data.height_fog_view.z > 0.0;
#endif
	vec3 capture_color = vec3(0.0);
	if (capture_ready && scene_data.height_fog.source.w > 0.0 && transmittance < 1.0 - 1e-6) {
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER)
		vec3 radiance_ray = sc_sky_capture_simple() ? ray : (scene_data.radiance_inverse_xform * view_ray);
#else
		vec3 radiance_ray = scene_data.radiance_inverse_xform * view_ray;
#endif
		float roughness_layer = scene_data.height_fog.options.x * MAX_ROUGHNESS_LOD;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		float low_layer = floor(roughness_layer);
		float frac_layer = roughness_layer - low_layer;
		capture_color = sample_sky_radiance_pair(radiance_ray, low_layer, min(low_layer + 1.0, MAX_ROUGHNESS_LOD), frac_layer, 0.0);
#else
		capture_color = sample_sky_radiance(radiance_ray, 0.0, roughness_layer).rgb;
#endif
	}
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER) && !defined(ANGE_FORWARD_WORLD_REFLECTIONS)
	float hf_strength = (sc_hf_has_capture() && capture_ready) ? scene_data.height_fog.source.w : 0.0;
	vec3 hf_src = sc_hf_has_capture() ? mix(scene_data.height_fog.source.rgb, capture_color, hf_strength) : scene_data.height_fog.source.rgb;
	vec3 hf_scat = hf_src * (1.0 - transmittance);
	if ((sc_hf_has_dir0() || sc_hf_has_dir1()) && hf_strength < 1.0) {
		float dir_op = 0.0;
		if (!sc_hf_has_dir_start() || scene_data.height_fog.control.y == 0.0) {
			dir_op = (1.0 - raw_transmittance) * (1.0 - hf_strength);
		} else {
			float rem = max(distance_to_surface - scene_data.height_fog.density.w, 0.0);
			float df = rem > 0.0 ? max(1.0 - scene_data.height_fog.control.y / rem, 0.0) : 0.0;
			if (df > 0.0) {
				float dt = (direct_tau || log_tau < 69.0) ? (tau * df) : exp(clamp(log_tau + log(df), -80.0, 69.0));
				dir_op = (1.0 - exp2(-dt * 1.44269504089)) * (1.0 - hf_strength);
			}
		}
		if (dir_op > 0.0) {
			vec3 dcol = vec3(0.0);
			if (sc_hf_has_dir0()) {
				float d0 = dot(ray, scene_data.height_fog.direction0.xyz);
				dcol += d0 > 0.0 ? scene_data.height_fog.color0.rgb * pow(d0, scene_data.height_fog.control.z) : (scene_data.height_fog.control.z <= 0.0 ? scene_data.height_fog.color0.rgb : vec3(0.0));
			}
			if (sc_hf_has_dir1()) {
				float d1 = dot(ray, scene_data.height_fog.direction1.xyz);
				dcol += d1 > 0.0 ? scene_data.height_fog.color1.rgb * pow(d1, scene_data.height_fog.control.z) : (scene_data.height_fog.control.z <= 0.0 ? scene_data.height_fog.color1.rgb : vec3(0.0));
			}
			hf_scat += dcol * dir_op * (1.0 / (4.0 * 3.141592653589793));
		}
	}
	return vec4(hf_scat, transmittance);
#else
	return height_fog_integrate_from_tau(scene_data.height_fog, ray, distance_to_surface, false, capture_color, capture_ready, tau, log_tau, direct_tau, raw_transmittance, transmittance);
#endif
}

vec4 native_height_fog_process(vec3 vertex) {
	if (scene_data.height_fog.control.w == 0.0 || scene_data.height_fog.control.x == 0.0 || scene_data.height_fog.density.x <= 0.0) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	vec3 origin_view = vec3(0.0);
#ifdef USE_MULTIVIEW
	origin_view = scene_data.eye_offset[ViewIndex].xyz;
#endif
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	if (!sc_camera_perspective() && scene_data.height_fog_view.x > 0.0) {
#else
	if (scene_data.height_fog_view.x > 0.0) {
#endif
		vec2 ndc = gl_FragCoord.xy * scene_data.screen_pixel_size * 2.0 - 1.0;
		vec4 near_h = inv_projection_matrix * vec4(ndc, 1.0, 1.0);
		vec4 far_h = inv_projection_matrix * vec4(ndc, 0.0, 1.0);
		vec3 near_point = near_h.xyz / near_h.w;
		vec3 parallel_ray = far_h.xyz / far_h.w - near_point;
		origin_view += near_point - parallel_ray * (near_point.z / parallel_ray.z);
	}
	vec3 segment = vertex - origin_view;
	float dist2 = dot(segment, segment);
	float inv_dist = inversesqrt(max(dist2, 1e-20));
	float distance_to_surface = dist2 * inv_dist;
	if (distance_to_surface <= scene_data.height_fog.density.w) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	vec3 view_ray = segment * inv_dist;
	return native_height_fog_process_ray(origin_view, view_ray, distance_to_surface);
}

float native_height_fog_transmittance(vec3 vertex) {
	if (scene_data.height_fog.control.w == 0.0 || scene_data.height_fog.control.x == 0.0 || scene_data.height_fog.density.x <= 0.0) {
		return 1.0;
	}
	vec3 origin_view = vec3(0.0);
#ifdef USE_MULTIVIEW
	origin_view = scene_data.eye_offset[ViewIndex].xyz;
#endif
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	if (!sc_camera_perspective() && scene_data.height_fog_view.x > 0.0) {
#else
	if (scene_data.height_fog_view.x > 0.0) {
#endif
		vec2 ndc = gl_FragCoord.xy * scene_data.screen_pixel_size * 2.0 - 1.0;
		vec4 near_h = inv_projection_matrix * vec4(ndc, 1.0, 1.0);
		vec4 far_h = inv_projection_matrix * vec4(ndc, 0.0, 1.0);
		vec3 near_point = near_h.xyz / near_h.w;
		vec3 parallel_ray = far_h.xyz / far_h.w - near_point;
		origin_view += near_point - parallel_ray * (near_point.z / parallel_ray.z);
	}
	vec3 segment = vertex - origin_view;
	float dist2 = dot(segment, segment);
	float inv_dist = inversesqrt(max(dist2, 1e-20));
	float distance_to_surface = dist2 * inv_dist;
	if (distance_to_surface <= scene_data.height_fog.density.w) {
		return 1.0;
	}
	vec3 view_ray = segment * inv_dist;
	vec3 ray = normalize(vec3(
			dot(scene_data.inv_view_matrix[0].xyz, view_ray),
			dot(scene_data.inv_view_matrix[1].xyz, view_ray),
			dot(scene_data.inv_view_matrix[2].xyz, view_ray)));
	vec3 origin = vec3(
			dot(scene_data.inv_view_matrix[0], vec4(origin_view, 1.0)),
			dot(scene_data.inv_view_matrix[1], vec4(origin_view, 1.0)),
			dot(scene_data.inv_view_matrix[2], vec4(origin_view, 1.0)));
	return height_fog_transmittance(scene_data.height_fog, origin, ray, distance_to_surface);
}
#endif // SKY_RADIANCE_SAMPLE_ONLY
