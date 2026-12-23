layout(std140, set = 0, binding = 8) uniform CloudView {
	mat4 inv_projection;
	mat4 camera;
	mat4 prev_view_proj;
	vec4 drift; // wind displacement in meters, history valid
	vec4 spectral; // AP ratios/start, or full size and half-res dispatch origin for local fog
	vec4 settings; // HDR multiplier, AP ready, quality tier, frame
	vec4 previous_eye;
}
view;

// Matches the interleaved depth representative, including repeated edge samples.
vec2 fog_sample_uv(ivec2 id, vec2 size, vec2 meta) {
	if (meta.x == 0.0) {
		return vec2(0.0);
	}
	int i = int(meta.y);
	vec2 offset = i == 4 ? vec2(1.0) : vec2(i & 1, i >> 1) + 0.5;
	return min(vec2(id * 2) + offset, size - 0.5) / size;
}

void camera_ray(vec2 uv, out vec3 eye, out vec3 ray) {
	vec4 a = view.inv_projection * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
	vec3 near_point = a.xyz / a.w;
	if (view.drift.y > 0.5) {
		eye = view.camera[3].xyz + mat3(view.camera) * vec3(near_point.xy, 0.0);
		ray = -view.camera[2].xyz;
	} else {
		eye = view.camera[3].xyz;
		ray = mat3(view.camera) * normalize(near_point);
	}
}

float scene_distance(vec2 uv, float z, vec3 eye) {
	if (z <= 0.0) {
		return 80000.0;
	}
	vec2 ndc = uv * 2.0 - 1.0;
	// Keep both jitter/asymmetric offsets (columns 2 and 3). Only omit
	// zero terms in the two screen axes of a standard perspective frustum.
	if (view.drift.y <= 0.5 && view.inv_projection[0].yzw == vec3(0.0) && view.inv_projection[1].xzw == vec3(0.0)) {
		vec4 q = view.inv_projection[2] * z + view.inv_projection[3];
		q.xy += ndc * vec2(view.inv_projection[0].x, view.inv_projection[1].y);
		return min(80000.0, length(q.xyz / q.w));
	}
	vec4 q = view.inv_projection * vec4(ndc, z, 1.0);
	vec3 v = q.xyz / q.w;
	if (view.drift.y <= 0.5) {
		return min(80000.0, length(v));
	}
	return min(80000.0, length(mat3(view.camera) * v + (view.camera[3].xyz - eye)));
}
