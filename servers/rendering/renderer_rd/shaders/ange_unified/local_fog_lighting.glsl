#[compute]

#version 450
#VERSION_DEFINES

#include "../environment/local_fog_volume_inc.glsl"

layout(local_size_x = 64) in;
layout(set=0, binding=0, std430) restrict buffer FogVolumes { LocalFogVolumeGPU data[64]; } fog;
layout(set=0, binding=1) uniform sampler3D irradiance;
layout(set=0, binding=2) uniform sampler2D distant_sky;
layout(push_constant, std430) uniform Params {
	vec4 origin_inv_step[3];
	vec4 sun_count;
	vec4 ambient_probes;
} p;

vec3 incident(vec3 position) {
	if (p.ambient_probes.w > 0.0) {
		for (int cascade = 0; cascade < 3; ++cascade) {
			vec4 lattice = p.origin_inv_step[cascade];
			vec3 cell = (position - lattice.xyz) * lattice.w;
			if (all(greaterThanEqual(cell, vec3(0.5))) && all(lessThanEqual(cell, vec3(31.5,15.5,31.5)))) {
				cell.z += 32.0 * float(cascade);
				return textureLod(irradiance, cell / vec3(32,16,96), 0.0).rgb;
			}
		}
	}
	return p.ambient_probes.rgb + texelFetch(distant_sky, ivec2(0), 0).rgb;
}

void main() {
	uint i = gl_LocalInvocationID.x;
	if (i >= uint(p.sun_count.w)) return;
	LocalFogVolumeGPU v = fog.data[i];
	mat3 basis = inverse(transpose(mat3(v.row0.xyz, v.row1.xyz, v.row2.xyz)));
	vec3 center = basis * -vec3(v.row0.w,v.row1.w,v.row2.w);
	float offset = 0.5 * length(vec3(basis[0].y,basis[1].y,basis[2].y));
	vec3 dy = vec3(0,offset,0);
	vec3 sky = (incident(center) + incident(center+dy) + incident(center-dy)) / 3.0;
	vec3 albedo = lfv_unpack_rgb(v.packed.z);
	fog.data[i].packed.z = lfv_pack_rgb(albedo * (sky + p.sun_count.rgb * (1.0/3.14159265)));
}
