float interleaved_gradient_noise(vec2 pixel) {
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

float animated_ign_tpdf(vec2 pixel, uint frame_index) {
	vec2 p = floor(pixel) + float(frame_index & 63u) * 5.588238;
	float n1 = interleaved_gradient_noise(p);
	float n2 = interleaved_gradient_noise(vec2(-p.y, p.x) + vec2(23.0, 41.0));
	return n1 + n2 - 1.0;
}
