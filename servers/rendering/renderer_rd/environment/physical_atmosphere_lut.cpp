/**************************************************************************/
/*  physical_atmosphere_lut.cpp                                           */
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

#include "physical_atmosphere_lut.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/environment/atmosphere_shader_library.h"
#include "servers/rendering/renderer_rd/environment/sky_artistic_grading.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/storage/environment_storage.h"

namespace {
enum Kernel {
	TRANSMITTANCE,
	MULTISCATTER,
	DISTANT,
	KERNEL_COUNT,
};
constexpr const char *names[] = { "TransmittanceLutCS", "MultiScatterLutCS", "DistantSkyReduceCS" };
RID shaders[KERNEL_COUNT], pipelines[KERNEL_COUNT], sampler;

constexpr const char *params_block = R"GLSL(
layout(std140, set = 0, binding = 0) uniform AtmosphereParams {
	vec4 planet;
	vec4 rayleigh;
	vec4 mie_scattering;
	vec4 mie_absorption;
	vec4 mie_shape_absorption;
	vec4 absorption;
	vec4 art_absorption;
	vec4 sun;
} params;
)GLSL";

// The two dirty-frame passes share the altitude/direction quadrature.
// Each altitude row stores 20 midpoint records for 64 rays, then the endpoints.
constexpr uint32_t ray_table_bytes = 32 * (2 * 20 + 2) * 64 * 4 * sizeof(float);
constexpr const char *ray_table_layout = R"GLSL(
struct RayStep {
	vec4 weight_and_horizon[64];
	vec4 lookup_geometry[64];
};
struct RayRow {
	RayStep steps[20];
	vec4 throughput_and_dt[64];
	vec4 bounce_and_length[64];
};
layout(std430, set = 0, binding = 5) RAY_ACCESS buffer RayWeights {
	RayRow rays[];
};
)GLSL";

constexpr const char *trans_main = R"GLSL(
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 1) uniform writeonly image2D output_lut;
layout(std430, set = 0, binding = 2) writeonly buffer LinearTrans {
	vec4 trans[];
};
// All 32 solar zenith columns share the same 20 midpoint samples along a
// given altitude/direction ray. Cache the medium-only weights once per ray.
void store_ray_weights(ivec2 xy) {
	uint lane = uint(xy.x), row = uint(xy.y);
	float r = planet_radius() + (float(row) + 0.5) * (atmosphere_height() / 32.0);
	float mu = 1.0 - 2.0 * (float(lane) + 0.5) / 64.0;
	float len = ray_length(r, mu), dt = len / 20.0;
	vec3 T = vec3(1.0);
	float bot = planet_radius(), top = top_radius();
	float H = max(sqrt(max(fma(top, top, -bot * bot), 0.0)), EPS);
	vec3 F = vec3(0.0);
	for (int i = 0; i < 20; ++i) {
		float nr = radius_at(r, mu, (float(i) + 0.5) * dt);
		vec3 scat, ext, rs, ms;
		medium(nr - planet_radius(), scat, ext, rs, ms);
		float rho = sqrt(max(fma(nr, nr, -bot * bot), 0.0));
		float dmin = top - nr;
		float span = rho + H - dmin;
		vec3 step_weight = T * scat * dt;
		F += step_weight;
		rays[row].steps[i].weight_and_horizon[lane] = vec4(step_weight, rho);
		rays[row].steps[i].lookup_geometry[lane] = vec4(rho / H, span > EPS ? 1.0 / span : 0.0, dmin, fma(top, top, -nr * nr));
		T *= exp(-ext * dt);
	}
	rays[row].throughput_and_dt[lane] = vec4(T, dt);
	rays[row].bounce_and_length[lane] = vec4(F, len);
}
// Metal imageStore can truncate float to half. Round once to a representable
// value before the store so square decoding keeps both sides of every bin.
vec3 round_to_half(vec3 x) {
	uvec3 bits = floatBitsToUint(x);
	vec3 normal = uintBitsToFloat((bits + 4095u + ((bits >> 13u) & 1u)) & ~8191u);
	return mix(normal, roundEven(x * 16777216.0) / 16777216.0, lessThan(x, vec3(0.00006103515625)));
}
void main() {
	ivec2 xy = ivec2(gl_GlobalInvocationID.xy);
	if (xy.x < 64 && xy.y < 32)
		store_ray_weights(xy);
	vec2 uv = (vec2(xy) + 0.5) / vec2(256, 64);
	float bot = planet_radius(), top = top_radius();
	float H = max(atmosphere_sqrt(max(fma(top, top, -(bot * bot)), 0.0)), EPS);
	float rho = H * uv.y;
	float r = atmosphere_sqrt(fma(rho, rho, bot * bot));
	float d = fma(uv.x, (rho + H) - (top - r), top - r);
	float mu = d > 0.0 ? clamp(fma(-d, d, fma(H, H, -(rho * rho))) / (2.0 * r * d), -1.0, 1.0) : 1.0;
	float dt = ray_length(r, mu) / 40.0;
	vec3 depth = vec3(0.0);
	for (int i = 0; i < 40; ++i) {
		vec3 scat, ext, rs, ms;
		medium(radius_at(r, mu, (float(i) + 0.5) * dt) - bot, scat, ext, rs, ms);
		depth = fma(ext, vec3(dt), depth);
	}
	vec3 linear_t = exp(-depth);
	// Replicate the one-texel border so all four bilinear loads are in range.
	int cell = xy.x + 1 + (xy.y + 1) * 258;
	vec4 value = vec4(linear_t, 1.0);
	trans[cell] = value;
	int dx = xy.x == 0 ? -1 : (xy.x == 255 ? 1 : 0), dy = xy.y == 0 ? -258 : (xy.y == 63 ? 258 : 0);
	if (dx != 0)
		trans[cell + dx] = value;
	if (dy != 0) {
		trans[cell + dy] = value;
		if (dx != 0)
			trans[cell + dx + dy] = value;
	}
	imageStore(output_lut, xy, vec4(round_to_half(sqrt(linear_t)), 1.0));
}
)GLSL";

constexpr const char *multi_main = R"GLSL(
layout(local_size_x = 64) in;
layout(rgba32f, set = 0, binding = 1) uniform writeonly image2D output_lut;
shared vec3 light[64];
shared vec3 bounce[64];
layout(std430, set = 0, binding = 2) readonly buffer LinearTrans {
	vec4 trans[];
};
// The transient linear table gives the same bilinear filtering as Core even
// at the terminator, where filtering sqrt(T) before squaring biases the result.
vec3 sample_transmittance(vec2 uv) {
	vec2 pos = clamp(uv, vec2(0.0), vec2(1.0)) * vec2(256.0, 64.0) + 0.5;
	ivec2 cell = ivec2(pos);
	vec2 f = fract(pos);
	int i = cell.x + cell.y * 258;
	return mix(mix(trans[i].rgb, trans[i + 1].rgb, f.x), mix(trans[i + 258].rgb, trans[i + 259].rgb, f.x), f.y);
}
vec3 linear_trans(float r, float mu) {
	if (hits_ground(r, mu))
		return vec3(0.0);
	return sample_transmittance(trans_uv(r, mu));
}
vec3 ray_sample(uint row, uint lane, int i, float dt, float dir_sun, float start_sun) {
	vec4 weight = rays[row].steps[i].weight_and_horizon[lane];
	float along = fma((float(i) + 0.5) * dt, dir_sun, start_sun);
	if (along <= -weight.w)
		return vec3(0.0);
	vec4 geom = rays[row].steps[i].lookup_geometry[lane];
	float d = sqrt(max(fma(along, along, geom.w), 0.0)) - along;
	return weight.rgb * sample_transmittance(vec2((d - geom.z) * geom.y, geom.x));
}
void main() {
	uint lane = gl_LocalInvocationIndex;
	ivec2 xy = ivec2(gl_WorkGroupID.xy);
	vec2 uv = (vec2(xy) + 0.5) / 32.0;
	float sy = uv.x * 2.0 - 1.0;
	float r = planet_radius() + uv.y * atmosphere_height();
	float fi = (float(lane) + 0.5) / 64.0;
	float mu = 1.0 - 2.0 * fi;
	float dz = sqrt(1.0 - mu * mu) * sin(fi * 2.39996 * 64.0);
	float dir_sun = mu * sy + dz * sqrt(1.0 - sy * sy);
	uint row = uint(xy.y);
	vec4 endpoint = rays[row].throughput_and_dt[lane];
	float dt = endpoint.w;
	vec4 transfer = rays[row].bounce_and_length[lane];
	float len = transfer.w;
	vec3 L = vec3(0.0);
	// A segment wholly inside the planet's solar shadow has no direct source.
	float horizon = sqrt(max(fma(top_radius(), top_radius(), -planet_radius() * planet_radius()), 0.0));
	if (r * sy + max(0.0, len * dir_sun) > -horizon) {
		for (int i = 0; i < 20; i += 4) {
			L +=
				(ray_sample(row, lane, i, dt, dir_sun, r * sy) + ray_sample(row, lane, i + 1, dt, dir_sun, r * sy)) +
				(ray_sample(row, lane, i + 2, dt, dir_sun, r * sy) + ray_sample(row, lane, i + 3, dt, dir_sun, r * sy));
		}
	}
	L *= 1.0 / (4.0 * PI);
	if (hits_ground(r, mu)) {
		float nr = radius_at(r, mu, len), sun_mu = (len * dir_sun + r * sy) / nr;
		if (sun_mu > 0.0)
			L += endpoint.rgb * linear_trans(nr, sun_mu) * scale.rgb.xyz * (sun_mu / PI);
	}
	light[lane] = L;
	bounce[lane] = transfer.rgb;
	barrier();
	if (lane < 8u) {
		vec3 group_light = light[lane], group_bounce = bounce[lane];
		for (uint i = 8u; i < 64u; i += 8u) {
			group_light += light[lane + i];
			group_bounce += bounce[lane + i];
		}
		light[lane] = group_light;
		bounce[lane] = group_bounce;
	}
	barrier();
	if (lane == 0u) {
		for (uint i = 1u; i < 8u; ++i) {
			light[0] += light[i];
			bounce[0] += bounce[i];
		}
		vec3 f = bounce[0] / 64.0, f2 = f * f;
		imageStore(output_lut, xy, vec4(light[0] / 64.0 * (1.0 + f + f2 + f * f2 + f2 * f2), 1.0));
	}
}
)GLSL";

constexpr const char *distant_main = R"GLSL(
layout(local_size_x = 64) in;
layout(rgba16f, set = 0, binding = 1) uniform writeonly image2D output_lut;
layout(std430, set = 0, binding = 4) writeonly buffer Reduced {
	vec4 radiance;
} result;
shared vec3 light[64];
float random_fraction(inout uint seed) {
	seed = seed * 196314165u + 907633515u;
	return float(seed >> 9u) / 8388608.0;
}
void main() {
	uint lane = gl_LocalInvocationIndex, i = lane % 8u, j = lane / 8u;
	// Advance Core's FRandomStream to the first sample of stratum (i,j)
	// by exponentiating the affine recurrence for two draws per stratum.
	uint seed = 0xDE4DC0DEu, mul = 196314165u, add = 907633515u;
	for (uint n = 2u * (i * 8u + j); n != 0u; n >>= 1u) {
		if ((n & 1u) != 0u)
			seed = mul * seed + add;
		add *= mul + 1u;
		mul *= mul;
	}
	float y = 1.0 - 2.0 * (float(i) + random_fraction(seed)) / 8.0;
	float phi = (float(j) + random_fraction(seed)) * (2.0 * PI / 8.0);
	float radius = sqrt(1.0 - y * y);
	vec3 dir = normalize(vec3(radius * cos(phi), y, radius * sin(phi)));
	float r = planet_radius() + 6.0;
	float dt = ray_length(r, dir.y) / 10.0;
	if (r > top_radius() && (dir.y >= 0.0 || r * r * (dir.y * dir.y - 1.0) + top_radius() * top_radius() < 0.0))
		dt = 0.0;
	vec3 s = sun_direction(), m = moon_direction(), T = vec3(1.0), L = vec3(0.0);
	for (int k = 0; k < 10; ++k) {
		float t = (float(k) + 0.3) * dt, nr = radius_at(r, dir.y, t);
		vec3 ext;
		vec2 phase = vec2(1.0 / (4.0 * PI));
		vec3 source = atmosphere_sample_source(nr, max(0.0, nr - planet_radius()), (t * dot(dir, s) + r * s.y) / nr,
											   (t * dot(dir, m) + r * m.y) / nr, phase, phase, ext);
		vec3 step_T = exp(-ext * dt);
		L += T * source * (1.0 - step_T) / max(ext, vec3(EPS));
		T *= step_T;
	}
	light[lane] = L * sky_art_multiplier(dir, s);
	for (uint s = 32u; s > 0u; s >>= 1u) {
		barrier();
		if (lane < s)
			light[lane] += light[lane + s];
	}
	if (lane == 0u) {
		vec4 value = vec4(light[0] * (1.0 / 64.0) * scale.rgb.xyz, 1.0);
		result.radiance = value;
		imageStore(output_lut, ivec2(0), min(value, vec4(65504.0)));
	}
}
)GLSL";

bool initialize() {
	if (sampler.is_valid()) {
		return true;
	}
	RD *rd = RD::get_singleton();
	const char *bodies[] = { trans_main, multi_main, distant_main };
	for (int kernel = 0; kernel < KERNEL_COUNT; kernel++) {
		String source = String("#version 450\n") + params_block;
		if (kernel != TRANSMITTANCE) {
			source += "layout(push_constant,std430) uniform Scale { vec4 rgb; } scale;\n";
		}
		if (kernel == DISTANT) {
			source += "#define ART_BINDING 5\n";
			source += SKY_ARTISTIC_GRADING_GLSL;
			source += "layout(set=0,binding=2) uniform sampler2D transmittance_lut;\n";
			source += "layout(set=0,binding=3) uniform sampler2D multiscatter_lut;\n";
		} else {
			source += "#define ATMOSPHERE_MEDIUM_ONLY\n";
			source += kernel == TRANSMITTANCE ? "#define RAY_ACCESS writeonly\n" : "#define RAY_ACCESS readonly\n";
			source += ray_table_layout;
		}
		source += ATMOSPHERE_SHADER_LIBRARY;
		source += bodies[kernel];
		String error;
		RD::ShaderStageSPIRVData stage;
		stage.shader_stage = RD::SHADER_STAGE_COMPUTE;
		stage.spirv = rd->shader_compile_spirv_from_source(stage.shader_stage, source, RD::SHADER_LANGUAGE_GLSL, &error);
		if (stage.spirv.is_empty()) {
			PhysicalAtmosphereLut::free_programs();
			ERR_FAIL_V_MSG(false, error);
		}
		Vector<RD::ShaderStageSPIRVData> stages;
		stages.push_back(stage);
		shaders[kernel] = rd->shader_create_from_spirv(stages, names[kernel]);
		pipelines[kernel] = rd->compute_pipeline_create(shaders[kernel]);
		if (pipelines[kernel].is_null()) {
			PhysicalAtmosphereLut::free_programs();
			ERR_FAIL_V_MSG(false, String("Could not create atmosphere compute pipeline: ") + names[kernel]);
		}
	}
	RD::SamplerState state;
	state.min_filter = state.mag_filter = RD::SAMPLER_FILTER_LINEAR;
	state.repeat_u = state.repeat_v = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
	sampler = rd->sampler_create(state);
	if (sampler.is_null()) {
		PhysicalAtmosphereLut::free_programs();
		return false;
	}
	return true;
}

RID texture(int p_width, int p_height, RD::DataFormat p_format) {
	RD::TextureFormat format;
	format.width = p_width;
	format.height = p_height;
	format.format = p_format;
	format.usage_bits = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	return RD::get_singleton()->texture_create(format, RD::TextureView());
}

RD::Uniform binding(int p_index, RD::UniformType p_type, RID p_id) {
	RD::Uniform u;
	u.binding = p_index;
	u.uniform_type = p_type;
	if (p_type == RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
		u.append_id(sampler);
	}
	u.append_id(p_id);
	return u;
}

bool dispatch(Kernel p_kernel, const LocalVector<RD::Uniform> &p_uniforms, const Vector3 &p_scale, int p_x, int p_y) {
	RD *rd = RD::get_singleton();
	RID set = UniformSetCacheRD::get_singleton()->get_cache_vec(shaders[p_kernel], 0, p_uniforms);
	ERR_FAIL_COND_V(set.is_null(), false);
	const float scale[4] = { float(p_scale.x), float(p_scale.y), float(p_scale.z), 0 };
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) {
		rd->capture_timestamp(String(names[p_kernel]) + "/begin");
	}
	RD::ComputeListID list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, pipelines[p_kernel]);
	rd->compute_list_bind_uniform_set(list, set, 0);
	if (p_kernel != TRANSMITTANCE) {
		rd->compute_list_set_push_constant(list, scale, sizeof(scale));
	}
	rd->compute_list_dispatch(list, p_x, p_y, 1);
	rd->compute_list_end();
	if (profile) {
		rd->capture_timestamp(String(names[p_kernel]) + "/end");
	}
	return true;
}
} // namespace

bool PhysicalAtmosphereLut::bake_medium(const PackedFloat32Array &p_medium, const Vector3 &p_albedo) {
	ERR_FAIL_COND_V(p_medium.size() != 32 || params_buffer.is_valid(), false);
	ERR_FAIL_COND_V(!initialize(), false);
	RD *rd = RD::get_singleton();
	grading_buffer = rd->uniform_buffer_create(sizeof(grade), Span<uint8_t>((const uint8_t *)grade, sizeof(grade)));
	params_buffer = rd->uniform_buffer_create(128, Span<uint8_t>((const uint8_t *)p_medium.ptr(), 128));
	transmittance = texture(256, 64, RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
	multiscatter = texture(32, 32, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
	LocalVector<RD::Uniform> uniforms;
	uniforms.push_back(binding(0, RD::UNIFORM_TYPE_UNIFORM_BUFFER, params_buffer));
	uniforms.push_back(binding(1, RD::UNIFORM_TYPE_IMAGE, transmittance));
	const RID linear_transmittance = rd->storage_buffer_create(258 * 66 * 4 * sizeof(float));
	uniforms.push_back(binding(2, RD::UNIFORM_TYPE_STORAGE_BUFFER, linear_transmittance));
	const RID ray_weights = rd->storage_buffer_create(ray_table_bytes);
	uniforms.push_back(binding(5, RD::UNIFORM_TYPE_STORAGE_BUFFER, ray_weights));
	if (!dispatch(TRANSMITTANCE, uniforms, Vector3(), 32, 8)) {
		rd->free_rid(ray_weights);
		rd->free_rid(linear_transmittance);
		return false;
	}
	uniforms[1] = binding(1, RD::UNIFORM_TYPE_IMAGE, multiscatter);
	const bool ok = dispatch(MULTISCATTER, uniforms, p_albedo, 32, 32);
	rd->free_rid(ray_weights);
	rd->free_rid(linear_transmittance);
	return ok;
}

bool PhysicalAtmosphereLut::reduce_distant(const PackedFloat32Array &p_medium, const Vector3 &p_gain, RID p_env) {
	ERR_FAIL_COND_V(p_medium.size() != 32 || multiscatter.is_null(), false);
	RD *rd = RD::get_singleton();
	if (distant_buffer.is_null()) {
		distant_texture = texture(1, 1, RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
		distant_buffer = rd->storage_buffer_create(16);
	}
	auto art = RendererEnvironmentStorage::get_singleton()->environment_get_sky_art(p_env);
	float packed[12] = { float(art.zenith.x), float(art.zenith.y), float(art.zenith.z), 0.0f, float(art.horizon.x), float(art.horizon.y), float(art.horizon.z), art.horizon_power, float(art.azimuth.x), float(art.azimuth.y), float(art.azimuth.z), 0.0f };
	if (memcmp(packed, grade, sizeof(grade)) != 0) {
		memcpy(grade, packed, sizeof(grade));
		rd->buffer_update(grading_buffer, 0, sizeof(grade), grade);
		++grading_revision;
	}
	rd->buffer_update(params_buffer, 0, 128, p_medium.ptr());
	LocalVector<RD::Uniform> uniforms;
	uniforms.push_back(binding(0, RD::UNIFORM_TYPE_UNIFORM_BUFFER, params_buffer));
	uniforms.push_back(binding(1, RD::UNIFORM_TYPE_IMAGE, distant_texture));
	uniforms.push_back(binding(2, RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, transmittance));
	uniforms.push_back(binding(3, RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, multiscatter));
	uniforms.push_back(binding(4, RD::UNIFORM_TYPE_STORAGE_BUFFER, distant_buffer));
	uniforms.push_back(binding(5, RD::UNIFORM_TYPE_UNIFORM_BUFFER, grading_buffer));
	return dispatch(DISTANT, uniforms, p_gain, 1, 1);
}

void PhysicalAtmosphereLut::_bind_methods() {
	ClassDB::bind_method(D_METHOD("bake_medium", "medium", "ground_albedo"), &PhysicalAtmosphereLut::bake_medium);
	ClassDB::bind_method(D_METHOD("reduce_distant", "medium", "gain", "environment"), &PhysicalAtmosphereLut::reduce_distant, DEFVAL(RID()));
	ClassDB::bind_method(D_METHOD("get_transmittance"), &PhysicalAtmosphereLut::get_transmittance);
	ClassDB::bind_method(D_METHOD("get_multiscatter"), &PhysicalAtmosphereLut::get_multiscatter);
	ClassDB::bind_method(D_METHOD("get_distant_texture"), &PhysicalAtmosphereLut::get_distant_texture);
	ClassDB::bind_method(D_METHOD("get_distant_buffer"), &PhysicalAtmosphereLut::get_distant_buffer);
}

PhysicalAtmosphereLut::~PhysicalAtmosphereLut() {
	RD *rd = RD::get_singleton();
	if (!rd) {
		return;
	}
	for (RID rid : { transmittance, multiscatter, distant_texture, distant_buffer, params_buffer, grading_buffer }) {
		if (rid.is_valid()) {
			RS::get_singleton()->call_on_render_thread(callable_mp(rd, &RD::free_rid).bind(rid));
		}
	}
}

void PhysicalAtmosphereLut::free_programs() {
	RD *rd = RD::get_singleton();
	for (int kernel = 0; kernel < KERNEL_COUNT; kernel++) {
		if (shaders[kernel].is_valid()) {
			rd->free_rid(shaders[kernel]);
		}
		shaders[kernel] = RID();
		pipelines[kernel] = RID();
	}
	if (sampler.is_valid()) {
		rd->free_rid(sampler);
	}
	sampler = RID();
}
