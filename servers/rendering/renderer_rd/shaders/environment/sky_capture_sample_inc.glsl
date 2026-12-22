// Apply each completed map's capture orientation before octahedral encoding.
// Layer, derivative LOD and border semantics remain identical to native sampling.
vec4 sample_capture_pair(vec3 direction, float layer, float lod, float border_size, vec4 capture_data,
		vec3 fallback, mat3 old_xform, mat3 next_xform) {
	vec2 border = vec2(border_size, 1.0 - 2.0 * border_size);
#ifdef ANGE_TILE_LIGHTING_PASS
	if ((tile_view_features & TILE_SKY_CAPTURE_BLEND) == 0u) {
		vec2 old_uv = vec3_to_oct_with_border(direction, border);
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		return textureLod(SKY_CAPTURE_CURRENT, vec3(old_uv, layer), lod);
#else
		return textureLod(SKY_CAPTURE_CURRENT, old_uv, lod);
#endif
	}
#endif
	uint fogged_maps = uint(capture_data.w);
	vec3 old_direction = (fogged_maps & 1u) != 0u ? old_xform * direction : direction;
	vec2 old_uv = vec3_to_oct_with_border(old_direction, border);
#ifdef USE_RADIANCE_OCTMAP_ARRAY
	vec4 old_sample = textureLod(SKY_CAPTURE_CURRENT, vec3(old_uv, layer), lod);
#else
	vec4 old_sample = textureLod(SKY_CAPTURE_CURRENT, old_uv, lod);
#endif
	if (capture_data.x == 0.0) {
		return old_sample;
	}
	vec3 old_rgb = capture_data.z > 0.0 ? old_sample.rgb : fallback;
	vec3 result = old_rgb;
	if (capture_data.y > 0.0) {
		vec3 next_direction = (fogged_maps & 2u) != 0u ? next_xform * direction : direction;
		vec2 next_uv = vec3_to_oct_with_border(next_direction, border);
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		vec3 next_rgb = textureLod(SKY_CAPTURE_NEXT, vec3(next_uv, layer), lod).rgb;
#else
		vec3 next_rgb = textureLod(SKY_CAPTURE_NEXT, next_uv, lod).rgb;
#endif
		result = mix(old_rgb, next_rgb, capture_data.y);
	}
	return vec4(result, 1.0);
}
