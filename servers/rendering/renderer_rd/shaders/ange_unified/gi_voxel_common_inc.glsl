// Keep the grid extent and the packed face layout in sync with WorldVoxelGI.
const ivec3 VOXEL_SIZE = ivec3(64, 32, 64);
const int VOXEL_COUNT = 64 * 32 * 64;
struct VoxelLight {
	vec4 position_range;
	vec4 direction_cosine;
	vec4 power_attenuation;
	uvec4 mask;
	vec4 shape; // spot exponent, area half-width, area half-height, type
};

#ifdef MODE_VOXEL_CAPTURE
layout(set = 1, binding = 40, std430) restrict buffer VoxelGeometry {
#elif defined(ANGE_SAMPLE_WORLD_REFLECTION)
layout(set = 1, binding = 40, std430) restrict readonly buffer VoxelGeometry {
#elif defined(ANGE_STORE_SURFACE_RADIANCE)
layout(set = 0, binding = 0, std430) restrict buffer VoxelGeometry {
#else
layout(set = 0, binding = 0, std430) restrict readonly buffer VoxelGeometry {
#endif
	// Explicit word indices keep large static member offsets out of the SSBO
	// descriptor. Some mobile drivers return zero for faces behind large arrays.
	uint words[];
}
voxels;

const int VOXEL_BRICKS = VOXEL_COUNT;
const int VOXEL_PAYLOAD = VOXEL_BRICKS + VOXEL_COUNT / (64 * 32);
const int VOXEL_SURFACES = VOXEL_PAYLOAD + 6 * VOXEL_COUNT;
// Zero-initialized 6-word global occupied brick AABB (8 words reserved):
// [0..2] = {16 - bmin_x, 8 - bmin_y, 16 - bmin_z}, [3..5] = {bmax_x + 1, bmax_y + 1, bmax_z + 1}.
const int VOXEL_BRICK_AABB = VOXEL_SURFACES + 12 * VOXEL_COUNT;

uvec2 voxel_surface(int slot) {
	int word = VOXEL_SURFACES + 2 * slot;
	return uvec2(voxels.words[word], voxels.words[word + 1]);
}

#ifndef ANGE_VOXEL_CLEAR
#if defined(MODE_VOXEL_CAPTURE) || defined(ANGE_SAMPLE_WORLD_REFLECTION)
layout(set = 1, binding = 41, std140) uniform VoxelParams {
#else
layout(set = 0, binding = 1, std140) uniform VoxelParams {
#endif
	vec4 origin_scale; // world lower corner, cells per meter
	vec4 sun_direction;
	vec4 sun_power; // rgb directional irradiance, w camera emission exposure
	uvec4 counts; // local light count, primary sun cull mask
	uvec4 bricks[16]; // 2048-brick occupancy bitmask mirrored from VOXEL_BRICKS into constant RAM
}
voxel_params;
#endif

#if defined(ANGE_STORE_SURFACE_RADIANCE) || defined(ANGE_SAMPLE_WORLD_REFLECTION)
vec3 decode_surface_radiance(uint word) {
	uvec3 mantissa = uvec3(word, word >> 9u, word >> 18u) & 511u;
	return vec3(mantissa) * exp2(float(word >> 27u) - 24.0);
}
#endif

#ifdef ANGE_STORE_SURFACE_RADIANCE
uint encode_surface_radiance(vec3 value) {
	vec3 rgb = clamp(value, vec3(0), vec3(65408.0));
	float peak = max(rgb.r, max(rgb.g, rgb.b));
	uint exponent = uint(clamp(int(floatBitsToUint(peak) >> 23u) - 111, 0, 31));
	uvec3 m = min(uvec3(rgb * exp2(24.0 - float(exponent)) + 0.5), uvec3(511));
	return m.x | (m.y << 9u) | (m.z << 18u) | (exponent << 27u);
}
#endif

int voxel_index(ivec3 p) {
	return (p.z * VOXEL_SIZE.y + p.y) * VOXEL_SIZE.x + p.x;
}

int voxel_brick_index(ivec3 cell) {
	ivec3 brick = cell >> 2;
	return (brick.z * (VOXEL_SIZE.y / 4) + brick.y) * (VOXEL_SIZE.x / 4) + brick.x;
}

bool inside_voxels(ivec3 p) {
	return ((uint(p.x) | uint(p.z)) < 64u) && (uint(p.y) < 32u);
}

int voxel_axis(vec3 n) {
	vec3 a = abs(n);
	return a.x >= a.y && a.x >= a.z ? 0 : (a.y >= a.z ? 1 : 2);
}

// Each of the four quadrants has a six-face occupancy mask. Bits
// 24..29 record faces with view-dependent radiance.
uint voxel_faces(uint coverage) {
	return (coverage | (coverage >> 6u) | (coverage >> 12u) | (coverage >> 18u)) & 63u;
}

uint voxel_quadrant_bit(int face, vec3 cell_position) {
	int axis = face >> 1;
	vec2 uv = (axis == 0) ? cell_position.yz : ((axis == 1) ? cell_position.zx : cell_position.xy);
	int quadrant = int(uv.x >= 0.5) | (int(uv.y >= 0.5) << 1);
	return 1u << uint(6 * quadrant + face);
}

ivec3 voxel_face_texel(ivec3 cell, int face) {
	return cell + ivec3((face % 3) * VOXEL_SIZE.x, (face / 3) * VOXEL_SIZE.y, 0);
}

#if !defined(MODE_VOXEL_CAPTURE) && !defined(ANGE_VOXEL_CLEAR)
vec3 decode_normal_raw(uint packed, int face) {
	vec3 n = vec3((face & 1) == 0 ? 1.0 : -1.0, (float((packed >> 16u) & 15u) - 7.0) * (1.0 / 7.0), (float((packed >> 20u) & 15u) - 7.0) * (1.0 / 7.0));
	return face < 2 ? n : (face < 4 ? n.zxy : n.yzx);
}

vec3 decode_normal(uint packed, int face) {
	return normalize(decode_normal_raw(packed, face));
}

vec3 voxel_face_center(ivec3 cell, int face, uint emission_depth) {
	float depth = float(emission_depth >> 24u) * (1.0 / 255.0);
	float offset = ((face & 1) == 0 ? depth : 1.0 - depth) - 0.5;
	return vec3(cell) + 0.5 + (face < 2 ? vec3(offset, 0, 0) : (face < 4 ? vec3(0, offset, 0) : vec3(0, 0, offset)));
}

#ifdef ANGE_LDS_BRICKS
shared uint s_bricks[64];
#endif

// March occupied cells conservatively; resolve the first actual plane within
// each cell. Uses unnormalized face normals (exact plane ratio) and returns
// hit_denom so callers can test front/backface without re-reading the surface.
bool trace_voxels_mat(vec3 start, vec3 direction, float max_t, out ivec3 cell, out int hit_face, out float hit_t, out float hit_denom, out uvec2 hit_mat, out uint hit_coverage) {
	cell = ivec3(floor(start));
	vec3 abs_dir = abs(direction);
	vec3 inv = 1.0 / max(abs_dir, vec3(1e-7));
	bvec3 pos_dir = greaterThan(direction, vec3(0.0));
	ivec3 step_dir = ivec3(sign(direction));
	vec3 boundary = mix(fract(start), 1.0 - fract(start), pos_dir) * inv;
	float entry = 0.0;
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
	bool in_receiver_shell = true;
#endif
	hit_face = -1;
	hit_t = 0.0;
	hit_denom = 0.0;
	hit_mat = uvec2(0u);
	hit_coverage = 0u;
#if !defined(ANGE_LDS_BRICKS) && defined(ANGE_PROBE_BRICK_FIRST)
	int cached_bword = -1;
	uint cached_bits = 0u;
#endif
	for (int i = 0; i < 160 && inside_voxels(cell); i++) {
#ifdef ANGE_LDS_BRICKS
		int brick = voxel_brick_index(cell);
		uint bbits = s_bricks[brick >> 5];
		if ((bbits & (1u << (brick & 31))) == 0u) {
			// Leap an empty 64x8x4 brick slab (all 32 bits 0) or empty 64x4x4 X-row (16-bit half 0).
			uint row_bits = (bbits >> (brick & 16)) & 0xFFFFu;
			ivec3 mask_lo = (bbits == 0u) ? ivec3(63, 7, 3) : ((row_bits == 0u) ? ivec3(63, 3, 3) : ivec3(3));
			ivec3 local = cell & mask_lo;
			ivec3 remaining = mix(local, mask_lo - local, pos_dir);
			vec3 far_planes = boundary + vec3(remaining) * inv;
			float end = min(far_planes.x, min(far_planes.y, far_planes.z));
			if (end >= max_t) {
				break;
			}
			ivec3 crossed = ivec3(clamp(floor((vec3(end) - boundary) * abs_dir) + 1.0, vec3(0.0), vec3(remaining)));
			crossed = mix(crossed, remaining + 1, lessThanEqual(far_planes, vec3(end)));
			cell += crossed * step_dir;
			boundary += vec3(crossed) * inv;
			entry = end;
			continue;
		}
		int idx = voxel_index(cell);
		uint coverage = voxels.words[idx];
		uint mask = voxel_faces(coverage);
#elif defined(ANGE_PROBE_BRICK_FIRST)
		int brick = voxel_brick_index(cell);
		int bword = brick >> 5;
		if (bword != cached_bword) {
			cached_bword = bword;
			cached_bits = voxels.words[VOXEL_BRICKS + bword];
		}
		bool empty_brick = (cached_bits & (1u << (brick & 31))) == 0u;
		if (empty_brick) {
			ivec3 local = cell & 3;
			ivec3 remaining = mix(local, 3 - local, pos_dir);
			vec3 far_planes = boundary + vec3(remaining) * inv;
			float end = min(far_planes.x, min(far_planes.y, far_planes.z));
			if (end >= max_t) {
				break;
			}
			ivec3 crossed = ivec3(clamp(floor((vec3(end) - boundary) * abs_dir) + 1.0, vec3(0.0), vec3(remaining)));
			crossed = mix(crossed, remaining + 1, lessThanEqual(far_planes, vec3(end)));
			cell += crossed * step_dir;
			boundary += vec3(crossed) * inv;
			entry = end;
			continue;
		}
		int idx = voxel_index(cell);
		uint coverage = voxels.words[idx];
		uint mask = voxel_faces(coverage);
#else
		uvec4 bw = voxel_params.bricks[cell.z >> 2];
		int blane = cell.y >> 3;
		uint bbits = (blane < 2) ? ((blane == 0) ? bw.x : bw.y) : ((blane == 2) ? bw.z : bw.w);
		if ((bbits & (1u << (((cell.y & 4) << 2) | (cell.x >> 2)))) == 0u) {
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
			in_receiver_shell = false;
#endif
			// Advance the same cell DDA to the first plane outside this empty brick, or
			// leap across an empty 64x8x4 brick slab (bbits == 0u) or empty 64x4x4 X-row (row_bits == 0u).
			uint row_bits = (bbits >> ((cell.y & 4) << 2)) & 0xFFFFu;
			ivec3 mask_lo = (bbits == 0u) ? ivec3(63, 7, 3) : ((row_bits == 0u) ? ivec3(63, 3, 3) : ivec3(3));
			ivec3 local = cell & mask_lo;
			ivec3 remaining = mix(local, mask_lo - local, pos_dir);
			vec3 far_planes = boundary + vec3(remaining) * inv;
			float end = min(far_planes.x, min(far_planes.y, far_planes.z));
			if (end >= max_t) {
				break;
			}
			ivec3 crossed = ivec3(clamp(floor((vec3(end) - boundary) * abs_dir) + 1.0, vec3(0.0), vec3(remaining)));
			crossed = mix(crossed, remaining + 1, lessThanEqual(far_planes, vec3(end)));
			cell += crossed * step_dir;
			boundary += vec3(crossed) * inv;
			entry = end;
			continue;
		}
		int idx = voxel_index(cell);
		uint coverage = voxels.words[idx];
		uint mask = voxel_faces(coverage);
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
		in_receiver_shell = in_receiver_shell && mask != 0u;
#endif
#endif
		float exit_t = min(boundary.x, min(boundary.y, boundary.z));
		if (mask != 0u) {
			float nearest = min(max_t, exit_t + 0.02);
			float min_t = max(entry - 0.02, 0.002);
			while (mask != 0u) {
				int f = findLSB(mask);
				mask &= mask - 1u;
				// Both words are written via atomicMax((depth << 24u) | low24), so their depth byte is identical.
				uint mat_x = voxels.words[VOXEL_SURFACES + 2 * (idx * 6 + f)];
				vec3 n_raw = decode_normal_raw(mat_x, f);
				float denom = dot(direction, n_raw);
				if (denom * denom > 1e-10 * dot(n_raw, n_raw)) {
					float t = dot(voxel_face_center(cell, f, mat_x) - start, n_raw) / denom;
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
					// The reconstructed receiver can extend into adjacent occupied
					// cells by one voxel diagonal. Skip only its outgoing crossings.
					// Once the ray crosses empty space, every backface blocks again.
					if (in_receiver_shell && denom > 0.0 && t < 1.732051) {
						continue;
					}
#endif
					if (t > min_t && t < nearest) {
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
						if ((coverage & voxel_quadrant_bit(f, start + t * direction - vec3(cell))) == 0u) {
							continue;
						}
#endif
						nearest = t;
						hit_face = f;
						hit_denom = denom;
						hit_mat.x = mat_x;
					}
				}
			}
			if (hit_face >= 0) {
				hit_mat.y = voxels.words[VOXEL_SURFACES + 2 * (idx * 6 + hit_face) + 1];
				hit_t = nearest;
				hit_coverage = coverage;
				return true;
			}
		}
		if (exit_t >= max_t) {
			break;
		}
		bvec3 advance = lessThanEqual(boundary, vec3(exit_t));
		cell += ivec3(advance) * step_dir;
		boundary += vec3(advance) * inv;
		entry = exit_t;
	}
	return false;
}

bool trace_voxels_ex(vec3 start, vec3 direction, float max_t, out ivec3 cell, out int hit_face, out float hit_t, out float hit_denom) {
	uvec2 hit_mat;
	uint hit_coverage;
	return trace_voxels_mat(start, direction, max_t, cell, hit_face, hit_t, hit_denom, hit_mat, hit_coverage);
}

bool trace_voxels(vec3 start, vec3 direction, float max_t, out ivec3 cell, out int hit_face, out float hit_t) {
	float hit_denom;
	return trace_voxels_ex(start, direction, max_t, cell, hit_face, hit_t, hit_denom);
}

bool trace_voxels(vec3 start, vec3 direction, float max_t, out ivec3 cell, out int hit_face) {
	float hit_t, hit_denom;
	return trace_voxels_ex(start, direction, max_t, cell, hit_face, hit_t, hit_denom);
}
#endif
