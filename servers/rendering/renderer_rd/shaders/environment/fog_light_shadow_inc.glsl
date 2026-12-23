// Direct SSBO field loads with explicit spot/omni branches avoid copying the 224-byte
// LightData struct or materializing a 16-float mat4 ternary temporary on mobile GPUs.
float local_shadow_at(uint id, bool spot, vec3 p, vec2 texel) {
	float opacity = spot ? LFV_SPOT_LIGHTS[id].shadow_opacity : LFV_OMNI_LIGHTS[id].shadow_opacity;
	if (opacity <= 0.0) {
		return 1.0;
	}
	vec4 rect;
	vec3 uvz;
	if (spot) {
		vec4 local = LFV_SPOT_LIGHTS[id].shadow_matrix * vec4(p, 1.0);
		rect = LFV_SPOT_LIGHTS[id].atlas_rect;
		uvz = local.xyz / local.w;
	} else {
		vec4 local = LFV_OMNI_LIGHTS[id].shadow_matrix * vec4(p, 1.0);
		rect = LFV_OMNI_LIGHTS[id].atlas_rect;
		float dist = length(local.xyz);
		vec3 n = local.xyz / max(dist, 1e-6);
		if (n.z >= 0.0) {
			rect.xy += LFV_OMNI_LIGHTS[id].direction.xy;
		}
		float bias = LFV_OMNI_LIGHTS[id].shadow_bias;
		float inv_r = LFV_OMNI_LIGHTS[id].inv_radius;
		uvz = vec3(0.5 + 0.5 * n.xy / (1.0 + abs(n.z)), 1.0 - (dist - bias) * inv_r);
	}
	vec2 uv = clamp(rect.xy + uvz.xy * rect.zw, rect.xy + 0.5 * texel, rect.xy + rect.zw - 0.5 * texel);
	float visible = textureLod(local_shadows, vec3(uv, uvz.z + 0.0001), 0.0);
	return mix(1.0, visible, opacity);
}
