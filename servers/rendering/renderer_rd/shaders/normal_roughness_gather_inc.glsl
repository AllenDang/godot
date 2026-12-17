// Each gather preserves sampler addressing and the hardware footprint order
// (lower x, upper y), (+,+), (+,-), (-,-). Transpose to decode each texel.
#ifdef USE_MULTIVIEW
vec4 normal_roughness_gather(texture2DArray tex, sampler smp, vec3 uv, int component) {
#else
vec4 normal_roughness_gather(texture2D tex, sampler smp, vec2 uv, int component) {
#endif
	mat4 channels = mat4(textureGather(multiviewSampler(tex, smp), uv, 0),
			textureGather(multiviewSampler(tex, smp), uv, 1),
			textureGather(multiviewSampler(tex, smp), uv, 2),
			textureGather(multiviewSampler(tex, smp), uv, 3));
	mat4 samples = transpose(channels);
	return vec4(normal_roughness_compatibility(samples[0])[component],
			normal_roughness_compatibility(samples[1])[component],
			normal_roughness_compatibility(samples[2])[component],
			normal_roughness_compatibility(samples[3])[component]);
}
