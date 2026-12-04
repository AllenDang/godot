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
} voxels;

const int VOXEL_BRICKS = VOXEL_COUNT;
const int VOXEL_PAYLOAD = VOXEL_BRICKS + VOXEL_COUNT / (64 * 32);
const int VOXEL_SURFACES = VOXEL_PAYLOAD + 6 * VOXEL_COUNT;

uvec2 voxel_surface(int slot) {
	int word = VOXEL_SURFACES + 2 * slot;
	return uvec2(voxels.words[word], voxels.words[word + 1]);
}

#if defined(MODE_VOXEL_CAPTURE) || defined(ANGE_SAMPLE_WORLD_REFLECTION)
layout(set = 1, binding = 41, std140) uniform VoxelParams {
#else
layout(set = 0, binding = 1, std140) uniform VoxelParams {
#endif
	vec4 origin_scale; // world lower corner, cells per metre
	vec4 sun_direction;
	vec4 sun_power; // rgb directional irradiance, w camera emission exposure
	uvec4 counts; // local light count, primary sun cull mask
} voxel_params;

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
	return all(greaterThanEqual(p, ivec3(0))) && all(lessThan(p, VOXEL_SIZE));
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
	int axis = face / 2;
	int quadrant = int(cell_position[(axis + 1) % 3] >= 0.5) + 2 * int(cell_position[(axis + 2) % 3] >= 0.5);
	return 1u << uint(6 * quadrant + face);
}

ivec3 voxel_face_texel(ivec3 cell, int face) {
	return cell + ivec3((face % 3) * VOXEL_SIZE.x, (face / 3) * VOXEL_SIZE.y, 0);
}

#ifndef MODE_VOXEL_CAPTURE
vec3 decode_normal(uint packed, int face) {
	vec3 n = vec3((face & 1) == 0 ? 1.0 : -1.0, (float((packed >> 16u) & 15u) - 7.0) / 7.0, (float((packed >> 20u) & 15u) - 7.0) / 7.0);
	n = normalize(n);
	return face < 2 ? n : (face < 4 ? n.zxy : n.yzx);
}

vec3 voxel_face_center(ivec3 cell, int face, uint emission_depth) {
	float depth = float(emission_depth >> 24u) / 255.0;
	float offset = ((face & 1) == 0 ? depth : 1.0 - depth) - 0.5;
	return vec3(cell) + 0.5 + (face < 2 ? vec3(offset, 0, 0) : (face < 4 ? vec3(0, offset, 0) : vec3(0, 0, offset)));
}

// March occupied cells conservatively; resolve the first actual plane within
// each cell. This keeps a lamp just below its housing from shadowing itself.
bool trace_voxels(vec3 start, vec3 direction, float max_t, out ivec3 cell, out int hit_face, out float hit_t) {
	cell = ivec3(floor(start));
	vec3 inv = 1.0 / max(abs(direction), vec3(1e-7));
	ivec3 step_dir = ivec3(sign(direction));
	vec3 boundary = mix(fract(start), 1.0 - fract(start), greaterThan(direction, vec3(0))) * inv;
	float entry = 0.0;
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
	bool in_receiver_shell = true;
#endif
	hit_face = -1;
	hit_t = 0.0;
	for (int i = 0; i < 160 && inside_voxels(cell); i++) {
		float exit_t = min(boundary.x, min(boundary.y, boundary.z));
		int idx = voxel_index(cell);
		uint coverage = voxels.words[idx];
		uint mask = voxel_faces(coverage);
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
		in_receiver_shell = in_receiver_shell && mask != 0u;
#endif
		if (mask == 0u) {
			int brick = voxel_brick_index(cell);
			if ((voxels.words[VOXEL_BRICKS + (brick >> 5)] & (1u << (brick & 31))) == 0u) {
				// Advance the same cell DDA to the first plane outside this empty brick.
				ivec3 local = cell & 3;
				ivec3 remaining = mix(local, 3 - local, greaterThan(step_dir, ivec3(0)));
				vec3 far_planes = boundary + vec3(remaining) * inv;
				float end = min(far_planes.x, min(far_planes.y, far_planes.z));
				if (end >= max_t) {
					break;
				}
				ivec3 crossed = ivec3(clamp(floor((vec3(end) - boundary) * abs(direction)) + 1.0, vec3(0), vec3(remaining)));
				crossed = mix(crossed, remaining + 1, lessThanEqual(far_planes, vec3(end)));
				cell += crossed * step_dir;
				boundary += vec3(crossed) * inv;
				entry = end;
				continue;
			}
		}
		float nearest = min(max_t, exit_t + 0.02);
		while (mask != 0u) {
			int f = findLSB(mask);
			mask &= mask - 1u;
			uvec2 mat = voxel_surface(idx * 6 + f);
			vec3 n = decode_normal(mat.x, f);
			float denom = dot(direction, n);
			if (abs(denom) > 1e-5) {
				float t = dot(voxel_face_center(cell, f, mat.y) - start, n) / denom;
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
				// The reconstructed receiver can extend into adjacent occupied
				// cells by one voxel diagonal. Skip only its outgoing crossings.
				// Once the ray crosses empty space, every backface blocks again.
				if (in_receiver_shell && denom > 0.0 && t < 1.732051) {
					continue;
				}
#endif
				if (t > max(entry - 0.02, 0.002) && t < nearest) {
#ifdef ANGE_SAMPLE_WORLD_REFLECTION
					if ((coverage & voxel_quadrant_bit(f, start + t * direction - vec3(cell))) == 0u) {
						continue;
					}
#endif
					nearest = t;
					hit_face = f;
				}
			}
		}
		if (hit_face >= 0) {
			hit_t = nearest;
			return true;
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

bool trace_voxels(vec3 start, vec3 direction, float max_t, out ivec3 cell, out int hit_face) {
	float hit_t;
	return trace_voxels(start, direction, max_t, cell, hit_face, hit_t);
}
#endif
