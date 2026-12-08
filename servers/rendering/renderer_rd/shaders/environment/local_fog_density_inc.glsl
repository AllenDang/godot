// LFV_TERRAIN samples the same height field as the atmospheric AP compute.
float lfv_density(vec3 local, vec3 world, bool box, bool terrain, vec2 medium,
		float softness, float base, vec4 rect, vec2 heights) {
	float edge = box ? 1.0-max(max(abs(local.x),abs(local.y)),abs(local.z)) : 1.0-dot(local,local);
	float profile = smoothstep(0.0,softness,edge);
	if (!box) profile *= edge*edge;
	vec2 uv = (world.xz-rect.xy)*rect.zw;
	if (terrain && rect.z > 0.0 && all(greaterThanEqual(uv,vec2(0))) && all(lessThanEqual(uv,vec2(1)))) {
		base = heights.x + LFV_TERRAIN(uv)*heights.y;
	}
	return medium.x * profile * exp(-medium.y*max(0.0,world.y-base));
}
