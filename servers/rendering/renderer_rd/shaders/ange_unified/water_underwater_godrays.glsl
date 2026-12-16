#[compute]
#version 450
#VERSION_DEFINES
#include "../light_data_inc.glsl"
#include "unified_params_inc.glsl"
#define WATER_RAY_COMPUTE
#include "../environment/water_view_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2DShadow pssm;
layout(set = 0, binding = 1) uniform sampler2D water_caustics_map;
layout(set = 0, binding = 2, std140) uniform Unified { AngeUnifiedParams water; };
layout(set = 0, binding = 3, std140) uniform Sun { DirectionalLightData sun; };
layout(set = 0, binding = 4, rgba16f) writeonly uniform image2DArray shafts;
layout(push_constant, std430) uniform Camera {
	mat4 inv_projection;
	vec4 world_x, world_y, world_z;
	float time;
	int frame, steps, ortho;
} pc;

// Hoist only the UV projection. Reassociating the depth as z0 + dz*t can
// flip the reversed-Z comparison at an occluder, even at full precision.
vec4 shaft_uv_ray(mat4 m, vec3 start, vec3 view_ray) {
	return vec4((m * vec4(start, 1.0)).xy, (mat3(m) * view_ray).xy);
}

// A per-ray PCG permutation avoids an affine screen-space lattice. Rotate
// the strata independently of time so a frozen frame still covers each bin.
float shaft_phase(ivec2 pixel, int width) {
	uint state = uint(pixel.y * width + pixel.x) * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return float(((word >> 22u) ^ word) >> 8u) * (1.0 / 16777216.0);
}

// A wider footprint for scattered light only. Keep the sharp receiver map.
// water_caustics_map already has hardware-filtered mipmaps via water_repeat_sampler,
// so a single mip-1 tap matches the 4-tap +-0.8-texel blur at 1/4 the texture bandwidth.
float shaft_focus(vec2 uv) {
	float mean = textureLod(water_caustics_map, uv, 1.0).r;
	return mean / (1.0 + 0.25 * mean);
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(shafts).xy;
	if (any(greaterThanEqual(p, size))) return;
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	float d = wave_water_distance(water.waterline, uv, pc.time, water.water_near_profile, water.water_profile_control.x);
	if (d >= 0.0) {
		for (int i = 0; i < 4; ++i) imageStore(shafts, ivec3(p, i), vec4(0));
		return;
	}
	vec4 near_p = pc.inv_projection * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
	vec3 start = near_p.xyz / near_p.w;
	vec3 view_ray = pc.ortho != 0 ? vec3(0,0,-1) : normalize(start);
	mat3 rotation = transpose(mat3(pc.world_x.xyz, pc.world_y.xyz, pc.world_z.xyz));
	vec3 ray = rotation * view_ray;
	vec3 origin = (rotation * start) + vec3(pc.world_x.w, pc.world_y.w, pc.world_z.w);
	vec3 light = rotation * sun.direction;
	vec3 incident = refract(-light, vec3(0,1,0), 1.0 / 1.333);
	float path = ray.y > 0.0 ? min(-d / ray.y, 18.0) : 18.0;
	float g = 0.56;
	float hg = (1.0 - g*g) / pow(max(1.0 + g*g + 2.0*g*dot(ray,incident), 0.08), 1.5);
	vec3 source = sun.color * sun.energy * vec3(.55,.88,.96) * max(light.y,0.0)
			* (.004 + .0035*hg) * water.water_ray_controls.x;
	float caustic_scale = water.water_caustic_params.x;
	float inv_neg_inc_y = 1.0 / max(-incident.y, 0.1);
	vec2 incident_xz = incident.xz * inv_neg_inc_y;
	vec2 entry_o = (origin.xz + incident_xz * d) * caustic_scale;
	vec2 entry_d = (ray.xz + incident_xz * ray.y) * caustic_scale;
	vec3 neg_ext_log2 = -1.44269504089 * water.water_extinction.rgb;
	float z_o = -start.z;
	float z_d = -view_ray.z;
	float z_end = z_o + z_d * path;
	vec4 splits = sun.shadow_split_offsets;
	bool shadowed = sun.shadow_opacity > 0.0 && z_o < splits.w;
	vec4 uv0, uv1, uv2, uv3;
	if (shadowed) {
		if (z_o < splits.x) uv0 = shaft_uv_ray(sun.shadow_matrix1, start, view_ray);
		if (z_o < splits.y && z_end >= splits.x) uv1 = shaft_uv_ray(sun.shadow_matrix2, start, view_ray);
		if (z_o < splits.z && z_end >= splits.y) uv2 = shaft_uv_ray(sun.shadow_matrix3, start, view_ray);
		if (z_end >= splits.z) uv3 = shaft_uv_ray(sun.shadow_matrix4, start, view_ray);
	}
	float phase = shaft_phase(p, size.x) + float(pc.frame) * (1.0 / 64.0);
	// Keep the HDR source and accumulation in FP32 until each integral is stored.
	vec3 sum = vec3(0);
	int count = pc.steps / 4;
	for (int layer = 0; layer < 4; ++layer) {
		float a = float(layer) * .25;
		float b = a + .25;
		float stride = path * (b*b - a*a) / float(count);
		for (int i = 0; i < count; ++i) {
			// A triangle wave moves samples continuously at the 64-frame wrap.
			float jitter = 0.1 + 0.8 * abs(2.0 * fract(phase) - 1.0);
			phase += 0.61803399;
			float t = path * a*a + (float(i)+jitter)*stride;
			float shadow = 1.0;
			float z = z_o + z_d * t;
			if (shadowed && z < splits.w) {
				vec4 v = vec4(start + view_ray * t, 1.0);
				vec4 uv_ray;
				float depth;
				if (z < splits.x) {
					uv_ray = uv0;
					depth = (sun.shadow_matrix1 * v).z;
				} else if (z < splits.y) {
					uv_ray = uv1;
					depth = (sun.shadow_matrix2 * v).z;
				} else if (z < splits.z) {
					uv_ray = uv2;
					depth = (sun.shadow_matrix3 * v).z;
				} else {
					uv_ray = uv3;
					depth = (sun.shadow_matrix4 * v).z;
				}
				vec3 uvz = vec3(uv_ray.xy + uv_ray.zw * t, depth);
				float visible = textureLod(pssm, uvz, 0.0);
				float fade = smoothstep(-sun.fade_from, -sun.fade_to, z);
				shadow = mix(1.0, visible, sun.shadow_opacity * (1.0 - fade));
			}
			if (shadow > 0.0) {
				float height = d + ray.y * t;
				float column = max(0.0, -height) * inv_neg_inc_y;
				vec2 entry_uv = height < 0.0 ? entry_o + entry_d * t : (origin.xz + ray.xz * t) * caustic_scale;
				float focus = shaft_focus(entry_uv);
				sum += exp2(neg_ext_log2 * (t + column)) *
						(stride * shadow * (0.40 + 0.45 * focus) * smoothstep(.14,1.5,t));
			}
		}
		imageStore(shafts, ivec3(p,layer), vec4(source*sum, path));
	}
}
