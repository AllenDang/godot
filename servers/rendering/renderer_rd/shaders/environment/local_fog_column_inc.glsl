#include "local_fog_density_inc.glsl"

float volume_density(LocalFogVolumeGPU f, vec3 local, vec3 p, vec4 rect, vec2 heights) {
	bool box = (f.packed.y & (1u << 24)) != 0u;
	bool terrain = (f.packed.y & (1u << 25)) != 0u;
	return lfv_density(local, p, box, terrain, unpackHalf2x16(f.packed.x), float((f.packed.y >> 16) & 255u) / 255.0,
			unpackHalf2x16(f.packed.y).x, rect, heights);
}
vec3 local_point(LocalFogVolumeGPU f, vec4 point) {
	return vec3(dot(f.row0, point), dot(f.row1, point), dot(f.row2, point));
}
float volume_column_tau(LocalFogVolumeGPU volume, vec3 origin, vec3 ray, float distance_m, vec4 rect, vec2 heights) {
	vec3 local = local_point(volume, vec4(origin, 1)), dir = local_point(volume, vec4(ray, 0));
	vec2 hit = lfv_interval(local, dir, distance_m, (volume.packed.y & (1u << 24)) != 0u);
	if (hit.y <= hit.x) {
		return 0.0;
	}
	vec2 t = mix(hit.xx, hit.yy, vec2(0.2113248654, 0.7886751346));
	return (hit.y - hit.x) * 0.5 * (volume_density(volume, local + dir * t.x, origin + ray * t.x, rect, heights) + volume_density(volume, local + dir * t.y, origin + ray * t.y, rect, heights));
}
