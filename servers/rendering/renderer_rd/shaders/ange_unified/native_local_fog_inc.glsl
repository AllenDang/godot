#define LFV_TERRAIN(uv) textureLod(sampler2D(local_fog_terrain,DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP),uv,0.0).r
#include "../environment/tile_local_fog_inc.glsl"
#undef LFV_TERRAIN

AirSegment native_local_fog(vec3 vertex) {
	vec3 origin = scene_data.height_fog_view.x > 0.0 ? vec3(vertex.xy,0.0) : vec3(0);
#ifdef USE_MULTIVIEW
	origin += scene_data.eye_offset[ViewIndex].xyz;
#endif
	mat4 inv_view = transpose(mat4(scene_data.inv_view_matrix[0],scene_data.inv_view_matrix[1],
			scene_data.inv_view_matrix[2],vec4(0,0,0,1)));
	return eval_tile_local_fog_volumes(uvec2(gl_FragCoord.xy),ange_unified.capsule_and_zbin_counts.yz,
			ange_unified.zbin_depth_params,ange_unified.capsule_and_zbin_counts.w,ange_unified.fog_terrain_rect,
			ange_unified.fog_terrain_heights.xy,vertex,origin,inv_view);
}
