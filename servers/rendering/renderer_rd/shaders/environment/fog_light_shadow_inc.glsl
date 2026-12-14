float local_shadow(LightData l, bool spot, vec3 p) {
	if (l.shadow_opacity <= 0.0) {
		return 1.0;
	}
	vec4 local = l.shadow_matrix * vec4(p, 1);
	vec4 rect = l.atlas_rect;
	vec3 uvz;
	if (spot) {
		uvz = local.xyz / local.w;
	} else {
		float dist = length(local.xyz);
		vec3 n = local.xyz / max(dist, 1e-6);
		if (n.z >= 0.0) {
			rect.xy += l.direction.xy;
		}
		uvz = vec3(0.5 + 0.5 * n.xy / (1.0 + abs(n.z)), 1.0 - (dist - l.shadow_bias) * l.inv_radius);
	}
	vec2 uv = rect.xy + uvz.xy * rect.zw;
#ifdef VOLUME_PCF
	if (VOLUME_PCF) {
		// Keep taps inside this light's spot or dual-paraboloid face.
		vec2 texel = 1.0 / vec2(textureSize(local_shadows, 0));
		float visible = 0.0;
		for (int i = 0; i < 4; ++i) {
			vec2 tap = uv + (vec2(i & 1, i >> 1) - 0.5) * texel;
			tap = clamp(tap, rect.xy + 0.5 * texel, rect.xy + rect.zw - 0.5 * texel);
			visible += 0.25 * step(textureLod(local_shadows, tap, 0.0).r, uvz.z + 0.0001);
		}
		return mix(1.0, visible, l.shadow_opacity);
	}
#endif
	float depth = textureLod(local_shadows, uv, 0.0).r;
	return mix(1.0, step(depth, uvz.z + 0.0001), l.shadow_opacity);
}
