#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]
#version 450
#extension GL_EXT_control_flow_attributes : require
#VERSION_DEFINES
layout(push_constant, std430) uniform Params {
	float near_z, far_z, near_focus, far_focus;
	float near_transition, far_transition, radius, phase;
	uint near_enabled, far_enabled, orthogonal, temporal;
	uint eff_full_packed, eff_half_packed, eff_tiles_packed, pad;
}
params;

ivec2 unpack_size(uint packed) {
	return ivec2(packed & 0xffffu, packed >> 16u);
}
layout(set = 0, binding = 0) uniform sampler2D source;
#if defined(PREFILTER) || defined(COMPOSITE)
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
void bokeh_prefilter_accum(float c, vec3 col, float layer, float abs_layer, float sign_layer, inout vec3 sum, inout float weights) {
	if (abs_layer >= 0.5 && c * sign_layer < 0.5) {
		return;
	}
	float w = 1.0 / (1.0 + max(0.0, dot(col, vec3(0.2126, 0.7152, 0.0722))));
	sum += w * col;
	weights += w;
}
#endif
#if defined(GATHER) || defined(COMPOSITE)
layout(set = 0, binding = 2) uniform sampler2D tile_bounds;
#endif
#ifdef GATHER
layout(location = 1) out vec4 far_layer;
#elif defined(COMPOSITE)
layout(set = 0, binding = 3) uniform sampler2D gathered_far;
#endif
layout(location = 0) out vec4 result;
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
#ifdef PREFILTER
	ivec2 last = unpack_size(params.eff_full_packed) - 1;
#elif defined(DILATE)
	ivec2 last = unpack_size(params.eff_tiles_packed) - 1;
#else
	ivec2 last = unpack_size(params.eff_half_packed) - 1;
#endif
#ifdef PREFILTER
	ivec2 q0 = min(2 * p + ivec2(0, 0), last);
	ivec2 q1 = min(2 * p + ivec2(1, 0), last);
	ivec2 q2 = min(2 * p + ivec2(0, 1), last);
	ivec2 q3 = min(2 * p + ivec2(1, 1), last);
	float c0 = coc(q0);
	float c1 = coc(q1);
	float c2 = coc(q2);
	float c3 = coc(q3);
	vec3 col0 = texelFetch(source, q0, 0).rgb;
	vec3 col1 = texelFetch(source, q1, 0).rgb;
	vec3 col2 = texelFetch(source, q2, 0).rgb;
	vec3 col3 = texelFetch(source, q3, 0).rgb;
	float closest = min(0.0, min(min(c0, c1), min(c2, c3)));
	float farthest = max(0.0, max(max(c0, c1), max(c2, c3)));
	float layer = closest <= -0.5 ? closest : farthest;
	float abs_layer = abs(layer);
	float sign_layer = sign(layer);
	vec3 sum = vec3(0.0);
	float weights = 0.0;
	bokeh_prefilter_accum(c0, col0, layer, abs_layer, sign_layer, sum, weights);
	bokeh_prefilter_accum(c1, col1, layer, abs_layer, sign_layer, sum, weights);
	bokeh_prefilter_accum(c2, col2, layer, abs_layer, sign_layer, sum, weights);
	bokeh_prefilter_accum(c3, col3, layer, abs_layer, sign_layer, sum, weights);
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
#elif defined(GATHER)
	vec2 bounds = texelFetch(tile_bounds, p / 8, 0).rg;
	if (max(abs(bounds.x), abs(bounds.y)) < 0.5) {
		result = vec4(0.0);
		far_layer = vec4(0.0);
		return;
	}
	float c = texelFetch(source, p, 0).a;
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
		vec2 center = vec2(p) + 0.5;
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
	result = near_sum / float(taps);
	far_layer = far_sum / float(taps);
#elif defined(COMPOSITE)
	vec2 bounds = texelFetch(tile_bounds, p / 16, 0).rg;
	if (max(-bounds.x, bounds.y) < 0.5) {
		discard;
	}
	vec2 half_pos = clamp(gl_FragCoord.xy * 0.5, vec2(0.5), vec2(unpack_size(params.eff_half_packed)) - 0.5);
	vec2 uv = half_pos / vec2(textureSize(source, 0));
	vec4 near_layer = textureLod(source, uv, 0.0);
	vec4 far_layer = textureLod(gathered_far, uv, 0.0);
	float far_coverage = smoothstep(0.5, 1.5, coc(p)) * step(0.0001, far_layer.a);
	far_layer = vec4(far_layer.rgb / max(far_layer.a, 0.0001), 1.0) * far_coverage;
	// Hardware source-over supplies the original sharp color and retains its alpha.
	result = near_layer + (1.0 - near_layer.a) * far_layer;
#endif
}
