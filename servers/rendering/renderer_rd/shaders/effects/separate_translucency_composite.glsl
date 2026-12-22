#[vertex]
#version 450
#VERSION_DEFINES

layout(location = 0) out vec2 uv;

void main() {
	uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(2.0 * uv - 1.0, 0.0, 1.0);
}

#[fragment]
#version 450
#VERSION_DEFINES

layout(location = 0) in vec2 uv;

layout(set = 0, binding = 0) uniform sampler2D scene_color;
layout(set = 0, binding = 1) uniform sampler2D sep_trans_color;
layout(set = 0, binding = 2) uniform sampler2D sep_trans_modulate;
layout(set = 0, binding = 3) uniform sampler2D scene_depth;

layout(push_constant, std430) uniform Params {
	vec2 target_size;
	vec2 internal_size;
	float near_z;
	float far_z;
	uint ortho;
	uint upscaled;
}
params;

layout(location = 0) out vec4 frag_color;

float linearize_depth(float z) {
	float n = params.near_z;
	float f = params.far_z;
	if (params.ortho != 0u) {
		return mix(f, n, z);
	}
	return n * f / max(n + z * (f - n), 1e-6);
}

void main() {
	ivec2 p = clamp(ivec2(gl_FragCoord.xy), ivec2(0), textureSize(scene_color, 0) - 1);
	vec4 base = texelFetch(scene_color, p, 0);

	vec3 trans_premul = vec3(0.0);
	float trans_mod = 1.0;

	ivec2 isize = (params.internal_size.x > 0.5 && params.internal_size.y > 0.5)
			? ivec2(params.internal_size)
			: textureSize(sep_trans_color, 0);
	if (params.upscaled == 0u) {
		ivec2 ip = clamp(p, ivec2(0), isize - 1);
		trans_premul = texelFetch(sep_trans_color, ip, 0).rgb;
		trans_mod = clamp(texelFetch(sep_trans_modulate, ip, 0).r, 0.0, 1.0);
	} else {
		// Depth-guarded 2x2 bilateral upsample prevents foreground translucency bleeding across silhouettes.
		vec2 fpos = uv * vec2(isize) - 0.5;
		ivec2 p0 = ivec2(floor(fpos));
		vec2 f = fract(fpos);
		ivec2 center_ip = clamp(ivec2(floor(uv * vec2(isize))), ivec2(0), isize - 1);
		float z_center = linearize_depth(texelFetch(scene_depth, center_ip, 0).r);
		float z_tol = max(0.05 * z_center, 0.02);

		vec3 acc_rgb = vec3(0.0);
		float acc_mod = 0.0;
		float w_sum = 0.0;

		const ivec2 offsets[4] = ivec2[4](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 1));
		const float bw[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
		for (int i = 0; i < 4; ++i) {
			ivec2 tap = clamp(p0 + offsets[i], ivec2(0), isize - 1);
			float z_tap = linearize_depth(texelFetch(scene_depth, tap, 0).r);
			float zw = exp(-abs(z_tap - z_center) / z_tol);
			float w = max(bw[i] * zw, 1e-5);
			acc_rgb += texelFetch(sep_trans_color, tap, 0).rgb * w;
			acc_mod += clamp(texelFetch(sep_trans_modulate, tap, 0).r, 0.0, 1.0) * w;
			w_sum += w;
		}
		trans_premul = acc_rgb / max(w_sum, 1e-5);
		trans_mod = clamp(acc_mod / max(w_sum, 1e-5), 0.0, 1.0);
	}

	vec3 composited = clamp(base.rgb * trans_mod + trans_premul, vec3(0.0), vec3(65000.0));
	frag_color = vec4(composited, base.a);
}
