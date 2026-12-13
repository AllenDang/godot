#include "local_fog_density_inc.glsl"

// The emission-only G-buffer path needs no extra textures or light buffers.
#ifndef LFV_TRANSMITTANCE_ONLY
#include "local_fog_column_inc.glsl"
AirSegment eval_tile_local_fog_volumes(const uvec2 pixel, const uvec2 grid, const vec4 depth_params, const uint light_count,
		const bool has_sun, const vec4 cloud, const vec4 cloud_origin,
#else
float eval_tile_local_fog_transmittance(const uvec2 pixel, const uvec2 grid, const vec4 depth_params,
#endif
		const vec4 rect, const vec4 heights, const vec3 vertex, const vec3 origin_view, const mat4 inv_view) {
	uvec2 xy = min(pixel/16u,grid-1u);
	uint tile = xy.y*grid.x+xy.x;
	uint prefix_offset = 256u + grid.x*grid.y*4u;
	uint address = prefix_offset+64u+2u*tile;
	uvec2 mask = uvec2(zbin_grid.data[address],zbin_grid.data[address+1u]);
	if ((mask.x | mask.y) == 0u) {
#ifdef LFV_TRANSMITTANCE_ONLY
		return 1.0;
#else
		return air_identity();
#endif
	}
	uint slice = uint(clamp(floor(log2(max(0.05,-vertex.z))*depth_params.x+depth_params.y),0.0,63.0));
	uint prefix = zbin_grid.data[prefix_offset+slice];
	if (prefix < 32u) mask &= uvec2((1u<<prefix)-1u,0u);
	else if (prefix < 64u) mask.y &= (1u<<(prefix-32u))-1u;

	float dist = length(vertex-origin_view);
	vec3 view_ray = (vertex-origin_view)/max(dist,1e-10);
	vec3 ray = mat3(inv_view)*view_ray;
	vec4 origin = inv_view*vec4(origin_view,1.0);
#ifdef LFV_TRANSMITTANCE_ONLY
	float tau = 0.0;
#else
	int steps = int(heights.z);
	float jitter = fract(52.9829189 * fract(dot(vec2(pixel), vec2(0.06711056, 0.00583715))));
	vec3 radiance = vec3(0.0);
	float tr = 1.0;
	vec3 sun_dir = has_sun ? mat3(inv_view) * LFV_SUN.direction : vec3(0.0);
#endif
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
			vec2 medium = unpackHalf2x16(v.packed.x);
			float softness = float((v.packed.y>>16u)&255u)/255.0;
			float base = unpackHalf2x16(v.packed.y).x;
			bool terrain = (v.packed.y & (1u<<25)) != 0u;
#ifdef LFV_TRANSMITTANCE_ONLY
			vec2 t = hit.x + span * vec2(0.2113248654, 0.7886751346);
			tau += 0.5 * span * (
					lfv_density(o+d*t.x,origin.xyz+ray*t.x,box,terrain,medium,softness,base,rect,heights.xy) +
					lfv_density(o+d*t.y,origin.xyz+ray*t.y,box,terrain,medium,softness,base,rect,heights.xy));
#else
			vec3 ambient = lfv_unpack_rgb(v.packed.z);
			vec3 albedo = lfv_unpack_rgb(v.packed.w);
			float g = v.noise_phase.w;
			// The second scattering order broadens the lobe in optically
			// thick media. Both orders receive the same CSM and cloud visibility.
			float mu = dot(ray, sun_dir);
			float scatter = fog_dual_hg(mu, g);
			scatter += 0.68 * (1.0 - exp(-0.5 * span * medium.x)) * fog_dual_hg(mu, g*g);
			vec3 sun = has_sun ? LFV_SUN.color * (LFV_SUN.energy * scatter) : vec3(0.0);
			float ds = span / float(steps);
#ifdef TILE_VOLUMETRIC_FOG
			[[dont_unroll]]
#endif
			for (int i = 0; i < steps; ++i) {
				float phase = fract(jitter + float(i) * 0.618034);
				float t = hit.x + (float(i) + mix(0.42, 0.58, phase)) * ds;
				vec3 world = origin.xyz + ray * t;
				vec3 pos = origin_view + view_ray * t;
				float sigma = lfv_density(o+d*t,world,box,terrain,medium,softness,base,rect,heights.xy);
				sigma *= lfv_turbulence(world, v.noise_phase.xyz, heights.w);
				float step_tr = exp(-sigma * ds);
				vec3 direct = vec3(0.0);
				if (has_sun) {
					// Average opposite halves of a High cell along the ray so a
					// narrow blocker cannot flicker between adjacent strata.
					float visibility;
					if (steps == 6) {
						vec3 offset = view_ray * (0.24 * ds);
						visibility = 0.5 * (lfv_sun_visibility(pos - offset) + lfv_sun_visibility(pos + offset));
					} else {
						visibility = lfv_sun_visibility(pos);
					}
					visibility *= unified_plate_transmittance(world, sun_dir, cloud, cloud_origin);
					direct = sun * visibility;
				}
				if (light_count > 0u) direct += lfv_point_source(tile, depth_params.xy, pos, view_ray, g);
				radiance += tr * (1.0 - step_tr) * (ambient + albedo * direct);
				tr *= step_tr;
			}
#endif
		}
	}
#ifdef LFV_TRANSMITTANCE_ONLY
	return exp(-tau);
#else
	return AirSegment(radiance, vec3(tr));
#endif
}
