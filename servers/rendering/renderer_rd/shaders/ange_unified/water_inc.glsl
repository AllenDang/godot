// View-space positions and positive axial depths use the current raster camera.
vec2 water_project(vec3 position) {
	vec4 clip = projection_matrix * vec4(position, 1.0);
	return clip.xy / clip.w * 0.5 + 0.5;
}

vec4 water_opaque_hit_z(vec2 uv, float z) {
	if (z <= 0.0 || z > gl_FragCoord.z) {
		return vec4(0.0);
	}
	// Columns 0 and 1 of inv_projection_matrix have only diagonal [0].x and [1].y non-zero.
	vec2 ndc_xy = uv * 2.0 - 1.0;
	vec4 hit = inv_projection_matrix[2] * z + inv_projection_matrix[3];
	hit.xy += vec2(inv_projection_matrix[0].x, inv_projection_matrix[1].y) * ndc_xy;
	return vec4(hit.xyz / hit.w, 1.0);
}

vec4 water_opaque_hit(vec2 uv) {
#ifdef MODE_WATER_SUBPASS
	float z = subpassLoad(water_depth_in).r;
#else
	float z = texelFetch(sampler2D(water_opaque_depth, SAMPLER_NEAREST_CLAMP), ivec2(gl_FragCoord.xy), 0).r;
#endif
	return water_opaque_hit_z(uv, z);
}

#ifndef MODE_WATER_SUBPASS
// All channels share one validated full-resolution bilinear footprint. On
// disocclusion retain the unshifted radiance, never a scalar transmission.
vec3 water_scene_rgb(vec2 uv) {
	return textureLod(sampler2D(water_scene_color_full, SAMPLER_LINEAR_CLAMP), uv, 0.0).rgb;
}

vec3 water_refracted(vec2 screen_uv, vec3 surface, vec3 geo_n, vec3 n, vec3 view, vec4 hit) {
	if (hit.w == 0.0) {
		return water_scene_rgb(screen_uv);
	}
	float distance_m = length(hit.xyz - surface);
	float blend = smoothstep(0.015, 0.18, distance_m);
	if (ange_unified.water_budget.y >= 3.0) {
		blend *= 1.0 - smoothstep(18.0, 32.0, length(surface));
	}
	if (blend <= 0.001) {
		return water_scene_rgb(screen_uv);
	}

	// Anchor the bend at the opaque hit. Only the wave perturbation gets
	// the longer lever arm, even when a refracted ray is parallel to the screen.
	vec3 base_ray = refract(-view, geo_n, 1.0 / 1.333);
	vec3 wave_ray = refract(-view, n, 1.0 / 1.333);
	if (dot(base_ray, base_ray) < 0.5 || dot(wave_ray, wave_ray) < 0.5) {
		return water_scene_rgb(screen_uv);
	}
	vec3 disp = (base_ray + view) * min(distance_m, 0.24) + (wave_ray - base_ray) * min(distance_m, 1.35);
	if (hit.z + disp.z >= -1e-4) {
		return water_scene_rgb(screen_uv);
	}
	vec2 raw_uv = water_project(hit.xyz + disp);
	vec2 delta = raw_uv - screen_uv;
	delta /= 1.0 + length(delta) / 0.045;
	vec2 uv = screen_uv + delta;
	vec2 size_f = scene_data.viewport_size;
	ivec2 size = ivec2(size_f);
	ivec2 base = ivec2(floor(uv * size_f - 0.5));
	if (any(lessThan(base, ivec2(0))) || any(greaterThanEqual(base + 1, size))) {
		return water_scene_rgb(screen_uv);
	}
	vec2 pixel = scene_data.screen_pixel_size;
	// Gather order is (01,11,10,00). Project the plane once into clip
	// space and evaluate its signed distance for all four opaque taps.
	vec4 z = textureGather(sampler2D(water_opaque_depth, SAMPLER_NEAREST_CLAMP), uv, 0);
	if (any(lessThanEqual(z, vec4(0.0)))) {
		return water_scene_rgb(screen_uv);
	}
	vec4 plane_v = vec4(-geo_n, dot(surface, geo_n));
	vec4 plane = vec4(
			inv_projection_matrix[0].x * plane_v.x,
			inv_projection_matrix[1].y * plane_v.y,
			dot(inv_projection_matrix[2], plane_v),
			dot(inv_projection_matrix[3], plane_v));
	vec2 corner = (vec2(base) + 0.5) * pixel * 2.0 - 1.0;
	vec2 plane_step = 2.0 * pixel * plane.xy;
	vec4 heights = dot(corner, plane.xy) + plane.w + plane.z * z + vec4(plane_step.y, plane_step.x + plane_step.y, plane_step.x, 0.0);
	heights /= z * inv_projection_matrix[2].w + inv_projection_matrix[3].w;
	float below = min(min(heights.x, heights.y), min(heights.z, heights.w));
	blend *= smoothstep(0.002, 0.045, below);
	// A submerged hull can pass the plane test. Require both a large
	// absolute jump and a shallow relative depth to reject its footprint.
	float hit_depth = dot(surface - hit.xyz, geo_n);
	float jump = hit_depth - below;
	float shallow = 1.0 - smoothstep(0.30, 0.55, below / max(hit_depth, 0.05));
	blend *= 1.0 - smoothstep(0.28, 0.70, jump) * shallow;
	vec2 edge = min(uv, 1.0 - uv) * size_f;
	blend *= smoothstep(1.0, 3.0, min(edge.x, edge.y));
	if (blend <= 0.001) {
		return water_scene_rgb(screen_uv);
	}
	vec2 lo = (vec2(base) + 0.5) * pixel;
	vec2 hi = lo + pixel;
	// Broaden the bilinear kernel slightly with optical path length.
	uv = mix(uv, (lo + hi) * 0.5, 0.24 * smoothstep(0.6, 6.0, distance_m));
	vec3 color = water_scene_rgb(uv);
#ifdef UBERSHADER
	bool chroma = (uint(ange_unified.water_tier_flags.y) & 1u) != 0u;
#else
	bool chroma = ange_fwd_feature(FWD_WATER_REFRACTION_CHROMA);
#endif
	if (chroma) {
		vec2 offset = uv - screen_uv;
		vec2 prism = offset / max(length(offset), 0.0022) * (0.0022 * clamp(distance_m * 0.45, 0.0, 1.0));
		vec2 prism_px = prism * size_f;
		if (dot(prism_px, prism_px) >= 0.25 * 0.25) {
			color.r = textureLod(sampler2D(water_scene_color_full, SAMPLER_LINEAR_CLAMP), clamp(uv + prism, lo, hi), 0.0).r;
			color.b = textureLod(sampler2D(water_scene_color_full, SAMPLER_LINEAR_CLAMP), clamp(uv - prism, lo, hi), 0.0).b;
		}
	}
	if (blend < 0.999) {
		color = mix(water_scene_rgb(screen_uv), color, blend);
	}
	return color;
}
#endif

#ifdef MODE_WATER_UNDERSIDE
vec4 sample_sky_radiance(vec3 direction, float layer, float lod);
vec3 water_window_sky(vec3 direction) {
	vec3 color = ange_unified.flat_reflection;
	if (sc_scene_use_reflection_cubemap()) {
		color = sample_sky_radiance(scene_data.radiance_inverse_xform * direction, 0.0, 0.0).rgb *
				scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a;
	}
	return color * 2.8;
}

vec3 water_underside_ray(vec3 vertex, vec3 ray_dir, vec3 wave_n) {
	vec3 v = projection_matrix[3][3] > 0.5 ? vec3(0, 0, 1) : -ray_dir;
	vec3 n = -normalize(wave_n);
	float ci = clamp(dot(v, n), 0.0, 1.0);
	const float eta = 1.333;
	float ct = sqrt(max(0.0, 1.0 - eta * eta * (1.0 - ci * ci)));
	float fresnel = 1.0;
	vec3 window = vec3(0.0);
	if (ct > 0.0) {
		vec3 through = refract(-v, n, eta);
		float rs = (eta * ci - ct) / (eta * ci + ct);
		float rp = (ci - eta * ct) / (ci + eta * ct);
		fresnel = 0.5 * (rs * rs + rp * rp);
		window = water_window_sky(through);
		if (ct < 0.36) {
			float fringe = .012 * (1.0 - smoothstep(0.0, .36, ct));
			window.r = water_window_sky(normalize(through - n * fringe)).r;
			window.b = water_window_sky(normalize(through + n * fringe)).b;
			// Critical-angle liquid-silver rim where refracted rays graze the surface.
			float rim = smoothstep(0.0, 0.08, ct) * (1.0 - smoothstep(0.14, 0.36, ct));
			window += vec3(0.55, 0.95, 1.05) * rim * (1.15 * scene_data.emissive_exposure_normalization);
		}
		if (scene_data.directional_light_count > 0u) {
			float sun = clamp(dot(through, directional_lights.data[0].direction), 0.0, 1.0);
			float s2 = sun * sun;
			float s4 = s2 * s2;
			float s8 = s4 * s4;
			float s22 = (s8 * s8) * s4 * s2;
			float sun_disk = sun > 0.96 ? (4.5 * pow(sun, 900.0)) : 0.0;
			window += directional_lights.data[0].color * directional_lights.data[0].energy * (sun_disk + 0.42 * s22);
		}
	}
	vec3 up = scene_data.inv_view_matrix[1].xyz;
	vec3 bounce = reflect(-v, n);
	float bounce_y = dot(up, bounce);
	vec3 scatter = ange_unified.water_scatter.rgb * scene_data.emissive_exposure_normalization;
	vec3 submerged = scatter * (.75 + .45 * (1.0 - abs(bounce_y)));
#ifndef MODE_WATER_SUBPASS
	if ((draw_call.uv_offset_or_receiver_slot & 3u) != 0u && bounce_y < 0.0) {
		// Only accept reflected opaque receivers inside the water column.
		// Probe a bounded segment, never project through the eye plane.
		vec2 depth_size = scene_data.viewport_size;
		// Hoist linear clip-space endpoints out of the 6-step loop (projection is affine along the ray).
		vec4 clip_v = projection_matrix * vec4(vertex, 1.0);
		vec4 clip_b = projection_matrix * vec4(bounce, 0.0);
		vec2 inv_p_diag = vec2(inv_projection_matrix[0].x, inv_projection_matrix[1].y);
		for (int i = 1; i <= 6; ++i) {
			float step_t = 0.17 * float(i * i);
			float qz = vertex.z + bounce.z * step_t;
			if (qz >= -0.01) {
				break;
			}
			vec4 clip_q = clip_v + clip_b * step_t;
			vec2 st = clip_q.xy / clip_q.w * 0.5 + 0.5;
			vec2 edge = min(st, 1.0 - st);
			if (min(edge.x, edge.y) <= .001) {
				break;
			}
			ivec2 pixel = ivec2(st * depth_size);
			float z = texelFetch(sampler2D(water_opaque_depth, SAMPLER_NEAREST_CLAMP), pixel, 0).r;
			if (z <= 0.0) {
				continue;
			}
			vec4 p = inv_projection_matrix[2] * z + inv_projection_matrix[3];
			p.xy += inv_p_diag * (st * 2.0 - 1.0);
			vec3 hit = p.xyz / p.w;
			float below = dot(vertex - hit, up);
			if (below < .025 || abs(hit.z - qz) > .16 + .17 * float(i)) {
				continue;
			}
			vec3 scene = texelFetch(sampler2D(water_scene_color_full, SAMPLER_NEAREST_CLAMP), pixel, 0).rgb *
					(float(sc_luminance_multiplier()) / max(view_pre_exposure(int(ViewIndex)), 1e-6));
			float w = smoothstep(0., .06, min(edge.x, edge.y)) * smoothstep(.025, .16, below);
			submerged = mix(submerged, scene, w);
			break;
		}
	}
#endif
	return mix(window, submerged, fresnel);
}
vec3 water_underside(vec3 vertex, vec3 wave_n) {
	return water_underside_ray(vertex, normalize(vertex), wave_n);
}
#endif

vec4 water_sample_reflection(vec2 uv, vec3 view_dir, vec3 macro_n, vec3 world_n) {
	// Match WaterReflectionBuffers::prepare, including fractional scales and odd sizes.
	vec2 size = ceil(scene_data.viewport_size * ange_unified.water_tier_flags.z);
	vec3 slope = ange_view_dir(world_n - macro_n);
	vec2 edge = min(uv, 1.0 - uv);
	float gain = smoothstep(0.0, 0.055, min(edge.x, edge.y)) * smoothstep(0.02, 0.30, dot(view_dir, ange_view_dir(macro_n)));
	vec2 shift = (projection_matrix * vec4(slope, 0.0)).xy * 5.0;
	shift *= gain * min(1.0, 1.5 / max(length(shift), 1e-5));
	// water_reflection_resolved is already normal-guided denoised by water_reflect_denoise;
	// hardware bilinear lookup preserves smooth slope parallax while cutting 8x texelFetch + register spill.
	vec2 sample_uv = clamp(uv + shift / size, vec2(0.0), vec2(1.0));
	return textureLod(sampler2D(water_reflection_resolved, SAMPLER_LINEAR_CLAMP), sample_uv, 0.0);
}

vec4 water_lake_hit(vec2 uv, vec3 world_normal, vec3 surface) {
	vec2 offset = world_normal.xz * min(0.018, 0.16 / max(1.0, -surface.z));
	vec2 raw_uv = uv + (mat3(scene_data.view_matrix) * vec3(offset.x, 0.0, offset.y)).xy;
	vec2 sample_uv = clamp(raw_uv, vec2(0.002), vec2(0.998));
	vec2 edge = min(uv, 1.0 - uv);
	if (min(edge.x, edge.y) <= 0.0 || world_normal.y < 0.75) {
		return vec4(0.0);
	}
	vec4 hit = textureLod(sampler2D(lake_reflection, SAMPLER_LINEAR_CLAMP), sample_uv, 0.0);
	if (hit.a > 1e-4) {
		hit.rgb /= hit.a;
	}
	hit.a *= smoothstep(0.0, 0.012, min(edge.x, edge.y)) * smoothstep(0.75, 0.95, world_normal.y);
	return hit;
}

vec3 water_escape(vec3 ray, vec3 world_n) {
	vec3 direction = ange_inv_view_dir(ray);
	if (world_n.y > 0.5 && direction.y < 0.035) {
		direction.y = 0.035;
		return ange_view_dir(normalize(direction));
	}
	return ray;
}
