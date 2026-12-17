#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 16, local_size_y = 16) in;
layout(set = 0, binding = 0) uniform sampler2D depth_tex;
layout(set = 0, binding = 1, std430) buffer IndirectCmds {
	uint cmd_32[4];
	uint cmd_256[4];
	uint cmd_planar[4];
	uint visible;
	uint pad[3];
} cmds;

layout(push_constant, std430) uniform Occlusion {
	ivec4 rect;
	uvec4 counts;
	vec4 depth_params;
} pc;

shared uint s_vis;
shared uint s_skip;

void main() {
	if (gl_LocalInvocationIndex == 0u) {
		s_vis = 0u;
		// Other workgroups can publish visibility concurrently.
		s_skip = atomicOr(cmds.visible, 0u);
	}
	barrier();
	if (s_skip != 0u) {
		return;
	}

	ivec2 p = pc.rect.xy + ivec2(gl_GlobalInvocationID.xy) * 2;
	float min_z = 2.0;
	if (p.x < pc.rect.z && p.y < pc.rect.w) {
		min_z = texelFetch(depth_tex, p, 0).r;
		if (p.x + 1 < pc.rect.z) {
			min_z = min(min_z, texelFetch(depth_tex, p + ivec2(1, 0), 0).r);
		}
		if (p.y + 1 < pc.rect.w) {
			min_z = min(min_z, texelFetch(depth_tex, p + ivec2(0, 1), 0).r);
			if (p.x + 1 < pc.rect.z) {
				min_z = min(min_z, texelFetch(depth_tex, p + ivec2(1, 1), 0).r);
			}
		}
	}
	// Reverse Z. Even one possible fragment needs the complete water maps.
	if (min_z <= pc.depth_params.x) {
		atomicOr(s_vis, 1u);
	}
	barrier();
	if (gl_LocalInvocationIndex == 0u && s_vis != 0u) {
		if (atomicExchange(cmds.visible, 1u) == 0u) {
			cmds.cmd_32[0] = 32u;
			cmds.cmd_32[1] = 32u;
			cmds.cmd_32[2] = 1u;
			cmds.cmd_256[0] = 256u;
			cmds.cmd_256[1] = 1u;
			cmds.cmd_256[2] = 1u;
			cmds.cmd_planar[0] = pc.counts.x;
			cmds.cmd_planar[1] = pc.counts.y;
			cmds.cmd_planar[2] = 1u;
		}
	}
}
