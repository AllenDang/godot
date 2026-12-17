#define M_PI 3.14159265359
#define MAX_VIEWS 2

#include "../decal_data_inc.glsl"
#include "../oct_inc.glsl"
#include "../scene_data_inc.glsl"

#if !defined(MODE_RENDER_DEPTH) || defined(MODE_RENDER_MATERIAL) || defined(MODE_RSM)
#define ANGE_SHADE_NORMALS_ACTIVE
#endif

#if defined(ANGE_SHADE_NORMALS_ACTIVE) || defined(TANGENT_USED) || defined(MODE_VOXEL_CAPTURE)
#ifndef NORMAL_USED
#define NORMAL_USED
#endif
#endif

#if defined(TANGENT_USED) || (defined(ANGE_SHADE_NORMALS_ACTIVE) && (defined(NORMAL_MAP_USED) || defined(BENT_NORMAL_MAP_USED) || defined(LIGHT_ANISOTROPY_USED)))
#define ANGE_TANGENT_FRAME_ACTIVE
#endif

#define USING_MOBILE_RENDERER

#ifndef ANGE_TILE_LIGHTING_PASS
layout(push_constant, std430) uniform DrawCall {
	uint uv_offset_or_receiver_slot;
	uint instance_index;
	uint multimesh_motion_vectors_current_offset;
	uint multimesh_motion_vectors_previous_offset;
#ifdef UBERSHADER
	uint sc_packed_0;
	uint sc_packed_1;
	float sc_packed_2;
	uint uc_packed_0;
#endif
}
draw_call;
#endif

/* Specialization Constants */

#if defined(UBERSHADER) && !defined(ANGE_TILE_LIGHTING_PASS)

#define POLYGON_CULL_DISABLED 0
#define POLYGON_CULL_FRONT 1
#define POLYGON_CULL_BACK 2

uint sc_packed_0() {
	return draw_call.sc_packed_0;
}

uint sc_packed_1() {
	return draw_call.sc_packed_1;
}

float sc_packed_2() {
	return draw_call.sc_packed_2;
}

uint uc_cull_mode() {
	return (draw_call.uc_packed_0 >> 0) & 3U;
}

#else

layout(constant_id = 0) const uint pso_sc_packed_0 = 0;
layout(constant_id = 1) const uint pso_sc_packed_1 = 0;
layout(constant_id = 2) const float pso_sc_packed_2 = 1.0;

uint sc_packed_0() {
	return pso_sc_packed_0;
}

uint sc_packed_1() {
	return pso_sc_packed_1;
}

float sc_packed_2() {
	return pso_sc_packed_2;
}

#endif

bool sc_tile_area_shadows() {
	return ((sc_packed_0() >> 19) & 1U) != 0;
}

#ifndef ANGE_TILE_LIGHTING_PASS
// Reuses bit 19 in forward PASS_MODE_COLOR (where tile_area_shadows is unused) to
// dead-code-eliminate directional PSSM/PCSS shadow evaluation on instances beyond fade_to.
// Compile-time false in ANGE_FORWARD_WORLD_REFLECTIONS (only bound inside the near voxel box)
// so the heavy reflection shader pays zero extra SPIR-V/link budget on Adreno qglc.
bool sc_skip_directional_shadows() {
#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) || defined(UBERSHADER)
	return false;
#else
	return ((sc_packed_0() >> 19) & 1U) != 0;
#endif
}

bool sc_skip_sharp_world_reflection() {
#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER)
	return ((sc_packed_0() >> 19) & 1U) != 0;
#else
	return false;
#endif
}
#endif

bool sc_use_light_projector() {
	return ((sc_packed_0() >> 0) & 1U) != 0;
}

// Reuses bit 0 in SHADOW_PASS / MODE_RENDER_DEPTH (where light projectors are unused)
// so IN_SHADOW_PASS folds at PSO compile time for both shadow maps (true) and depth prepass (false).
bool sc_in_shadow_pass() {
	return ((sc_packed_0() >> 0) & 1U) != 0;
}

bool sc_use_light_soft_shadows() {
	return ((sc_packed_0() >> 1) & 1U) != 0;
}

bool sc_use_directional_soft_shadows() {
	return ((sc_packed_0() >> 2) & 1U) != 0;
}

bool sc_decal_use_mipmaps() {
	return ((sc_packed_0() >> 3) & 1U) != 0;
}

bool sc_projector_use_mipmaps() {
	return ((sc_packed_0() >> 4) & 1U) != 0;
}

bool sc_disable_fog() {
	return ((sc_packed_0() >> 5) & 1U) != 0;
}

bool sc_use_depth_fog() {
	return ((sc_packed_0() >> 6) & 1U) != 0;
}

bool sc_use_fog_aerial_perspective() {
	return ((sc_packed_0() >> 7) & 1U) != 0;
}

bool sc_use_fog_sun_scatter() {
	return ((sc_packed_0() >> 8) & 1U) != 0;
}

bool sc_use_fog_height_density() {
	return ((sc_packed_0() >> 9) & 1U) != 0;
}

bool sc_use_lightmap_bicubic_filter() {
	return ((sc_packed_0() >> 10) & 1U) != 0;
}

bool sc_use_material_debanding() {
	return ((sc_packed_0() >> 11) & 1U) != 0;
}

bool sc_multimesh() {
	return ((sc_packed_0() >> 12) & 1U) != 0;
}

bool sc_multimesh_format_2d() {
	return ((sc_packed_0() >> 13) & 1U) != 0;
}

bool sc_multimesh_has_color() {
	return ((sc_packed_0() >> 14) & 1U) != 0;
}

bool sc_multimesh_has_custom_data() {
	return ((sc_packed_0() >> 15) & 1U) != 0;
}

bool sc_scene_use_ambient_cubemap() {
	return ((sc_packed_0() >> 16) & 1U) != 0;
}

bool sc_scene_use_reflection_cubemap() {
	return ((sc_packed_0() >> 17) & 1U) != 0;
}

bool sc_scene_roughness_limiter_enabled() {
	return ((sc_packed_0() >> 18) & 1U) != 0;
}

bool sc_material_feedback() {
	return ((sc_packed_0() >> 19) & 1U) != 0;
}

uint sc_soft_shadow_samples() {
	return (sc_packed_0() >> 20) & 63U;
}

uint sc_penumbra_shadow_samples() {
	return (sc_packed_0() >> 26) & 63U;
}

uint sc_directional_soft_shadow_samples() {
	return sc_packed_1() & 1U;
}

#if !defined(ANGE_TILE_LIGHTING_PASS) && !defined(UBERSHADER)
#define ANGE_UNIFIED_FORWARD_SPEC_FLAGS
// Reuses unused bits 1..5 of directional_soft_shadow_samples (pvsc_sample_inc only tests bit 0)
// for scene-global forward compile-time DCE flags (zero new constant_ids, UBERSHADER untouched):
//   bit 1: sc_sky_capture_simple() — steady-state sky radiance (no dual-capture blend or xform)
//   bit 2: sc_camera_perspective() — perspective camera (DCEs ortho inv_projection_matrix paths)
//   bit 3: sc_no_gi_debug()        — gi_disable_mask == 0 (DCEs 7x ange_lighting_disabled checks)
//   bit 4: sc_no_sdsm()            — sdsm_active == 0 (DCEs SDSM tile/tangent branch in PCSS)
//   bit 5: sc_no_fog_debug()       — aerial/height fog debug overlays disabled
bool sc_sky_capture_simple() {
	return ((sc_packed_1() >> 1) & 1U) != 0;
}

bool sc_camera_perspective() {
	return ((sc_packed_1() >> 2) & 1U) != 0;
}

bool sc_no_gi_debug() {
	return ((sc_packed_1() >> 3) & 1U) != 0;
}

bool sc_no_sdsm() {
	return ((sc_packed_1() >> 4) & 1U) != 0;
}

bool sc_no_fog_debug() {
	return ((sc_packed_1() >> 5) & 1U) != 0;
}
bool sc_hf_has_capture() {
	return !sc_disable_fog() || sc_use_fog_aerial_perspective();
}
bool sc_hf_has_dir0() {
	return !sc_disable_fog() || sc_use_fog_sun_scatter();
}
bool sc_hf_has_dir1() {
	return !sc_disable_fog() || sc_use_fog_height_density();
}
bool sc_hf_has_dir_start() {
	return !sc_disable_fog() || sc_use_depth_fog();
}
// Reuses unused bits 24..25 of sc_packed_1 (directional_light_blend_splits[1..2])
// strictly when directional_lights <= 1 and disable_fog is set (scene-global, zero PSO splits):
//   bit 24: sc_hf_direct() — CPU-proven direct-range native height fog (no log-domain fallback, no sky capture, no dir1)
//   bit 25: sc_hf_exp4()   — native height fog directional exponent == 4.0 (replaces pow() with 2 squarings)
bool sc_hf_direct() {
	return (((sc_packed_1() >> 20) & 3U) <= 1U) && sc_disable_fog() && (((sc_packed_1() >> 24) & 1U) != 0U);
}
bool sc_hf_exp4() {
	return (((sc_packed_1() >> 20) & 3U) <= 1U) && sc_disable_fog() && (((sc_packed_1() >> 25) & 1U) != 0U);
}
#endif

uint sc_directional_penumbra_shadow_samples() {
	return (sc_packed_1() >> 6) & 63U;
}

// Reuses bits 6..11 of sc_packed_1 (unused directional_penumbra_shadow_samples in ange_unified)
// for compile-time forward specialization flags (zero new constant_ids, zero ABI impact).
// Under UBERSHADER, packed constants are runtime push constants so these fold to their
// unconditional runtime-checked defaults, keeping ubershader CFG lean on Metal/Vulkan compilers.
//   bit  6: sc_skip_gi_cascade0()       — outside Cascade 0 32x16x32 probe volume
//   bit  7: sc_skip_gi_all_cascades()   — outside all 3 world GI cascades
//   bit  8: sc_main_camera_world_gi()   — main camera with world GI active (DCEs probe-capture & no-GI paths)
//   bit  9: sc_skip_native_ap()         — aerial perspective off or instance within 100m start distance
//   bit 10: sc_skip_native_height_fog() — native height fog off or instance within excluded start distance
//   bit 11: sc_has_capsule_ao()         — scene has at least one active character AO capsule
bool sc_skip_gi_cascade0() {
#if defined(ANGE_TILE_LIGHTING_PASS) || defined(UBERSHADER) || (defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK))
	return false;
#else
	return ((sc_packed_1() >> 6) & 1U) != 0;
#endif
}

bool sc_skip_gi_all_cascades() {
#if defined(ANGE_TILE_LIGHTING_PASS) || defined(UBERSHADER)
	return false;
#else
	return ((sc_packed_1() >> 7) & 1U) != 0;
#endif
}

bool sc_main_camera_world_gi() {
#if defined(ANGE_TILE_LIGHTING_PASS) || defined(UBERSHADER)
	return false;
#else
	return ((sc_packed_1() >> 8) & 1U) != 0;
#endif
}

bool sc_skip_native_ap() {
#if defined(ANGE_TILE_LIGHTING_PASS) || defined(CUSTOM_FOG_USED) || defined(UBERSHADER)
	return false;
#else
	return ((sc_packed_1() >> 9) & 1U) != 0;
#endif
}

bool sc_skip_native_height_fog() {
#if defined(ANGE_TILE_LIGHTING_PASS) || defined(CUSTOM_FOG_USED) || defined(UBERSHADER)
	return false;
#else
	return ((sc_packed_1() >> 10) & 1U) != 0;
#endif
}

bool sc_has_capsule_ao() {
#ifdef ANGE_TILE_LIGHTING_PASS
	return false;
#elif defined(UBERSHADER)
	return true;
#else
	return ((sc_packed_1() >> 11) & 1U) != 0;
#endif
}

#define SHADER_COUNT_NONE 0
#define SHADER_COUNT_SINGLE 1
#define SHADER_COUNT_MULTIPLE 2

uint option_to_count(uint option, uint bound) {
	switch (option) {
		case SHADER_COUNT_NONE:
			return 0;
		case SHADER_COUNT_SINGLE:
			return 1;
		case SHADER_COUNT_MULTIPLE:
			return bound;
	}
	return 0;
}

uint sc_omni_lights(uint bound) {
	uint option = (sc_packed_1() >> 12) & 3U;
	return option_to_count(option, bound);
}

uint sc_spot_lights(uint bound) {
	uint option = (sc_packed_1() >> 14) & 3U;
	return option_to_count(option, bound);
}

uint sc_area_lights(uint bound) {
	uint option = (sc_packed_1() >> 16) & 3U;
	return option_to_count(option, bound);
}

uint sc_reflection_probes(uint bound) {
	uint option = (sc_packed_1() >> 18) & 3U;
	return option_to_count(option, bound);
}

uint sc_directional_lights(uint bound) {
	uint option = (sc_packed_1() >> 20) & 3U;
	return option_to_count(option, bound);
}

uint sc_decals(uint bound) {
	if (((sc_packed_1() >> 22) & 1U) != 0) {
		return bound;
	} else {
		return 0;
	}
}

bool sc_directional_light_blend_split(uint i) {
	return ((sc_packed_1() >> (23 + i)) & 1U) != 0;
}

bool sc_at_most_two_shadow_cascades() {
	return ((sc_packed_1() >> 31) & 1U) != 0;
}

half sc_luminance_multiplier() {
	return half(sc_packed_2());
}

layout(constant_id = 3) const bool sc_emulate_point_size = false;

#ifdef POINT_SIZE_USED
#define VERTEX_INDEX (sc_emulate_point_size ? gl_InstanceIndex : gl_VertexIndex)
#define INSTANCE_INDEX (sc_emulate_point_size ? (gl_VertexIndex / 6) : gl_InstanceIndex)
#else
#define VERTEX_INDEX gl_VertexIndex
#define INSTANCE_INDEX gl_InstanceIndex
#endif

// True HDR float B10G11R11F / RGBA16F radiance buffers need no LDR 2x scaling.
#define REFLECTION_MULTIPLIER half(1.0)

// Unified G-Buffer Shading Models & Flags (matches ange_unified_types.h 1:1):
#define ANGE_SHADING_STANDARD_PBR 0u
#define ANGE_SHADING_TWO_SIDED_FOLIAGE 1u
#define ANGE_SHADING_CLEARCOAT 2u
#define ANGE_SHADING_CHARACTER 3u

#define ANGE_GBUF_FLAG_VALID (1u << 0)
#define ANGE_GBUF_FLAG_SHADOWS_DISABLED (1u << 1)
#define ANGE_GBUF_FLAG_AMBIENT_DISABLED (1u << 2)
#define ANGE_GBUF_FLAG_FOG_DISABLED (1u << 3)
#define ANGE_GBUF_FLAG_SPECULAR_OCCLUSION_DISABLED (1u << 4)

// Exact std140 UBO matching AngeUnifiedParamsUBO (848 bytes):
struct AngeUnifiedParams {
	mat4 prev_view_proj;
	vec4 prev_view_depth_row;
	vec4 prev_camera_origin_ortho;

	vec4 capsule_p0_radius[16];
	vec4 capsule_p1_strength[16];
	uvec4 capsule_and_zbin_counts;

	vec4 zbin_depth_params;

	vec4 gi_cascade_origin_inv_step[3];
	vec4 gi_cascade_scroll_offset[3];
	vec4 gi_params0;
	vec4 gi_sky_ambient_top;
	vec4 gi_sky_ambient_ground;
	vec3 flat_reflection;
	float sdsm_active;
	vec4 dir_soft_cone_radius[2];
	vec4 primary_sun_prev_clip_dir;
};

/* Set 0: Base Pass */

#include "../light_data_inc.glsl"

layout(set = 0, binding = 2) uniform sampler shadow_sampler;

#define INSTANCE_FLAGS_DYNAMIC (1 << 3)
#define INSTANCE_FLAGS_NON_UNIFORM_SCALE (1 << 4)
#define INSTANCE_FLAGS_USE_GI_BUFFERS (1 << 5)
#define INSTANCE_FLAGS_USE_SDFGI (1 << 6)
#define INSTANCE_FLAGS_USE_LIGHTMAP_CAPTURE (1 << 7)
#define INSTANCE_FLAGS_USE_LIGHTMAP (1 << 8)
#define INSTANCE_FLAGS_USE_SH_LIGHTMAP (1 << 9)
#define INSTANCE_FLAGS_USE_VOXEL_GI (1 << 10)
#define INSTANCE_FLAGS_PARTICLES (1 << 11)
#define INSTANCE_FLAGS_PARTICLE_TRAIL_SHIFT 16
#define INSTANCE_FLAGS_PARTICLE_TRAIL_MASK 0xFF

layout(set = 0, binding = 3, std430) restrict readonly buffer OmniLights {
	LightData data[];
}
omni_lights;

layout(set = 0, binding = 4, std430) restrict readonly buffer SpotLights {
	LightData data[];
}
spot_lights;

layout(set = 0, binding = 5, std430) restrict readonly buffer AreaLights {
	LightData data[];
}
area_lights;

layout(set = 0, binding = 6, std430) restrict readonly buffer ReflectionProbeData {
	ReflectionData data[];
}
reflections;

layout(set = 0, binding = 7, std140) uniform DirectionalLights {
	DirectionalLightData data[MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS];
}
directional_lights;

#define LIGHTMAP_FLAG_USE_DIRECTION 1
#define LIGHTMAP_FLAG_USE_SPECULAR_DIRECTION 2

#define LIGHTMAP_SHADOWMASK_MODE_NONE 0
#define LIGHTMAP_SHADOWMASK_MODE_REPLACE 1
#define LIGHTMAP_SHADOWMASK_MODE_OVERLAY 2
#define LIGHTMAP_SHADOWMASK_MODE_ONLY 3

struct Lightmap {
	mat3x4 normal_xform_and_specular_intensity;
	vec2 light_texture_size;
	float exposure_normalization;
	uint flags;
};

layout(set = 0, binding = 8, std140) restrict readonly buffer Lightmaps {
	Lightmap data[];
}
lightmaps;

struct LightmapCapture {
	vec4 sh[9];
};

layout(set = 0, binding = 9, std140) restrict readonly buffer LightmapCaptures {
	LightmapCapture data[];
}
lightmap_captures;

layout(set = 0, binding = 10) uniform texture2D decal_atlas;
layout(set = 0, binding = 11) uniform texture2D decal_atlas_srgb;

layout(set = 0, binding = 12, std430) restrict readonly buffer Decals {
	DecalData data[];
}
decals;

layout(set = 0, binding = 13, std430) restrict readonly buffer GlobalShaderUniformData {
	vec4 data[];
}
global_shader_uniforms;

layout(set = 0, binding = 14) uniform sampler DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP;

layout(set = 0, binding = 15) uniform texture2D ltc_lut1;
layout(set = 0, binding = 16) uniform texture2D ltc_lut2;
layout(set = 0, binding = 17) uniform texture2D area_light_atlas;
layout(set = 0, binding = 18) uniform texture2D kulla_conty_lut;

/* Set 1: Render Pass */

layout(set = 1, binding = 0, std140) uniform SceneDataBlock {
	SceneData data;
	SceneData prev_data;
}
scene_data_block;

struct InstanceData {
	highp mat3x4 transform;
	vec4 compressed_aabb_position_pad;
	vec3 compressed_aabb_size_pad;
	uint material_feedback_index;
	vec4 uv_scale;
	uint flags;
	uint instance_uniforms_ofs;
	uint gi_offset;
	uint layer_mask;
	highp mat3x4 prev_transform;

	vec4 lightmap_uv_scale;
	uvec2 reflection_probes;
	uvec2 omni_lights;
	uvec2 spot_lights;
	uvec2 area_lights;
	uvec2 decals;
	uvec2 padding;
#ifdef USE_DOUBLE_PRECISION
	vec4 model_precision;
	vec4 prev_model_precision;
#endif
};

layout(set = 1, binding = 1, std430) buffer restrict readonly InstanceDataBuffer {
	InstanceData data[];
}
instances;

#ifdef USE_RADIANCE_OCTMAP_ARRAY
layout(set = 1, binding = 2) uniform texture2DArray radiance_octmap;
#else
layout(set = 1, binding = 2) uniform texture2D radiance_octmap;
#endif

layout(set = 1, binding = 3) uniform texture2DArray reflection_atlas;
layout(set = 1, binding = 4) uniform texture2D shadow_atlas;
layout(set = 1, binding = 5) uniform texture2D directional_shadow_atlas;
layout(set = 1, binding = 6) uniform texture2DArray lightmap_textures[MAX_LIGHTMAP_TEXTURES * 2];

#ifdef USE_MULTIVIEW
layout(set = 1, binding = 9) uniform texture2DArray depth_buffer;
layout(set = 1, binding = 10) uniform texture2DArray color_buffer;
#define multiviewSampler sampler2DArray
#else
layout(set = 1, binding = 9) uniform texture2D depth_buffer;
layout(set = 1, binding = 10) uniform texture2D color_buffer;
#define multiviewSampler sampler2D
#endif

layout(set = 1, binding = 11) uniform sampler decal_sampler;
layout(set = 1, binding = 12) uniform sampler light_projector_sampler;

layout(set = 1, binding = 13 + 0) uniform sampler SAMPLER_NEAREST_CLAMP;
layout(set = 1, binding = 13 + 1) uniform sampler SAMPLER_LINEAR_CLAMP;
layout(set = 1, binding = 13 + 2) uniform sampler SAMPLER_NEAREST_WITH_MIPMAPS_CLAMP;
layout(set = 1, binding = 13 + 3) uniform sampler SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP;
layout(set = 1, binding = 13 + 4) uniform sampler SAMPLER_NEAREST_WITH_MIPMAPS_ANISOTROPIC_CLAMP;
layout(set = 1, binding = 13 + 5) uniform sampler SAMPLER_LINEAR_WITH_MIPMAPS_ANISOTROPIC_CLAMP;
layout(set = 1, binding = 13 + 6) uniform sampler SAMPLER_NEAREST_REPEAT;
layout(set = 1, binding = 13 + 7) uniform sampler SAMPLER_LINEAR_REPEAT;
layout(set = 1, binding = 13 + 8) uniform sampler SAMPLER_NEAREST_WITH_MIPMAPS_REPEAT;
layout(set = 1, binding = 13 + 9) uniform sampler SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT;
layout(set = 1, binding = 13 + 10) uniform sampler SAMPLER_NEAREST_WITH_MIPMAPS_ANISOTROPIC_REPEAT;
layout(set = 1, binding = 13 + 11) uniform sampler SAMPLER_LINEAR_WITH_MIPMAPS_ANISOTROPIC_REPEAT;

#ifdef TEXTURE_STREAMING
layout(set = 1, binding = 25, std430) buffer restrict MaterialFeedbackBuffer {
	uint data[];
}
material_feedback;
#endif

#ifdef USE_RADIANCE_OCTMAP_ARRAY
layout(set = 1, binding = 26) uniform texture2DArray radiance_octmap_next;
#else
layout(set = 1, binding = 26) uniform texture2D radiance_octmap_next;
#endif

layout(set = 1, binding = 27) uniform texture3D aerial_perspective_volume;
#ifdef USE_MULTIVIEW
layout(set = 1, binding = 28) uniform texture3D aerial_perspective_volume_eye1;
#endif

layout(set = 1, binding = 29, std140) uniform AngeUnifiedParamsBlock {
	AngeUnifiedParams data;
}
ange_unified_block;
#define ange_unified ange_unified_block.data

// Disabled features in a reserved component of the clipmap parameters.
// Zero preserves the default path, including reflection-probe capture.
const uint ANGE_NO_SCREEN_AO = 1u;
const uint ANGE_NO_SCREEN_BOUNCE = 2u;
const uint ANGE_NO_SCREEN_BENT = 4u;
const uint ANGE_NO_WORLD_BOUNCE = 8u;
const uint ANGE_NO_VOXEL_VISIBILITY = 16u;
const uint ANGE_NO_CONTACT_SHADOW = 32u;

#ifdef ANGE_TILE_LIGHTING_PASS
// Matches RenderAngeUnified::TileViewFeature.
const uint TILE_DIRECTIONAL_SHADOWS = 1u << 0;
const uint TILE_AREA_TEXTURE = 1u << 1;
const uint TILE_WORLD_REFLECTIONS = 1u << 2;
const uint TILE_NATIVE_HEIGHT_FOG = 1u << 3;
const uint TILE_SKIP_EMPTY_BLEND = 1u << 4;
const uint TILE_HAS_FOLIAGE = 1u << 5;
const uint TILE_CONTACT_SHADOWS = 1u << 6;
const uint TILE_CAPSULE_AO = 1u << 7;
const uint TILE_EARLY_STENCIL = 1u << 8;
const uint TILE_HAS_CLEARCOAT = 1u << 9;
const uint TILE_HAS_CHARACTER = 1u << 10;
const uint TILE_AERIAL_PERSPECTIVE = 1u << 11;
const uint TILE_SDSM_ACTIVE = 1u << 12;
const uint TILE_WORLD_GI = 1u << 13;
const uint TILE_VOXEL_LOBE_C0 = 1u << 14;
const uint TILE_SCREEN_GI = 1u << 15;
const uint TILE_SKY_CAPTURE_BLEND = 1u << 16;
const uint TILE_NO_DEBUG_DISABLED = 1u << 17;
layout(constant_id = 4) const uint tile_view_features = 0x1FE2Fu;

bool ange_lighting_disabled(uint mask) {
	return ((tile_view_features & TILE_NO_DEBUG_DISABLED) == 0u) && ((uint(ange_unified.gi_cascade_scroll_offset[0].z) & mask) == mask);
}

bool ange_sdsm_active() {
	return (tile_view_features & TILE_SDSM_ACTIVE) != 0u;
}

bool ange_world_gi_enabled() {
	return (tile_view_features & TILE_WORLD_GI) != 0u;
}

bool ange_voxel_lobe_c0_enabled() {
	return (tile_view_features & TILE_VOXEL_LOBE_C0) != 0u;
}

bool ange_screen_gi_enabled() {
	return (tile_view_features & TILE_SCREEN_GI) != 0u;
}
#else
bool ange_lighting_disabled(uint mask) {
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	return !sc_no_gi_debug() && ((uint(ange_unified.gi_cascade_scroll_offset[0].z) & mask) == mask);
#else
	return (uint(ange_unified.gi_cascade_scroll_offset[0].z) & mask) == mask;
#endif
}

bool ange_sdsm_active() {
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	return !sc_no_sdsm() && ange_unified.sdsm_active > 0.5;
#else
	return ange_unified.sdsm_active > 0.5;
#endif
}

bool ange_world_gi_enabled() {
	return ange_unified.gi_sky_ambient_top.w > 0.5;
}

bool ange_voxel_lobe_c0_enabled() {
#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER)
	return true;
#else
	return ange_unified.gi_cascade_scroll_offset[0].x > 0.5;
#endif
}

bool ange_screen_gi_enabled() {
	return !ange_lighting_disabled(ANGE_NO_SCREEN_AO | ANGE_NO_SCREEN_BOUNCE | ANGE_NO_SCREEN_BENT) && ange_unified.gi_sky_ambient_ground.w > 0.5;
}
#endif

layout(set = 1, binding = 32) uniform texture3D gi_irradiance_l0;
layout(set = 1, binding = 33) uniform texture3D gi_direction_l1;
layout(set = 1, binding = 34) uniform texture2D gi_screen_short_range;

layout(set = 1, binding = 35, std430) restrict readonly buffer ZBinLightGridBuffer {
	uint data[];
}
zbin_grid;

layout(set = 1, binding = 36) uniform texture2D prev_depth_pyramid;
layout(set = 1, binding = 37) uniform texture2D gi_screen_bent_normal;
layout(set = 1, binding = 39) uniform texture3D gi_world_lobes;
layout(set = 1, binding = 42) uniform texture2D gi_surface_radiance;
// The forward, shadow and G-buffer variants share the render-pass layout.
// Its canonical descriptor set is created from the default G-buffer shader.
#if !defined(ANGE_TILE_LIGHTING_PASS) || defined(TILE_WORLD_REFLECTIONS_ENABLED)
#define ANGE_SAMPLE_WORLD_REFLECTION
#include "gi_voxel_common_inc.glsl"
#undef ANGE_SAMPLE_WORLD_REFLECTION
#endif
layout(set = 1, binding = 38) uniform texture2D gi_screen_linear_depth;

#ifndef ANGE_TILE_LIGHTING_PASS
/* Set 2: Skeleton & Instancing */
layout(set = 2, binding = 0, std430) restrict readonly buffer Transforms {
	vec4 data[];
}
transforms;
#endif

// 10+10-bit octahedral unit normal packing/unpacking (0.09 deg angular precision).
// L1 normalization is scale-invariant (n / ||n||_1 == (n/||n||_2) / ||n/||n||_2||_1),
// eliminating length(n) + sqrt + divide with algebraically identical output.
vec2 ange_oct_pack_normal(vec3 n) {
	float l1 = abs(n.x) + abs(n.y) + abs(n.z);
	vec3 u = (l1 > 1e-5) ? (n / l1) : vec3(0.0, 0.0, 1.0);
	vec2 oct = (u.z >= 0.0) ? u.xy : ((1.0 - abs(u.yx)) * vec2(u.x >= 0.0 ? 1.0 : -1.0, u.y >= 0.0 ? 1.0 : -1.0));
	return clamp(oct * 0.5 + 0.5, vec2(0.0), vec2(1.0));
}

vec3 ange_oct_unpack_normal(vec2 packed_oct) {
	vec2 f = packed_oct * 2.0 - 1.0;
	vec3 n = vec3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
	float t = max(-n.z, 0.0);
	n.x += (n.x >= 0.0) ? -t : t;
	n.y += (n.y >= 0.0) ? -t : t;
	float len_n = length(n);
	return (len_n > 1e-5) ? (n / len_n) : vec3(0.0, 0.0, 1.0);
}
