#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 64) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D spectrum;

// Airy fold caustic. Solve Ai''(x)=x Ai(x) about zero and use the
// oscillatory / evanescent asymptotes outside the first lobe.
float airy_power(float x) {
	if (abs(x) <= 1.7) {
		float x3 = x * x * x;
		float ai = 0.35502805 * (1.0 + x3 / 6.0 * (1.0 + x3 / 30.0 * (1.0 + x3 / 72.0 * (1.0 + x3 / 132.0)))) -
				0.25881940 * x * (1.0 + x3 / 12.0 * (1.0 + x3 / 42.0 * (1.0 + x3 / 90.0 * (1.0 + x3 / 156.0))));
		return ai * ai;
	}
	float r = sqrt(abs(x));
	float phase = (2.0 / 3.0) * abs(x) * r;
	if (x > 0.0) {
		return 0.0795775 * exp(-2.0 * phase) / r;
	}
	float wave = sin(phase + 0.785398 - 0.06944 / phase);
	// A spread of droplet sizes damps the higher supernumeraries.
	return 0.31831 / r * mix(0.5, wave * wave, exp(-0.0025 * phase * phase));
}

// Stationary deviation of a water sphere, one and two internal reflections.
// Wavelength in micrometres, angles measured from the antisolar direction.
vec2 caustic(float wavelength) {
	float q = 1.0 / (wavelength * wavelength);
	float n = 1.322 + q * (0.0032 + 0.00003 * q);
	vec2 order = vec2(2, 3);
	vec2 si = sqrt((order * order - n * n) / (order * order - 1.0));
	vec2 angle = degrees(2.0 * (order * asin(si / n) - asin(si)));
	return vec2(angle.x, 180.0 - angle.y);
}

void main() {
	int index = int(gl_GlobalInvocationID.x);
	float theta = 38.0 + float(index) * (18.0 / 255.0);
	vec2 violet = caustic(0.40), red = caustic(0.70);
	vec3 light = vec3(0), norm = vec3(0);
	for (int i = 0; i < 48; ++i) {
		float lambda = 0.4 + float(i) * (0.30 / 47.0);
		vec2 fraction = (caustic(lambda) - violet) / (red - violet);
		vec2 peaks = mix(vec2(40.6, 53.5), vec2(42.5, 50.5), fraction);
		vec2 width = vec2(0.145, 0.225) * pow(lambda / 0.55, 2.0 / 3.0);
		vec2 x = (theta - peaks) * vec2(1, -1) / width - 1.01879;
		vec3 k = (lambda - vec3(0.626, 0.538, 0.449)) / vec3(0.037, 0.030, 0.026);
		vec3 response = exp(-0.5 * k * k);
		light += response * (airy_power(x.x) + 0.42 * airy_power(x.y));
		norm += response;
	}
	float band = smoothstep(42.55, 43.25, theta) * (1.0 - smoothstep(49.6, 50.45, theta));
	imageStore(spectrum, ivec2(index, 0), vec4(3.8 * light / norm, 0.24 * band));
}
