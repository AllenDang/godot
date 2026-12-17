// Projector RGB is stored in the sRGB decal atlas. Alpha modulates emitted radiance.
vec2 omni_projector_uv(vec3 local_dir) {
	vec3 dir = normalize(local_dir);
	return dir.xy / (1.0 + abs(dir.z)) * 0.5 + 0.5;
}

vec3 sample_omni_projector(uint idx, vec3 vertex, vec3 vertex_ddx, vec3 vertex_ddy) {
	mat4 transform = omni_lights.data[idx].shadow_matrix;
	vec3 local = (transform * vec4(vertex, 1.0)).xyz;
	vec4 rect = omni_lights.data[idx].projector_rect;
	if (local.z >= 0.0) {
		rect.y += rect.w;
	}
	vec2 half_texel = 0.5 / vec2(textureSize(sampler2D(decal_atlas_srgb, light_projector_sampler), 0));
	vec2 uv = clamp(omni_projector_uv(local) * rect.zw, half_texel, rect.zw - half_texel);
	vec4 color;
	if (sc_projector_use_mipmaps()) {
		vec2 dx = omni_projector_uv(local + mat3(transform) * vertex_ddx) * rect.zw - uv;
		vec2 dy = omni_projector_uv(local + mat3(transform) * vertex_ddy) * rect.zw - uv;
		color = textureGrad(sampler2D(decal_atlas_srgb, light_projector_sampler), rect.xy + uv, dx, dy);
	} else {
		color = textureLod(sampler2D(decal_atlas_srgb, light_projector_sampler), rect.xy + uv, 0.0);
	}
	return color.rgb * color.a;
}

vec3 sample_spot_projector(uint idx, vec3 vertex, vec3 vertex_ddx, vec3 vertex_ddy) {
	mat4 transform = spot_lights.data[idx].shadow_matrix;
	vec4 clip = transform * vec4(vertex, 1.0);
	vec4 rect = spot_lights.data[idx].projector_rect;
	vec2 uv = clip.xy / clip.w * rect.zw;
	vec4 color;
	if (sc_projector_use_mipmaps()) {
		vec4 dx = clip + transform * vec4(vertex_ddx, 0.0);
		vec4 dy = clip + transform * vec4(vertex_ddy, 0.0);
		color = textureGrad(sampler2D(decal_atlas_srgb, light_projector_sampler), rect.xy + uv,
				dx.xy / dx.w * rect.zw - uv, dy.xy / dy.w * rect.zw - uv);
	} else {
		color = textureLod(sampler2D(decal_atlas_srgb, light_projector_sampler), rect.xy + uv, 0.0);
	}
	return color.rgb * color.a;
}

#if !defined(ANGE_TILE_LIGHTING_PASS) || defined(TILE_AREA_LIGHTS)
// Area shadow maps use one paraboloid and a range measured from the emitter center.
vec2 ange_area_shadow_uv(vec3 dir, vec4 rect) {
	return rect.xy + (dir.xy / (1.0 + abs(dir.z)) * 0.5 + 0.5) * rect.zw;
}

float ange_area_shadow(uint idx, vec3 vertex, vec3 normal) {
	vec2 texel = scene_data.shadow_atlas_pixel_size;
	vec4 rect = area_lights.data[idx].atlas_rect + vec4(texel, -2.0 * texel);
	mat4 transform = area_lights.data[idx].shadow_matrix;
	vec3 local = (transform * vec4(vertex, 1.0)).xyz;
	float center_dist = max(length(local), 1e-6);
	vec3 dir = local / center_dist;
	vec3 local_normal = normalize(mat3(transform) * normal);
	vec3 bias = local_normal * area_lights.data[idx].shadow_normal_bias * (1.0 - abs(dot(local_normal, dir)));
	float inv_range = area_lights.data[idx].cone_attenuation;
	float receiver = 1.0 - center_dist * inv_range;
	float compare_depth = receiver + area_lights.data[idx].shadow_bias * inv_range;
	float blur = area_lights.data[idx].soft_shadow_scale;
	float emitter_size = area_lights.data[idx].soft_shadow_size;
	uint samples = sc_penumbra_shadow_samples();
	float visibility;
#ifdef ANGE_TILE_LIGHTING_PASS
	bool soft_shadows = sc_tile_area_shadows();
#else
	bool soft_shadows = sc_use_light_soft_shadows();
#endif
	if (soft_shadows && emitter_size > 0.0 && samples > 0u) {
		vec3 up = abs(dir.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
		vec3 tangent = normalize(cross(up, dir));
		mat2x3 basis = mat2x3(tangent, cross(tangent, dir)) * (emitter_size * blur);
		float angle = ange_shadow_ign(gl_FragCoord.xy, scene_data.taa_frame_count) * (2.0 * M_PI);
		mat2 disk = mat2(vec2(cos(angle), -sin(angle)), vec2(sin(angle), cos(angle)));
		float sum = 0.0;
		float count = 0.0;
		[[dont_unroll]] for (uint i = 0u; i < samples; i++) {
			vec2 offset = disk * scene_data.penumbra_shadow_kernel[i].xy;
			vec2 uv = ange_area_shadow_uv(normalize(local + basis * offset), rect);
			float blocker = textureLod(sampler2D(shadow_atlas, SAMPLER_LINEAR_CLAMP), uv, 0.0).r;
			if (blocker > receiver) {
				sum += blocker;
				count += 1.0;
			}
		}
		if (count == 0.0) {
			return 1.0;
		}
		float blocker = sum / count;
		basis *= (blocker - receiver) / max(1.0 - blocker, 1e-5);
		visibility = 0.0;
		[[dont_unroll]] for (uint i = 0u; i < samples; i++) {
			vec2 offset = disk * scene_data.penumbra_shadow_kernel[i].xy;
			vec3 ray = normalize(normalize(local + basis * offset) + bias);
			vec2 uv = ange_area_shadow_uv(ray, rect);
			visibility += textureLod(sampler2DShadow(shadow_atlas, shadow_sampler), vec3(uv, compare_depth), 0.0);
		}
		visibility /= float(samples);
	} else {
		vec3 ray = normalize(dir + bias);
		float scale = 1.0 / (1.0 + abs(ray.z));
		visibility = ange_sample_omni_dp_pcf(shadow_atlas, blur * scale, ray.xy * scale, rect, vec2(0.0), compare_depth, scene_data.taa_frame_count);
	}
	return mix(1.0, visibility, area_lights.data[idx].shadow_opacity);
}
#endif
