struct LocalFogVolumeGPU {
	vec4 row0, row1, row2;
	uvec4 packed;
	vec4 noise_phase;
	vec4 world_min, world_max;
};

// R11G11B10F has the same exponent bias as fp16.
vec3 lfv_unpack_rgb(uint bits) {
	return vec3(unpackHalf2x16((bits & 2047u) << 4).x,
			unpackHalf2x16(((bits >> 11) & 2047u) << 4).x,
			unpackHalf2x16((bits >> 22) << 5).x);
}

uint lfv_pack_rgb(vec3 color) {
	color = clamp(color, vec3(0.0), vec3(64000.0));
	return (packHalf2x16(vec2(color.r, 0)) >> 4) |
			((packHalf2x16(vec2(color.g, 0)) >> 4) << 11) |
			((packHalf2x16(vec2(color.b, 0)) >> 5) << 22);
}
