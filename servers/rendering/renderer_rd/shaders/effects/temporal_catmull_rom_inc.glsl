#ifdef HALF_INC_H
hvec4 sample_history_catmull_rom_5_rgba_h(highp vec2 uv) {
	highp vec2 sample_pos = uv * params.target_size;
	// Round-to-nearest texel center check avoids 1-ULP floor wraparound (f = 0.99999) on static cameras,
	// keeping 100% of static pixels on the coherent 1-tap path with zero wave64 divergence.
	highp vec2 nearest = round(sample_pos - 0.5) + 0.5;
	highp vec2 df = abs(sample_pos - nearest);
	if (df.x < 1e-3 && df.y < 1e-3) {
		hvec4 s = hvec4(textureLod(u_history, uv, 0.0));
		return hvec4(max(s.rgb, hvec3(0.0)), s.a);
	}
	highp vec2 tc1 = floor(sample_pos - 0.5) + 0.5;
	highp vec2 f = sample_pos - tc1;
	highp vec2 f2 = f * f;

	highp vec2 w0 = f * (-0.5 * f2 + f - 0.5);
	highp vec2 w2 = f * (-1.5 * f2 + 2.0 * f + 0.5);
	highp vec2 w3 = f2 * (0.5 * f - 0.5);
	highp vec2 w12 = 1.0 + f * (0.5 - 0.5 * f);

	highp vec2 tc0 = (tc1 - 1.0) * params.inv_target_size;
	highp vec2 tc3 = (tc1 + 2.0) * params.inv_target_size;
	highp vec2 tc12 = (tc1 + w2 / max(w12, vec2(1e-5))) * params.inv_target_size;

	half wc = half(w12.x * w12.y);
	half wl = half(w0.x * w12.y);
	half wr = half(w3.x * w12.y);
	half wt = half(w12.x * w0.y);
	half wb = half(w12.x * w3.y);
	half inv_w_sum = half(1.0 / max(w12.y + w12.x * (1.0 - w12.y), 1e-5));

	hvec4 sc = hvec4(textureLod(u_history, vec2(tc12.x, tc12.y), 0.0));
	hvec3 sl = hvec3(textureLod(u_history, vec2(tc0.x, tc12.y), 0.0).rgb);
	hvec3 sr = hvec3(textureLod(u_history, vec2(tc3.x, tc12.y), 0.0).rgb);
	hvec3 st = hvec3(textureLod(u_history, vec2(tc12.x, tc0.y), 0.0).rgb);
	hvec3 sb = hvec3(textureLod(u_history, vec2(tc12.x, tc3.y), 0.0).rgb);
	hvec3 accum = (sc.rgb * wc + sl * wl + sr * wr + st * wt + sb * wb) * inv_w_sum;
	// Anti-ringing clamp to the 5-tap convex hull eliminates negative-lobe dark halos on foliage & brick seams.
	hvec3 lo = min(sc.rgb, min(min(sl, sr), min(st, sb)));
	hvec3 hi = max(sc.rgb, max(max(sl, sr), max(st, sb)));
	return hvec4(clamp(accum, max(lo, hvec3(0.0)), hi), sc.a);
}
#endif

vec4 sample_history_catmull_rom_5_rgba(highp vec2 uv) {
#ifdef HALF_INC_H
	return vec4(sample_history_catmull_rom_5_rgba_h(uv));
#else
	highp vec2 sample_pos = uv * params.target_size;
	highp vec2 nearest = round(sample_pos - 0.5) + 0.5;
	highp vec2 df = abs(sample_pos - nearest);
	if (df.x < 1e-3 && df.y < 1e-3) {
		vec4 s = textureLod(u_history, uv, 0.0);
		return vec4(max(s.rgb, vec3(0.0)), s.a);
	}
	highp vec2 tc1 = floor(sample_pos - 0.5) + 0.5;
	highp vec2 f = sample_pos - tc1;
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
	float inv_w_sum = 1.0 / max(w12.y + w12.x * (1.0 - w12.y), 1e-5);

	vec4 sc = textureLod(u_history, vec2(tc12.x, tc12.y), 0.0);
	vec3 sl = textureLod(u_history, vec2(tc0.x, tc12.y), 0.0).rgb;
	vec3 sr = textureLod(u_history, vec2(tc3.x, tc12.y), 0.0).rgb;
	vec3 st = textureLod(u_history, vec2(tc12.x, tc0.y), 0.0).rgb;
	vec3 sb = textureLod(u_history, vec2(tc12.x, tc3.y), 0.0).rgb;
	vec3 accum = (sc.rgb * wc + sl * wl + sr * wr + st * wt + sb * wb) * inv_w_sum;
	vec3 lo = min(sc.rgb, min(min(sl, sr), min(st, sb)));
	vec3 hi = max(sc.rgb, max(max(sl, sr), max(st, sb)));
	return vec4(clamp(accum, max(lo, vec3(0.0)), hi), sc.a);
#endif
}

vec3 sample_history_catmull_rom_5(highp vec2 uv) {
	return sample_history_catmull_rom_5_rgba(uv).rgb;
}
