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
layout(set = 0, binding = 2, std140) uniform Unified {
	AngeUnifiedParams water;
};
layout(set = 0, binding = 3, std140) uniform Sun {
	DirectionalLightData sun;
};
layout(set = 0, binding = 4, rgba16f) writeonly uniform image2DArray shafts;
layout(push_constant, std430) uniform Camera {
	mat4 inv_projection;
	vec4 world_x, world_y, world_z;
	float time;
	int frame, steps, ortho;
}
pc;

float shaft_visibility(vec3 pos) {
	if (sun.shadow_opacity <= 0.0 || -pos.z >= sun.shadow_split_offsets.w) {
		return 1.0;
	}
	vec4 v = vec4(pos, 1.0);
	vec3 uvz;
	float z = -pos.z;
	if (z < sun.shadow_split_offsets.x) {
		uvz = (sun.shadow_matrix1 * v).xyz;
	} else if (z < sun.shadow_split_offsets.y) {
		uvz = (sun.shadow_matrix2 * v).xyz;
	} else if (z < sun.shadow_split_offsets.z) {
		uvz = (sun.shadow_matrix3 * v).xyz;
	} else {
		uvz = (sun.shadow_matrix4 * v).xyz;
	}
	// The atlas and comparison sampler use reversed Z, as in surface PSSM.
	float visible = textureLod(pssm, uvz, 0.0);
	float fade = smoothstep(-sun.fade_from, -sun.fade_to, z);
	return mix(1.0, visible, sun.shadow_opacity * (1.0 - fade));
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
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	float d = WAVE_WATER_DISTANCE(water.waterline, uv, pc.time, water.water_near_profile, water.water_profile_control.x);
	if (d >= 0.0) {
		for (int i = 0; i < 4; ++i) {
			imageStore(shafts, ivec3(p, i), vec4(0));
		}
		return;
	}
	vec4 near_p = pc.inv_projection * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
	vec3 start = near_p.xyz / near_p.w;
	vec3 view_ray = pc.ortho != 0 ? vec3(0, 0, -1) : normalize(start);
	mat3 rotation = transpose(mat3(pc.world_x.xyz, pc.world_y.xyz, pc.world_z.xyz));
	vec3 ray = rotation * view_ray;
	vec3 origin = (rotation * start) + vec3(pc.world_x.w, pc.world_y.w, pc.world_z.w);
	vec3 light = rotation * sun.direction;
	vec3 incident = refract(-light, vec3(0, 1, 0), 1.0 / 1.333);
	float path = ray.y > 0.0 ? min(-d / ray.y, 18.0) : 18.0;
	float g = 0.56;
	float hg = (1.0 - g * g) / pow(max(1.0 + g * g + 2.0 * g * dot(ray, incident), 0.08), 1.5);
	vec3 source = sun.color * sun.energy * vec3(.55, .88, .96) * max(light.y, 0.0) * (.004 + .0035 * hg) * water.water_ray_controls.x;
	float caustic_scale = water.water_caustic_params.x;
	vec3 water_ext = water.water_extinction.rgb;
	float phase = shaft_phase(p, size.x) + float(pc.frame) * (1.0 / 64.0);
	vec3 sum = vec3(0);
	int count = pc.steps / 4;
	for (int layer = 0; layer < 4; ++layer) {
		float a = float(layer) * .25;
		float b = a + .25;
		float stride = path * (b * b - a * a) / float(count);
		for (int i = 0; i < count; ++i) {
			// A triangle wave moves samples continuously at the 64-frame wrap.
			float jitter = 0.1 + 0.8 * abs(2.0 * fract(phase) - 1.0);
			phase += 0.61803399;
			float t = path * a * a + (float(i) + jitter) * stride;
			float shadow = shaft_visibility(start + view_ray * t);
			if (shadow > 0.0) {
				float column = max(0., -(d + ray.y * t)) / max(-incident.y, .1);
				vec2 entry = origin.xz + ray.xz * t - incident.xz * column;
				float focus = shaft_focus(entry * caustic_scale);
				sum += exp(-water_ext * (t + column)) *
						(stride * shadow * (0.40 + 0.45 * focus) * smoothstep(.14, 1.5, t));
			}
		}
		imageStore(shafts, ivec3(p, layer), vec4(source * sum, path));
	}
}
