// Evaluate a single packed local light directly from SSBO (overflow fallback when tile has >16 lights).
vec3 lfv_eval_light(uint packed_id, vec3 pos, vec3 ray, float g, vec2 texel) {
	uint type = packed_id >> 30u;
	uint id = packed_id & 0x3fffffffu;
	bool spot = (type == 1u);
	vec3 lpos = spot ? spot_lights.data[id].position : omni_lights.data[id].position;
	float linv_r = spot ? spot_lights.data[id].inv_radius : omni_lights.data[id].inv_radius;
	vec3 delta = lpos - pos;
	float d2 = dot(delta, delta);
	float r2 = d2 * linv_r * linv_r;
	if (r2 >= 1.0) {
		return vec3(0.0);
	}
	float d = max(sqrt(d2), 0.001);
	vec3 dir = delta / d;
	float lsize = spot ? spot_lights.data[id].size : omni_lights.data[id].size;
	float latt = spot ? spot_lights.data[id].attenuation : omni_lights.data[id].attenuation;
	float fade = 1.0 - r2 * r2;
	float att = (fade * fade) * pow(max(d, max(0.4, lsize)), -latt);
	if (spot) {
		float cone = dot(-dir, spot_lights.data[id].direction);
		float ca = spot_lights.data[id].cone_angle;
		if (cone <= ca) {
			return vec3(0.0);
		}
		att *= 1.0 - pow(max((1.0 - cone) / max(1.0 - ca, 1e-5), 0.0001), spot_lights.data[id].cone_attenuation);
	}
	float vol_e = spot ? spot_lights.data[id].volumetric_fog_energy : omni_lights.data[id].volumetric_fog_energy;
	if (vol_e <= 0.0) {
		return vec3(0.0);
	}
	att *= local_shadow_at(id, spot, pos, texel);
	vec3 col = spot ? spot_lights.data[id].color : omni_lights.data[id].color;
	return col * (vol_e * att * fog_dual_hg(dot(ray, dir), g));
}
