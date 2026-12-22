// Classification and marching must select the same full-res sample and shell interval.
layout(set = 0, binding = 6) uniform sampler2D depth_tex;

// (0,0), (1,1), (1,0), (0,1), without a dynamically indexed local array.
ivec2 bayer_offset(int phase) {
	return ivec2((phase ^ (phase >> 1)) & 1, phase & 1);
}

bool cloud_interval(ivec2 id, out vec2 uv, out float scene, out vec3 ray, out vec3 offset,
		out vec2 inner, out float start, out float stop) {
	ivec2 size = textureSize(depth_tex, 0);
	int frame = int(view.settings.w);
	// Clamp-to-edge repeats the last row/column for odd extents. Rotate
	// row-major depths into frame, frame+1, frame+2, frame+3 Bayer order.
	vec4 row = textureGather(depth_tex, vec2(id * 2 + 1) / vec2(size)).wzxy;
	vec4 depths = row.xwyz;
	if ((frame & 2) != 0) {
		depths = depths.zwxy;
	}
	if ((frame & 1) != 0) {
		depths = depths.yzwx;
	}
	float nearest = max(max(depths.x, depths.y), max(depths.z, depths.w));
	float farthest = min(min(depths.x, depths.y), min(depths.z, depths.w));
	float z = depths.x;
	int phase = frame;
	if (nearest - farthest > 0.03 * nearest) {
		// Always cover an isolated sky opening. Nearer surfaces can
		// reject a layer behind them, but cannot reconstruct a missing sky.
		bool foreground = farthest > 0.0 && ((id.x + id.y + frame) & 1) == 0;
		z = foreground ? nearest : farthest;
		// A tie belongs to the first matching Bayer phase.
		phase += z == depths.x ? 0 : (z == depths.y ? 1 : (z == depths.z ? 2 : 3));
	}
	ivec2 full_px = min(id * 2 + bayer_offset(phase), size - 1);
	uv = (vec2(full_px) + 0.5) / vec2(size);
	vec3 eye;
	camera_ray(uv, eye, ray);
	scene = scene_distance(uv, z, eye);
	offset = eye * 0.001 - p.eye.xyz;
	vec3 radial = offset + vec3(0, p.eye.y, 0);
	inner = cloud_sphere(radial, ray, p.eye.w, p.shell.x);
	vec2 outer = cloud_sphere(radial, ray, p.eye.w, p.shell.x + p.shell.y);
	vec2 ground = cloud_sphere(radial, ray, p.eye.w, 0.0);
	stop = min(outer.y, scene * 0.001);
	if (ground.x > 0.0 && ground.y >= ground.x) {
		stop = min(stop, ground.x);
	}
	start = max(0.0005, outer.x);
	if (inner.x <= start && inner.y > start) {
		start = inner.y;
	}
	return stop > start && p.shell.z * p.shell.w > 0.0;
}
