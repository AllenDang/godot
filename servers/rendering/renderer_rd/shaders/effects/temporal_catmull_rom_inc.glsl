vec3 sample_history_catmull_rom_5(highp vec2 uv) {
	highp vec2 sample_pos = uv * params.target_size;
	highp vec2 tc1 = floor(sample_pos - 0.5) + 0.5;
	highp vec2 f = sample_pos - tc1;
	if (abs(f.x) < 1e-4 && abs(f.y) < 1e-4) {
		return max(textureLod(u_history, uv, 0.0).rgb, vec3(0.0));
	}
	if (abs(f.y) < 1e-4) {
		highp float fx = f.x;
		highp float fx2 = fx * fx;
		highp float w0x = fx * (-0.5 * fx2 + fx - 0.5);
		highp float w2x = fx * (-1.5 * fx2 + 2.0 * fx + 0.5);
		highp float w3x = fx2 * (0.5 * fx - 0.5);
		highp float w12x = 1.0 + fx * (0.5 - 0.5 * fx);
		highp float tc0x = (tc1.x - 1.0) * params.inv_target_size.x;
		highp float tc3x = (tc1.x + 2.0) * params.inv_target_size.x;
		highp float tc12x = (tc1.x + w2x / max(w12x, 1e-5)) * params.inv_target_size.x;
		vec3 s12 = textureLod(u_history, vec2(tc12x, uv.y), 0.0).rgb;
		vec3 s0 = textureLod(u_history, vec2(tc0x, uv.y), 0.0).rgb;
		vec3 s3 = textureLod(u_history, vec2(tc3x, uv.y), 0.0).rgb;
		vec3 accum = s12 * w12x + s0 * w0x + s3 * w3x;
		return clamp(accum, max(min(s12, min(s0, s3)), vec3(0.0)), max(s12, max(s0, s3)));
	}
	if (abs(f.x) < 1e-4) {
		highp float fy = f.y;
		highp float fy2 = fy * fy;
		highp float w0y = fy * (-0.5 * fy2 + fy - 0.5);
		highp float w2y = fy * (-1.5 * fy2 + 2.0 * fy + 0.5);
		highp float w3y = fy2 * (0.5 * fy - 0.5);
		highp float w12y = 1.0 + fy * (0.5 - 0.5 * fy);
		highp float tc0y = (tc1.y - 1.0) * params.inv_target_size.y;
		highp float tc3y = (tc1.y + 2.0) * params.inv_target_size.y;
		highp float tc12y = (tc1.y + w2y / max(w12y, 1e-5)) * params.inv_target_size.y;
		vec3 s12 = textureLod(u_history, vec2(uv.x, tc12y), 0.0).rgb;
		vec3 s0 = textureLod(u_history, vec2(uv.x, tc0y), 0.0).rgb;
		vec3 s3 = textureLod(u_history, vec2(uv.x, tc3y), 0.0).rgb;
		vec3 accum = s12 * w12y + s0 * w0y + s3 * w3y;
		return clamp(accum, max(min(s12, min(s0, s3)), vec3(0.0)), max(s12, max(s0, s3)));
	}
	highp vec2 f2 = f * f;

	highp vec2 w0 = f * (-0.5 * f2 + f - 0.5);
	highp vec2 w2 = f * (-1.5 * f2 + 2.0 * f + 0.5);
	highp vec2 w3 = f2 * (0.5 * f - 0.5);
	highp vec2 w12 = 1.0 + f * (0.5 - 0.5 * f);

	highp vec2 tc0 = (tc1 - 1.0) * params.inv_target_size;
	highp vec2 tc3 = (tc1 + 2.0) * params.inv_target_size;
	highp vec2 tc12 = (tc1 + w2 / max(w12, vec2(1e-5))) * params.inv_target_size;

	float wc = w12.x * w12.y;
	float wl = w0.x * w12.y;
	float wr = w3.x * w12.y;
	float wt = w12.x * w0.y;
	float wb = w12.x * w3.y;
	float w_sum = w12.y + w12.x * (1.0 - w12.y);

	vec3 sc = textureLod(u_history, vec2(tc12.x, tc12.y), 0.0).rgb;
	vec3 sl = textureLod(u_history, vec2(tc0.x, tc12.y), 0.0).rgb;
	vec3 sr = textureLod(u_history, vec2(tc3.x, tc12.y), 0.0).rgb;
	vec3 st = textureLod(u_history, vec2(tc12.x, tc0.y), 0.0).rgb;
	vec3 sb = textureLod(u_history, vec2(tc12.x, tc3.y), 0.0).rgb;
	vec3 accum = (sc * wc + sl * wl + sr * wr + st * wt + sb * wb) / max(w_sum, 1e-5);
	// Anti-ringing clamp to the 5-tap convex hull eliminates negative-lobe dark halos on foliage & brick seams.
	vec3 lo = min(sc, min(min(sl, sr), min(st, sb)));
	vec3 hi = max(sc, max(max(sl, sr), max(st, sb)));
	return clamp(accum, max(lo, vec3(0.0)), hi);
}
