#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;

layout(set = 0, binding = 0) uniform sampler2D depth_tex;
layout(set = 0, binding = 1, rg32f) uniform image2D af_state;
layout(set = 0, binding = 2, std430) buffer AFReadback {
	float focus_distance_m;
	float target_distance_m;
}
readback;

layout(push_constant, std430) uniform AFParams {
	vec2 roi_uv;
	float roi_radius_v;
	float near_z;
	float far_z;
	float min_distance;
	float max_distance;
	float speed;
	float hysteresis_m;
	float dt;
	float init_focus_m;
	uint flags; // bit 0: orthogonal, bit 1: snap_reset
	ivec2 eff_size;
	ivec2 pad;
}
params;

shared float s_depths[25];

void main() {
	uint lx = gl_LocalInvocationID.x;
	uint ly = gl_LocalInvocationID.y;
	uint tid = ly * 8u + lx;

	if (lx < 5u && ly < 5u) {
		uint k = ly * 5u + lx;
		vec2 u_off = vec2(float(lx) - 2.0, float(ly) - 2.0) * 0.5;
		ivec2 tex_size = (params.eff_size.x > 0 && params.eff_size.y > 0) ? params.eff_size : textureSize(depth_tex, 0);
		vec2 size = max(vec2(tex_size), vec2(1.0));
		float aspect = size.x / size.y;
		vec2 uv = clamp(params.roi_uv + vec2(u_off.x * params.roi_radius_v / aspect, u_off.y * params.roi_radius_v), vec2(0.0), vec2(1.0));
		ivec2 p = clamp(ivec2(uv * size), ivec2(0), tex_size - 1);
		float reversed_z = texelFetch(depth_tex, p, 0).r;
		if (reversed_z <= 1e-6) {
			s_depths[k] = 1e20;
		} else {
			float z = (params.flags & 1u) != 0u
					? mix(params.far_z, params.near_z, reversed_z)
					: params.near_z * params.far_z / mix(params.near_z, params.far_z, reversed_z);
			s_depths[k] = clamp(z, params.min_distance, params.max_distance);
		}
	}
	barrier();

	if (tid == 0u) {
		// Sort valid depths in-place within shared memory to avoid a 100-byte per-thread stack array.
		int count = 0;
		for (int i = 0; i < 25; ++i) {
			float d = s_depths[i];
			if (d < 1e19) {
				int j = count;
				while (j > 0 && s_depths[j - 1] > d) {
					s_depths[j] = s_depths[j - 1];
					--j;
				}
				s_depths[j] = d;
				++count;
			}
		}

		vec2 prev = imageLoad(af_state, ivec2(0, 0)).rg;
		bool reset = ((params.flags & 2u) != 0u) || (prev.g < 0.5) || !(prev.r > 0.0) || isnan(prev.r) || isinf(prev.r);
		float prev_focus = reset ? clamp(params.init_focus_m, params.min_distance, params.max_distance) : clamp(prev.r, params.min_distance, params.max_distance);
		float target = prev_focus;
		if (count > 0) {
			// 30th-percentile near-median rejects isolated 1px occluders while locking onto foreground subjects.
			int idx = clamp(int(floor(0.30 * float(count))), 0, count - 1);
			target = s_depths[idx];
			if (!reset && abs(target - prev_focus) < params.hysteresis_m) {
				target = prev_focus;
			}
		}
		float alpha = reset ? 1.0 : (1.0 - exp(-max(params.dt, 0.0) * max(params.speed, 0.01)));
		float next_focus = clamp(mix(prev_focus, target, alpha), params.min_distance, params.max_distance);
		imageStore(af_state, ivec2(0, 0), vec4(next_focus, 1.0, 0.0, 0.0));
		readback.focus_distance_m = next_focus;
		readback.target_distance_m = target;
	}
}
