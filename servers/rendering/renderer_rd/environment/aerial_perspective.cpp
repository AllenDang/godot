/**************************************************************************/
/*  aerial_perspective.cpp                                                */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "aerial_perspective.h"

#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/ange_unified/near_volumetric_fog.h"
#include "servers/rendering/renderer_rd/environment/atmosphere_shader_library.h"
#include "servers/rendering/renderer_rd/shaders/directional_cloud_shadow_inc.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/environment/terrain_max_height.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"

#include <cfloat>
#include <cstring>

namespace RendererRD {
namespace {
constexpr uint64_t VOLUME_BYTES = 32 * 32 * 16 * 8;
#ifdef TESTS_ENABLED
// Explicit process-local test seam. No public state key, release code path or
// input-validation exemption: the normal compiler/allocation failure arms run.
bool ap_test_failure(const char *p_point) {
	return OS::get_singleton()->get_environment("ANGE_TEST_AP_FAILURE") == p_point;
}
#endif
const char *AP_DECLARATIONS = R"GLSL(#version 450
layout(local_size_x=8, local_size_y=8, local_size_z=1) in;
layout(set=0,binding=0) uniform sampler2D transmittance_lut;
layout(set=0,binding=1) uniform sampler2D multiscatter_lut;
layout(rgba16f,set=0,binding=2) uniform writeonly image3D ap_volume;
layout(std140,set=0,binding=3) uniform AtmosphereParams {
 vec4 planet; vec4 rayleigh; vec4 mie_scattering; vec4 mie_absorption;
 vec4 mie_shape_absorption; vec4 absorption; vec4 art_absorption; vec4 sun;
} params;
layout(std140,set=0,binding=4) uniform ViewParams {
 mat4 inverse_projection; mat4 world_from_view;
 vec4 origin_orthographic; vec4 radiance_scale; vec4 eye_offset;
 vec4 terrain_rect; vec4 terrain_heights;
 vec4 cloud_control; vec4 cloud_origin; vec4 horizon_rect;
} view;
layout(set=0,binding=5) uniform sampler2D terrain_height;
layout(set=0,binding=6) uniform sampler2D cloud_plate;
layout(set=0,binding=7) uniform sampler2D horizon_height;
#define CLOUD_SAMPLE(uv) textureLod(cloud_plate, uv, 0.0)
#define CLOUD_SIZE textureSize(cloud_plate, 0)
layout(constant_id=0) const bool has_terrain=false;
)GLSL";
const char *AP_MAIN = R"GLSL(
float terrain_visibility(vec3 world, vec3 light) {
 vec2 uv=(world.xz-view.terrain_rect.xy)*view.terrain_rect.zw;
 float visibility=1.0;
 int taps=int(view.terrain_heights.z);
 for(int i=0;i<taps;++i) {
  float u=float(i)/float(taps-1);
  float d=60.0*exp2(u*7.64385619); // log2(12000/60)
  vec2 q=uv+light.xz*d*view.terrain_rect.zw;
  float h;
  if(view.terrain_rect.z > 0.0 && all(greaterThanEqual(q,vec2(0))) && all(lessThanEqual(q,vec2(1)))) {
   h=view.terrain_heights.x+textureLod(terrain_height,q,round(3.0*u)).r*view.terrain_heights.y;
  } else {
   if(view.terrain_heights.w <= 0.0) continue;
   vec2 far_uv=(world.xz+light.xz*d-view.horizon_rect.xy)*view.horizon_rect.zw;
   if(any(lessThan(far_uv,vec2(0))) || any(greaterThan(far_uv,vec2(1)))) continue;
   h=textureLod(horizon_height,far_uv,round(3.0*u)).r*view.terrain_heights.w;
  }
  visibility=min(visibility,smoothstep(-0.015,0.025,(world.y+light.y*d-h)/d));
 }
 return visibility;
}
void main() {
 ivec2 pixel=ivec2(gl_GlobalInvocationID.xy);
 ivec3 dim=imageSize(ap_volume);
 if(any(greaterThanEqual(pixel,dim.xy))) return;
 vec2 ndc=((vec2(pixel)+0.5)/vec2(dim.xy))*2.0-1.0;
 vec4 a=view.inverse_projection*vec4(ndc,1.0,1.0);
 vec4 b=view.inverse_projection*vec4(ndc,0.5,1.0);
 vec3 near_p=a.xyz/a.w;
 vec3 ray_v=normalize(b.xyz/b.w-near_p);
 vec3 origin_v=view.eye_offset.xyz;
 if(view.origin_orthographic.w>0.0)
  origin_v+=near_p-ray_v*(near_p.z/ray_v.z);
 vec3 ray=normalize(mat3(view.world_from_view)*ray_v);
 // Same local planet convention as SkyView: planet vertically below observer.
 vec3 origin=vec3(0.0,planet_radius()+view.origin_orthographic.y*0.001,0.0)
             +mat3(view.world_from_view)*origin_v*0.001;
 float r0=length(origin);
 float mu=dot(origin,ray)/max(r0,EPS);
 float limit=ray_length(r0,mu);
 // An observer above the atmosphere first travels through vacuum.
 float enter=0.0;
 if(r0>top_radius()) {
  float disc=r0*r0*(mu*mu-1.0)+top_radius()*top_radius();
  if(disc<0.0 || mu>=0.0) limit=0.0;
  else enter=max(0.0,-r0*mu-sqrt(max(disc,0.0)));
 }
 vec3 sun_d=sun_direction(), moon_d=moon_direction();
 vec2 phase_s=vec2(phase_rayleigh(dot(ray,sun_d)),phase_mie(dot(ray,sun_d),params.mie_shape_absorption.y));
 vec2 phase_m=vec2(phase_rayleigh(dot(ray,moon_d)),phase_mie(dot(ray,moon_d),params.mie_shape_absorption.y));
 vec3 T=vec3(1.0), L=vec3(0.0);
 imageStore(ap_volume,ivec3(pixel,0),vec4(0.0,0.0,0.0,1.0));
 float start=view.radiance_scale.w*0.001;
 float previous=start;
 for(int z=1;z<dim.z;++z) {
  float u=float(z)/float(dim.z-1);
  float distance=start+(96.0-start)*u*u;
  float begin=max(previous,enter), end=min(distance,limit);
  float dt=max(0.0,end-begin)*0.5;
  for(int step=0;step<2;++step) {
   if(dt<=0.0) break;
   vec3 pos=origin+ray*(begin+(float(step)+0.5)*dt);
   float nr=length(pos), alt=max(0.0,nr-planet_radius());
   float sun_mu=dot(pos,sun_d)/max(nr,EPS);
   float moon_mu=dot(pos,moon_d)/max(nr,EPS);
   vec3 ext;
   vec3 world=view.origin_orthographic.xyz+mat3(view.world_from_view)*origin_v
              +ray*((begin+(float(step)+0.5)*dt)*1000.0);
   bool lunar=moon_illuminance()>0.0 && (sun_d.y<=0.0 || moon_illuminance()>sun_illuminance());
   vec3 primary=lunar ? moon_d : sun_d;
   float shadow=has_terrain ? terrain_visibility(world,primary) : 1.0;
   shadow*=unified_plate_transmittance(world,primary,view.cloud_control,view.cloud_origin);
   vec2 visibility=lunar ? vec2(1,shadow) : vec2(shadow,1);
   vec3 source=atmosphere_sample_source(nr,alt,sun_mu,moon_mu,phase_s,phase_m,visibility,ext);
   vec3 step_T=exp(-ext*dt);
   L+=T*source*(vec3(1.0)-step_T)/max(ext,vec3(EPS));
   T*=step_T;
  }
  previous=distance;
  imageStore(ap_volume,ivec3(pixel,z),vec4(min(max(L*view.radiance_scale.rgb,vec3(0.0)),vec3(64000.0)),T.g));
 }
}
)GLSL";
struct ViewUniform {
	float inverse_projection[16];
	float world_from_view[16];
	float origin_orthographic[4];
	float radiance_scale[4];
	float eye_offset[4];
	float terrain_rect[4];
	float terrain_heights[4];
	float cloud_control[4], cloud_origin[4], horizon_rect[4];
};
} //namespace

AerialPerspective *AerialPerspective::singleton = nullptr;
AerialPerspective::AerialPerspective() {
	singleton = this;
}
AerialPerspective::~AerialPerspective() {
	current[0].unref();
	current[1].unref();
	capture_view.unref();
	for (View *view : views) {
		view->free_data();
	}
	RD *rd = RD::get_singleton();
	for (KeyValue<RID, Environment> &entry : environments) {
		if (rd && entry.value.medium_buffer.is_valid()) {
			rd->free_rid(entry.value.medium_buffer);
			entry.value.medium_buffer = RID();
		}
	}
	environments.clear();
	if (pipeline.is_valid()) {
		rd->free_rid(pipeline);
	}
	if (max_version.is_valid()) {
		max_program.version_free(max_version);
	}
	if (terrain_pipeline.is_valid()) {
		rd->free_rid(terrain_pipeline);
	}
	if (shader.is_valid()) {
		rd->free_rid(shader);
	}
	if (sampler.is_valid()) {
		rd->free_rid(sampler);
	}
	singleton = nullptr;
}
AerialPerspective::View::View() {
	if (singleton) {
		singleton->views.insert(this);
	}
}
AerialPerspective::View::~View() {
	free_data();
	if (singleton) {
		singleton->views.erase(this);
	}
}
void AerialPerspective::View::free_data() {
	if (RD::get_singleton()) {
		if (terrain_mips.is_valid()) {
			RD::get_singleton()->free_rid(terrain_mips);
		}
		terrain_source = terrain_mips = RID();
		if (horizon_mips.is_valid()) {
			RD::get_singleton()->free_rid(horizon_mips);
		}
		horizon_source = horizon_mips = RID();
		for (RID &texture : volumes) {
			if (texture.is_valid()) {
				RD::get_singleton()->free_rid(texture);
			}
			texture = RID();
		}
		for (RID &ubo : uniform_buffers) {
			if (ubo.is_valid()) {
				RD::get_singleton()->free_rid(ubo);
			}
			ubo = RID();
		}
	}
	for (RID &ubo : uniform_buffers) {
		ubo = RID();
	}
	uniform_cursor = 0;
	key.clear();
	revision = 0;
	state = "DISABLED";
}
void AerialPerspective::detach(RID p_environment) {
	for (View *view : views) {
		if (view->environment == p_environment) {
			view->free_data();
		}
	}
}
void AerialPerspective::fail(Environment &r_env, RID p_environment, const String &p_reason) {
	r_env.enabled = false;
	r_env.state = "FAILED";
	if (r_env.reason != p_reason) {
		ERR_PRINT("RENDER-AP-FAILED: " + p_reason);
	}
	r_env.reason = p_reason;
	r_env.source.unref();
	if (RD::get_singleton() && r_env.medium_buffer.is_valid()) {
		RD::get_singleton()->free_rid(r_env.medium_buffer);
	}
	r_env.medium_buffer = RID();
	r_env.medium_buffer_revision = 0;
	detach(p_environment);
}
void AerialPerspective::free_environment(RID p_environment) {
	detach(p_environment);
	if (Environment *env = environments.getptr(p_environment)) {
		if (RD::get_singleton() && env->medium_buffer.is_valid()) {
			RD::get_singleton()->free_rid(env->medium_buffer);
		}
		env->medium_buffer = RID();
		env->medium_buffer_revision = 0;
	}
	environments.erase(p_environment);
}

Dictionary AerialPerspective::get_capabilities() {
	Dictionary d;
	d["version"] = 1;
	d["renderer"] = OS::get_singleton()->get_current_rendering_method();
	const bool supported = singleton && RD::get_singleton() && RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
	d["supported"] = supported;
	d["dimensions"] = Vector3i(32, 32, 16);
	d["volume_pair_bytes"] = int64_t(VOLUME_BYTES * 2);
	d["error"] = supported ? "" : "RENDER-AP-UNSUPPORTED";
	return d;
}

void AerialPerspective::set_state(RID p_environment, const Dictionary &p_state) {
	Environment &env = environments[p_environment];
	if (p_state.is_empty()) {
		free_environment(p_environment);
		return;
	}
	// An older asynchronous publication may arrive after a newer ready view.
	// Reject it before parsing any fields, including disable and pending states.
	const Variant incoming_generation = p_state.get("generation", Variant());
	if (incoming_generation.get_type() == Variant::INT && int64_t(incoming_generation) >= 0 && int64_t(incoming_generation) < env.generation) {
		return;
	}
	const String allowed[] = { "version", "generation", "source_generation", "enabled", "source_ready", "medium", "lut", "radiance_scale", "debug_view", "extinction_ratio", "ap_start_m", "high", "low", "horizon", "horizon_rect", "horizon_height", "measure" };
	for (const Variant *key = p_state.next(nullptr); key; key = p_state.next(key)) {
		bool known = false;
		if (key->get_type() == Variant::STRING || key->get_type() == Variant::STRING_NAME) {
			for (const String &name : allowed) {
				known |= String(*key) == name;
			}
		}
		if (!known) {
			fail(env, p_environment, "unknown_parameter");
			return;
		}
	}
	Variant version = p_state.get("version", Variant()), generation = p_state.get("generation", Variant()), enabled = p_state.get("enabled", Variant());
	if (version.get_type() != Variant::INT || int64_t(version) != 1 || generation.get_type() != Variant::INT || int64_t(generation) < 0 || enabled.get_type() != Variant::BOOL) {
		fail(env, p_environment, "invalid_contract");
		return;
	}
	env.measure = p_state.get("measure", false);
	if (!bool(enabled)) {
		detach(p_environment);
		env.source.unref();
		env.enabled = false;
		env.width = 32;
		env.state = "DISABLED";
		env.reason = String();
		env.accepted = p_state.duplicate(true);
		env.generation = generation;
		return;
	}
	Variant high = p_state.get("high", false);
	Variant low = p_state.get("low", false);
	Variant ready = p_state.get("source_ready", Variant());
	if (high.get_type() != Variant::BOOL || low.get_type() != Variant::BOOL || (bool(high) && bool(low)) || ready.get_type() != Variant::BOOL) {
		fail(env, p_environment, "invalid_source_readiness");
		return;
	}
	const int width = bool(high) ? 64 : (bool(low) ? 32 : 48);
	if (!bool(ready)) {
		detach(p_environment);
		env.source.unref();
		env.enabled = false;
		env.width = width;
		env.state = "PENDING";
		env.reason = "source_not_ready";
		env.accepted = p_state.duplicate(true);
		env.generation = generation;
		return;
	}
	Variant packed = p_state.get("medium", Variant()), scale = p_state.get("radiance_scale", Variant()), debug = p_state.get("debug_view", Variant());
	if (packed.get_type() != Variant::PACKED_FLOAT32_ARRAY || PackedFloat32Array(packed).size() != 32 || scale.get_type() != Variant::VECTOR3 || debug.get_type() != Variant::INT || int64_t(debug) < 0 || int64_t(debug) > 2) {
		fail(env, p_environment, "invalid_parameters");
		return;
	}
	PackedFloat32Array medium = packed;
	for (float f : medium) {
		if (!Math::is_finite(f)) {
			fail(env, p_environment, "nonfinite_medium");
			return;
		}
	}
	// Coefficients, heights and source illuminances are nonnegative. Arc angles
	// and anisotropy are signed; altitude is observer-owned by the AP view.
	const int positive[] = { 0, 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 19, 20, 21, 22, 23, 24, 25, 30, 31 };
	for (int i : positive) {
		if (medium[i] < 0) {
			fail(env, p_environment, "negative_medium");
			return;
		}
	}
	Variant k = p_state.get("extinction_ratio", Variant());
	Variant start = p_state.get("ap_start_m", Variant());
	Vector3 ratio = k;
	float start_m = start;
	if (k.get_type() != Variant::VECTOR3 || !ratio.is_finite() || ratio.x < 0 || ratio.y != 1 || ratio.z < 0 ||
			(start_m != 32.0f && start_m != NearVolumetricFog::MAX_DISTANCE && start_m != NearVolumetricFog::ULTRA_DISTANCE)) {
		fail(env, p_environment, "invalid_ap_extinction_or_start");
		return;
	}
	Vector4 extinction_and_start(ratio.x, ratio.y, ratio.z, start_m);
	Vector3 art = scale;
	if (medium[0] <= 0 || medium[1] <= 0 || !art.is_finite() || art.x < 0 || art.y < 0 || art.z < 0) {
		fail(env, p_environment, "invalid_medium_or_scale");
		return;
	}
	Variant sg = p_state.get("source_generation", generation);
	if (sg.get_type() != Variant::INT || int64_t(sg) < 0) {
		fail(env, p_environment, "invalid_source_generation");
		return;
	}
	Ref<PhysicalAtmosphereLut> source = p_state.get("lut", Variant());
	if (source.is_null() || source->get_multiscatter().is_null()) {
		fail(env, p_environment, "invalid_source_lut");
		return;
	}
	env.source_generation = sg;
	bool unchanged = env.enabled && env.width == width && env.generation == int64_t(generation) && env.source == source && env.debug == int64_t(debug) && env.scale == art && env.extinction_and_start == extinction_and_start && memcmp(env.medium, medium.ptr(), sizeof(env.medium)) == 0;
	env.width = width;
	env.source = source;
	memcpy(env.medium, medium.ptr(), sizeof(env.medium));
	env.scale = art;
	env.extinction_and_start = extinction_and_start;
	env.debug = debug;
	env.enabled = true;
	env.generation = generation;
	env.accepted = p_state.duplicate(true);
	env.reason = String();
	if (!unchanged) {
		env.revision = ++serial;
		env.state = "PENDING";
	}
}

bool AerialPerspective::initialize() {
	if (pipeline.is_valid()) {
		return true;
	}
	if (!shader_error.is_empty()) {
		return false;
	}
	RD *rd = RD::get_singleton();
	if (!bool(get_capabilities()["supported"])) {
		shader_error = "format_unsupported";
		return false;
	}
	RD::ShaderStageSPIRVData stage;
	stage.shader_stage = RD::SHADER_STAGE_COMPUTE;
	String compute_source = String(AP_DECLARATIONS) + ATMOSPHERE_SHADER_LIBRARY + directional_cloud_shadow_inc_shader_glsl + AP_MAIN;
#ifdef TESTS_ENABLED
	if (ap_test_failure("shader")) {
		// This is a real compiler rejection, not a fabricated FAILED status.
		compute_source += "\n#error ANGE_TEST_AP_FAILURE_SHADER\n";
	}
#endif
	stage.spirv = rd->shader_compile_spirv_from_source(RD::SHADER_STAGE_COMPUTE, compute_source, RD::SHADER_LANGUAGE_GLSL, &shader_error);
	if (stage.spirv.is_empty()) {
		if (shader_error.is_empty()) {
			shader_error = "shader_compilation_failed";
		}
		return false;
	}
	Vector<RD::ShaderStageSPIRVData> stages;
	stages.push_back(stage);
	shader = rd->shader_create_from_spirv(stages, "Native aerial perspective");
	if (!shader.is_valid()) {
		shader_error = "shader_creation_failed";
		return false;
	}
	pipeline = rd->compute_pipeline_create(shader);
	RD::PipelineSpecializationConstant use_terrain;
	use_terrain.constant_id = 0;
	use_terrain.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
	use_terrain.bool_value = true;
	terrain_pipeline = rd->compute_pipeline_create(shader, { use_terrain });
	RD::SamplerState sam;
	sam.mag_filter = RD::SAMPLER_FILTER_LINEAR;
	sam.min_filter = RD::SAMPLER_FILTER_LINEAR;
	sam.repeat_u = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
	sam.repeat_v = sam.repeat_u;
	sam.repeat_w = sam.repeat_u;
	sampler = rd->sampler_create(sam);
	if (!pipeline.is_valid() || !terrain_pipeline.is_valid() || !sampler.is_valid()) {
		shader_error = "pipeline_or_sampler_allocation_failed";
		return false;
	}
	return true;
}

void AerialPerspective::update_height_mips(RID &source, RID &mips, RID terrain) {
	if (source == terrain) {
		return;
	}
	RD *rd = RD::get_singleton();
	if (max_shader.is_null()) {
		max_program.initialize(Vector<String>({ "" }));
		max_version = max_program.version_create();
		max_shader = max_program.version_get_shader(max_version, 0);
		max_pipeline = rd->compute_pipeline_create(max_shader);
	}
	if (mips.is_valid()) {
		rd->free_rid(mips);
	}
	const auto src = rd->texture_get_format(terrain);
	RD::TextureFormat fmt;
	fmt.width = src.width;
	fmt.height = src.height;
	fmt.format = RD::DATA_FORMAT_R32_SFLOAT;
	fmt.mipmaps = 4;
	fmt.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	mips = rd->texture_create(fmt, RD::TextureView());
	RID previous = terrain;
	for (unsigned i = 0; i < fmt.mipmaps; ++i) {
		RID dst = rd->texture_create_shared_from_slice(RD::TextureView(), mips, 0, i);
		RID set = UniformSetCacheRD::get_singleton()->get_cache(max_shader, 0,
				RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, previous })),
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, dst));
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, max_pipeline);
		rd->compute_list_bind_uniform_set(list, set, 0);
		rd->compute_list_dispatch_threads(list, MAX(1u, fmt.width >> i), MAX(1u, fmt.height >> i), 1);
		rd->compute_list_end();
		previous = dst;
	}
	source = terrain;
}

bool AerialPerspective::render_view(const RenderDataRD *p_data, Ref<View> view, int p_eye) {
	Environment *env = environments.getptr(p_data->environment);
	if (!env || !env->enabled || env->source.is_null()) {
		view->free_data();
		return false;
	}
	if (view->width != env->width) {
		view->free_data();
		view->width = env->width;
	}
	view->environment = p_data->environment;
	view->probe = p_data->reflection_probe;
	view->capture_face = p_data->reflection_probe.is_valid() ? p_data->reflection_probe_pass : -1;
	view->eye = p_eye;
	view->origin = p_data->scene_data->cam_transform.origin;
	Projection correction;
	correction.set_depth_correction(p_data->scene_data->flip_y, true);
	correction.add_jitter_offset(p_data->scene_data->taa_jitter);
	Projection projection = correction * (p_data->scene_data->view_count > 1 ? p_data->scene_data->view_projection[p_eye] : p_data->scene_data->cam_projection);
	view->projection = projection;
	view->orthographic = p_data->scene_data->cam_orthogonal;
	ViewUniform data = {};
	MaterialStorage::store_camera(projection.inverse(), data.inverse_projection);
	MaterialStorage::store_transform(p_data->scene_data->cam_transform, data.world_from_view);
	for (int c = 0; c < 3; c++) {
		data.origin_orthographic[c] = view->origin[c];
		data.radiance_scale[c] = env->scale[c];
		data.eye_offset[c] = p_data->scene_data->view_count > 1 ? p_data->scene_data->view_eye_offset[p_eye][c] : 0;
	}
	data.origin_orthographic[3] = p_data->scene_data->cam_orthogonal ? 1 : 0;
	data.radiance_scale[3] = env->extinction_and_start.w;
	const Ref<RenderSceneBuffersRD> &buffers = p_data->render_buffers;
	RID terrain = p_data->reflection_probe.is_null() ? buffers->get_atmosphere_terrain() : RID();
	const RID horizon_rid = env->accepted.get("horizon", RID());
	const RID horizon = horizon_rid.is_valid() ? TextureStorage::get_singleton()->texture_get_rd_texture(horizon_rid, false) : RID();
	const bool near_grid = terrain.is_valid() && RD::get_singleton()->texture_is_valid(terrain);
	const bool has_terrain = near_grid || horizon.is_valid();
	if (horizon.is_valid()) {
		const Vector4 rect = env->accepted["horizon_rect"];
		for (int i = 0; i < 4; ++i) {
			data.horizon_rect[i] = rect[i];
		}
		data.terrain_heights[3] = env->accepted["horizon_height"];
	}
	if (near_grid) {
		const Vector4 rect = buffers->get_atmosphere_terrain_rect();
		const Vector2 heights = buffers->get_atmosphere_height_range();
		for (int i = 0; i < 4; ++i) {
			data.terrain_rect[i] = rect[i];
		}
		data.terrain_heights[0] = heights.x;
		data.terrain_heights[1] = heights.y;
	}
	data.terrain_heights[2] = view->width == 64 ? 8 : (view->width == 48 ? 4 : 2);
	const RID cloud = RenderSceneDataRD::cloud_plate_resources(p_data->environment, data.cloud_control, data.cloud_origin);
	const uint64_t receivers[] = { near_grid ? terrain.get_id() : 0, horizon.get_id(), cloud.get_id() };
	const Size2i internal = p_data->render_buffers->get_internal_size(), target = p_data->render_buffers->get_target_size();
	int32_t dimensions[] = { internal.x, internal.y, target.x, target.y, int32_t(p_data->reflection_probe_pass) };
	PackedByteArray key;
	ERR_FAIL_COND_V(key.resize(sizeof(data) + sizeof(dimensions) + sizeof(receivers)) != OK, false);
	uint8_t *key_ptr = key.ptrw();
	ERR_FAIL_NULL_V(key_ptr, false);
	memcpy(key_ptr, &data, sizeof(data));
	memcpy(key_ptr + sizeof(data), dimensions, sizeof(dimensions));
	memcpy(key_ptr + sizeof(data) + sizeof(dimensions), receivers, sizeof(receivers));
	// A view skipped for an even number of frames can see the same ping-pong
	// RID with different transmittance. Only static plates permit view reuse.
	if (data.cloud_control[0] != 2.0f && view->revision == env->revision && view->key == key && view->state == "READY") {
		return true;
	}
	view->state = "PENDING";
	view->reason = String();
	if (!initialize()) {
		view->reason = shader_error;
		fail(*env, p_data->environment, shader_error);
		view->state = "FAILED";
		return false;
	}
	RD *rd = RD::get_singleton();
	if (view->volumes[0].is_null()) {
		RD::TextureFormat format;
		format.texture_type = RD::TEXTURE_TYPE_3D;
		format.width = view->width;
		format.height = format.width;
		format.depth = format.width / 2;
		format.array_layers = 1;
		format.mipmaps = 1;
		format.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		format.usage_bits = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		for (int i = 0; i < 2; i++) {
#ifdef TESTS_ENABLED
			if (i == 1 && ap_test_failure("volume")) {
				// Inject an allocator's invalid return after one real allocation,
				// so the existing branch must also release partial resources.
				view->volumes[i] = RID();
				continue;
			}
#endif
			view->volumes[i] = rd->texture_create(format, RD::TextureView());
		}

		if (!view->volumes[0].is_valid() || !view->volumes[1].is_valid()) {
			fail(*env, p_data->environment, "view_allocation_failed");
			view->state = "FAILED";
			view->reason = "view_allocation_failed";
			return false;
		}
	}
	const int back = 1 - view->front;
	// Use a 6-slot persistent UBO ring (per probe face for serial 6-face captures,
	// double-buffered for main views) and Environment-scoped medium_buffer so RD
	// avoids per-frame UBO alloc/free churn while keeping 100% UniformSetCacheRD hits.
	const int ubo_slot = (view->capture_face >= 0) ? (view->capture_face % 6) : ((view->uniform_cursor++) & 1);
	if (view->uniform_buffers[ubo_slot].is_null()) {
		view->uniform_buffers[ubo_slot] = rd->uniform_buffer_create(sizeof(data), Span<uint8_t>(reinterpret_cast<uint8_t *>(&data), sizeof(data)));
	} else {
		rd->buffer_update(view->uniform_buffers[ubo_slot], 0, sizeof(data), &data);
	}
#ifdef TESTS_ENABLED
	if (ap_test_failure("uniform")) {
		if (env->medium_buffer.is_valid()) {
			rd->free_rid(env->medium_buffer);
		}
		env->medium_buffer = RID();
		env->medium_buffer_revision = 0;
	} else
#endif
			if (env->medium_buffer.is_null()) {
		env->medium_buffer = rd->uniform_buffer_create(sizeof(env->medium), Span<uint8_t>(reinterpret_cast<uint8_t *>(env->medium), sizeof(env->medium)));
		env->medium_buffer_revision = env->revision;
	} else if (env->medium_buffer_revision != env->revision) {
		rd->buffer_update(env->medium_buffer, 0, sizeof(env->medium), env->medium);
		env->medium_buffer_revision = env->revision;
	}
	if (!view->uniform_buffers[ubo_slot].is_valid() || !env->medium_buffer.is_valid()) {
		fail(*env, p_data->environment, "view_uniform_allocation_failed");
		view->state = "FAILED";
		return false;
	}
	RD::Uniform u[8];
	for (int i = 0; i < 2; i++) {
		u[i].binding = i;
		u[i].uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		u[i].append_id(sampler);
		u[i].append_id(i == 0 ? env->source->get_transmittance() : env->source->get_multiscatter());
	}
	u[2].binding = 2;
	u[2].uniform_type = RD::UNIFORM_TYPE_IMAGE;
	u[2].append_id(view->volumes[back]);
	u[3].binding = 3;
	u[3].uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	u[3].append_id(env->medium_buffer);
	u[4].binding = 4;
	u[4].uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
	u[4].append_id(view->uniform_buffers[ubo_slot]);
	u[5].binding = 5;
	u[5].uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	if (near_grid) {
		update_height_mips(view->terrain_source, view->terrain_mips, terrain);
	}
	if (horizon.is_valid()) {
		update_height_mips(view->horizon_source, view->horizon_mips, horizon);
	}
	auto &maps = view->height_maps;
	maps.terrain = near_grid ? view->terrain_mips : RID();
	maps.horizon = horizon.is_valid() ? view->horizon_mips : RID();
	memcpy(maps.relief.rect, data.terrain_rect, sizeof(maps.relief.rect));
	memcpy(maps.relief.horizon_rect, data.horizon_rect, sizeof(maps.relief.horizon_rect));
	memcpy(maps.relief.heights, data.terrain_heights, sizeof(maps.relief.heights));
	u[5].append_id(sampler);
	u[5].append_id(near_grid ? view->terrain_mips : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_BLACK));
	u[6].binding = 6;
	u[6].uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u[6].append_id(data.cloud_control[0] == 2 ? sampler : MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED));
	u[6].append_id(cloud);
	u[7].binding = 7;
	u[7].uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u[7].append_id(sampler);
	u[7].append_id(horizon.is_valid() ? view->horizon_mips : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_BLACK));
	RID set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0, u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7]);
	if (!set.is_valid()) {
		fail(*env, p_data->environment, "view_uniform_set_failed");
		view->state = "FAILED";
		return false;
	}
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) {
		rd->capture_timestamp("AerialPerspective/begin");
	}
	RD::ComputeListID list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, has_terrain ? terrain_pipeline : pipeline);
	rd->compute_list_bind_uniform_set(list, set, 0);
	rd->compute_list_dispatch(list, view->width / 8, view->width / 8, 1);
	rd->compute_list_end();
	if (profile) {
		rd->capture_timestamp("AerialPerspective/end");
	}
	// The same texture RID is subsequently bound as sampled data, so RD's
	// resource graph emits the storage-write -> fragment-read dependency. This
	// also orders a serial probe face before the pool's next compute overwrite.
	view->front = back;
	view->key = key;
	view->revision = env->revision;
	view->generation = env->generation;
	view->state = "READY";
	++view->dispatches;
	++total_dispatches;
	env->state = "READY";
	return true;
}

void AerialPerspective::prepare(const RenderDataRD *p_data) {
	current[0].unref();
	current[1].unref();
	ERR_FAIL_NULL(p_data);
	ERR_FAIL_COND(p_data->render_buffers.is_null());
	Environment *env = environments.getptr(p_data->environment);
	if (!env || !env->enabled) {
		if (p_data->reflection_probe.is_valid()) {
			if (capture_view.is_valid()) {
				capture_view->free_data();
			}
		} else {
			for (const StringName &scope : { SNAME("aerial_perspective_0"), SNAME("aerial_perspective_1") }) {
				if (p_data->render_buffers->has_custom_data(scope)) {
					p_data->render_buffers->get_custom_data(scope)->free_data();
				}
			}
		}
		return;
	}
	if (p_data->reflection_probe.is_valid()) {
		if (capture_view.is_null()) {
			capture_view.instantiate();
		}
		// Only one face renders at a time in the native ONCE/ALWAYS pipeline.
		if (render_view(p_data, capture_view, 0)) {
			current[0] = capture_view;
		}
		return;
	}
	for (uint32_t eye = 0; eye < MIN(p_data->scene_data->view_count, 2u); eye++) {
		const StringName scope = eye == 0 ? SNAME("aerial_perspective_0") : SNAME("aerial_perspective_1");
		Ref<View> view;
		if (p_data->render_buffers->has_custom_data(scope)) {
			view = p_data->render_buffers->get_custom_data(scope);
		}
		if (view.is_null()) {
			view.instantiate();
			p_data->render_buffers->set_custom_data(scope, view);
		}
		if (render_view(p_data, view, eye)) {
			current[eye] = view;
		}
	}
}
const AerialPerspective::HeightMaps &AerialPerspective::get_height_maps() const {
	static const HeightMaps empty;
	return current[0].is_valid() && current[0]->state == "READY" ? current[0]->height_maps : empty;
}

RID AerialPerspective::get_texture(int p_eye) const {
	if (p_eye >= 0 && p_eye < 2 && current[p_eye].is_valid() && current[p_eye]->state == "READY") {
		return current[p_eye]->volumes[current[p_eye]->front];
	}
	return TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK);
}
Vector4 AerialPerspective::get_extinction_and_start(RID p_environment) const {
	const Environment *env = environments.getptr(p_environment);
	return env ? env->extinction_and_start : Vector4(1, 1, 1, 32);
}
Vector4 AerialPerspective::get_parameters() const {
	Vector4 result;
	for (int i = 0; i < 2; i++) {
		if (current[i].is_valid() && current[i]->state == "READY") {
			result[i] = 1;
		}
	}
	if (current[0].is_valid()) {
		const Environment *env = environments.getptr(current[0]->environment);
		if (env) {
			result.z = env->debug;
		}
	}
	return result;
}
Dictionary AerialPerspective::get_state(RID p_environment) const {
	const Environment *env = environments.getptr(p_environment);
	return env ? env->accepted.duplicate(true) : Dictionary();
}
// Read only the final 1x1 meter, asynchronously, for timing-enabled HUDs.
void AerialPerspective::measure_exposure(RID environment, RID meter, float scale) {
	Environment *env = environments.getptr(environment);
	if (!env || !env->measure || meter.is_null()) {
		return;
	}
	const uint64_t now = OS::get_singleton()->get_ticks_msec();
	if (now - env->last_meter < 250) {
		return;
	}
	env->last_meter = now;
	RD::get_singleton()->texture_get_data_async(meter, 0, callable_mp_static(&AerialPerspective::receive_meter).bind(environment, scale));
}

void AerialPerspective::receive_meter(PackedByteArray data, RID environment, float scale) {
	if (!singleton || data.size() < 4) {
		return;
	}
	Environment *env = singleton->environments.getptr(environment);
	if (!env || !env->measure) {
		return;
	}
	float luma;
	memcpy(&luma, data.ptr(), sizeof(luma));
	if (luma > 0 && scale > 0) {
		env->adapted_ev = Math::log(scale / luma) / Math::log(2.f);
	}
}

Dictionary AerialPerspective::get_status(RID p_environment) const {
	Dictionary result = get_capabilities();
	const Environment *env = environments.getptr(p_environment);
	if (env) {
		if (env->measure) {
			result["adapted_ev"] = env->adapted_ev;
		}
		result["dimensions"] = Vector3i(env->width, env->width, env->width / 2);
		result["volume_pair_bytes"] = int64_t(env->width * env->width * env->width * 8);
	}
	result["state"] = env ? env->state : String("DISABLED");
	result["reason"] = env ? env->reason : String();
	result["generation"] = env ? env->generation : int64_t(0);
	if (env && env->state == "FAILED") {
		result["error"] = "RENDER-AP-FAILED";
	}
	Array records;
	uint64_t bytes = 0, total_bytes = 0;
	HashSet<const PhysicalAtmosphereLut *> sources;
	uint64_t source_bytes = 0;
	for (const KeyValue<RID, Environment> &entry : environments) {
		if (entry.value.source.is_valid() && !sources.has(entry.value.source.ptr())) {
			sources.insert(entry.value.source.ptr());
			source_bytes += (256 * 64 * 8 + 32 * 32 * 16);
		}
	}
	for (View *view : views) {
		uint64_t allocated = 0;
		for (RID texture : view->volumes) {
			if (texture.is_valid()) {
				allocated += view->width * view->width * view->width * 4;
			}
		}
		total_bytes += allocated;
		if (view->environment != p_environment) {
			continue;
		}
		bytes += allocated;
		Dictionary record;
		record["view_id"] = int64_t(view->get_instance_id());
		record["kind"] = view->capture_face < 0 ? "main" : "capture";
		record["eye"] = view->eye;
		record["capture_face"] = view->capture_face;
		record["probe"] = view->probe;
		record["environment_generation"] = view->generation;
		record["projection"] = view->projection;
		record["orthographic"] = view->orthographic;
		record["state"] = (env && env->enabled && view->revision != env->revision) ? String("PENDING") : view->state;
		record["reason"] = view->reason;
		record["bytes"] = int64_t(allocated);
		record["dispatches"] = int64_t(view->dispatches);
		record["origin"] = view->origin;
		record["texture"] = view->state == "READY" ? view->volumes[view->front] : RID();
		records.push_back(record);
	}
	result["views"] = records;
	result["bytes"] = int64_t(bytes);
	result["total_bytes"] = int64_t(total_bytes);
	result["source_bytes"] = int64_t(source_bytes);
	result["total_dispatches"] = int64_t(total_dispatches);
	result["source_copies"] = 0;
	result["source_generation"] = env && env->source.is_valid() ? env->source_generation : int64_t(0);
	result["scene_depth_copies"] = int64_t(scene_depth_copies);
	result["scene_depth_copy_resolves"] = int64_t(scene_depth_copy_resolves);
	return result;
}
} // namespace RendererRD
