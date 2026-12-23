#[vertex]

#version 450

#VERSION_DEFINES

layout(push_constant, std140) uniform Pos {
	vec4 src_rect;
	vec4 dst_rect;

	float rotation_sin;
	float rotation_cos;
	vec2 eye_center;

	float k1;
	float k2;
	float upscale;
	float aspect_ratio;

	uint layer;
	bool source_is_srgb;
	int dither_levels; // Negative selects animated IGN, positive selects STBN.
	uint target_color_space;

	float reference_multiplier;
	float output_max_value;
	uint frame_index;
	uint source_space;

	float ui_paper_white_scale;
	float hdr_ui_scrim_scale;
	uint use_ui_overlay;
	uint pad_ui;
}
data;

layout(location = 0) out vec2 uv;

void main() {
	mat4 swapchain_transform = mat4(1.0);
	swapchain_transform[0][0] = data.rotation_cos;
	swapchain_transform[0][1] = -data.rotation_sin;
	swapchain_transform[1][0] = data.rotation_sin;
	swapchain_transform[1][1] = data.rotation_cos;

	vec2 base_arr[4] = vec2[](vec2(0.0, 0.0), vec2(0.0, 1.0), vec2(1.0, 1.0), vec2(1.0, 0.0));
	uv = data.src_rect.xy + base_arr[gl_VertexIndex] * data.src_rect.zw;
	vec2 vtx = data.dst_rect.xy + base_arr[gl_VertexIndex] * data.dst_rect.zw;
	gl_Position = swapchain_transform * vec4(vtx * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(push_constant, std140) uniform Pos {
	vec4 src_rect;
	vec4 dst_rect;

	float rotation_sin;
	float rotation_cos;
	vec2 eye_center;

	float k1;
	float k2;
	float upscale;
	float aspect_ratio;

	uint layer;
	bool source_is_srgb;
	int dither_levels; // Negative selects animated IGN, positive selects STBN.
	uint target_color_space;

	float reference_multiplier;
	float output_max_value;
	uint frame_index;
	uint source_space;

	float ui_paper_white_scale;
	float hdr_ui_scrim_scale;
	uint use_ui_overlay;
	uint pad_ui;
}
data;

layout(location = 0) in vec2 uv;

layout(location = 0) out vec4 color;

#ifdef USE_LAYER
layout(binding = 0) uniform sampler2DArray src_rt;
#else
layout(binding = 0) uniform sampler2D src_rt;
#endif

// Keep in sync with `RenderingDeviceCommons::ColorSpace`.
#define COLOR_SPACE_REC709_LINEAR 0
#define COLOR_SPACE_REC709_NONLINEAR_SRGB 1

vec3 srgb_to_linear(vec3 color) {
	return mix(pow((color.rgb + vec3(0.055)) * (1.0 / (1.0 + 0.055)), vec3(2.4)), color.rgb * (1.0 / 12.92), lessThan(color.rgb, vec3(0.04045)));
}

vec3 linear_to_srgb(vec3 color) {
	const vec3 a = vec3(0.055f);
	return mix((vec3(1.0f) + a) * pow(color.rgb, vec3(1.0f / 2.4f)) - a, 12.92f * color.rgb, lessThan(color.rgb, vec3(0.0031308f)));
}

#include "display_color_inc.glsl"
layout(binding = 1) uniform sampler2DArray stbn_atlas;
layout(binding = 2) uniform sampler2D ui_overlay_rt;
#include "effects/animated_dither_inc.glsl"
float dither_code(ivec2 p) {
	if (data.dither_levels < 0) {
		return animated_ign_tpdf(vec2(p), data.frame_index);
	}
	int slice = int(data.frame_index & 63u);
	ivec2 q = ivec2(-p.y, p.x) + ivec2(23, 41);
	float a = texelFetch(stbn_atlas, ivec3(p & 63, slice), 0).r;
	float b = texelFetch(stbn_atlas, ivec3(q & 63, slice), 0).r;
	return ((a + b) * 255.0 + 1.0) / 256.0 - 1.0;
}

vec3 st2084(vec3 normalized_nits) {
	vec3 y = pow(clamp(normalized_nits, 0.0, 1.0), vec3(2610.0 / 16384.0));
	return pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y), vec3(2523.0 / 32.0));
}

void main() {
#ifdef APPLY_LENS_DISTORTION
	vec2 coords = uv * 2.0 - 1.0;
	vec2 offset = coords - data.eye_center;

	// take aspect ratio into account
	offset.y /= data.aspect_ratio;

	// distort
	vec2 offset_sq = offset * offset;
	float radius_sq = offset_sq.x + offset_sq.y;
	float radius_s4 = radius_sq * radius_sq;
	float distortion_scale = 1.0 + (data.k1 * radius_sq) + (data.k2 * radius_s4);
	offset *= distortion_scale;

	// reapply aspect ratio
	offset.y *= data.aspect_ratio;

	// add our eye center back in
	coords = offset + data.eye_center;
	coords /= data.upscale;

	// and check our color
	if (coords.x < -1.0 || coords.y < -1.0 || coords.x > 1.0 || coords.y > 1.0) {
		color = vec4(0.0, 0.0, 0.0, 1.0);
	} else {
		// layer is always used here
		coords = (coords + vec2(1.0)) / vec2(2.0);
		color = textureLod(src_rt, vec3(coords, data.layer), 0.0);
	}
#elif defined(USE_LAYER)
	color = textureLod(src_rt, vec3(uv, data.layer), 0.0);
#else
	color = textureLod(src_rt, uv, 0.0);
#endif

	if (data.source_is_srgb) {
		color.rgb = srgb_to_linear(color.rgb);
	}
	if (data.source_space != data.target_color_space) {
		color.rgb = display_primaries(display_to_rec709(color.rgb, data.source_space), data.target_color_space);
	}
	if (data.use_ui_overlay != 0u) {
		vec4 ui = textureLod(ui_overlay_rt, uv, 0.0);
		float ui_a = clamp(ui.a, 0.0, 1.0);
		if (ui_a > 1e-4) {
			vec3 ui_straight = clamp(ui.rgb / max(ui_a, 1e-4), 0.0, 1.0);
			vec3 ui_lin = srgb_to_linear(ui_straight);
			if (data.target_color_space != COLOR_SPACE_REC709_LINEAR && data.target_color_space != COLOR_SPACE_REC709_NONLINEAR_SRGB) {
				ui_lin = display_primaries(ui_lin, data.target_color_space);
			}
			ui_lin *= data.ui_paper_white_scale;
			// Soft-knee HDR background scrim protection behind translucent/opaque UI over bright 3D highlights.
			if (data.hdr_ui_scrim_scale > 0.0) {
				vec3 luma = vec3(0.2126, 0.7152, 0.0722);
				if (data.target_color_space == DISPLAY_REC2020_PQ) {
					luma = vec3(0.2627, 0.6780, 0.0593);
				} else if (data.target_color_space == DISPLAY_P3_LINEAR || data.target_color_space == DISPLAY_P3_SRGB) {
					luma = vec3(0.22897, 0.69174, 0.07929);
				}
				float bg_luma = max(dot(color.rgb, luma), 1e-5);
				float scrim_cap = data.hdr_ui_scrim_scale;
				float target_luma = bg_luma > scrim_cap ? (scrim_cap + (bg_luma - scrim_cap) * 0.15) : bg_luma;
				float scrim_gain = mix(1.0, target_luma / bg_luma, smoothstep(0.05, 0.45, ui_a));
				color.rgb *= scrim_gain;
			}
			color.rgb = color.rgb * (1.0 - ui_a) + ui_lin * ui_a;
		}
	}
	bool pq = data.target_color_space == DISPLAY_REC2020_PQ;
	bool edr = data.target_color_space == DISPLAY_P3_LINEAR || data.target_color_space == COLOR_SPACE_REC709_LINEAR;
	if (edr || pq) {
		color.rgb = clamp(color.rgb, vec3(0.0), vec3(data.output_max_value)) * data.reference_multiplier;
		if (pq) {
			color.rgb = st2084(color.rgb);
		}
	} else {
		color.rgb = linear_to_srgb(clamp(color.rgb, 0.0, 1.0));
	}
	if (data.dither_levels != 0) {
		color.rgb += dither_code(ivec2(gl_FragCoord.xy)) / float(abs(data.dither_levels));
	}
}
