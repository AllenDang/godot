#[compute]

#version 450

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : require

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
#ifdef AO_ONLY
layout(r32f, set = 0, binding = 0) uniform writeonly image2D dst_gi;
#else
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D dst_gi;
layout(set = 0, binding = 1) uniform sampler2D prev_color_mip_tex;
#endif
layout(set = 0, binding = 2) uniform sampler2D linear_depth;
#ifndef AO_ONLY
layout(rgba8_snorm, set = 0, binding = 3) uniform writeonly image2D dst_bent;
#endif

#ifdef USE_DEPTH_GUIDE
layout(set = 0, binding = 5) uniform sampler2D surface_guide;
#endif

const float PI = 3.14159265359;

uint hilbert_index(uvec2 pixel) {
	uint index = 0u;
	for (uint level = 32u; level > 0u; level /= 2u) {
		bool right = (pixel.x & level) > 0u;
		bool top = (pixel.y & level) > 0u;
		index += level * level * ((right ? 3u : 0u) ^ uint(top));
		if (!top) {
			if (right) pixel = uvec2(63u) - pixel;
			pixel = pixel.yx;
		}
	}
	return index;
}

uint pack_sector_mask(vec2 u_minmax, float dither) {
	uvec2 bits = clamp(uvec2(floor(u_minmax * 32.0 + dither)), uvec2(0u), uvec2(32u));
	uint width = bits.y > bits.x ? (bits.y - bits.x) : 0u;
	return width > 0u ? ((0xFFFFFFFFu >> (32u - width)) << bits.x) : 0u;
}

// Slice-relative cosine CDF remap on the negative side: maps (h_back, h_front) -> [u_min, u_max] in [0, u_pole].
vec2 remap_cosine_neg(vec2 h_bf, float cos_n, float sin_n, float g_edge_neg, float inv_norm) {
	vec2 hc = clamp(max(h_bf, vec2(sin_n)), -1.0, 1.0);
	vec2 sc = sqrt(max(vec2(0.0), 1.0 - hc * hc));
	vec2 theta = acos(hc);
	vec2 cos_2t_plus_n = (2.0 * hc * hc - 1.0) * cos_n - 2.0 * hc * sc * sin_n;
	vec2 g_theta = cos_n - 2.0 * theta * sin_n - cos_2t_plus_n;
	return clamp((vec2(g_edge_neg) - g_theta) * inv_norm, 0.0, 1.0);
}

// Slice-relative cosine CDF remap on the positive side: maps (h_front, h_back) -> [u_min, u_max] in [u_pole, 1].
vec2 remap_cosine_pos(vec2 h_fb, float cos_n, float sin_n, float g_edge_neg, float inv_norm) {
	vec2 hc = clamp(max(h_fb, vec2(-sin_n)), -1.0, 1.0);
	vec2 sc = sqrt(max(vec2(0.0), 1.0 - hc * hc));
	vec2 theta = acos(hc);
	vec2 cos_2t_minus_n = (2.0 * hc * hc - 1.0) * cos_n + 2.0 * hc * sc * sin_n;
	vec2 g_theta = cos_n + 2.0 * theta * sin_n - cos_2t_minus_n;
	return clamp((vec2(g_edge_neg) + g_theta) * inv_norm, 0.0, 1.0);
}

// Bin directions in angle space, then use the same cosine CDF as the hit
// masks to count the open bits in each bin. Uniform angles per bit would
// bias the first moment toward the pole on tilted surfaces.
void integrate_open_directions(uint mask, vec3 view, vec3 tangent, float n, float cn, float sn,
		float edge, float inv_norm, float dither, float weight,
		inout vec3 moment, inout vec2 sky) {
	float lower = 0.0;
	vec3 world_v = mat3(params.camera_to_world) * view;
	vec3 world_t = mat3(params.camera_to_world) * tangent;
	// Directions at the eight fixed midpoints of [-pi/2, pi/2].
	const vec2 mids[8] = vec2[](vec2(0.195090, -0.980785), vec2(0.555570, -0.831470),
			vec2(0.831470, -0.555570), vec2(0.980785, -0.195090), vec2(0.980785, 0.195090),
			vec2(0.831470, 0.555570), vec2(0.555570, 0.831470), vec2(0.195090, 0.980785));
	// cos/sin of twice each upper bin edge, relative to the projected normal.
	const vec2 edges[8] = vec2[](vec2(-0.707107, -0.707107), vec2(0, -1), vec2(0.707107, -0.707107),
			vec2(1, 0), vec2(0.707107, 0.707107), vec2(0, 1), vec2(-0.707107, 0.707107), vec2(-1, 0));
	vec3 projected = cn * world_v + sn * world_t;
	vec3 perpendicular = cn * world_t - sn * world_v;
	for (int i = 0; i < 8; i++) {
		float theta = n - PI * 0.5 + float(i + 1) * (PI / 8.0);
		float integral = cn + 2.0 * theta * sn - dot(vec2(cn, -sn), edges[i]);
		float upper = i == 7 ? 1.0 : clamp((edge + sign(theta) * integral) * inv_norm, lower, 1.0);
		uint bin = pack_sector_mask(vec2(lower, upper), dither);
		vec3 dir = mids[i].x * projected + mids[i].y * perpendicular;
		float open_weight = float(bitCount(bin & ~mask)) * weight;
		moment += dir * open_weight;
		if (dir.y > 0.0) {
			sky += vec2(open_weight, float(bitCount(bin)) * weight);
		}
		lower = upper;
	}
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst_gi);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
#ifdef USE_DEPTH_GUIDE
	vec4 guide = texelFetch(surface_guide, p, 0);
	float depth = guide.w;
#else
	float depth = texelFetch(linear_depth, p, 0).r;
#endif
	if (depth >= SKY_DEPTH) {
#ifdef AO_ONLY
		imageStore(dst_gi, p, vec4(1));
#else
		imageStore(dst_gi, p, vec4(0, 0, 0, 1));
		imageStore(dst_bent, p, vec4(0, 1, 0, 1));
#endif
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec3 center = view_position(uv, depth);
#ifdef USE_DEPTH_GUIDE
	vec3 normal = guide.xyz;
#else
	vec3 normal = depth_normal(linear_depth, p, 0, center);
#endif
	bool ortho = params.proj[2][3] == 0.0;
	vec3 view = ortho ? vec3(0, 0, 1) : normalize(-center);
	// Signed UV per view-space metre, including Vulkan's Y flip.
	vec2 uv_per_meter = 0.5 * vec2(params.proj[0][0], params.proj[1][1]) / (ortho ? 1.0 : depth);
	float radius = params.radius;
	float footprint = 1.0 / (abs(uv_per_meter.x) * float(size.x));
	float base_thickness = min(max(0.30 * radius, 1.5 * footprint), 0.75 * radius);
	uint h = hilbert_index(uvec2(p) & 63u);
	vec2 noise = fract(0.5 + vec2(0.7548776865, 0.5698403120) * float(h));
	float open_sum = 0.0, measure = 0.0;
	vec3 bounce = vec3(0), moment = vec3(0);
	vec2 sky = vec2(0);
	for (int slice = 0; slice < params.slice_count; slice++) {
		float phi = (float(slice) + noise.x) * (PI / float(params.slice_count));
		vec3 axis = vec3(cos(phi), sin(phi), 0);
		vec3 tangent = normalize(axis - view * dot(axis, view));
		vec3 plane_n = cross(tangent, view);
		vec3 projected = normal - plane_n * dot(normal, plane_n);
		float normal_length = length(projected);
		if (normal_length < 1e-4) {
			continue;
		}
		float cn = clamp(dot(projected, view) / normal_length, 0.0, 1.0);
		float n = sign(dot(tangent, projected)) * acos(cn);
		float sn = sin(n);
		float slice_norm = max(cn + n * sn, 1e-4);
		float inv_norm = 0.25 / slice_norm;
		float edge = 2.0 * cn + (2.0 * n - PI) * sn;
		float dither = fract(0.5 + 0.618033989 * float(h + uint(slice) * 19u));
		float slice_weight = slice_norm * normal_length;
		measure += slice_weight;
		uint slice_mask = 0u;
		[[dont_unroll]] for (int s = 0; s < params.step_count; s++) {
			float jitter = fract(noise.y + float(slice + 3 * s) * 0.618033989);
			float t = (float(s) + jitter) / float(params.step_count);
			vec2 offset = axis.xy * uv_per_meter * (radius * t * t + footprint);
			int lod = int(clamp(floor(log2(max(length(offset * vec2(size)), 1.0)) - 2.0), 0.0, float(params.max_lod)));
			ivec2 mip_size = textureSize(linear_depth, lod);
			for (int side = 0; side < 2; side++) {
				vec2 suv = uv + (side == 0 ? offset : -offset);
				if (any(lessThan(suv, vec2(0))) || any(greaterThanEqual(suv, vec2(1)))) {
					continue;
				}
				ivec2 q = ivec2(suv * vec2(mip_size));
				float z = texelFetch(linear_depth, q, lod).r;
				if (z >= SKY_DEPTH || abs(z - depth) >= radius) {
					continue;
				}
				vec2 hit_uv = (vec2(q) + 0.5) / vec2(mip_size);
				vec3 hit = view_position(hit_uv, z);
				vec3 delta = hit - center;
				float dist = length(delta);
				if (dist < 1e-5 || dist >= radius) {
					continue;
				}
				float w = 1.0 - smoothstep(radius * 0.5, radius, dist);
				vec3 dir = delta / dist;
				vec3 back = delta - view * (base_thickness * w);
				vec2 horizons = vec2(dot(dir, view), dot(back, view) * inversesqrt(max(dot(back, back), 1e-10)));
				vec2 interval = side == 0 ? remap_cosine_pos(horizons, cn, sn, edge, inv_norm)
										  : remap_cosine_neg(horizons.yx, cn, sn, edge, inv_norm);
				uint sector_mask = pack_sector_mask(interval, dither);
				uint new_bits = sector_mask & ~slice_mask;
				slice_mask |= sector_mask;
#ifndef AO_ONLY
				if (new_bits != 0u && params.feedback_gain > 0.0) {
#ifdef USE_DEPTH_GUIDE
					vec3 hit_n = texelFetch(surface_guide, q, lod).xyz;
#else
					vec3 hit_n = depth_normal(linear_depth, q, lod, hit);
#endif
					float facing = max(dot(hit_n, -dir), 0.0);
					bounce += texelFetch(prev_color_mip_tex, q, lod).rgb *
							(float(bitCount(new_bits)) / 32.0 * slice_weight * facing * w);
				}
#endif
			}
			if (slice_mask == 0xFFFFFFFFu) {
				break;
			}
		}
		open_sum += (1.0 - float(bitCount(slice_mask)) / 32.0) * slice_weight;
#ifndef AO_ONLY
		if (params.use_bent != 0) {
			integrate_open_directions(slice_mask, view, tangent, n, cn, sn, edge, inv_norm, dither, slice_weight, moment, sky);
		}
#endif
	}
	float visibility = open_sum / max(measure, 1e-5);
	float ao = clamp(visibility, 0.04, 1.0);
#ifdef AO_ONLY
	imageStore(dst_gi, p, vec4(ao));
#else
	// Limit near-field response to the blocked measure after applying the AO floor.
	float gain = params.feedback_gain * min(1.0, (1.0 - ao) / max(1.0 - visibility, 1e-5));
	vec3 bent = visibility < 1.0 && length(moment) > 1e-4 ? normalize(moment) : normalize(mat3(params.camera_to_world) * normal);
	imageStore(dst_gi, p, vec4(bounce * (gain / max(measure, 1e-5)), ao));
	imageStore(dst_bent, p, vec4(bent, params.use_bent == 0 ? 1.0 : (sky.y > 0.0 ? sky.x / sky.y : visibility)));
#endif
}
