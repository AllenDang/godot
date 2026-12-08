// LFV_TERRAIN samples the same height field as the atmospheric AP compute.
float lfv_density(vec3 local, vec3 world, bool box, bool terrain, vec2 medium,
		float softness, float base, vec4 rect, vec2 heights) {
	float edge = box ? 1.0-max(max(abs(local.x),abs(local.y)),abs(local.z)) : 1.0-dot(local,local);
	float profile = smoothstep(0.0,softness,edge);
	if (!box) profile *= edge*edge;
	vec2 uv = (world.xz-rect.xy)*rect.zw;
	if (terrain && rect.z > 0.0 && all(greaterThanEqual(uv,vec2(0))) && all(lessThanEqual(uv,vec2(1)))) {
		base = heights.x + LFV_TERRAIN(uv)*heights.y;
	}
	return medium.x * profile * exp(-medium.y*max(0.0,world.y-base));
}

vec3 lfv_point_source(uint tile, vec3 origin, vec3 ray, vec2 hit) {
	vec3 lit = vec3(0);
	for (uint w = 0u; w < 4u; ++w) {
		uint bits = zbin_grid.data[256u + tile*4u + w];
		while (bits != 0u) {
			uint slot = w*32u + uint(findLSB(bits));
			bits &= bits-1u;
			uint id = zbin_grid.data[slot];
			if ((id >> 30u) != 0u) continue;
			LightData light = omni_lights.data[id];
			vec3 delta = light.position - origin;
			float along = dot(delta,ray);
			float r2 = max(dot(delta,delta)-along*along,0.0);
			float radius = 1.0/max(light.inv_radius,1e-8);
			if (r2 >= radius*radius) continue;
			float extent = sqrt(radius*radius-r2);
			float a = max(hit.x-along,-extent), b = min(hit.y-along,extent);
			if (b <= a) continue;
			float r = sqrt(r2+max(0.01,light.size*light.size));
			float integral = (atan(b/r)-atan(a/r))/r;
			lit += light.color * (light.volumetric_fog_energy * integral / (hit.y-hit.x));
		}
	}
	return lit;
}

AirSegment eval_tile_local_fog_volumes(uvec2 pixel, uvec2 grid, vec4 depth_params, uint light_count,
		vec4 rect, vec2 heights, vec3 vertex, vec3 origin_view, mat4 inv_view) {
	uvec2 xy = min(pixel/16u,grid-1u);
	uint tile = xy.y*grid.x+xy.x;
	uint prefix_offset = 256u + grid.x*grid.y*4u;
	uint address = prefix_offset+64u+2u*tile;
	uvec2 mask = uvec2(zbin_grid.data[address],zbin_grid.data[address+1u]);
	if ((mask.x | mask.y) == 0u) return air_identity();
	uint slice = uint(clamp(floor(log2(max(0.05,-vertex.z))*depth_params.x+depth_params.y),0.0,63.0));
	uint prefix = zbin_grid.data[prefix_offset+slice];
	if (prefix < 32u) mask &= uvec2((1u<<prefix)-1u,0u);
	else if (prefix < 64u) mask.y &= (1u<<(prefix-32u))-1u;

	float dist = length(vertex-origin_view);
	vec3 view_ray = (vertex-origin_view)/max(dist,1e-10);
	vec3 ray = mat3(inv_view)*view_ray;
	vec4 origin = inv_view*vec4(origin_view,1.0);
	float tau = 0.0;
	vec3 weighted = vec3(0);
	for (uint w = 0u; w < 2u; ++w) {
		uint bits = mask[w];
		while (bits != 0u) {
			uint index = w*32u + uint(findLSB(bits));
			bits &= bits-1u;
			LocalFogVolumeGPU v = lfv.volumes[index];
			vec3 o = vec3(dot(v.row0,origin),dot(v.row1,origin),dot(v.row2,origin));
			vec3 d = vec3(dot(v.row0.xyz,ray),dot(v.row1.xyz,ray),dot(v.row2.xyz,ray));
			bool box = (v.packed.y & (1u<<24)) != 0u;
			vec2 hit = lfv_interval(o,d,dist,box);
			if (hit.y <= hit.x) continue;
			float span = hit.y-hit.x;
			vec2 t = hit.x+span*vec2(0.2113248654,0.7886751346);
			vec2 medium = unpackHalf2x16(v.packed.x);
			float softness = float((v.packed.y>>16u)&255u)/255.0;
			float base = unpackHalf2x16(v.packed.y).x;
			bool terrain = (v.packed.y & (1u<<25)) != 0u;
			float optical_depth = 0.5*span*(
					lfv_density(o+d*t.x,origin.xyz+ray*t.x,box,terrain,medium,softness,base,rect,heights) +
					lfv_density(o+d*t.y,origin.xyz+ray*t.y,box,terrain,medium,softness,base,rect,heights));
			vec3 source = lfv_unpack_rgb(v.packed.z);
			float local_weight = unpackHalf2x16(v.packed.w).y;
			if (light_count > 0u && local_weight > 0.0)
				source += local_weight*lfv_point_source(tile,origin_view,view_ray,hit);
			tau += optical_depth;
			weighted += optical_depth*source;
		}
	}
	float tr = exp(-tau);
	return AirSegment(weighted*((1.0-tr)/max(tau,1e-10)),vec3(tr));
}
