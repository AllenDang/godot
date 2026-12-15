layout(std140, set = 0, binding = 8) uniform CloudView {
	mat4 inv_projection;
	mat4 camera;
	mat4 prev_view_proj;
	vec4 drift; // wind displacement in metres, history valid
	vec4 spectral; // AP extinction ratios, start in metres
	vec4 settings; // HDR multiplier, AP ready, quality tier, frame
	vec4 previous_eye;
} view;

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
	if (z <= 0.0) return 80000.0;
	vec4 q = view.inv_projection * vec4(uv * 2.0 - 1.0, z, 1.0);
	vec3 v = q.xyz / q.w;
	if (view.drift.y <= 0.5) {
		return min(80000.0, length(mat3(view.camera) * v));
	}
	return min(80000.0, length(mat3(view.camera) * v + (view.camera[3].xyz - eye)));
}
