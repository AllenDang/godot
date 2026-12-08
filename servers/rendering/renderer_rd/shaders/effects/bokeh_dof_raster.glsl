#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]
#version 450
#VERSION_DEFINES
layout(push_constant, std430) uniform Params {
	float near_z, far_z, near_focus, far_focus;
	float near_transition, far_transition, radius, phase;
	uint near_enabled, far_enabled, orthogonal, temporal;
} params;
layout(set = 0, binding = 0) uniform sampler2D source;
#if defined(PREFILTER) || defined(GATHER)
layout(set = 0, binding = 1) uniform sampler2D depth_buffer;
float coc(ivec2 p) {
	float z = texelFetch(depth_buffer, p, 0).r;
	float d = params.orthogonal != 0u ? mix(params.far_z, params.near_z, z)
			: params.near_z * params.far_z / mix(params.near_z, params.far_z, z);
	bool near_layer = params.near_enabled != 0u && d < params.near_focus;
	float delta = near_layer ? params.near_focus - d : d - params.far_focus;
	if (!near_layer && (params.far_enabled == 0u || delta <= 0.0)) {
		return 0.0;
	}
	float t = near_layer ? params.near_transition : params.far_transition;
	float fraction = t < 0.0 ? delta / d : smoothstep(0.0, max(t, 0.00001), delta);
	return (near_layer ? -1.0 : 1.0) * min(params.radius * fraction, 32.0);
}
#endif
#ifdef GATHER
layout(set = 0, binding = 2) uniform sampler2D tile_bounds;
#endif
layout(location = 0) out vec4 result;
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 last = textureSize(source, 0) - 1;
#ifdef PREFILTER
	float circles[4];
	vec3 colors[4];
	float closest = 0.0, farthest = 0.0;
	for (int i = 0; i < 4; ++i) {
		ivec2 q = min(2 * p + ivec2(i & 1, i >> 1), last);
		circles[i] = coc(q);
		colors[i] = texelFetch(source, q, 0).rgb;
		closest = min(closest, circles[i]);
		farthest = max(farthest, circles[i]);
	}
	float layer = closest <= -0.5 ? closest : farthest;
	vec3 sum = vec3(0.0);
	float weights = 0.0;
	for (int i = 0; i < 4; ++i) {
		if (abs(layer) >= 0.5 && circles[i] * sign(layer) < 0.5) {
			continue;
		}
		float w = 1.0 / (1.0 + max(0.0, dot(colors[i], vec3(0.2126, 0.7152, 0.0722))));
		sum += w * colors[i];
		weights += w;
	}
	result = vec4(sum / weights, layer);
#elif defined(CLASSIFY)
	vec2 bounds = vec2(0.0);
	for (int y = 0; y < 8; ++y) {
		for (int x = 0; x < 8; ++x) {
			float c = texelFetch(source, min(p * 8 + ivec2(x, y), last), 0).a;
			bounds = vec2(min(bounds.x, c), max(bounds.y, c));
		}
	}
	result = vec4(bounds, 0.0, 0.0);
#elif defined(DILATE)
	vec2 bounds = texelFetch(source, p, 0).rg;
	float max_near = params.near_transition < 0.0 ? 32.0 : min(params.radius, 32.0);
	int reach = params.near_enabled != 0u ? int(ceil(max_near / 8.0)) : 0;
	for (int y = -reach; y <= reach; ++y) {
		for (int x = -reach; x <= reach; ++x) {
			ivec2 q = clamp(p + ivec2(x, y), ivec2(0), last);
			float near_coc = texelFetch(source, q, 0).r;
			vec2 gap = max(vec2(abs(q - p) * 8 - 7), vec2(0.0));
			if (length(gap) <= -near_coc + 1.0) {
				bounds.x = min(bounds.x, near_coc);
			}
		}
	}
	result = vec4(bounds, 0.0, 0.0);
#else
	vec2 bounds = texelFetch(tile_bounds, p / 16, 0).rg;
	if (max(abs(bounds.x), abs(bounds.y)) < 0.5) {
		discard;
	}
	float c = coc(p);
	float far_radius = max(c, 0.0), near_radius = -bounds.x;
	float angle = 0.0;
	int taps = 13;
	if (params.temporal != 0u) {
		angle = 6.2831853 * fract(52.9829189 * fract(dot(vec2(p), vec2(0.06711056, 0.00583715))) + params.phase * 0.618034);
		taps = 9;
	}
	vec4 near_sum = vec4(0.0), far_sum = vec4(0.0);
	for (int i = 0; i < taps; ++i) {
		float r = sqrt((float(i) + 0.5) / float(taps));
		vec2 disk = r * vec2(cos(angle), sin(angle));
		angle += 2.39996323;
		vec2 center = (vec2(p) + 0.5) * 0.5;
		if (far_radius >= 0.5) {
			vec4 s = texelFetch(source, clamp(ivec2(floor(center + disk * far_radius)), ivec2(0), last), 0);
			float w = smoothstep(0.0, 1.0, s.a - far_radius * r + 0.5) * step(0.5, s.a);
			far_sum += vec4(s.rgb, 1.0) * w;
		}
		if (near_radius >= 0.5) {
			vec4 s = texelFetch(source, clamp(ivec2(floor(center + disk * near_radius)), ivec2(0), last), 0);
			float w = smoothstep(0.0, 1.0, -s.a - near_radius * r + 0.5) * step(0.5, -s.a);
			near_sum += vec4(s.rgb, 1.0) * w;
		}
	}
	float f = smoothstep(0.5, 1.5, far_radius) * step(0.0001, far_sum.a);
	vec4 far_layer = vec4(far_sum.rgb / max(far_sum.a, 0.0001) * f, f);
	vec4 near_layer = near_sum / float(taps);
	result = near_layer + (1.0 - near_layer.a) * far_layer;
#endif
}
