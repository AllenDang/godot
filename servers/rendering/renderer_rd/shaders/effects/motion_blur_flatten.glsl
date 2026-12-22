#[compute]
#version 450
#VERSION_DEFINES
#ifdef USE_SUBGROUP_REDUCE
#extension GL_KHR_shader_subgroup_basic : enable
#extension GL_KHR_shader_subgroup_arithmetic : enable
#extension GL_KHR_shader_subgroup_ballot : enable
#endif
#ifdef USE_SUBGROUP_VOTE
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_vote : require
#endif
#include "../half_inc.glsl"

#if defined(TILE_SCAN) || defined(TILE_NEED)
layout(local_size_x = 8, local_size_y = 8) in;
#else
layout(local_size_x = 16, local_size_y = 16) in;
#endif
layout(set = 0, binding = 0, std140) uniform Flatten {
	mat4 reprojection, inverse_projection;
	vec2 target_size, internal_size, flat_size, jitter_px;
	float shutter_scale, max_radius_px;
	float near_z, far_z;
	uint orthogonal, multiview, static_velocity, flags;
	vec2 inv_depth_size;
	uint scan_radius, pad;
}
params;
#ifdef TILE_SCAN
layout(set = 0, binding = 1) uniform sampler2D velocity;
layout(set = 0, binding = 2, r8ui) uniform restrict writeonly uimage2D active_tile;
shared uint wg_active;

bool any_active(bool hit) {
#ifdef USE_SUBGROUP_VOTE
	hit = subgroupAny(hit) && gl_SubgroupInvocationID == 0u;
#endif
	if (gl_LocalInvocationIndex == 0u) {
		wg_active = 0u;
	}
	barrier();
	if (hit) {
		atomicOr(wg_active, 1u);
	}
	barrier();
	return wg_active != 0u;
}

bool moving(vec2 v) {
	return !all(equal(v, vec2(-1.0))) && !all(equal(v, vec2(0.0))) && !any(isnan(v)) && !any(isinf(v));
}

void main() {
	ivec2 p0 = ivec2(gl_WorkGroupID.xy) * 16 + ivec2(gl_LocalInvocationID.xy) * 2;
	ivec2 last = ivec2(params.internal_size) - 1;
	vec2 uv = vec2(min(p0 + 1, last)) / vec2(textureSize(velocity, 0));
	vec4 vx = textureGather(velocity, uv, 0);
	vec4 vy = textureGather(velocity, uv, 1);
	// Replicate the last column/row even when the last tile is one texel wide.
	if (p0.x >= last.x) {
		vx = vx.yyzz;
		vy = vy.yyzz;
	}
	if (p0.y >= last.y) {
		vx = vx.xyyx;
		vy = vy.xyyx;
	}
	bool hit = any_active(moving(vec2(vx.x, vy.x)) || moving(vec2(vx.y, vy.y)) ||
			moving(vec2(vx.z, vy.z)) || moving(vec2(vx.w, vy.w)));
	if (gl_LocalInvocationIndex == 0u) {
		imageStore(active_tile, ivec2(gl_WorkGroupID.xy), uvec4(uint(hit)));
	}
}
#elif defined(TILE_NEED)
layout(set = 0, binding = 1) uniform usampler2D active_tile;
layout(set = 0, binding = 2, r8ui) uniform restrict writeonly uimage2D need_tile;
layout(set = 0, binding = 3, rgba16f) uniform restrict writeonly image2D dst_tile;
layout(set = 0, binding = 4, std430) buffer DispatchArgs {
	uint x, y, z;
}
sparse_indirect;
layout(set = 0, binding = 5, std430) writeonly buffer TileList {
	uint sparse_tiles[];
};

void main() {
	ivec2 tile = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = textureSize(active_tile, 0);
	if (any(greaterThanEqual(tile, size))) {
		return;
	}
	ivec2 lo = max(tile - int(params.scan_radius), ivec2(0));
	ivec2 hi = min(tile + int(params.scan_radius), size - 1);
	for (int y = lo.y; y <= hi.y; ++y) {
		for (int x = lo.x; x <= hi.x; ++x) {
			if (texelFetch(active_tile, ivec2(x, y), 0).r != 0u) {
				imageStore(need_tile, tile, uvec4(1u));
				uint idx = atomicAdd(sparse_indirect.x, 1u);
				sparse_tiles[idx] = uint(tile.x) | (uint(tile.y) << 16u);
				return;
			}
		}
	}
	imageStore(need_tile, tile, uvec4(0u));
	imageStore(dst_tile, tile, vec4(0.0));
}
#else
#ifdef USE_ACTIVE_TILE
layout(set = 0, binding = 5, std430) readonly buffer TileList {
	uint sparse_tiles[];
};
#endif
#ifdef MSAA_INPUT
layout(set = 0, binding = 1) uniform sampler2DMS velocity;
layout(set = 0, binding = 2) uniform sampler2DMS depth;
#else
layout(set = 0, binding = 1) uniform sampler2D velocity;
layout(set = 0, binding = 2) uniform sampler2D depth;
#endif
layout(set = 0, binding = 3, rgba16f) uniform restrict writeonly image2D dst;
layout(set = 0, binding = 4, rgba16f) uniform restrict writeonly image2D dst_tile;

#ifdef USE_SUBGROUP_REDUCE
// Max 64 subgroups for 256-thread workgroup (covers subgroup size >= 4: Mali=16, Apple/NV=32, Adreno=64).
shared vec4 tile_red[64];
#else
shared hvec4 tile_red[256];
#endif

void main() {
#ifdef USE_ACTIVE_TILE
	uint packed = sparse_tiles[gl_WorkGroupID.x];
	ivec2 tile = ivec2(packed & 65535u, packed >> 16u);
	ivec2 raw_p = tile * 16 + ivec2(gl_LocalInvocationID.xy);
#else
	ivec2 tile = ivec2(gl_WorkGroupID.xy);
	ivec2 raw_p = ivec2(gl_GlobalInvocationID.xy);
#endif
	ivec2 flat_sz = ivec2(params.flat_size);
	// Duplicating the edge leaves both extrema unchanged for partial tiles (matches TILE_MAX).
	ivec2 p = min(raw_p, flat_sz - 1);

	// Undo the reconstruction sampling offset, then dilate the nearest reversed-Z surface.
	vec2 q = (vec2(p) + 0.5) * params.internal_size / params.flat_size - params.jitter_px;
	ivec2 last = ivec2(params.internal_size) - 1;
	ivec2 center = clamp(ivec2(floor(q)), ivec2(0), last);
	ivec2 closest = center;
	int closest_sample = 0;
#ifdef MSAA_INPUT
	int samples = textureSamples(depth);
	float z = texelFetch(depth, center, 0).r;
	for (int s = 1; s < samples; ++s) {
		float d = texelFetch(depth, center, s).r;
		if (d > z) {
			z = d;
			closest_sample = s;
		}
	}
	for (int dy = -1; dy <= 1; ++dy) {
		int ty = clamp(center.y + dy, 0, last.y);
		for (int dx = -1; dx <= 1; ++dx) {
			if (dx == 0 && dy == 0) {
				continue;
			}
			ivec2 tap = ivec2(clamp(center.x + dx, 0, last.x), ty);
			for (int s = 0; s < samples; ++s) {
				float d = texelFetch(depth, tap, s).r;
				if (d > z) {
					z = d;
					closest = tap;
					closest_sample = s;
				}
			}
		}
	}
#else
	// 3x textureGather + 1x texelFetch fetches all 9 R32F depths in 4 T-pipe ops (-56% vs 9 texelFetch, DRS-safe).
	int x0 = max(center.x - 1, 0);
	int x2 = min(center.x + 1, last.x);
	int y0 = max(center.y - 1, 0);
	int y2 = min(center.y + 1, last.y);
	vec2 inv_d = params.inv_depth_size;
	vec4 dg00 = textureGather(depth, vec2(center) * inv_d, 0);
	vec4 dg10 = textureGather(depth, vec2(x2, center.y) * inv_d, 0);
	vec4 dg01 = textureGather(depth, vec2(center.x, y2) * inv_d, 0);
	float d_br = texelFetch(depth, ivec2(x2, y2), 0).r;
	float z = dg00.y;
	// Vector max skips all 8 neighbor closest branches on flat/sky/center-closest pixels (~80% of frame).
	float z_max = max(max(max(dg00.x, dg00.y), max(dg00.z, dg00.w)), max(max(dg10.z, dg10.y), max(max(dg01.x, dg01.y), d_br)));
	if (z_max > z) {
		z = z_max;
		if (dg00.w == z_max) {
			closest = ivec2(x0, y0);
		} else if (dg00.z == z_max) {
			closest = ivec2(center.x, y0);
		} else if (dg10.z == z_max) {
			closest = ivec2(x2, y0);
		} else if (dg00.x == z_max) {
			closest = ivec2(x0, center.y);
		} else if (dg10.y == z_max) {
			closest = ivec2(x2, center.y);
		} else if (dg01.x == z_max) {
			closest = ivec2(x0, y2);
		} else if (dg01.y == z_max) {
			closest = ivec2(center.x, y2);
		} else {
			closest = ivec2(x2, y2);
		}
	}
#endif
	float linear_z;
	vec2 v_px = vec2(0.0);
	float speed = 0.0;
	bool simple_persp = (params.flags & 2u) != 0u;
	bool cam_stationary = (params.flags & 1u) != 0u;
	if (params.orthogonal != 0u) {
		linear_z = mix(params.far_z, params.near_z, z);
	} else if (simple_persp) {
		float vz = fma(params.inverse_projection[2].z, z, params.inverse_projection[3].z);
		float vw = fma(params.inverse_projection[2].w, z, params.inverse_projection[3].w);
		linear_z = -vz / max(vw, 1e-8);
	} else {
		vec2 uv_z = (vec2(closest) + 0.5 + params.jitter_px) / params.internal_size;
		vec4 clip_z = vec4(uv_z * 2.0 - 1.0, z, 1.0);
		float vz = dot(vec4(params.inverse_projection[0].z, params.inverse_projection[1].z, params.inverse_projection[2].z, params.inverse_projection[3].z), clip_z);
		float vw = dot(vec4(params.inverse_projection[0].w, params.inverse_projection[1].w, params.inverse_projection[2].w, params.inverse_projection[3].w), clip_z);
		linear_z = -vz / max(vw, 1e-8);
	}

	if (params.shutter_scale != 0.0) {
		vec2 v = vec2(-1.0);
		if (params.static_velocity == 0u) {
			v = texelFetch(velocity, closest, closest_sample).rg;
		}
		bool use_static = all(equal(v, vec2(-1.0))) || any(isnan(v)) || any(isinf(v));
		if (use_static) {
			if (!cam_stationary) {
				vec2 uv = (vec2(closest) + 0.5 + params.jitter_px) / params.internal_size;
				vec4 prev = params.reprojection * vec4(uv * 2.0 - 1.0, z, 1.0);
				v = prev.xy / max(prev.w, 1e-8) * 0.5 + 0.5 - uv;
				v_px = v * (params.target_size * params.shutter_scale);
				speed = length(v_px);
			}
		} else {
			if (params.multiview != 0u) {
				v *= vec2(-0.5, 0.5);
			}
			v_px = v * (params.target_size * params.shutter_scale);
			speed = length(v_px);
		}
		if (speed > params.max_radius_px) {
			v_px *= params.max_radius_px / speed;
			speed = params.max_radius_px;
		}
	}
	if (all(lessThan(raw_p, flat_sz))) {
		imageStore(dst, raw_p, vec4(v_px, clamp(linear_z, 0.0, 65504.0), speed));
	}

	// Fused 16x16 TILE_MAX reduction directly in-workgroup (1-barrier subgroup reduction vs 8-barrier LDS tree).
#ifdef USE_SUBGROUP_REDUCE
	float sg_max = subgroupMax(speed);
	if (sg_max == 0.0) {
		if (gl_SubgroupInvocationID == 0u) {
			tile_red[gl_SubgroupID] = vec4(0.0);
		}
	} else {
		float sg_min = subgroupMin(speed);
		uint win_lane = subgroupBallotFindLSB(subgroupBallot(speed == sg_max));
		if (gl_SubgroupInvocationID == win_lane) {
			tile_red[gl_SubgroupID] = vec4(v_px, sg_min, sg_max);
		}
	}
	barrier();
	if (gl_SubgroupID == 0u) {
		vec2 best_v = vec2(0.0);
		float best_max = -1.0;
		float best_min = 65504.0;
		for (uint k = gl_SubgroupInvocationID; k < gl_NumSubgroups; k += gl_SubgroupSize) {
			vec4 e = tile_red[k];
			if (e.w > best_max) {
				best_max = e.w;
				best_v = e.xy;
			}
			best_min = min(best_min, e.z);
		}
		float w_max = subgroupMax(best_max);
		if (w_max <= 0.0) {
			if (gl_SubgroupInvocationID == 0u) {
				imageStore(dst_tile, tile, vec4(0.0));
			}
		} else {
			float w_min = subgroupMin(best_min);
			uint w_lane = subgroupBallotFindLSB(subgroupBallot(best_max == w_max));
			if (gl_SubgroupInvocationID == w_lane) {
				imageStore(dst_tile, tile, vec4(best_v, w_min, length(best_v)));
			}
		}
	}
#else
	uint lid = gl_LocalInvocationIndex;
	half hs = half(speed);
	tile_red[lid] = hvec4(hvec2(v_px), hs, hs);
	barrier();
	for (uint stride = 128u; stride > 0u; stride >>= 1u) {
		if (lid < stride) {
			hvec4 a = tile_red[lid], b = tile_red[lid + stride];
			tile_red[lid] = hvec4(a.w >= b.w ? a.xy : b.xy, min(a.z, b.z), max(a.w, b.w));
		}
		barrier();
	}
	if (lid == 0u) {
		hvec4 best = tile_red[0];
		imageStore(dst_tile, tile, vec4(vec3(best.xyz), length(vec2(best.xy))));
	}
#endif
}
#endif // TILE_SCAN
