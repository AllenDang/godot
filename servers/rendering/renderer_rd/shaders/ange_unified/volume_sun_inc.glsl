float lfv_sun_visibility(vec3 pos) {
	float z = -pos.z;
	vec4 splits = LFV_SUN.shadow_split_offsets;
	if (LFV_SUN.shadow_opacity <= 0.0 || z >= splits.w) {
		return 1.0;
	}
	vec4 p = vec4(pos, 1.0);
	vec3 uvz;
#ifdef LFV_C0_ONLY
	uvz = (LFV_SUN.shadow_matrix1 * p).xyz;
#else
	if (z < splits.x) {
		uvz = (LFV_SUN.shadow_matrix1 * p).xyz;
	} else if (z < splits.y) {
		uvz = (LFV_SUN.shadow_matrix2 * p).xyz;
	} else if (z < splits.z) {
		uvz = (LFV_SUN.shadow_matrix3 * p).xyz;
	} else {
		uvz = (LFV_SUN.shadow_matrix4 * p).xyz;
	}
#endif
#ifdef LFV_SHADOW_COMPARE
	return mix(1.0, LFV_SHADOW_COMPARE(uvz.xy, uvz.z + 0.0001), LFV_SUN.shadow_opacity);
#else
	return mix(1.0, step(LFV_SHADOW(uvz.xy), uvz.z + 0.0001), LFV_SUN.shadow_opacity);
#endif
}
