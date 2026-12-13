#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(set=0, binding=0, std140) uniform Look {
	vec4 tonemapper_params;
	vec4 lift, gamma, gain, shadows, midtones, highlights;
	vec4 bcs; // brightness, contrast, saturation, external LUT strength
	vec3 lms_scale;
	float output_max_value;
	vec4 cdl_slope, cdl_offset, cdl_power;
} params;
layout(set=0, binding=1) uniform sampler3D external_lut;
layout(set=0, binding=2, std430) buffer Accumulation { vec4 total[]; };
#ifdef PACKED_BUFFER
layout(set=0, binding=3, std430) writeonly buffer Output { uint packed_color[]; };
#elif defined(HDR_LUT)
layout(rgba16f,set=0,binding=3) uniform writeonly image3D destination;
#else
layout(rgb10_a2,set=0,binding=3) uniform writeonly image3D destination;
#endif
layout(push_constant,std430) uniform Command {
	uint mode, first, last, scene_grading;
	float weight;
	uint color_space;
	float aces_reference_scale;
	uint identity;
	uint lut_size, agx_look;
} cmd;
#include "../display_color_inc.glsl"

#include "tonemap_curves_inc.glsl"
#include "aces2_output_inc.glsl"
#include "gt7_inc.glsl"

vec3 pbr_neutral(vec3 c) {
	float v = min(c.r, min(c.g, c.b));
	c -= v < 0.08 ? v - 6.25*v*v : 0.04;
	float p = max(c.r, max(c.g, c.b));
	if (p < 0.76) return c;
	float peak = 1.0 - 0.0576 / (p - 0.52);
	return mix(vec3(peak), c * (peak/p), 1.0 / (1.0 + 0.15*(p-peak)));
}

vec3 apply_agx_look(vec3 c, uint look) {
	if (look == 0u) return c;
	vec3 base = max(c, vec3(0.0));
	float peak = max(1.0, max(base.r, max(base.g, base.b)));
	vec3 s = linear_to_srgb(clamp(base / peak, 0.0, 1.0));
	const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
	if (look == 1u) {
		s = pow(s, vec3(1.35));
		s = max(mix(vec3(dot(s, luma)), s, 1.40), vec3(0.0));
	} else if (look == 2u) {
		s = pow(s, vec3(1.12));
		float lum = dot(s, luma);
		s *= mix(vec3(0.90, 0.99, 1.08), vec3(1.09, 1.01, 0.87), smoothstep(0.15, 0.85, lum));
		s = max(mix(vec3(dot(s, luma)), s, 1.18), vec3(0.0));
	}
	return srgb_to_linear(clamp(s, 0.0, 1.0)) * peak;
}

vec3 transform(vec3 c) {
	const vec3 luma = vec3(.2126,.7152,.0722);
	if (cmd.scene_grading != 0u) {
		// Bradford XYZ cone responses composed with Rec.709 -> XYZ.
		const mat3 rgb_lms = mat3(.422725,.055699,.021383, .491346,.961535,.087642, .027358,.023183,.980509);
		if (any(notEqual(params.lms_scale, vec3(1.0)))) c = inverse(rgb_lms) * (params.lms_scale * (rgb_lms*c));
		if (any(notEqual(params.cdl_slope.rgb, vec3(1.0))) ||
				any(notEqual(params.cdl_offset.rgb, vec3(0.0))) ||
				any(notEqual(params.cdl_power.rgb, vec3(1.0)))) {
			c = pow(max(c * params.cdl_slope.rgb + params.cdl_offset.rgb, vec3(0.0)), max(params.cdl_power.rgb, vec3(1e-4)));
		}
		c = pow(max(c + params.lift.rgb, vec3(0)), 1.0 / params.gamma.rgb) * params.gain.rgb;
		c = .18 + (c - .18) * params.bcs.y;
		c = max(mix(vec3(dot(c,luma)), c, params.bcs.z) * params.bcs.x, vec3(0));
		float ev = log2(max(dot(c,luma), 1e-12) / .18);
		float s = 1.0 - smoothstep(-2.0,0.0,ev), h = smoothstep(0.0,2.0,ev);
		c *= s*params.shadows.rgb + (1.0-s-h)*params.midtones.rgb + h*params.highlights.rgb;
	}
	switch(cmd.mode) {
		case 1u: c = tonemap_reinhard(c); break;
		case 2u: c = tonemap_filmic(c); break;
		case 3u: c = tonemap_aces(c); break;
		case 4u: c = apply_agx_look(tonemap_agx(c), cmd.agx_look); break;
		case 5u: c = gt7(c,params.output_max_value); break;
		case 6u: c = aces2_output(vec4(c,1)).rgb; break;
		case 7u: c = pbr_neutral(c); break;
	}
	if (cmd.scene_grading == 0u && any(notEqual(params.bcs.xyz, vec3(1)))) {
		vec3 encoded = linear_to_srgb(max(vec3(0), c * params.bcs.x));
		encoded = .5 + (encoded-.5)*params.bcs.y;
		c = srgb_to_linear(mix(vec3(dot(encoded,vec3(1.0/3.0))),encoded,params.bcs.z));
	}
	if (params.bcs.w > 0.0) {
		float scale = max(1.0,max(c.r,max(c.g,c.b)));
		vec3 encoded = linear_to_srgb(clamp(c/scale,0.0,1.0));
		float n = float(textureSize(external_lut,0).x);
		vec3 styled = textureLod(external_lut, (encoded*(n-1.0)+.5)/n,0.0).rgb;
		c += scale * (srgb_to_linear(mix(encoded,styled,params.bcs.w)) - srgb_to_linear(encoded));
	}
	return c;
}

void main() {
	ivec3 cell = ivec3(gl_GlobalInvocationID.xyz);
	uint index = gl_GlobalInvocationID.x + cmd.lut_size * (gl_GlobalInvocationID.y + cmd.lut_size * gl_GlobalInvocationID.z);
	float inv_max = 1.0 / float(cmd.lut_size - 1u);
	vec3 x = (exp2(vec3(cell) * (log2(4194305.0) * inv_max)) - 1.0)/4096.0;
	vec3 sum = cmd.weight * transform(x);
	// Preserve the exact unbounded Linear transform between quantized log-lattice
	// nodes. Alpha marks cells that require the interpolated, graded RGB result.
	float graded = cmd.identity == 0u && cmd.weight > 0.0 ? 1.0 : 0.0;
	if (cmd.first == 0u) {
		vec4 previous = total[index];
		sum += previous.rgb;
		graded = max(graded, previous.a);
	}
	if (cmd.last == 0u) {
		total[index] = vec4(sum, graded);
		return;
	}
	sum = display_primaries(sum, cmd.color_space);
#ifndef HDR_LUT
	sum = linear_to_srgb(clamp(sum, 0.0, 1.0));
#endif
#ifdef PACKED_BUFFER
	uvec3 rgb = uvec3(round(clamp(sum,0.0,1.0)*1023.0));
	packed_color[cell.x + 64*(cell.y + 32*cell.z)] = rgb.r | (rgb.g<<10) | (rgb.b<<20) | (uint(graded * 3.0)<<30);
#else
	imageStore(destination, cell, vec4(sum, graded));
#endif
}
