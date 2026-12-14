vec3 lfv_point_source(uint tile, vec2 depth, vec3 pos, vec3 ray, float g) {
	uint slice = uint(clamp(floor(log2(max(0.05, -pos.z)) * depth.x + depth.y), 0.0, 63.0));
	uint first = zbin_grid.data[128u + 2u * slice], last = zbin_grid.data[129u + 2u * slice];
	vec3 lit = vec3(0.0);
	for (uint w = first / 32u; w <= min(last / 32u, 3u); ++w) {
		uint bits = zbin_grid.data[256u + tile * 4u + w];
		while (bits != 0u) {
			uint slot = w * 32u + uint(findLSB(bits));
			bits &= bits - 1u;
			if (slot < first || slot > last) continue;
			uint id = zbin_grid.data[slot], type = id >> 30u;
			if (type > 1u) continue;
			id &= 0x3fffffffu;
			LightData l;
			if (type == 1u) l = spot_lights.data[id];
			else l = omni_lights.data[id];
			vec3 delta = l.position - pos;
			float d = max(length(delta), 0.001);
			float r = d * l.inv_radius;
			if (r >= 1.0) continue;
			vec3 dir = delta / d;
			float att = pow(1.0 - r*r*r*r, 2.0) * pow(max(d, max(0.4, l.size)), -l.attenuation);
			if (type == 1u) {
				float cone = dot(-dir, l.direction);
				if (cone <= l.cone_angle) continue;
				att *= 1.0 - pow(max((1.0 - cone) / max(1.0 - l.cone_angle, 1e-5), 0.0001), l.cone_attenuation);
			}
			att *= local_shadow(l, type == 1u, pos);
			lit += l.color * (l.volumetric_fog_energy * att * fog_dual_hg(dot(ray, dir), g));
		}
	}
	return lit;
}
