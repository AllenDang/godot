#[vertex]
#version 450
#VERSION_DEFINES

layout(set = 0, binding = 0) uniform sampler2D probe;
layout(push_constant, std430) uniform Bolt {
	mat4 view_projection;
	vec4 eye_gain;
}
bolt;
layout(location = 0) out vec3 profile;
layout(location = 1) out vec3 energy;

// Evaluate a binary midpoint tree along the selected path. Shared vertices
// use the same seed and midpoint at each level, even on separate triangles.
vec3 path(vec3 a, vec3 b, float t, uint seed, int levels) {
	for (int i = 0; i < levels; ++i) {
		uint code = seed * 747796405u + 2891336453u;
		code = ((code >> ((code >> 28u) + 4u)) ^ code) * 277803737u;
		vec3 offset = vec3(uvec3(code, code >> 8, code >> 16) & 255u) / 255.0 - 0.5;
		vec3 mid = (a + b) * 0.5 + offset * vec3(0.51, 0.16, 0.51) * length(a - b);
		bool right = t >= 0.5;
		if (right) {
			a = mid;
		} else {
			b = mid;
		}
		t = t * 2.0 - float(right);
		seed = seed * 2u + uint(right);
	}
	return mix(a, b, t);
}

vec3 trunk(vec3 core, vec3 knee, float t) {
	vec3 foot = vec3(knee.x + 0.14, 0.0, knee.z - 0.08);
	return t < 0.5 ? path(core, knee, t * 2.0, 17u, 5) : path(knee, foot, t * 2.0 - 1.0, 53u, 5);
}

void main() {
	// 64 trunk segments plus four 16-segment forks, two triangles each.
	int segment = gl_VertexIndex / 6;
	int corner = int[6](0, 1, 2, 2, 1, 3)[gl_VertexIndex % 6];
	int branch = max(0, segment / 16 - 3);
	float side = float(corner & 1) * 2.0 - 1.0;
	float t = float((branch == 0 ? segment : segment % 16) + (corner >> 1)) / (branch == 0 ? 64.0 : 16.0);
	vec3 core = texelFetch(probe, ivec2(1, 0), 0).xyz;
	vec3 knee = texelFetch(probe, ivec2(2, 0), 0).xyz;
	vec3 fork = texelFetch(probe, ivec2(3, 0), 0).xyz;
	vec3 x;
	if (branch == 0) {
		x = trunk(core, knee, t);
	} else {
		float root = float[4](0.5, 0.3125, 0.625, 0.75)[branch - 1];
		vec3 a = trunk(core, knee, root);
		vec3 b = a + (fork - knee) * vec3(-0.64, 1.0, -0.64);
		if (branch == 1) {
			b = fork;
		}
		if (branch == 3) {
			b = a + (fork - knee) * 0.58;
		}
		if (branch == 4) {
			b = a - vec3(0.17, 0.19, 0.08);
		}
		x = path(a, b, t, 109u + uint(branch), 4);
	}
	vec3 eye_ray = x * 1000.0 - bolt.eye_gain.xyz;
	vec3 right = normalize(cross(eye_ray, vec3(0, 1, 0)));
	float width = branch == 0 ? 1.0 : 0.56 * (1.0 - 0.8 * t);
	float distance_m = length(eye_ray);
	gl_Position = bolt.view_projection * vec4(x * 1000.0 + right * side * width * 0.021 * distance_m, 1);
	profile = vec3(side, width, distance_m);
	energy = texelFetch(probe, ivec2(0), 0).rgb * bolt.eye_gain.w;
}

#[fragment]
#version 450
#VERSION_DEFINES
layout(set = 0, binding = 1) uniform sampler2D depth_tex;
layout(set = 0, binding = 2) uniform sampler2D layer;
layout(set = 0, binding = 3) uniform sampler2D optical;
layout(location = 0) in vec3 profile;
layout(location = 1) in vec3 energy;
layout(location = 0) out vec4 color;
void main() {
	ivec2 pixel = ivec2(gl_FragCoord.xy);
	if (gl_FragCoord.z < texelFetch(depth_tex, pixel, 0).r) {
		discard;
	}
	float hit = texelFetch(optical, pixel, 0).g;
	float T = texelFetch(layer, pixel, 0).a;
	float visibility = mix(1.0, T, smoothstep(hit - 320.0, hit + 220.0, profile.z));
	float x = abs(profile.x);
	float core = 1.0 - smoothstep(0.025, 0.06 + 0.48 * fwidth(profile.x), x);
	vec3 ion = vec3(0.24, 0.045, 0.42) * exp(-5.6 * x) * (1.0 - x);
	color = vec4(energy * (vec3(1.46, 1.25, 1.14) * core + ion) * profile.y * visibility, 0);
}
