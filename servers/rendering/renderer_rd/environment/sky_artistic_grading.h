#pragma once

inline constexpr const char *SKY_ARTISTIC_GRADING_GLSL = R"GLSL(
layout(std140,set=0,binding=ART_BINDING) uniform SkyGrade { vec4 zenith; vec4 horizon; vec4 azimuth; } art;
vec3 sky_art_multiplier(vec3 v, vec3 sun) {
	float z = smoothstep(0.05, 0.65, v.y);
	float h = pow(1.0 - clamp(abs(v.y), 0.0, 1.0), art.horizon.w);
	float a = clamp(dot(v.xz, sun.xz) / max(length(v.xz) * length(sun.xz), 0.0001), 0.0, 1.0);
	return mix(vec3(1.0), art.zenith.xyz, z) * mix(vec3(1.0), art.horizon.xyz, h) *
			(vec3(1.0) + (art.azimuth.xyz - 1.0) * h * a*a*a);
}
)GLSL";
