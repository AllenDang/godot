#[compute]
#version 450
#VERSION_DEFINES
#ifdef USE_SUBGROUP_REDUCE
#extension GL_KHR_shader_subgroup_basic : enable
#extension GL_KHR_shader_subgroup_arithmetic : enable
#endif
#include "../half_inc.glsl"
#ifdef FUSE_PREPARE
#include "bokeh_dof_aaa_inc.glsl"
#endif

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

const uint MAX_HIGHLIGHT_EMITTERS = 16384u;

#ifdef FUSE_PREPARE
layout(set = 0, binding = 0) uniform sampler2D depth_tex;
layout(set = 0, binding = 1) uniform sampler2D color_tex;
#ifndef NO_SCATTER
layout(set = 0, binding = 2, std430) buffer IndirectArgs {
	uint far_vertex_count;
	uint far_instance_count;
	uint far_first_vertex;
	uint far_first_instance;
	uint near_vertex_count;
	uint near_instance_count;
	uint near_first_vertex;
	uint near_first_instance;
}
indirect;
// Packed pairs of vec4 per emitter (pos_rad_norm, radiance_pad); flat vec4[] avoids Adreno 740 QGLC
// VK_ERROR_UNKNOWN (-13) on writeonly runtime-sized struct-of-vec4 SSBOs with identical std430 layout.
layout(set = 0, binding = 3, std430) writeonly buffer FarEmitterList {
	vec4 emitters[];
}
far_list;
layout(set = 0, binding = 4, std430) writeonly buffer NearEmitterList {
	vec4 emitters[];
}
near_list;
#endif
layout(set = 0, binding = 5, rgba16f) uniform restrict writeonly image2D dst_tile;
layout(set = 0, binding = 6) uniform sampler2D autofocus_tex;
layout(set = 0, binding = 7, r16f) uniform restrict writeonly image2D dst_coc;
layout(set = 0, binding = 8, rgba16f) uniform restrict writeonly image2D dst_prefilter;

float round_r16f(float v) {
#ifdef EXPLICIT_FP16
	return float(half(v));
#else
	return unpackHalf2x16(packHalf2x16(vec2(v, 0.0))).x;
#endif
}

float signed_radius_from_depth(float reversed_z, float phys_scale, float focus) {
	float z = params.orthogonal != 0u ? mix(params.far_z, params.near_z, reversed_z)
									  : params.near_z * params.far_z / mix(params.near_z, params.far_z, reversed_z);
	if (params.physical != 0u) {
		return phys_scale * ((z - focus) / max(z, 0.05));
	}
	bool foreground = params.near_enabled != 0u && z < params.near_focus;
	float delta = foreground ? params.near_focus - z : z - params.far_focus;
	if (!foreground && (params.far_enabled == 0u || delta <= 0.0)) {
		return 0.0;
	}
	float t = foreground ? params.near_transition : params.far_transition;
	float fraction = t < 0.0 ? delta / z : smoothstep(0.0, max(t, 0.00001), delta);
	return (foreground ? -1.0 : 1.0) * params.legacy_radius * fraction;
}

vec3 finite_hdr(ivec2 q) {
	vec3 c = texelFetch(color_tex, q, 0).rgb;
	return clamp(mix(c, vec3(0.0), isnan(c)), 0.0, 65000.0);
}

float peak(vec3 c) {
	return max(c.r, max(c.g, c.b));
}

#ifndef NO_SCATTER
// Constant-time polar quadrature of the diaphragm footprint (12 angles x 4 interior + 3 rim).
float inverse_area(float radius, vec2 field) {
	const int NA = 12;
	const float dtheta = TAU / float(NA);
	vec2 ce_shift = field * params.cats_eye;
	bool use_ce = params.cats_eye > 1e-4;
	float inv_r = 1.0 / max(radius, 1e-4);
	float area = 0.0;
	for (int ka = 0; ka < NA; ++ka) {
		float theta = dtheta * (float(ka) + 0.5);
		vec2 dir = vec2(cos(theta), sin(theta));
		float edge = radius * aperture_scale(theta);
		float inv_edge = 1.0 / max(edge, 1e-4);
		float r_in = max(edge - 0.75, 0.0);
		float dr_in = r_in * 0.25;
		float ray = 0.0;
		for (int kr = 0; kr < 4; ++kr) {
			float r = (float(kr) + 0.5) * dr_in;
			float m = use_ce ? (1.0 - smoothstep(0.92, 1.04, length(dir * (r * inv_r) - ce_shift))) : 1.0;
			ray += r * m * bokeh_spherical_weight(r * inv_edge, params.spherical_aberration) * dr_in;
		}
		float dr_rim = (edge + 0.75 - r_in) * (1.0 / 3.0);
		for (int kr = 0; kr < 3; ++kr) {
			float r = r_in + (float(kr) + 0.5) * dr_rim;
			float m = 1.0 - smoothstep(edge - 0.75, edge + 0.75, r);
			if (use_ce) {
				m *= 1.0 - smoothstep(0.92, 1.04, length(dir * (r * inv_r) - ce_shift));
			}
			ray += r * m * bokeh_spherical_weight(min(r * inv_edge, 1.0), params.spherical_aberration) * dr_rim;
		}
		area += ray;
	}
	area *= dtheta;
	return area >= 0.01 ? 1.0 / area : 0.0;
}
#endif
#else
layout(push_constant, std430) uniform EmitPush {
	ivec2 eff_half;
	uint max_emitters;
	uint pad;
}
ep;

layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1) uniform sampler2D highlights;
layout(set = 0, binding = 2, std430) buffer IndirectArgs {
	uint far_vertex_count;
	uint far_instance_count;
	uint far_first_vertex;
	uint far_first_instance;
	uint near_vertex_count;
	uint near_instance_count;
	uint near_first_vertex;
	uint near_first_instance;
}
indirect;
// Packed pairs of vec4 per emitter (pos_rad_norm, radiance_pad); flat vec4[] avoids Adreno 740 QGLC
// VK_ERROR_UNKNOWN (-13) on writeonly runtime-sized struct-of-vec4 SSBOs with identical std430 layout.
layout(set = 0, binding = 3, std430) writeonly buffer FarEmitterList {
	vec4 emitters[];
}
far_list;
layout(set = 0, binding = 4, std430) writeonly buffer NearEmitterList {
	vec4 emitters[];
}
near_list;
layout(set = 0, binding = 5, rgba16f) uniform restrict writeonly image2D dst_tile;
#endif

#ifdef USE_SUBGROUP_REDUCE
shared vec3 s_fg_min[64];
#else
shared hvec3 s_fg_min[256];
#endif

void main() {
#ifdef FUSE_PREPARE
	ivec2 hp = ivec2(gl_GlobalInvocationID.xy);
	ivec2 half_size = unpack_size(params.eff_half_packed);
	ivec2 full_size = unpack_size(params.eff_full_packed);
	ivec2 last = full_size - 1;
	ivec2 hp_clamped = min(hp, half_size - 1);
	ivec2 p = hp_clamped * 2;
	bool in_bounds = hp.x < half_size.x && hp.y < half_size.y;

	float focus = 0.0;
	float phys_scale = 0.0;
	if (params.physical != 0u) {
		float f = params.focal_length_mm;
		float f_m = f * 0.001;
		focus = params.autofocus_enabled != 0u ? texelFetch(autofocus_tex, ivec2(0, 0), 0).r : params.focus_distance_m;
		phys_scale = 0.5 * f * f_m / (max(params.aperture_fstop, 0.5) * max(focus - f_m, 0.01)) *
				(float(full_size.x) / 36.0);
	}

	ivec2 q0 = min(p, last);
	ivec2 q1 = min(p + ivec2(1, 0), last);
	ivec2 q2 = min(p + ivec2(0, 1), last);
	ivec2 q3 = min(p + ivec2(1, 1), last);
	vec4 d4;
	if (p.x + 1 < full_size.x && p.y + 1 < full_size.y) {
		// textureGather order: .w=(0,0), .z=(1,0), .x=(0,1), .y=(1,1).
		d4 = textureGather(depth_tex, (vec2(p) + 1.0) / vec2(textureSize(depth_tex, 0)), 0).wzxy;
	} else {
		d4 = vec4(
				texelFetch(depth_tex, q0, 0).r,
				texelFetch(depth_tex, q1, 0).r,
				texelFetch(depth_tex, q2, 0).r,
				texelFetch(depth_tex, q3, 0).r);
	}
	float r0 = round_r16f(clamp(signed_radius_from_depth(d4.x, phys_scale, focus), -params.max_coc_px, params.max_coc_px));
	float r1 = round_r16f(clamp(signed_radius_from_depth(d4.y, phys_scale, focus), -params.max_coc_px, params.max_coc_px));
	float r2 = round_r16f(clamp(signed_radius_from_depth(d4.z, phys_scale, focus), -params.max_coc_px, params.max_coc_px));
	float r3 = round_r16f(clamp(signed_radius_from_depth(d4.w, phys_scale, focus), -params.max_coc_px, params.max_coc_px));

	float nearest = min(0.0, min(min(r0, r1), min(r2, r3)));
	float farthest = max(0.0, max(max(r0, r1), max(r2, r3)));
	float layer = nearest < -0.5 ? nearest : farthest;
	float radius = layer * 0.5;
	float coc = round_r16f(radius);

	if (in_bounds) {
		imageStore(dst_coc, p, vec4(r0, 0.0, 0.0, 0.0));
		if (p.x + 1 < full_size.x) {
			imageStore(dst_coc, p + ivec2(1, 0), vec4(r1, 0.0, 0.0, 0.0));
		}
		if (p.y + 1 < full_size.y) {
			imageStore(dst_coc, p + ivec2(0, 1), vec4(r2, 0.0, 0.0, 0.0));
		}
		if (p.x + 1 < full_size.x && p.y + 1 < full_size.y) {
			imageStore(dst_coc, p + ivec2(1, 1), vec4(r3, 0.0, 0.0, 0.0));
		}

		vec3 c0 = finite_hdr(q0);
		vec3 c1 = finite_hdr(q1);
		vec3 c2 = finite_hdr(q2);
		vec3 c3 = finite_hdr(q3);
		vec4 r4 = vec4(r0, r1, r2, r3);
		vec4 w4 = 1.0 - smoothstep(vec4(0.5), vec4(2.0), abs(vec4(layer) - r4));
		if (abs(layer) > 0.5) {
			float s_layer = sign(layer);
			w4 *= vec4(greaterThan(r4 * s_layer, vec4(0.5)));
		}
		vec3 sum = c0 * w4.x + c1 * w4.y + c2 * w4.z + c3 * w4.w;
		float weights = (w4.x + w4.y) + (w4.z + w4.w);
		vec3 color = sum / max(weights, 1e-4);
		vec3 out_rgb = color;
#ifndef NO_SCATTER
		float abs_r = abs(radius);
		float c_peak = peak(color);
		if (params.scatter_enabled != 0u && abs_r >= 4.0 && c_peak > 1.0) {
			int stride = int(ceil(abs_r));
			float surround = max(
					max(peak(finite_hdr(clamp(p + ivec2(-stride, -stride), ivec2(0), last))),
							peak(finite_hdr(clamp(p + ivec2(stride, -stride), ivec2(0), last)))),
					max(peak(finite_hdr(clamp(p + ivec2(-stride, stride), ivec2(0), last))),
							peak(finite_hdr(clamp(p + ivec2(stride, stride), ivec2(0), last)))));
			if (c_peak > surround + 1.0) {
				vec2 field = field_position(vec2(hp) + 0.5, vec2((last + 2) / 2));
				float normalization = inverse_area(abs_r, field);
				if (normalization > 0.0) {
					out_rgb = radius >= 0.0 ? vec3(0.0) : vec3(-1.0, 0.0, 0.0);
					// Match original RGBA16F prefilter/highlights round-trip and emit threshold.
					float abs_coc = abs(coc);
					float norm_h = abs(round_r16f(radius >= 0.0 ? normalization : -normalization));
					if (abs_coc >= 4.0 && norm_h != 0.0) {
						vec3 col_h = vec3(round_r16f(color.r), round_r16f(color.g), round_r16f(color.b));
						vec4 pos_rad_norm = vec4(vec2(hp) + 0.5, abs_coc, norm_h);
						vec4 radiance_pad = vec4(col_h * norm_h, 0.0);
						uint cap = min(params.scatter_enabled, MAX_HIGHLIGHT_EMITTERS);
						if (radius >= 0.0) {
							uint idx = atomicAdd(indirect.far_instance_count, 1u);
							if (idx < cap) {
								far_list.emitters[idx * 2u] = pos_rad_norm;
								far_list.emitters[idx * 2u + 1u] = radiance_pad;
							}
						} else {
							uint idx = atomicAdd(indirect.near_instance_count, 1u);
							if (idx < cap) {
								near_list.emitters[idx * 2u] = pos_rad_norm;
								near_list.emitters[idx * 2u + 1u] = radiance_pad;
							}
						}
					}
				}
			}
		}
#endif
		imageStore(dst_prefilter, hp, vec4(out_rgb, radius));
	}
#else
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = ep.eff_half;
	ivec2 p_clamped = min(p, size - 1);
	float coc = texelFetch(source, p_clamped, 0).a;

	// Only pixels with |CoC| >= 4.0 can ever hold an emitted highlight (skips highlights reads on 60-90% of pixels).
	if (ep.max_emitters > 0u && p.x < size.x && p.y < size.y && abs(coc) >= 4.0) {
		vec4 light = texelFetch(highlights, p, 0);
		if (light.a != 0.0) {
			float abs_radius = abs(coc);
			float norm = abs(light.a);
			vec4 pos_rad_norm = vec4(vec2(p) + 0.5, abs_radius, norm);
			vec4 radiance_pad = vec4(light.rgb * norm, 0.0);
			uint cap = min(ep.max_emitters, MAX_HIGHLIGHT_EMITTERS);
			if (light.a > 0.0) {
				uint idx = atomicAdd(indirect.far_instance_count, 1u);
				if (idx < cap) {
					far_list.emitters[idx * 2u] = pos_rad_norm;
					far_list.emitters[idx * 2u + 1u] = radiance_pad;
				}
			} else {
				uint idx = atomicAdd(indirect.near_instance_count, 1u);
				if (idx < cap) {
					near_list.emitters[idx * 2u] = pos_rad_norm;
					near_list.emitters[idx * 2u + 1u] = radiance_pad;
				}
			}
		}
	}
#endif

	// R bounds all foreground discs. G and B preserve the two smaller bands
	// even when a larger disc sets the tile maximum.
	vec3 radii = vec3(min(0.0, coc),
			coc >= -2.25 ? min(0.0, coc) : 0.0,
			coc < -2.25 && coc >= -5.5 ? coc : 0.0);
#ifdef USE_SUBGROUP_REDUCE
	vec3 sg_min = subgroupMin(radii);
	if (gl_SubgroupInvocationID == 0u) {
		s_fg_min[gl_SubgroupID] = sg_min;
	}
	barrier();
	if (gl_SubgroupID == 0u) {
		vec3 tile_min = vec3(0.0);
		for (uint k = gl_SubgroupInvocationID; k < gl_NumSubgroups; k += gl_SubgroupSize) {
			tile_min = min(tile_min, s_fg_min[k]);
		}
		tile_min = subgroupMin(tile_min);
		if (gl_SubgroupInvocationID == 0u) {
			imageStore(dst_tile, ivec2(gl_WorkGroupID.xy), vec4(tile_min, 0.0));
		}
	}
#else
	uint lid = gl_LocalInvocationIndex;
	s_fg_min[lid] = hvec3(radii);
	barrier();
	for (uint stride = 128u; stride > 0u; stride >>= 1u) {
		if (lid < stride) {
			s_fg_min[lid] = min(s_fg_min[lid], s_fg_min[lid + stride]);
		}
		barrier();
	}
	if (lid == 0u) {
		imageStore(dst_tile, ivec2(gl_WorkGroupID.xy), vec4(s_fg_min[0], 0.0));
	}
#endif
}
