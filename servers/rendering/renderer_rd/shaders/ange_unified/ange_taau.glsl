#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) out vec2 uv_interp;

void main() {
	vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	uv_interp = pos;
	gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

// Lightweight Mobile Temporal Anti-Aliasing & Super-Resolution (SGSR2 / Mobile TAAU Hybrid):
//   - Raster pass (zero STORAGE_BIT required on SceneColor -> preserves 100% AFBC/UBWC/AGX compression!)
//   - Reversed-Z 3x3 closest-depth dilation + zero-bandwidth static camera matrix reprojection
//   - YCoCg HDR variance clipping + 5-Tap Catmull-Rom bicubic history + RCAS-lite sharpening

layout(location = 0) in vec2 uv_interp;
layout(location = 0) out vec4 frag_color;

layout(set = 0, binding = 0) uniform sampler2D curr_color_tex;
layout(set = 0, binding = 1) uniform sampler2D curr_depth_tex;
layout(set = 0, binding = 2) uniform sampler2D history_color_tex;

layout(push_constant, std430) uniform TaauPush {
	mat4 curr_to_prev_clip;
	vec2 internal_size;
	vec2 inv_internal_size;
	vec2 target_size;
	vec2 jitter_uv;
	float blend_alpha;
	float sharpness;
	float reset_history;
	float pad0;
}
pc;

vec3 rgb_to_ycocg(vec3 c) {
	return vec3(
			0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
			0.5 * c.r - 0.5 * c.b,
			-0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

vec3 ycocg_to_rgb(vec3 y) {
	float tmp = y.x - y.z;
	return max(vec3(tmp + y.y, y.x + y.z, tmp - y.y), vec3(0.0));
}

vec3 tonemap_reinhard_fast(vec3 c) {
	float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
	return c / (1.0 + lum);
}

vec3 inv_tonemap_reinhard_fast(vec3 c) {
	float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
	return c / max(1.0 - min(lum, 0.985), 0.015);
}

// 5-Tap Catmull-Rom bicubic history fetch (eliminates bilinear blur during slow camera pans)
vec3 sample_history_catmull_rom(sampler2D tex, vec2 uv, vec2 tex_size) {
	vec2 sample_pos = uv * tex_size;
	vec2 tex_pos1 = floor(sample_pos - 0.5) + 0.5;
	vec2 f = sample_pos - tex_pos1;
	vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	vec2 w3 = f * f * (-0.5 + 0.5 * f);

	vec2 w12 = w1 + w2;
	vec2 offset12 = w2 / max(w12, vec2(1e-5));

	vec2 inv_sz = 1.0 / tex_size;
	vec2 tc0 = (tex_pos1 - 1.0) * inv_sz;
	vec2 tc3 = (tex_pos1 + 2.0) * inv_sz;
	vec2 tc12 = (tex_pos1 + offset12) * inv_sz;

	float ww0 = w12.x * w0.y;
	float ww1 = w0.x * w12.y;
	float ww2 = w12.x * w12.y;
	float ww3 = w3.x * w12.y;
	float ww4 = w12.x * w3.y;
	vec3 s = textureLod(tex, vec2(tc12.x, tc0.y), 0.0).rgb * ww0 +
			textureLod(tex, vec2(tc0.x, tc12.y), 0.0).rgb * ww1 +
			textureLod(tex, vec2(tc12.x, tc12.y), 0.0).rgb * ww2 +
			textureLod(tex, vec2(tc3.x, tc12.y), 0.0).rgb * ww3 +
			textureLod(tex, vec2(tc12.x, tc3.y), 0.0).rgb * ww4;
	float weight_sum = ww0 + ww1 + ww2 + ww3 + ww4;
	return max(s / max(weight_sum, 1e-5), vec3(0.0));
}

void main() {
	vec2 unjittered_uv = uv_interp - pc.jitter_uv;
	vec4 curr_rgba = textureLod(curr_color_tex, clamp(unjittered_uv, vec2(0.0), vec2(1.0)), 0.0);

	if (pc.reset_history > 0.5) {
		frag_color = curr_rgba;
		return;
	}

	// 1. Reversed-Z 3x3 Closest-Depth Dilation around silhouette edges:
	float closest_d = 0.0;
	vec2 closest_uv = uv_interp;
	for (int dy = -1; dy <= 1; dy++) {
		for (int dx = -1; dx <= 1; dx++) {
			vec2 duv = uv_interp + vec2(float(dx), float(dy)) * pc.inv_internal_size;
			float d = textureLod(curr_depth_tex, duv, 0.0).r;
			if (d > closest_d) {
				closest_d = d;
				closest_uv = duv;
			}
		}
	}

	// 2. Zero-bandwidth Static Camera Reprojection from NDC depth:
	vec4 prev_clip = pc.curr_to_prev_clip * vec4(closest_uv * 2.0 - 1.0, closest_d, 1.0);
	vec2 prev_uv = (prev_clip.xy / max(prev_clip.w, 1e-6)) * 0.5 + 0.5;
	if (any(lessThan(prev_uv, vec2(0.001))) || any(greaterThan(prev_uv, vec2(0.999)))) {
		frag_color = curr_rgba;
		return;
	}

	// 3. 3x3 Neighborhood YCoCg HDR Variance Clipping (eliminates foliage/sky ghosting!):
	// Reuse the already-sampled center color & YCoCg conversion instead of re-fetching (0,0).
	vec3 curr_ycc = rgb_to_ycocg(tonemap_reinhard_fast(curr_rgba.rgb));
	vec3 m1 = curr_ycc;
	vec3 m2 = curr_ycc * curr_ycc;
	vec3 cross_sum = vec3(0.0);
	for (int dy = -1; dy <= 1; dy++) {
		for (int dx = -1; dx <= 1; dx++) {
			if (dx == 0 && dy == 0) {
				continue;
			}
			vec2 suv = unjittered_uv + vec2(float(dx), float(dy)) * pc.inv_internal_size;
			vec3 c_raw = textureLod(curr_color_tex, clamp(suv, vec2(0.0), vec2(1.0)), 0.0).rgb;
			vec3 ycc = rgb_to_ycocg(tonemap_reinhard_fast(c_raw));
			m1 += ycc;
			m2 += ycc * ycc;
			if (abs(dx) + abs(dy) == 1) {
				cross_sum += c_raw;
			}
		}
	}
	vec3 mean = m1 * (1.0 / 9.0);
	vec3 stddev = sqrt(max(m2 * (1.0 / 9.0) - mean * mean, vec3(1e-7)));
	const float gamma = 1.25;
	vec3 box_min = mean - stddev * gamma;
	vec3 box_max = mean + stddev * gamma;

	vec3 hist_rgb = sample_history_catmull_rom(history_color_tex, prev_uv, pc.target_size);
	vec3 hist_ycc = clamp(rgb_to_ycocg(tonemap_reinhard_fast(hist_rgb)), box_min, box_max);

	// Velocity-adaptive blend factor (higher responsiveness during fast camera motion):
	float motion_px = length((prev_uv - uv_interp) * pc.target_size);
	float alpha = clamp(mix(pc.blend_alpha, 0.25, smoothstep(1.0, 16.0, motion_px)), 0.06, 0.35);

	vec3 resolved_rgb = inv_tonemap_reinhard_fast(ycocg_to_rgb(mix(hist_ycc, curr_ycc, alpha)));

	// Subtle RCAS-lite unsharp mask to keep foliage cards & RVT micro-grain crisp:
	if (pc.sharpness > 0.001) {
		vec3 highpass = curr_rgba.rgb - cross_sum * 0.25;
		resolved_rgb = max(resolved_rgb + highpass * (pc.sharpness * 0.28), vec3(0.0));
	}

	frag_color = vec4(resolved_rgb, curr_rgba.a);
}
