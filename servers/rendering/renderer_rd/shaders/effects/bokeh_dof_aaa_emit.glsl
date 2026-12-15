#[compute]
#version 450
#VERSION_DEFINES
#ifdef USE_SUBGROUP_REDUCE
#extension GL_KHR_shader_subgroup_basic : enable
#extension GL_KHR_shader_subgroup_arithmetic : enable
#endif
#include "../half_inc.glsl"

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

const uint MAX_HIGHLIGHT_EMITTERS = 16384u;

struct HighlightEmitter {
	vec4 pos_rad_norm; // xy = center, z = abs_radius, w = normalization
	vec4 radiance_pad; // rgb = light.rgb * norm
};

layout(push_constant, std430) uniform EmitPush {
	ivec2 eff_half;
	uint max_emitters;
	uint pad;
} ep;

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
} indirect;
layout(set = 0, binding = 3, std430) writeonly buffer FarEmitterList {
	HighlightEmitter emitters[];
} far_list;
layout(set = 0, binding = 4, std430) writeonly buffer NearEmitterList {
	HighlightEmitter emitters[];
} near_list;
layout(set = 0, binding = 5, r16f) uniform restrict writeonly image2D dst_tile;

#ifdef USE_SUBGROUP_REDUCE
shared float s_fg_min[64];
#else
shared half s_fg_min[256];
#endif

void main() {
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
			HighlightEmitter e;
			e.pos_rad_norm = vec4(vec2(p) + 0.5, abs_radius, norm);
			e.radiance_pad = vec4(light.rgb * norm, 0.0);
			uint cap = min(ep.max_emitters, MAX_HIGHLIGHT_EMITTERS);
			if (light.a > 0.0) {
				uint idx = atomicAdd(indirect.far_instance_count, 1u);
				if (idx < cap) {
					far_list.emitters[idx] = e;
				}
			} else {
				uint idx = atomicAdd(indirect.near_instance_count, 1u);
				if (idx < cap) {
					near_list.emitters[idx] = e;
				}
			}
		}
	}

	// Fused 16x16 foreground tile-min reduction (1-barrier subgroupMin vs 8-barrier LDS tree).
#ifdef USE_SUBGROUP_REDUCE
	float sg_min = subgroupMin(min(0.0, coc));
	if (subgroupElect()) {
		s_fg_min[gl_SubgroupID] = sg_min;
	}
	barrier();
	if (gl_SubgroupID == 0u) {
		float tile_min = 0.0;
		for (uint k = gl_SubgroupInvocationID; k < gl_NumSubgroups; k += gl_SubgroupSize) {
			tile_min = min(tile_min, s_fg_min[k]);
		}
		tile_min = subgroupMin(tile_min);
		if (subgroupElect()) {
			imageStore(dst_tile, ivec2(gl_WorkGroupID.xy), vec4(tile_min, 0.0, 0.0, 0.0));
		}
	}
#else
	uint lid = gl_LocalInvocationIndex;
	s_fg_min[lid] = min(half(0.0), half(coc));
	barrier();
	for (uint stride = 128u; stride > 0u; stride >>= 1u) {
		if (lid < stride) {
			s_fg_min[lid] = min(s_fg_min[lid], s_fg_min[lid + stride]);
		}
		barrier();
	}
	if (lid == 0u) {
		imageStore(dst_tile, ivec2(gl_WorkGroupID.xy), vec4(float(s_fg_min[0]), 0.0, 0.0, 0.0));
	}
#endif
}
