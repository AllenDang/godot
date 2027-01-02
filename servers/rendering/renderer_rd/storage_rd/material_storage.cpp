/**************************************************************************/
/*  material_storage.cpp                                                  */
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

#include "material_storage.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/io/resource_loader.h"
#include "core/math/projection.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/renderer_rd/ange_unified/scene_shader_ange_unified.h"
#include "servers/rendering/renderer_rd/forward_clustered/scene_shader_forward_clustered.h"
#include "servers/rendering/renderer_rd/forward_mobile/scene_shader_forward_mobile.h"
#include "servers/rendering/renderer_rd/shader_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/storage/variant_converters.h"

#include <cstdio>
#include <cstdlib>

using namespace RendererRD;

///////////////////////////////////////////////////////////////////////////
// UBI helper functions

static void _fill_std140_variant_ubo_value(ShaderLanguage::DataType type, int p_array_size, const Variant &value, uint8_t *data, bool p_linear_color) {
	switch (type) {
		case ShaderLanguage::TYPE_BOOL: {
			uint32_t *gui = (uint32_t *)data;

			if (p_array_size > 0) {
				PackedInt32Array ba = value;
				for (int i = 0; i < ba.size(); i++) {
					ba.set(i, ba[i] ? 1 : 0);
				}
				write_array_std140<int32_t>(ba, gui, p_array_size, 4);
			} else {
				bool v = value;
				gui[0] = v ? 1 : 0;
			}
		} break;
		case ShaderLanguage::TYPE_BVEC2: {
			uint32_t *gui = (uint32_t *)data;

			if (p_array_size > 0) {
				PackedInt32Array ba = convert_array_std140<Vector2i, int32_t>(value);
				for (int i = 0; i < ba.size(); i++) {
					ba.set(i, ba[i] ? 1 : 0);
				}
				write_array_std140<Vector2i>(ba, gui, p_array_size, 4);
			} else {
				uint32_t v = value;
				gui[0] = v & 1 ? 1 : 0;
				gui[1] = v & 2 ? 1 : 0;
			}
		} break;
		case ShaderLanguage::TYPE_BVEC3: {
			uint32_t *gui = (uint32_t *)data;

			if (p_array_size > 0) {
				PackedInt32Array ba = convert_array_std140<Vector3i, int32_t>(value);
				for (int i = 0; i < ba.size(); i++) {
					ba.set(i, ba[i] ? 1 : 0);
				}
				write_array_std140<Vector3i>(ba, gui, p_array_size, 4);
			} else {
				uint32_t v = value;
				gui[0] = (v & 1) ? 1 : 0;
				gui[1] = (v & 2) ? 1 : 0;
				gui[2] = (v & 4) ? 1 : 0;
			}
		} break;
		case ShaderLanguage::TYPE_BVEC4: {
			uint32_t *gui = (uint32_t *)data;

			if (p_array_size > 0) {
				PackedInt32Array ba = convert_array_std140<Vector4i, int32_t>(value);
				for (int i = 0; i < ba.size(); i++) {
					ba.set(i, ba[i] ? 1 : 0);
				}
				write_array_std140<Vector4i>(ba, gui, p_array_size, 4);
			} else {
				uint32_t v = value;
				gui[0] = (v & 1) ? 1 : 0;
				gui[1] = (v & 2) ? 1 : 0;
				gui[2] = (v & 4) ? 1 : 0;
				gui[3] = (v & 8) ? 1 : 0;
			}
		} break;
		case ShaderLanguage::TYPE_INT: {
			int32_t *gui = (int32_t *)data;

			if (p_array_size > 0) {
				const PackedInt32Array &iv = value;
				write_array_std140<int32_t>(iv, gui, p_array_size, 4);
			} else {
				int v = value;
				gui[0] = v;
			}
		} break;
		case ShaderLanguage::TYPE_IVEC2: {
			int32_t *gui = (int32_t *)data;

			if (p_array_size > 0) {
				const PackedInt32Array &iv = convert_array_std140<Vector2i, int32_t>(value);
				write_array_std140<Vector2i>(iv, gui, p_array_size, 4);
			} else {
				Vector2i v = convert_to_vector<Vector2i>(value);
				gui[0] = v.x;
				gui[1] = v.y;
			}
		} break;
		case ShaderLanguage::TYPE_IVEC3: {
			int32_t *gui = (int32_t *)data;

			if (p_array_size > 0) {
				const PackedInt32Array &iv = convert_array_std140<Vector3i, int32_t>(value);
				write_array_std140<Vector3i>(iv, gui, p_array_size, 4);
			} else {
				Vector3i v = convert_to_vector<Vector3i>(value);
				gui[0] = v.x;
				gui[1] = v.y;
				gui[2] = v.z;
			}
		} break;
		case ShaderLanguage::TYPE_IVEC4: {
			int32_t *gui = (int32_t *)data;

			if (p_array_size > 0) {
				const PackedInt32Array &iv = convert_array_std140<Vector4i, int32_t>(value);
				write_array_std140<Vector4i>(iv, gui, p_array_size, 4);
			} else {
				Vector4i v = convert_to_vector<Vector4i>(value);
				gui[0] = v.x;
				gui[1] = v.y;
				gui[2] = v.z;
				gui[3] = v.w;
			}
		} break;
		case ShaderLanguage::TYPE_UINT: {
			uint32_t *gui = (uint32_t *)data;

			if (p_array_size > 0) {
				const PackedInt32Array &iv = value;
				write_array_std140<uint32_t>(iv, gui, p_array_size, 4);
			} else {
				int v = value;
				gui[0] = v;
			}
		} break;
		case ShaderLanguage::TYPE_UVEC2: {
			uint32_t *gui = (uint32_t *)data;

			if (p_array_size > 0) {
				const PackedInt32Array &iv = convert_array_std140<Vector2i, int32_t>(value);
				write_array_std140<Vector2i>(iv, gui, p_array_size, 4);
			} else {
				Vector2i v = convert_to_vector<Vector2i>(value);
				gui[0] = v.x;
				gui[1] = v.y;
			}
		} break;
		case ShaderLanguage::TYPE_UVEC3: {
			uint32_t *gui = (uint32_t *)data;

			if (p_array_size > 0) {
				const PackedInt32Array &iv = convert_array_std140<Vector3i, int32_t>(value);
				write_array_std140<Vector3i>(iv, gui, p_array_size, 4);
			} else {
				Vector3i v = convert_to_vector<Vector3i>(value);
				gui[0] = v.x;
				gui[1] = v.y;
				gui[2] = v.z;
			}
		} break;
		case ShaderLanguage::TYPE_UVEC4: {
			uint32_t *gui = (uint32_t *)data;

			if (p_array_size > 0) {
				const PackedInt32Array &iv = convert_array_std140<Vector4i, int32_t>(value);
				write_array_std140<Vector4i>(iv, gui, p_array_size, 4);
			} else {
				Vector4i v = convert_to_vector<Vector4i>(value);
				gui[0] = v.x;
				gui[1] = v.y;
				gui[2] = v.z;
				gui[3] = v.w;
			}
		} break;
		case ShaderLanguage::TYPE_FLOAT: {
			float *gui = reinterpret_cast<float *>(data);

			if (p_array_size > 0) {
				const PackedFloat32Array &a = value;
				write_array_std140<float>(a, gui, p_array_size, 4);
			} else {
				float v = value;
				gui[0] = v;
			}
		} break;
		case ShaderLanguage::TYPE_VEC2: {
			float *gui = reinterpret_cast<float *>(data);

			if (p_array_size > 0) {
				const PackedFloat32Array &a = convert_array_std140<Vector2, float>(value);
				write_array_std140<Vector2>(a, gui, p_array_size, 4);
			} else {
				Vector2 v = convert_to_vector<Vector2>(value);
				gui[0] = v.x;
				gui[1] = v.y;
			}
		} break;
		case ShaderLanguage::TYPE_VEC3: {
			float *gui = reinterpret_cast<float *>(data);

			if (p_array_size > 0) {
				const PackedFloat32Array &a = convert_array_std140<Vector3, float>(value, p_linear_color);
				write_array_std140<Vector3>(a, gui, p_array_size, 4);
			} else {
				Vector3 v = convert_to_vector<Vector3>(value, p_linear_color);
				gui[0] = v.x;
				gui[1] = v.y;
				gui[2] = v.z;
			}
		} break;
		case ShaderLanguage::TYPE_VEC4: {
			float *gui = reinterpret_cast<float *>(data);

			if (p_array_size > 0) {
				const PackedFloat32Array &a = convert_array_std140<Vector4, float>(value, p_linear_color);
				write_array_std140<Vector4>(a, gui, p_array_size, 4);
			} else {
				Vector4 v = convert_to_vector<Vector4>(value, p_linear_color);
				gui[0] = v.x;
				gui[1] = v.y;
				gui[2] = v.z;
				gui[3] = v.w;
			}
		} break;
		case ShaderLanguage::TYPE_MAT2: {
			float *gui = reinterpret_cast<float *>(data);

			if (p_array_size > 0) {
				const PackedFloat32Array &a = value;
				int s = a.size();

				for (int i = 0, j = 0; i < p_array_size * 4; i += 4, j += 8) {
					if (i + 3 < s) {
						gui[j] = a[i];
						gui[j + 1] = a[i + 1];

						gui[j + 4] = a[i + 2];
						gui[j + 5] = a[i + 3];
					} else {
						gui[j] = 1;
						gui[j + 1] = 0;

						gui[j + 4] = 0;
						gui[j + 5] = 1;
					}
					gui[j + 2] = 0; // ignored
					gui[j + 3] = 0; // ignored
					gui[j + 6] = 0; // ignored
					gui[j + 7] = 0; // ignored
				}
			} else {
				Transform2D v = value;

				//in std140 members of mat2 are treated as vec4s
				gui[0] = v.columns[0][0];
				gui[1] = v.columns[0][1];
				gui[2] = 0; // ignored
				gui[3] = 0; // ignored

				gui[4] = v.columns[1][0];
				gui[5] = v.columns[1][1];
				gui[6] = 0; // ignored
				gui[7] = 0; // ignored
			}
		} break;
		case ShaderLanguage::TYPE_MAT3: {
			float *gui = reinterpret_cast<float *>(data);

			if (p_array_size > 0) {
				const PackedFloat32Array &a = convert_array_std140<Basis, float>(value);
				const Basis default_basis;
				const int s = a.size();

				for (int i = 0, j = 0; i < p_array_size * 9; i += 9, j += 12) {
					if (i + 8 < s) {
						gui[j] = a[i];
						gui[j + 1] = a[i + 1];
						gui[j + 2] = a[i + 2];
						gui[j + 3] = 0; // Ignored.

						gui[j + 4] = a[i + 3];
						gui[j + 5] = a[i + 4];
						gui[j + 6] = a[i + 5];
						gui[j + 7] = 0; // Ignored.

						gui[j + 8] = a[i + 6];
						gui[j + 9] = a[i + 7];
						gui[j + 10] = a[i + 8];
						gui[j + 11] = 0; // Ignored.
					} else {
						convert_item_std140(default_basis, gui + j);
					}
				}
			} else {
				convert_item_std140<Basis>(value, gui);
			}
		} break;
		case ShaderLanguage::TYPE_MAT4: {
			float *gui = reinterpret_cast<float *>(data);

			if (p_array_size > 0) {
				const PackedFloat32Array &a = convert_array_std140<Projection, float>(value);
				write_array_std140<Projection>(a, gui, p_array_size, 16);
			} else {
				convert_item_std140<Projection>(value, gui);
			}
		} break;
		default: {
		}
	}
}

_FORCE_INLINE_ static void _fill_std140_ubo_value(ShaderLanguage::DataType type, const Vector<ShaderLanguage::Scalar> &value, uint8_t *data, bool p_use_linear_color) {
	switch (type) {
		case ShaderLanguage::TYPE_BOOL: {
			uint32_t *gui = (uint32_t *)data;
			gui[0] = value[0].boolean ? 1 : 0;
		} break;
		case ShaderLanguage::TYPE_BVEC2: {
			uint32_t *gui = (uint32_t *)data;
			gui[0] = value[0].boolean ? 1 : 0;
			gui[1] = value[1].boolean ? 1 : 0;

		} break;
		case ShaderLanguage::TYPE_BVEC3: {
			uint32_t *gui = (uint32_t *)data;
			gui[0] = value[0].boolean ? 1 : 0;
			gui[1] = value[1].boolean ? 1 : 0;
			gui[2] = value[2].boolean ? 1 : 0;

		} break;
		case ShaderLanguage::TYPE_BVEC4: {
			uint32_t *gui = (uint32_t *)data;
			gui[0] = value[0].boolean ? 1 : 0;
			gui[1] = value[1].boolean ? 1 : 0;
			gui[2] = value[2].boolean ? 1 : 0;
			gui[3] = value[3].boolean ? 1 : 0;

		} break;
		case ShaderLanguage::TYPE_INT: {
			int32_t *gui = (int32_t *)data;
			gui[0] = value[0].sint;

		} break;
		case ShaderLanguage::TYPE_IVEC2: {
			int32_t *gui = (int32_t *)data;

			for (int i = 0; i < 2; i++) {
				gui[i] = value[i].sint;
			}

		} break;
		case ShaderLanguage::TYPE_IVEC3: {
			int32_t *gui = (int32_t *)data;

			for (int i = 0; i < 3; i++) {
				gui[i] = value[i].sint;
			}

		} break;
		case ShaderLanguage::TYPE_IVEC4: {
			int32_t *gui = (int32_t *)data;

			for (int i = 0; i < 4; i++) {
				gui[i] = value[i].sint;
			}

		} break;
		case ShaderLanguage::TYPE_UINT: {
			uint32_t *gui = (uint32_t *)data;
			gui[0] = value[0].uint;

		} break;
		case ShaderLanguage::TYPE_UVEC2: {
			int32_t *gui = (int32_t *)data;

			for (int i = 0; i < 2; i++) {
				gui[i] = value[i].uint;
			}
		} break;
		case ShaderLanguage::TYPE_UVEC3: {
			int32_t *gui = (int32_t *)data;

			for (int i = 0; i < 3; i++) {
				gui[i] = value[i].uint;
			}

		} break;
		case ShaderLanguage::TYPE_UVEC4: {
			int32_t *gui = (int32_t *)data;

			for (int i = 0; i < 4; i++) {
				gui[i] = value[i].uint;
			}
		} break;
		case ShaderLanguage::TYPE_FLOAT: {
			float *gui = reinterpret_cast<float *>(data);
			gui[0] = value[0].real;

		} break;
		case ShaderLanguage::TYPE_VEC2: {
			float *gui = reinterpret_cast<float *>(data);

			for (int i = 0; i < 2; i++) {
				gui[i] = value[i].real;
			}

		} break;
		case ShaderLanguage::TYPE_VEC3: {
			Color c = Color(value[0].real, value[1].real, value[2].real);
			if (p_use_linear_color) {
				c = c.srgb_to_linear();
			}

			float *gui = reinterpret_cast<float *>(data);

			for (int i = 0; i < 3; i++) {
				gui[i] = c.components[i];
			}

		} break;
		case ShaderLanguage::TYPE_VEC4: {
			Color c = Color(value[0].real, value[1].real, value[2].real, value[3].real);
			if (p_use_linear_color) {
				c = c.srgb_to_linear();
			}

			float *gui = reinterpret_cast<float *>(data);

			for (int i = 0; i < 4; i++) {
				gui[i] = c.components[i];
			}
		} break;
		case ShaderLanguage::TYPE_MAT2: {
			float *gui = reinterpret_cast<float *>(data);

			//in std140 members of mat2 are treated as vec4s
			gui[0] = value[0].real;
			gui[1] = value[1].real;
			gui[2] = 0;
			gui[3] = 0;
			gui[4] = value[2].real;
			gui[5] = value[3].real;
			gui[6] = 0;
			gui[7] = 0;
		} break;
		case ShaderLanguage::TYPE_MAT3: {
			float *gui = reinterpret_cast<float *>(data);

			gui[0] = value[0].real;
			gui[1] = value[1].real;
			gui[2] = value[2].real;
			gui[3] = 0;
			gui[4] = value[3].real;
			gui[5] = value[4].real;
			gui[6] = value[5].real;
			gui[7] = 0;
			gui[8] = value[6].real;
			gui[9] = value[7].real;
			gui[10] = value[8].real;
			gui[11] = 0;
		} break;
		case ShaderLanguage::TYPE_MAT4: {
			float *gui = reinterpret_cast<float *>(data);

			for (int i = 0; i < 16; i++) {
				gui[i] = value[i].real;
			}
		} break;
		default: {
		}
	}
}

_FORCE_INLINE_ static void _fill_std140_ubo_empty(ShaderLanguage::DataType type, int p_array_size, uint8_t *data) {
	if (p_array_size <= 0) {
		p_array_size = 1;
	}

	switch (type) {
		case ShaderLanguage::TYPE_BOOL:
		case ShaderLanguage::TYPE_INT:
		case ShaderLanguage::TYPE_UINT:
		case ShaderLanguage::TYPE_FLOAT: {
			memset(data, 0, 4 * p_array_size);
		} break;
		case ShaderLanguage::TYPE_BVEC2:
		case ShaderLanguage::TYPE_IVEC2:
		case ShaderLanguage::TYPE_UVEC2:
		case ShaderLanguage::TYPE_VEC2: {
			memset(data, 0, 8 * p_array_size);
		} break;
		case ShaderLanguage::TYPE_BVEC3:
		case ShaderLanguage::TYPE_IVEC3:
		case ShaderLanguage::TYPE_UVEC3:
		case ShaderLanguage::TYPE_VEC3: {
			memset(data, 0, 12 * p_array_size);
		} break;
		case ShaderLanguage::TYPE_BVEC4:
		case ShaderLanguage::TYPE_IVEC4:
		case ShaderLanguage::TYPE_UVEC4:
		case ShaderLanguage::TYPE_VEC4: {
			memset(data, 0, 16 * p_array_size);
		} break;
		case ShaderLanguage::TYPE_MAT2: {
			memset(data, 0, 32 * p_array_size);
		} break;
		case ShaderLanguage::TYPE_MAT3: {
			memset(data, 0, 48 * p_array_size);
		} break;
		case ShaderLanguage::TYPE_MAT4: {
			memset(data, 0, 64 * p_array_size);
		} break;

		default: {
		}
	}
}

///////////////////////////////////////////////////////////////////////////
// MaterialStorage::ShaderData

void MaterialStorage::ShaderData::set_path_hint(const String &p_hint) {
	path = p_hint;
}

void MaterialStorage::ShaderData::set_default_texture_parameter(const StringName &p_name, RID p_texture, int p_index) {
	if (!p_texture.is_valid()) {
		if (default_texture_params.has(p_name) && default_texture_params[p_name].has(p_index)) {
			default_texture_params[p_name].erase(p_index);

			if (default_texture_params[p_name].is_empty()) {
				default_texture_params.erase(p_name);
			}
		}
	} else {
		if (!default_texture_params.has(p_name)) {
			default_texture_params[p_name] = HashMap<int, RID>();
		}
		default_texture_params[p_name][p_index] = p_texture;
	}
}

Variant MaterialStorage::ShaderData::get_default_parameter(const StringName &p_parameter) const {
	if (uniforms.has(p_parameter)) {
		ShaderLanguage::ShaderNode::Uniform uniform = uniforms[p_parameter];
		Vector<ShaderLanguage::Scalar> default_value = uniform.default_value;
		if (default_value.is_empty()) {
			return ShaderLanguage::get_default_datatype_value(uniform.type, uniform.array_size, uniform.hint);
		}
		return ShaderLanguage::constant_value_to_variant(default_value, uniform.type, uniform.array_size, uniform.hint);
	}
	return Variant();
}

void MaterialStorage::ShaderData::get_shader_uniform_list(List<PropertyInfo> *p_param_list) const {
	SortArray<Pair<StringName, int>, ShaderLanguage::UniformOrderComparator> sorter;
	LocalVector<Pair<StringName, int>> filtered_uniforms;

	for (const KeyValue<StringName, ShaderLanguage::ShaderNode::Uniform> &E : uniforms) {
		if (E.value.scope != ShaderLanguage::ShaderNode::Uniform::SCOPE_LOCAL) {
			continue;
		}
		filtered_uniforms.push_back(Pair<StringName, int>(E.key, E.value.prop_order));
	}
	int uniform_count = filtered_uniforms.size();
	sorter.sort(filtered_uniforms.ptr(), uniform_count);

	String last_group;
	for (int i = 0; i < uniform_count; i++) {
		const StringName &uniform_name = filtered_uniforms[i].first;
		const ShaderLanguage::ShaderNode::Uniform &uniform = uniforms[uniform_name];

		String group = uniform.group;

		if (group != last_group) {
			PropertyInfo pi;
			pi.usage = PROPERTY_USAGE_GROUP;
			pi.name = group;
			p_param_list->push_back(pi);

			last_group = group;
		}

		PropertyInfo pi = ShaderLanguage::uniform_to_property_info(uniform);
		pi.name = uniform_name;
		p_param_list->push_back(pi);
	}
}

void MaterialStorage::ShaderData::get_instance_param_list(List<RendererMaterialStorage::InstanceShaderParam> *p_param_list) const {
	for (const KeyValue<StringName, ShaderLanguage::ShaderNode::Uniform> &E : uniforms) {
		if (E.value.scope != ShaderLanguage::ShaderNode::Uniform::SCOPE_INSTANCE) {
			continue;
		}

		RendererMaterialStorage::InstanceShaderParam p;
		p.info = ShaderLanguage::uniform_to_property_info(E.value);
		p.info.name = E.key; //supply name
		p.index = E.value.instance_index;
		p.default_value = ShaderLanguage::constant_value_to_variant(E.value.default_value, E.value.type, E.value.array_size, E.value.hint);
		p_param_list->push_back(p);
	}
}

bool MaterialStorage::ShaderData::is_parameter_texture(const StringName &p_param) const {
	if (!uniforms.has(p_param)) {
		return false;
	}

	return uniforms[p_param].is_texture();
}

RD::PipelineColorBlendState::Attachment MaterialStorage::ShaderData::blend_mode_to_blend_attachment(BlendMode p_mode) {
	RD::PipelineColorBlendState::Attachment attachment;

	switch (p_mode) {
		case BLEND_MODE_MIX: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_ADD;
			attachment.color_blend_op = RD::BLEND_OP_ADD;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		} break;
		case BLEND_MODE_ADD: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_ADD;
			attachment.color_blend_op = RD::BLEND_OP_ADD;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		} break;
		case BLEND_MODE_SUB: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_REVERSE_SUBTRACT;
			attachment.color_blend_op = RD::BLEND_OP_REVERSE_SUBTRACT;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		} break;
		case BLEND_MODE_MUL: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_ADD;
			attachment.color_blend_op = RD::BLEND_OP_ADD;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_DST_COLOR;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ZERO;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_DST_ALPHA;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ZERO;
		} break;
		case BLEND_MODE_ALPHA_TO_COVERAGE: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_ADD;
			attachment.color_blend_op = RD::BLEND_OP_ADD;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ZERO;
		} break;
		case BLEND_MODE_PREMULTIPLIED_ALPHA: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_ADD;
			attachment.color_blend_op = RD::BLEND_OP_ADD;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		} break;
		case BLEND_MODE_DISABLED:
		default: {
			// Use default attachment values.
		} break;
	}

	return attachment;
}

bool MaterialStorage::ShaderData::blend_mode_uses_blend_alpha(BlendMode p_mode) {
	switch (p_mode) {
		case BLEND_MODE_MIX:
			return false;
		case BLEND_MODE_ADD:
			return true;
		case BLEND_MODE_SUB:
			return true;
		case BLEND_MODE_MUL:
			return true;
		case BLEND_MODE_ALPHA_TO_COVERAGE:
			return false;
		case BLEND_MODE_PREMULTIPLIED_ALPHA:
			return true;
		case BLEND_MODE_DISABLED:
		default:
			return false;
	}
}

///////////////////////////////////////////////////////////////////////////
// MaterialStorage::MaterialData

void MaterialStorage::MaterialData::update_uniform_buffer(const HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> &p_uniforms, const uint32_t *p_uniform_offsets, const HashMap<StringName, Variant> &p_parameters, uint8_t *p_buffer, uint32_t p_buffer_size, bool p_use_linear_color) {
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	bool uses_global_buffer = false;

	for (const KeyValue<StringName, ShaderLanguage::ShaderNode::Uniform> &E : p_uniforms) {
		if (E.value.is_texture()) {
			continue; // texture, does not go here
		}

		if (E.value.scope == ShaderLanguage::ShaderNode::Uniform::SCOPE_INSTANCE) {
			continue; //instance uniforms don't appear in the buffer
		}

		if (E.value.hint == ShaderLanguage::ShaderNode::Uniform::HINT_SCREEN_TEXTURE ||
				E.value.hint == ShaderLanguage::ShaderNode::Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE ||
				E.value.hint == ShaderLanguage::ShaderNode::Uniform::HINT_DEPTH_TEXTURE) {
			continue;
		}

		if (E.value.scope == ShaderLanguage::ShaderNode::Uniform::SCOPE_GLOBAL) {
			//this is a global variable, get the index to it
			GlobalShaderUniforms::Variable *gv = material_storage->global_shader_uniforms.variables.getptr(E.key);
			uint32_t index = 0;
			if (gv) {
				index = gv->buffer_index;
			} else {
				WARN_PRINT("Shader uses global parameter '" + E.key + "', but it was removed at some point. Material will not display correctly.");
			}

			uint32_t offset = p_uniform_offsets[E.value.order];
			uint32_t *intptr = (uint32_t *)&p_buffer[offset];
			*intptr = index;
			uses_global_buffer = true;
			continue;
		}

		//regular uniform
		uint32_t offset = p_uniform_offsets[E.value.order];
#ifdef DEBUG_ENABLED
		uint32_t size = 0U;
		// The following code enforces a 16-byte alignment of uniform arrays.
		if (E.value.array_size > 0) {
			size = ShaderLanguage::get_datatype_size(E.value.type) * E.value.array_size;
			int m = (16 * E.value.array_size);
			if ((size % m) != 0U) {
				size += m - (size % m);
			}
		} else {
			size = ShaderLanguage::get_datatype_size(E.value.type);
		}
		ERR_CONTINUE(offset + size > p_buffer_size);
#endif
		uint8_t *data = &p_buffer[offset];
		HashMap<StringName, Variant>::ConstIterator V = p_parameters.find(E.key);

		if (V) {
			//user provided
			if (E.value.hint == ShaderLanguage::ShaderNode::Uniform::HINT_COLOR_CONVERSION_DISABLED) {
				_fill_std140_variant_ubo_value(E.value.type, E.value.array_size, V->value, data, false);
			} else {
				_fill_std140_variant_ubo_value(E.value.type, E.value.array_size, V->value, data, p_use_linear_color);
			}

		} else if (E.value.default_value.size()) {
			//default value
			_fill_std140_ubo_value(E.value.type, E.value.default_value, data, E.value.hint == ShaderLanguage::ShaderNode::Uniform::HINT_SOURCE_COLOR && p_use_linear_color);
			//value=E.value.default_value;
		} else {
			//zero because it was not provided
			if ((E.value.type == ShaderLanguage::TYPE_VEC3 || E.value.type == ShaderLanguage::TYPE_VEC4) && E.value.hint == ShaderLanguage::ShaderNode::Uniform::HINT_SOURCE_COLOR) {
				//colors must be set as black, with alpha as 1.0
				_fill_std140_variant_ubo_value(E.value.type, E.value.array_size, Color(0, 0, 0, 1), data, p_use_linear_color);
			} else if ((E.value.type == ShaderLanguage::TYPE_VEC3 || E.value.type == ShaderLanguage::TYPE_VEC4) && E.value.hint == ShaderLanguage::ShaderNode::Uniform::HINT_COLOR_CONVERSION_DISABLED) {
				_fill_std140_variant_ubo_value(E.value.type, E.value.array_size, Color(0, 0, 0, 1), data, false);
			} else if (E.value.type == ShaderLanguage::TYPE_MAT2) {
				// mat uniforms are identity matrix by default.
				_fill_std140_variant_ubo_value(E.value.type, E.value.array_size, Transform2D(), data, false);
			} else if (E.value.type == ShaderLanguage::TYPE_MAT3) {
				_fill_std140_variant_ubo_value(E.value.type, E.value.array_size, Basis(), data, false);
			} else if (E.value.type == ShaderLanguage::TYPE_MAT4) {
				_fill_std140_variant_ubo_value(E.value.type, E.value.array_size, Projection(), data, false);
			} else {
				//else just zero it out
				_fill_std140_ubo_empty(E.value.type, E.value.array_size, data);
			}
		}
	}

	if (uses_global_buffer != (global_buffer_E != nullptr)) {
		if (uses_global_buffer) {
			global_buffer_E = material_storage->global_shader_uniforms.materials_using_buffer.push_back(self);
		} else {
			material_storage->global_shader_uniforms.materials_using_buffer.erase(global_buffer_E);
			global_buffer_E = nullptr;
		}
	}
}

bool MaterialStorage::MaterialData::has_only_immutable_textures() const {
	if (texture_cache.is_empty()) {
		return false;
	}
	for (RID texture : texture_cache) {
		if (!RD::get_singleton()->texture_is_immutable(texture)) {
			return false;
		}
	}
	return true;
}

MaterialStorage::MaterialData::~MaterialData() {
	MaterialStorage *material_storage = MaterialStorage::get_singleton();

	if (global_buffer_E) {
		//unregister global buffers
		material_storage->global_shader_uniforms.materials_using_buffer.erase(global_buffer_E);
	}

	if (global_texture_E) {
		//unregister global textures

		for (const KeyValue<StringName, uint64_t> &E : used_global_textures) {
			GlobalShaderUniforms::Variable *v = material_storage->global_shader_uniforms.variables.getptr(E.key);
			if (v) {
				v->texture_materials.erase(self);
			}
		}
		//unregister material from those using global textures
		material_storage->global_shader_uniforms.materials_using_texture.erase(global_texture_E);
	}

	for (int i = 0; i < 2; i++) {
		if (uniform_buffer[i].is_valid()) {
			RD::get_singleton()->free_rid(uniform_buffer[i]);
		}
	}
}

void MaterialStorage::MaterialData::update_textures(const HashMap<StringName, Variant> &p_parameters, const HashMap<StringName, HashMap<int, RID>> &p_default_textures, const Vector<ShaderCompiler::GeneratedCode::Texture> &p_texture_uniforms, RID *p_textures, bool p_use_linear_color, bool p_3d_material) {
	MaterialStorage *material_storage = MaterialStorage::get_singleton();

#ifdef TOOLS_ENABLED
	TextureStorage::Texture *roughness_detect_texture = nullptr;
	RSE::TextureDetectRoughnessChannel roughness_channel = RSE::TEXTURE_DETECT_ROUGHNESS_R;
	TextureStorage::Texture *normal_detect_texture = nullptr;
#endif

	bool uses_global_textures = false;
	global_textures_pass++;

	for (int i = 0, k = 0; i < p_texture_uniforms.size(); i++) {
		const StringName &uniform_name = p_texture_uniforms[i].name;
		int uniform_array_size = p_texture_uniforms[i].array_size;

		Vector<RID> textures;

		if (p_texture_uniforms[i].hint == ShaderLanguage::ShaderNode::Uniform::HINT_SCREEN_TEXTURE ||
				p_texture_uniforms[i].hint == ShaderLanguage::ShaderNode::Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE ||
				p_texture_uniforms[i].hint == ShaderLanguage::ShaderNode::Uniform::HINT_DEPTH_TEXTURE) {
			continue;
		}

		if (p_texture_uniforms[i].global) {
			uses_global_textures = true;

			GlobalShaderUniforms::Variable *v = material_storage->global_shader_uniforms.variables.getptr(uniform_name);
			if (v) {
				if (v->buffer_index >= 0) {
					WARN_PRINT("Shader uses global parameter texture '" + String(uniform_name) + "', but it changed type and is no longer a texture!.");

				} else {
					HashMap<StringName, uint64_t>::Iterator E = used_global_textures.find(uniform_name);
					if (!E) {
						E = used_global_textures.insert(uniform_name, global_textures_pass);
						v->texture_materials.insert(self);
					} else {
						E->value = global_textures_pass;
					}

					RID override_rid = v->override;
					if (override_rid.is_valid()) {
						textures.push_back(override_rid);
					} else {
						RID value_rid = v->value;
						if (value_rid.is_valid()) {
							textures.push_back(value_rid);
						}
					}
				}

			} else {
				WARN_PRINT("Shader uses global parameter texture '" + String(uniform_name) + "', but it was removed at some point. Material will not display correctly.");
			}
		} else {
			HashMap<StringName, Variant>::ConstIterator V = p_parameters.find(uniform_name);
			if (V) {
				if (V->value.is_array()) {
					Array array = (Array)V->value;
					if (uniform_array_size > 0) {
						int size = MIN(uniform_array_size, array.size());
						for (int j = 0; j < size; j++) {
							textures.push_back(array[j]);
						}
					} else {
						if (array.size() > 0) {
							textures.push_back(array[0]);
						}
					}
				} else {
					textures.push_back(V->value);
				}
			}

			if (uniform_array_size > 0) {
				if (textures.size() < uniform_array_size) {
					HashMap<StringName, HashMap<int, RID>>::ConstIterator W = p_default_textures.find(uniform_name);
					for (int j = textures.size(); j < uniform_array_size; j++) {
						if (W && W->value.has(j)) {
							textures.push_back(W->value[j]);
						} else {
							textures.push_back(RID());
						}
					}
				}
			} else if (textures.is_empty()) {
				HashMap<StringName, HashMap<int, RID>>::ConstIterator W = p_default_textures.find(uniform_name);
				if (W && W->value.has(0)) {
					textures.push_back(W->value[0]);
				}
			}
		}

		if (textures.is_empty()) {
			//check default usage
			RID rd_texture = get_default_texture_id(p_texture_uniforms[i].type, p_texture_uniforms[i].hint);
#ifdef TOOLS_ENABLED
			if (roughness_detect_texture && normal_detect_texture && !normal_detect_texture->path.is_empty()) {
				roughness_detect_texture->detect_roughness_callback(roughness_detect_texture->detect_roughness_callback_ud, normal_detect_texture->path, roughness_channel);
			}
#endif
			if (uniform_array_size > 0) {
				for (int j = 0; j < uniform_array_size; j++) {
					p_textures[k++] = rd_texture;
				}
			} else {
				p_textures[k++] = rd_texture;
			}
		} else {
			bool srgb = p_use_linear_color && p_texture_uniforms[i].use_color;
			RID rd_default;

			for (int j = 0; j < textures.size(); j++) {
				TextureStorage::Texture *tex = TextureStorage::get_singleton()->get_texture(textures[j]);
				RID rd_texture;

				if (tex) {
					// Remember resolved bindings, including globals, arrays, shader defaults and skies.
					tex->was_material_texture = true;
					if (srgb && tex->rd_texture_srgb.is_valid() && RD::get_singleton()->texture_is_valid(tex->rd_texture_srgb)) {
						rd_texture = tex->rd_texture_srgb;
					} else if (tex->rd_texture.is_valid() && RD::get_singleton()->texture_is_valid(tex->rd_texture)) {
						rd_texture = tex->rd_texture;
					}
					if (p_3d_material) {
						tex->used_by_3d_material = true;
						if (tex->proxy_to.is_valid()) {
							TextureStorage::Texture *owner = TextureStorage::get_singleton()->get_texture(tex->proxy_to);
							if (owner) {
								owner->used_by_3d_material = true;
							}
						}
					}
#ifdef TOOLS_ENABLED
					if (tex->detect_3d_callback && p_3d_material) {
						tex->detect_3d_callback(tex->detect_3d_callback_ud);
					}
					if (tex->detect_normal_callback && (p_texture_uniforms[i].hint == ShaderLanguage::ShaderNode::Uniform::HINT_NORMAL || p_texture_uniforms[i].hint == ShaderLanguage::ShaderNode::Uniform::HINT_ROUGHNESS_NORMAL)) {
						if (p_texture_uniforms[i].hint == ShaderLanguage::ShaderNode::Uniform::HINT_ROUGHNESS_NORMAL) {
							normal_detect_texture = tex;
						}
						tex->detect_normal_callback(tex->detect_normal_callback_ud);
					}
					if (tex->detect_roughness_callback && (p_texture_uniforms[i].hint >= ShaderLanguage::ShaderNode::Uniform::HINT_ROUGHNESS_R || p_texture_uniforms[i].hint <= ShaderLanguage::ShaderNode::Uniform::HINT_ROUGHNESS_GRAY)) {
						//find the normal texture
						roughness_detect_texture = tex;
						roughness_channel = RSE::TextureDetectRoughnessChannel(p_texture_uniforms[i].hint - ShaderLanguage::ShaderNode::Uniform::HINT_ROUGHNESS_R);
					}
#endif // TOOLS_ENABLED
					if (tex->render_target) {
						tex->render_target->was_used = true;
						render_target_cache.push_back(tex->render_target);
					}
				}
				if (rd_texture.is_null() || !RD::get_singleton()->texture_is_valid(rd_texture)) {
					if (rd_default.is_null()) {
						rd_default = get_default_texture_id(p_texture_uniforms[i].type, p_texture_uniforms[i].hint);
					}
					rd_texture = rd_default;
				}
#ifdef TOOLS_ENABLED
				if (roughness_detect_texture && normal_detect_texture && !normal_detect_texture->path.is_empty()) {
					roughness_detect_texture->detect_roughness_callback(roughness_detect_texture->detect_roughness_callback_ud, normal_detect_texture->path, roughness_channel);
				}
#endif
				p_textures[k++] = rd_texture;
			}
		}
	}
	{
		//for textures no longer used, unregister them
		List<StringName> to_delete;
		for (KeyValue<StringName, uint64_t> &E : used_global_textures) {
			if (E.value != global_textures_pass) {
				to_delete.push_back(E.key);

				GlobalShaderUniforms::Variable *v = material_storage->global_shader_uniforms.variables.getptr(E.key);
				if (v) {
					v->texture_materials.erase(self);
				}
			}
		}

		while (to_delete.front()) {
			used_global_textures.erase(to_delete.front()->get());
			to_delete.pop_front();
		}
		//handle registering/unregistering global textures
		if (uses_global_textures != (global_texture_E != nullptr)) {
			if (uses_global_textures) {
				global_texture_E = material_storage->global_shader_uniforms.materials_using_texture.push_back(self);
			} else {
				material_storage->global_shader_uniforms.materials_using_texture.erase(global_texture_E);
				global_texture_E = nullptr;
			}
		}
	}
}

RID MaterialStorage::MaterialData::get_default_texture_id(ShaderLanguage::DataType p_type, ShaderLanguage::ShaderNode::Uniform::Hint p_hint) {
	TextureStorage *texture_storage = TextureStorage::get_singleton();
	RID rd_texture;

	switch (p_type) {
		case ShaderLanguage::TYPE_ISAMPLER2D:
		case ShaderLanguage::TYPE_USAMPLER2D:
		case ShaderLanguage::TYPE_SAMPLER2D: {
			switch (p_hint) {
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_BLACK: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
				} break;
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_TRANSPARENT: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_TRANSPARENT);
				} break;
				case ShaderLanguage::ShaderNode::Uniform::HINT_ANISOTROPY: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_ANISO);
				} break;
				case ShaderLanguage::ShaderNode::Uniform::HINT_NORMAL: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_NORMAL);
				} break;
				case ShaderLanguage::ShaderNode::Uniform::HINT_ROUGHNESS_NORMAL: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_NORMAL);
				} break;
				default: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
				} break;
			}
		} break;

		case ShaderLanguage::TYPE_SAMPLERCUBE: {
			switch (p_hint) {
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_BLACK: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_CUBEMAP_BLACK);
				} break;
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_TRANSPARENT: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_CUBEMAP_TRANSPARENT);
				} break;
				default: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_CUBEMAP_WHITE);
				} break;
			}
		} break;
		case ShaderLanguage::TYPE_SAMPLERCUBEARRAY: {
			switch (p_hint) {
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_WHITE: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_CUBEMAP_ARRAY_WHITE);
				} break;
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_TRANSPARENT: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_CUBEMAP_ARRAY_TRANSPARENT);
				} break;
				default: { // previously this only had the black texture available. Keeping black as the default to minimize breaking anything.
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_CUBEMAP_ARRAY_BLACK);
				} break;
			}
		} break;

		case ShaderLanguage::TYPE_ISAMPLER3D:
		case ShaderLanguage::TYPE_USAMPLER3D:
		case ShaderLanguage::TYPE_SAMPLER3D: {
			switch (p_hint) {
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_BLACK: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK);
				} break;
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_TRANSPARENT: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_TRANSPARENT);
				} break;
				default: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
				} break;
			}
		} break;

		case ShaderLanguage::TYPE_ISAMPLER2DARRAY:
		case ShaderLanguage::TYPE_USAMPLER2DARRAY:
		case ShaderLanguage::TYPE_SAMPLER2DARRAY: {
			switch (p_hint) {
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_BLACK: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK);
				} break;
				case ShaderLanguage::ShaderNode::Uniform::HINT_DEFAULT_TRANSPARENT: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_TRANSPARENT);
				} break;
				default: {
					rd_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
				} break;
			}
		} break;

		default: {
		}
	}

	return rd_texture;
}

void MaterialStorage::MaterialData::free_parameters_uniform_set(RID p_uniform_set) {
	if (p_uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(p_uniform_set)) {
		RD::get_singleton()->uniform_set_set_invalidation_callback(p_uniform_set, nullptr, nullptr);
		RD::get_singleton()->free_rid(p_uniform_set);
	}
}

Error MaterialStorage::material_selection_acquire(RID p_rid, NativeSelectionLease &r_lease, uint64_t p_expected_generation) {
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (r_lease.is_active()) {
		return ERR_ALREADY_IN_USE;
	}
	MaterialData *data = nullptr;
	const Error ready = material_get_native_preparation_data(p_rid, p_expected_generation, data);
	if (ready != OK) {
		return ready;
	}
	auto *material = material_owner.get_or_null(p_rid);
	if (material->selection_holds == UINT32_MAX || material->shader->selection_holds == UINT32_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	++material->selection_holds;
	++material->shader->selection_holds;
	r_lease.owner = this;
	r_lease.device = rd;
	r_lease.rid = p_rid;
	r_lease.generation = material->generation;
	return OK;
}

Error MaterialStorage::material_selection_release(NativeSelectionLease &r_lease) {
	if (r_lease.owner != this || !r_lease.device || r_lease.device != RD::get_singleton() || !r_lease.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	auto *material = material_owner.get_or_null(r_lease.rid);
	if (!material || material->generation != r_lease.generation || !material->selection_holds || !material->shader || !material->shader->selection_holds) {
		return ERR_INVALID_DATA;
	}
	--material->selection_holds;
	--material->shader->selection_holds;
	r_lease.owner = nullptr;
	r_lease.device = nullptr;
	r_lease.rid = RID();
	r_lease.generation = 0;
	return OK;
}

Error MaterialStorage::material_selection_get_shader_features(const NativeSelectionLease &p_lease, NativeSelectionShaderFeatures &r_features) const {
	if (p_lease.owner != this || !p_lease.device || p_lease.device != RD::get_singleton() || !p_lease.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	const Material *material = material_owner.get_or_null(p_lease.rid);
	if (!material || !p_lease.generation || material->generation != p_lease.generation || material->generation == UINT64_MAX ||
			!material->selection_holds || material->shader_type != SHADER_TYPE_3D || !material->data ||
			!material->shader || !material->shader->selection_holds || !material->shader->data) {
		return ERR_INVALID_DATA;
	}
	if (material->uniform_dirty || material->texture_dirty) {
		return ERR_BUSY;
	}
	if (material->next_pass.is_valid()) {
		return ERR_UNAVAILABLE;
	}
	ShaderData::NativeInstance192ShaderFeatures compiled;
	const Error observed = material->shader->data->get_native_instance192_shader_features(compiled);
	if (observed != OK) {
		return observed;
	}
	const auto original = material->shader->data->get_native_shader_and_version();
	if (!compiled.shader || compiled.version.is_null() || compiled.shader != original.first || compiled.version != original.second) {
		return ERR_INVALID_DATA;
	}
	NativeSelectionShaderFeatures result;
	result.material = p_lease.rid;
	result.material_generation = p_lease.generation;
	result.compiled = compiled;
	r_features = result;
	return OK;
}

Error MaterialStorage::material_selection_get_shader_observation(const NativeSelectionLease &p_lease, NativeSelectionShaderObservation &r_observation) const {
	NativeSelectionShaderFeatures features;
	const Error observed = material_selection_get_shader_features(p_lease, features);
	if (observed != OK) {
		return observed;
	}
	NativeSelectionShaderObservation observation;
	observation.material = features.material;
	observation.material_generation = features.material_generation;
	observation.shader_version = features.compiled.version;
	observation.needs_inverse = features.compiled.needs_inverse;
	observation.zero_displacement = features.compiled.zero_displacement;
	observation.material_recipe_rejections = features.compiled.material_recipe_rejections;
	observation.output_pass_mask = features.compiled.output_pass_mask;
	r_observation = observation;
	return OK;
}

bool MaterialStorage::MaterialData::native_immutable_busy() const {
	auto *rd = RD::get_singleton();
	if (!rd) {
		return false;
	}
	for (const auto &state : native_uniform_sets) {
		if (rd->native_immutable_resource_is_held(state.uniform_set) || rd->native_immutable_resource_is_held(state.uniform_buffer)) {
			return true;
		}
	}
	auto *storage = MaterialStorage::get_singleton();
	const auto *material = storage ? storage->get_material(self) : nullptr;
	return material && (material->native_immutable_holds != 0 || material->selection_holds != 0);
}

bool MaterialStorage::_shader_native_immutable_busy(const Shader *p_shader) {
	if (p_shader && p_shader->selection_holds) {
		return true;
	}
	if (!p_shader || !p_shader->data) {
		return false;
	}
	const auto native = p_shader->data->get_native_shader_and_version();
	return native.first && native.first->version_native_is_held(native.second);
}

Error MaterialStorage::_material_selection_native_hold_plan_ready(const NativeSelectionLease &p_lease) const {
	if (p_lease.owner != this || !p_lease.device || p_lease.device != RD::get_singleton() || !p_lease.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	const Material *material = material_owner.get_or_null(p_lease.rid);
	if (!material || !p_lease.generation || material->generation != p_lease.generation || material->generation == UINT64_MAX ||
			!material->selection_holds || material->shader_type != SHADER_TYPE_3D || !material->data ||
			!material->shader || !material->shader->selection_holds || !material->shader->data) {
		return ERR_INVALID_DATA;
	}
	return OK;
}

Error MaterialStorage::material_selection_get_native_hold_plan(const NativeSelectionLease &p_lease, RID p_shader, RID p_pipeline, RID p_uniform_set, NativeMaterialRootPlan &r_plan, uint32_t p_max_resources) const {
	const Error ready = _material_selection_native_hold_plan_ready(p_lease);
	if (ready != OK) {
		return ready;
	}
	// Observation-only limit. Actual acquire retains the original RD leaf
	// validation order, including device escape before its upper limit check.
	if (p_max_resources > 1024) {
		return ERR_INVALID_PARAMETER;
	}
	return _material_native_hold_plan(p_lease.rid, p_shader, p_pipeline, p_uniform_set, r_plan, p_max_resources, p_lease.generation);
}

Error MaterialStorage::material_selection_get_future_pipeline_hold_plan(const NativeSelectionLease &p_lease, RID p_shader, RID p_uniform_set, NativeMaterialFuturePipelinePlan &r_plan, uint32_t p_max_resources) const {
	const Error ready = _material_selection_native_hold_plan_ready(p_lease);
	if (ready != OK) {
		return ready;
	}
	if (p_max_resources > 1024) {
		return ERR_INVALID_PARAMETER;
	}
	NativeMaterialFuturePipelinePlan plan;
	const Error planned = _material_native_hold_plan(p_lease.rid, p_shader, RID(), p_uniform_set, plan.material, p_max_resources, p_lease.generation, true);
	if (planned != OK) {
		return planned;
	}
	if (plan.roots.resize(plan.material.roots.size() + 1) != OK || plan.pipeline.dependencies.resize(1) != OK) {
		return ERR_OUT_OF_MEMORY;
	}
	plan.pipeline.kind = RD::NativeProspectiveSymbol::FUTURE_RENDER_PIPELINE;
	plan.pipeline.dependencies.write[0] = p_shader;
	plan.roots.write[0] = { plan.material.roots[0], UINT32_MAX };
	plan.roots.write[1] = { RID(), 0 }; // Typed symbol key, never an actual resource RID.
	for (int64_t i = 1; i < plan.material.roots.size(); ++i) {
		plan.roots.write[i + 1] = { plan.material.roots[i], UINT32_MAX };
	}
	r_plan = std::move(plan);
	return OK;
}

Error MaterialStorage::_material_native_hold_plan(RID p_material, RID p_shader, RID p_pipeline, RID p_uniform_set, NativeMaterialRootPlan &r_plan, uint32_t p_max_resources, uint64_t p_expected_generation, bool p_future_pipeline) const {
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	const Material *material = material_owner.get_or_null(p_material);
	if (!material || !material->data || !material->shader || !material->shader->data) {
		return ERR_INVALID_PARAMETER;
	}
	if (p_expected_generation && (material->generation != p_expected_generation || p_expected_generation == UINT64_MAX)) {
		return ERR_INVALID_DATA;
	}
	if (material->native_immutable_holds == UINT32_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	if (material->uniform_dirty || material->texture_dirty || material->next_pass.is_valid()) {
		return ERR_UNAVAILABLE;
	}
	const auto native = material->shader->data->get_native_shader_and_version();
	if (!native.first || !native.first->version_native_shader_is_ready(native.second, p_shader) || (!p_future_pipeline && !rd->native_immutable_pipeline_matches_shader(p_pipeline, p_shader))) {
		return ERR_INVALID_DATA;
	}
	const MaterialData::NativeUniformSetState *selected = nullptr;
	for (const auto &state : material->data->native_uniform_sets) {
		if (state.supported && state.uniform_set == p_uniform_set && native.first->version_native_shader_is_ready(native.second, state.shader)) {
			selected = &state;
			break;
		}
	}
	if (!selected) {
		return ERR_UNAVAILABLE;
	}
	if (selected->uniform_set.is_null() && (selected->uniform_buffer.is_valid() || !selected->uniform_bytes.is_empty() || !selected->textures.is_empty())) {
		// Only a genuinely empty material profile can omit its native set.
		return ERR_UNAVAILABLE;
	}
	// Same ShaderRD version does not imply compatible native descriptor layout.
	// Compare the actual original set format with this exact pipeline/set slot.
	if (p_future_pipeline ? !rd->_native_immutable_uniform_set_matches_future_render_pipeline(selected->uniform_set, p_shader, selected->uniform_set_index) : !rd->native_immutable_uniform_set_matches_pipeline(selected->uniform_set, p_pipeline, selected->uniform_set_index)) {
		return ERR_INVALID_DATA;
	}
	// Count RAW entries before any closure deduplication, including repeated
	// textures/default samplers. Shader and pipeline always contribute two.
	uint32_t sampler_count = 0;
	for (const auto &filters : default_samplers.rids) {
		for (RID sampler : filters) {
			sampler_count += sampler.is_valid();
		}
	}
	const uint64_t root_count = 2 + uint64_t(selected->uniform_set.is_valid()) + uint64_t(selected->uniform_buffer.is_valid()) + uint64_t(selected->textures.size()) + sampler_count;
	if (root_count > p_max_resources) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	NativeMaterialRootPlan plan;
	if (plan.roots.resize(root_count - uint64_t(p_future_pipeline)) != OK || plan.snapshot.samplers.resize(sampler_count) != OK) {
		return ERR_OUT_OF_MEMORY;
	}
	plan.uniform_state_shader = selected->shader;
	plan.uniform_state_owner_generation = selected->owner_generation;
	auto &snapshot = plan.snapshot;
	snapshot.shader = p_shader;
	snapshot.pipeline = p_pipeline;
	snapshot.uniform_set = selected->uniform_set;
	snapshot.uniform_set_index = selected->uniform_set_index;
	snapshot.uniform_buffer = selected->uniform_buffer;
	snapshot.uniform_bytes = selected->uniform_bytes;
	snapshot.textures = selected->textures;
	snapshot.material_generation = material->generation;
	snapshot.priority = material->priority;
	auto *roots = plan.roots.ptrw();
	uint32_t root = 0, sampler_index = 0;
	roots[root++] = p_shader;
	if (!p_future_pipeline) {
		roots[root++] = p_pipeline;
	}
	if (snapshot.uniform_set.is_valid()) {
		roots[root++] = snapshot.uniform_set;
	}
	if (snapshot.uniform_buffer.is_valid()) {
		roots[root++] = snapshot.uniform_buffer;
	}
	for (RID texture : snapshot.textures) {
		roots[root++] = texture;
	}
	// This leaf supports the original default sampler profile only. A future
	// packet with viewport/custom samplers must capture its own original owner.
	for (const auto &filters : default_samplers.rids) {
		for (RID sampler : filters) {
			if (sampler.is_valid()) {
				roots[root++] = sampler;
				snapshot.samplers.write[sampler_index++] = sampler;
			}
		}
	}
	r_plan = std::move(plan);
	return OK;
}

Error MaterialStorage::material_native_hold_acquire(RID p_material, RID p_shader, RID p_pipeline, RID p_uniform_set, NativeMaterialHold &r_hold, uint32_t p_max_resources, uint64_t p_expected_generation, const NativeMaterialFuturePipelinePlan *p_expected_future) {
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (r_hold.is_active()) {
		return ERR_ALREADY_IN_USE;
	}
	NativeMaterialRootPlan plan;
	const Error planned = _material_native_hold_plan(p_material, p_shader, p_pipeline, p_uniform_set, plan, p_max_resources, p_expected_generation);
	if (planned != OK) {
		return planned;
	}
	if (p_expected_future) {
		const auto &expected = p_expected_future->material.snapshot;
		const auto &actual = plan.snapshot;
		if (p_expected_future->material.uniform_state_shader != plan.uniform_state_shader ||
				p_expected_future->material.uniform_state_owner_generation != plan.uniform_state_owner_generation ||
				uint64_t(p_expected_future->material.roots.size()) + 1 != uint64_t(plan.roots.size())) {
			return ERR_INVALID_DATA;
		}
		// Actual acquisition inserts precisely the original row's newly created
		// pipeline at raw index1; preserve every other raw entry and duplicate.
		for (int64_t i = 0; i < plan.roots.size(); ++i) {
			if (i == 1) {
				if (plan.roots[i] != p_pipeline) {
					return ERR_INVALID_DATA;
				}
			} else if (plan.roots[i] != p_expected_future->material.roots[i ? i - 1 : 0]) {
				return ERR_INVALID_DATA;
			}
		}
		// Future pipeline identity is this actual factory output. Everything
		// else must still be the original preeffect material observation BEFORE
		// acquiring even one physical share; no snapshot supplies authority.
		if (expected.pipeline.is_valid() || expected.shader != actual.shader || expected.uniform_set != actual.uniform_set ||
				expected.uniform_set_index != actual.uniform_set_index || expected.uniform_buffer != actual.uniform_buffer ||
				expected.uniform_bytes != actual.uniform_bytes || expected.textures != actual.textures || expected.samplers != actual.samplers ||
				expected.material_generation != actual.material_generation || expected.priority != actual.priority) {
			return ERR_INVALID_DATA;
		}
	}
	const Error error = rd->native_immutable_hold_acquire(plan.roots, r_hold.native, p_max_resources);
	if (error != OK) {
		return error;
	}
	auto *material = material_owner.get_or_null(p_material);
	r_hold.native.material_origin = p_material;
	r_hold.native.material_origin_generation = material->generation;
	r_hold.snapshot = std::move(plan.snapshot);
	r_hold.material = p_material;
	r_hold.device = rd;
	++material->native_immutable_holds;
	return OK;
}

bool MaterialStorage::_native_hold_callback_is_owned(RID material_rid, uint64_t generation, RD::InvalidationCallback callback, void *userdata, RID uniform_set) {
	if (callback != _material_uniform_set_erased || !userdata || !uniform_set.is_valid() || !generation) {
		return false;
	}
	MaterialStorage *storage = get_singleton();
	if (!storage) {
		return false;
	}
	const Material *material = storage->material_owner.get_or_null(material_rid);
	if (!material || !material->data || userdata != &material->data->self) {
		return false;
	}
	// Never dereference arbitrary userdata or scan unrelated async materials.
	// A later parameter revision cannot relabel this actual old set's capture.
	for (const auto &state : material->data->native_uniform_sets) {
		if (state.uniform_set == uniform_set && state.owner_generation == generation) {
			return true;
		}
	}
	return false;
}

RD::NativeImmutableHold *MaterialStorage::_native_hold_transfer_source(NativeMaterialHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread() || hold.physical_transferred || hold.metadata_return_active || !hold.native.is_valid()) {
		return nullptr;
	}
	return &hold.native;
}

Error MaterialStorage::_native_hold_mark_transferred(NativeMaterialHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (hold.physical_transferred || hold.native.is_active() || hold.metadata_return_active) {
		return ERR_INVALID_DATA;
	}
	hold.physical_transferred = true;
	return OK;
}

Error MaterialStorage::_native_hold_begin_return(NativeMaterialHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.physical_transferred || hold.native.is_active() || hold.metadata_return_active) {
		return ERR_BUSY;
	}
	if (hold.metadata_returned) {
		return OK;
	}
	// Material's original ordering differs from Surface: actual Core physical
	// group drop is complete before the caller returns this logical metadata.
	hold.metadata_return_active = true;
	if (auto *storage = MaterialStorage::get_singleton()) {
		if (auto *material = storage->material_owner.get_or_null(hold.material)) {
			CRASH_COND(!material->native_immutable_holds);
			--material->native_immutable_holds;
		}
	}
	hold.metadata_returned = true;
	hold.metadata_return_active = false;
	return OK;
}

Error MaterialStorage::_native_hold_finish_return(NativeMaterialHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.physical_transferred || !hold.metadata_returned || hold.metadata_return_active || hold.native.is_active()) {
		return ERR_BUSY;
	}
	hold.snapshot = {};
	hold.material = RID();
	hold.device = nullptr;
	hold.physical_transferred = hold.metadata_returned = false;
	return OK;
}

Error MaterialStorage::material_native_hold_release(NativeMaterialHold &r_hold) {
	if (r_hold.physical_transferred) {
		return ERR_BUSY; // The original finite Core group owns physical custody.
	}

	if (!r_hold.device) {
		return ERR_INVALID_PARAMETER;
	}
	const Error error = r_hold.device->native_immutable_hold_release(r_hold.native);
	if (error != OK) {
		return error;
	}
	// Material free may already have detached its logical RID. No pointer to
	// the former MaterialData, ShaderData or Texture owner is retained here.
	if (auto *storage = MaterialStorage::get_singleton()) {
		if (auto *material = storage->material_owner.get_or_null(r_hold.material)) {
			CRASH_COND(!material->native_immutable_holds);
			--material->native_immutable_holds;
		}
	}
	r_hold.snapshot = {};
	r_hold.material = RID();
	r_hold.device = nullptr;
	return OK;
}

bool MaterialStorage::MaterialData::_try_patch_single_local_uniform(
		const StringName &p_param,
		const HashMap<StringName, Variant> &p_parameters,
		const HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> &p_uniforms,
		const uint32_t *p_uniform_offsets,
		uint32_t p_ubo_size,
		bool p_use_linear_color,
		uint32_t &r_offset,
		uint32_t &r_size) {
	if (p_param.is_empty() || !p_uniform_offsets || p_ubo_size == 0 || (uint32_t)ubo_data[p_use_linear_color].size() != p_ubo_size) {
		return false;
	}
	const ShaderLanguage::ShaderNode::Uniform *u = p_uniforms.getptr(p_param);
	if (!u || u->is_texture() || u->scope != ShaderLanguage::ShaderNode::Uniform::SCOPE_LOCAL || u->array_size > 0 || u->order < 0) {
		return false;
	}
	if (u->hint == ShaderLanguage::ShaderNode::Uniform::HINT_SCREEN_TEXTURE ||
			u->hint == ShaderLanguage::ShaderNode::Uniform::HINT_DEPTH_TEXTURE ||
			u->hint == ShaderLanguage::ShaderNode::Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE) {
		return false;
	}
	switch (u->type) {
		case ShaderLanguage::TYPE_BOOL:
		case ShaderLanguage::TYPE_INT:
		case ShaderLanguage::TYPE_UINT:
		case ShaderLanguage::TYPE_FLOAT:
		case ShaderLanguage::TYPE_VEC2:
		case ShaderLanguage::TYPE_VEC3:
		case ShaderLanguage::TYPE_VEC4:
			break;
		default:
			return false;
	}
	const Variant *val = p_parameters.getptr(p_param);
	if (!val || val->get_type() == Variant::NIL) {
		return false;
	}
	const uint32_t offset = p_uniform_offsets[u->order];
	const uint32_t size = ShaderLanguage::get_datatype_size(u->type);
	if (size == 0 || offset + size > p_ubo_size) {
		return false;
	}
	uint8_t *dst = ubo_data[p_use_linear_color].ptrw() + offset;
	const bool linear = (u->hint == ShaderLanguage::ShaderNode::Uniform::HINT_COLOR_CONVERSION_DISABLED) ? false : p_use_linear_color;
	_fill_std140_variant_ubo_value(u->type, 0, *val, dst, linear);
	r_offset = offset;
	r_size = size;
	return true;
}

bool MaterialStorage::MaterialData::update_retained_env_uniform_buffer(const HashMap<StringName, Variant> &p_parameters, const HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> &p_uniforms, const uint32_t *p_uniform_offsets, uint32_t p_ubo_size, bool p_use_linear_color) {
	if (p_ubo_size == 0 || (uint32_t)ubo_data[p_use_linear_color].size() != p_ubo_size || uniform_buffer[p_use_linear_color].is_null()) {
		return false;
	}
	uint32_t patch_offset = 0;
	uint32_t patch_size = p_ubo_size;
	const bool single_patched =
			(uniform_patch_mode == UniformPatchMode::PATCH_SINGLE_LOCAL && !single_dirty_param.is_empty()) &&
			_try_patch_single_local_uniform(single_dirty_param, p_parameters, p_uniforms, p_uniform_offsets, p_ubo_size, p_use_linear_color, patch_offset, patch_size);
	if (!single_patched) {
		update_uniform_buffer(p_uniforms, p_uniform_offsets, p_parameters, ubo_data[p_use_linear_color].ptrw(), p_ubo_size, p_use_linear_color);
		patch_offset = 0;
		patch_size = p_ubo_size;
	}
	if (RD::get_singleton()->buffer_update_retained_material_ubo(uniform_buffer[p_use_linear_color], patch_offset, patch_size, ubo_data[p_use_linear_color].ptr() + patch_offset) != OK) {
		return false;
	}
	auto &state = native_uniform_sets[p_use_linear_color];
	if (state.supported && state.uniform_buffer == uniform_buffer[p_use_linear_color]) {
		if (single_patched && (uint32_t)state.uniform_bytes.size() == p_ubo_size) {
			memcpy(state.uniform_bytes.ptrw() + patch_offset, ubo_data[p_use_linear_color].ptr() + patch_offset, patch_size);
		} else {
			state.uniform_bytes = ubo_data[p_use_linear_color];
		}
	}
	return true;
}

bool MaterialStorage::MaterialData::update_parameters_uniform_set(const HashMap<StringName, Variant> &p_parameters, bool p_uniform_dirty, bool p_textures_dirty, const HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> &p_uniforms, const uint32_t *p_uniform_offsets, const Vector<ShaderCompiler::GeneratedCode::Texture> &p_texture_uniforms, const HashMap<StringName, HashMap<int, RID>> &p_default_texture_params, uint32_t p_ubo_size, RID &uniform_set, RID p_shader, uint32_t p_shader_uniform_set, bool p_use_linear_color, bool p_3d_material) {
	ERR_FAIL_COND_V_MSG(native_immutable_busy(), false, "Material native inputs are immutable while retained.");
	if ((uint32_t)ubo_data[p_use_linear_color].size() != p_ubo_size || (p_ubo_size && uniform_buffer[p_use_linear_color].is_null()) || (preparing_native_qualification && p_uniform_dirty && p_ubo_size)) {
		p_uniform_dirty = true;
		uniform_patch_mode = UniformPatchMode::PATCH_FULL;
		single_dirty_param = StringName();
		native_uniform_sets[p_use_linear_color] = {};
		if (uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(uniform_set)) {
			RD::get_singleton()->uniform_set_set_invalidation_callback(uniform_set, nullptr, nullptr);
			RD::get_singleton()->free_rid(uniform_set);
			uniform_set = RID();
			update_uniform_set_changed = true;
		}
		if (uniform_buffer[p_use_linear_color].is_valid()) {
			RD::get_singleton()->free_rid(uniform_buffer[p_use_linear_color]);
			uniform_buffer[p_use_linear_color] = RID();
		}

		ubo_data[p_use_linear_color].resize(p_ubo_size);
		if (ubo_data[p_use_linear_color].size()) {
			if (preparing_native_qualification) {
				memset(ubo_data[p_use_linear_color].ptrw(), 0, ubo_data[p_use_linear_color].size()); //clear
				update_uniform_buffer(p_uniforms, p_uniform_offsets, p_parameters, ubo_data[p_use_linear_color].ptrw(), ubo_data[p_use_linear_color].size(), p_use_linear_color);
				uniform_buffer[p_use_linear_color] = RD::get_singleton()->uniform_buffer_create(ubo_data[p_use_linear_color].size(), ubo_data[p_use_linear_color]);
				if (uniform_buffer[p_use_linear_color].is_null()) {
					update_retry_pending = true;
					return false;
				}
				p_uniform_dirty = false;
			} else {
				uniform_buffer[p_use_linear_color] = RD::get_singleton()->uniform_buffer_create(ubo_data[p_use_linear_color].size());
				if (uniform_buffer[p_use_linear_color].is_null()) {
					update_retry_pending = true;
					return false;
				}
				memset(ubo_data[p_use_linear_color].ptrw(), 0, ubo_data[p_use_linear_color].size()); //clear
			}
		}
	}

	uint32_t tex_uniform_count = 0U;
	for (int i = 0; i < p_texture_uniforms.size(); i++) {
		tex_uniform_count += uint32_t(p_texture_uniforms[i].array_size > 0 ? p_texture_uniforms[i].array_size : 1);
	}

	//check whether buffer changed
	if (p_uniform_dirty && ubo_data[p_use_linear_color].size()) {
		const bool can_fast_patch =
				!p_textures_dirty &&
				!preparing_native_qualification &&
				uniform_patch_mode == UniformPatchMode::PATCH_SINGLE_LOCAL &&
				uniform_set.is_valid() &&
				RD::get_singleton()->uniform_set_is_valid(uniform_set) &&
				(uint32_t)texture_cache.size() == tex_uniform_count;
		uint32_t patch_offset = 0;
		uint32_t patch_size = 0;
		if (can_fast_patch && _try_patch_single_local_uniform(single_dirty_param, p_parameters, p_uniforms, p_uniform_offsets, p_ubo_size, p_use_linear_color, patch_offset, patch_size)) {
			if (RD::get_singleton()->buffer_update(uniform_buffer[p_use_linear_color], patch_offset, patch_size, ubo_data[p_use_linear_color].ptr() + patch_offset) != OK) {
				update_retry_pending = true;
				uniform_patch_mode = UniformPatchMode::PATCH_FULL;
				single_dirty_param = StringName();
				return false;
			}
			auto &state = native_uniform_sets[p_use_linear_color];
			if (state.uniform_set == uniform_set && state.shader == p_shader && state.uniform_set_index == p_shader_uniform_set && state.uniform_buffer == uniform_buffer[p_use_linear_color] && state.uniform_bytes.size() == ubo_data[p_use_linear_color].size()) {
				memcpy(state.uniform_bytes.ptrw() + patch_offset, ubo_data[p_use_linear_color].ptr() + patch_offset, patch_size);
				if (state.owner_generation != generation) {
					state.owner_generation = generation;
					RD::get_singleton()->_production_output_set_material_origin(uniform_set, self, state.owner_generation);
				}
				return false;
			}
			// Uniform-set cache missing/mismatched: fall through to capture_native().
			p_uniform_dirty = false;
		} else {
			update_uniform_buffer(p_uniforms, p_uniform_offsets, p_parameters, ubo_data[p_use_linear_color].ptrw(), ubo_data[p_use_linear_color].size(), p_use_linear_color);
			if (RD::get_singleton()->buffer_update(uniform_buffer[p_use_linear_color], 0, ubo_data[p_use_linear_color].size(), ubo_data[p_use_linear_color].ptrw()) != OK) {
				update_retry_pending = true;
				return false;
			}
		}
	}

	if ((uint32_t)texture_cache.size() != tex_uniform_count || p_textures_dirty) {
		texture_cache.resize(tex_uniform_count);
		render_target_cache.clear();
		p_textures_dirty = true;

		//clear previous uniform set
		native_uniform_sets[p_use_linear_color] = {};
		if (uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(uniform_set)) {
			RD::get_singleton()->uniform_set_set_invalidation_callback(uniform_set, nullptr, nullptr);
			RD::get_singleton()->free_rid(uniform_set);
			uniform_set = RID();
			update_uniform_set_changed = true;
		}
	}

	if (p_textures_dirty && tex_uniform_count) {
		update_textures(p_parameters, p_default_texture_params, p_texture_uniforms, texture_cache.ptrw(), p_use_linear_color, p_3d_material);
	}

	auto capture_native = [&](const Vector<RD::Uniform> *p_sources = nullptr) {
		auto &state = native_uniform_sets[p_use_linear_color];
		const RID previous_set = state.uniform_set;
		Vector<RD::Uniform> previous_sources = std::move(state.uniform_sources);
		state = {};
		if (p_sources) {
			state.uniform_sources = *p_sources;
		} else if (previous_set == uniform_set) {
			state.uniform_sources = std::move(previous_sources);
		}
		state.owner_generation = generation;
		state.shader = p_shader;
		state.uniform_set = uniform_set;
		state.uniform_set_index = p_shader_uniform_set;
		state.uniform_buffer = uniform_buffer[p_use_linear_color];
		state.uniform_bytes = ubo_data[p_use_linear_color];
		state.textures = texture_cache;
		state.supported = render_target_cache.is_empty() && !global_buffer_E && !global_texture_E && used_global_textures.is_empty();
		for (const auto &entry : p_uniforms) {
			state.supported &= entry.value.scope == ShaderLanguage::ShaderNode::Uniform::SCOPE_LOCAL;
		}
		for (const auto &texture : p_texture_uniforms) {
			state.supported &= !texture.global && texture.hint != ShaderLanguage::ShaderNode::Uniform::HINT_SCREEN_TEXTURE && texture.hint != ShaderLanguage::ShaderNode::Uniform::HINT_DEPTH_TEXTURE && texture.hint != ShaderLanguage::ShaderNode::Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE && texture.hint != ShaderLanguage::ShaderNode::Uniform::HINT_BLIT_SOURCE0 && texture.hint != ShaderLanguage::ShaderNode::Uniform::HINT_BLIT_SOURCE1 && texture.hint != ShaderLanguage::ShaderNode::Uniform::HINT_BLIT_SOURCE2 && texture.hint != ShaderLanguage::ShaderNode::Uniform::HINT_BLIT_SOURCE3;
		}
		if (uniform_set.is_valid()) {
			// State is initialized before publishing the original factory hint.
			RD::get_singleton()->_production_output_set_material_origin(uniform_set, self, state.owner_generation);
		}
	};

	if (p_ubo_size == 0 && (p_texture_uniforms.is_empty())) {
		// This material does not require an uniform set, so don't create it.
		capture_native();
		return false;
	}

	if (!p_textures_dirty && uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(uniform_set)) {
		//no reason to update uniform set, only UBO (or nothing) was needed to update
		capture_native();
		return false;
	}

	Vector<RD::Uniform> uniforms;

	{
		if (p_ubo_size) {
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
			u.binding = 0;
			u.append_id(uniform_buffer[p_use_linear_color]);
			uniforms.push_back(u);
		}

		const RID *textures = texture_cache.ptrw();
		for (int i = 0, k = 0; i < p_texture_uniforms.size(); i++) {
			const int array_size = p_texture_uniforms[i].array_size;

			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
			u.binding = 1 + k;
			if (array_size > 0) {
				for (int j = 0; j < array_size; j++) {
					u.append_id(textures[k++]);
				}
			} else {
				u.append_id(textures[k++]);
			}
			uniforms.push_back(u);
		}
	}

	uniform_set = RD::get_singleton()->uniform_set_create(uniforms, p_shader, p_shader_uniform_set);
	if (uniform_set.is_null()) {
		update_retry_pending = true;
		return false;
	}

	RD::get_singleton()->uniform_set_set_invalidation_callback(uniform_set, MaterialStorage::_material_uniform_set_erased, &self);
	update_uniform_set_changed = true;

	capture_native(&uniforms);
	return true;
}

void MaterialStorage::MaterialData::set_as_used() {
	for (int i = 0; i < render_target_cache.size(); i++) {
		render_target_cache[i]->was_used = true;
	}
}

/* TextureBlit SHADER */

void MaterialStorage::TexBlitShaderData::set_code(const String &p_code) {
	TextureStorage *texture_storage = TextureStorage::get_singleton();
	// Initialize and compile the shader.

	code = p_code;
	valid = false;
	ubo_size = 0;
	uniforms.clear();

	if (code.is_empty()) {
		return; // Just invalid, but no error.
	}

	ShaderCompiler::GeneratedCode gen_code;

	// Actual enum set further down after compilation.
	int blend_modei = BLEND_MODE_DISABLED;

	ShaderCompiler::IdentifierActions actions;
	actions.entry_point_stages["blit"] = ShaderCompiler::STAGE_FRAGMENT;

	actions.render_mode_values["blend_add"] = Pair<int *, int>(&blend_modei, BLEND_MODE_ADD);
	actions.render_mode_values["blend_mix"] = Pair<int *, int>(&blend_modei, BLEND_MODE_MIX);
	actions.render_mode_values["blend_sub"] = Pair<int *, int>(&blend_modei, BLEND_MODE_SUB);
	actions.render_mode_values["blend_mul"] = Pair<int *, int>(&blend_modei, BLEND_MODE_MUL);
	actions.render_mode_values["blend_disabled"] = Pair<int *, int>(&blend_modei, BLEND_MODE_DISABLED);

	actions.uniforms = &uniforms;
	Error err = texture_storage->tex_blit_shader.compiler.compile(RSE::SHADER_TEXTURE_BLIT, code, &actions, path, gen_code);
	ERR_FAIL_COND_MSG(err != OK, "Shader compilation failed.");

	if (version.is_null()) {
		version = texture_storage->tex_blit_shader.shader.version_create();
	}

	blend_mode = BlendMode(blend_modei);

#if 0
	print_line("**compiling shader:");
	print_line("**defines:\n");
	for (int i = 0; i < gen_code.defines.size(); i++) {
		print_line(gen_code.defines[i]);
	}

	HashMap<String, String>::Iterator el = gen_code.code.begin();
	while (el) {
		print_line("\n**code " + el->key + ":\n" + el->value);
		++el;
	}

	print_line("\n**uniforms:\n" + gen_code.uniforms);
	print_line("\n**vertex_globals:\n" + gen_code.stage_globals[ShaderCompiler::STAGE_VERTEX]);
	print_line("\n**fragment_globals:\n" + gen_code.stage_globals[ShaderCompiler::STAGE_FRAGMENT]);
#endif

	texture_storage->tex_blit_shader.shader.version_set_code(version, gen_code.code, gen_code.uniforms, gen_code.stage_globals[ShaderCompiler::STAGE_VERTEX], gen_code.stage_globals[ShaderCompiler::STAGE_FRAGMENT], gen_code.defines);
	ERR_FAIL_COND(!texture_storage->tex_blit_shader.shader.version_is_valid(version));

	ubo_size = gen_code.uniform_total_size;
	ubo_offsets = gen_code.uniform_offsets;
	texture_uniforms = gen_code.texture_uniforms;

	RD::PipelineColorBlendState blend_state_color_blend;
	RD::PipelineColorBlendState::Attachment attachment;

	// blend_mode_to_blend_attachment(blend_mode) does not work
	// Because we want BlendAdd and BlendSub to behave differently for Texture_Blit
	switch (blend_mode) {
		case BLEND_MODE_MIX: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_ADD;
			attachment.color_blend_op = RD::BLEND_OP_ADD;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		} break;
		case BLEND_MODE_ADD: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_ADD;
			attachment.color_blend_op = RD::BLEND_OP_ADD;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		} break;
		case BLEND_MODE_SUB: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_REVERSE_SUBTRACT;
			attachment.color_blend_op = RD::BLEND_OP_REVERSE_SUBTRACT;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		} break;
		case BLEND_MODE_MUL: {
			attachment.enable_blend = true;
			attachment.alpha_blend_op = RD::BLEND_OP_ADD;
			attachment.color_blend_op = RD::BLEND_OP_ADD;
			attachment.src_color_blend_factor = RD::BLEND_FACTOR_DST_COLOR;
			attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ZERO;
			attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_DST_ALPHA;
			attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ZERO;
		} break;
		case BLEND_MODE_DISABLED:
		default: {
			// Use default attachment values.
		} break;
	}

	blend_state_color_blend.attachments = { attachment, attachment, attachment, attachment };

	// Update Pipelines
	for (int i = 0; i < 4; i++) {
		RID shader_variant = texture_storage->tex_blit_shader.shader.version_get_shader(version, i);

		pipelines[i].setup(shader_variant, RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), RD::PipelineDepthStencilState(), blend_state_color_blend, 0);
	}

	valid = true;
}

bool MaterialStorage::TexBlitShaderData::is_animated() const {
	return false;
}

bool MaterialStorage::TexBlitShaderData::casts_shadows() const {
	return false;
}

RenderingServerTypes::ShaderNativeSourceCode MaterialStorage::TexBlitShaderData::get_native_source_code() const {
	return TextureStorage::get_singleton()->tex_blit_shader.shader.version_get_native_source_code(version);
}

Pair<ShaderRD *, RID> MaterialStorage::TexBlitShaderData::get_native_shader_and_version() const {
	return { &TextureStorage::get_singleton()->tex_blit_shader.shader, version };
}

MaterialStorage::TexBlitShaderData::TexBlitShaderData() {
	valid = false;
}

MaterialStorage::TexBlitShaderData::~TexBlitShaderData() {
	if (version.is_valid()) {
		TextureStorage::get_singleton()->tex_blit_shader.shader.version_free(version);
	}
}

MaterialStorage::ShaderData *MaterialStorage::_create_tex_blit_shader_func() {
	MaterialStorage::TexBlitShaderData *shader_data = memnew(MaterialStorage::TexBlitShaderData);
	return shader_data;
}

bool MaterialStorage::TexBlitMaterialData::update_parameters(const HashMap<StringName, Variant> &p_parameters, bool p_uniform_dirty, bool p_textures_dirty) {
	uniform_set_updated = true;

	return update_parameters_uniform_set(p_parameters, p_uniform_dirty, p_textures_dirty, shader_data->uniforms, shader_data->ubo_offsets.ptr(), shader_data->texture_uniforms, shader_data->default_texture_params, shader_data->ubo_size, uniform_set, TextureStorage::get_singleton()->tex_blit_shader.shader.version_get_shader(shader_data->version, 0), 1, true, false);
}

MaterialStorage::TexBlitMaterialData::~TexBlitMaterialData() {
	free_parameters_uniform_set(uniform_set);
}

MaterialStorage::MaterialData *MaterialStorage::_create_tex_blit_material_func(MaterialStorage::ShaderData *p_shader) {
	MaterialStorage::TexBlitMaterialData *material_data = memnew(TexBlitMaterialData);
	material_data->shader_data = static_cast<TexBlitShaderData *>(p_shader);
	//update will happen later anyway so do nothing.
	return material_data;
}

///////////////////////////////////////////////////////////////////////////
// MaterialStorage::Samplers

template void MaterialStorage::Samplers::append_uniforms(LocalVector<RD::Uniform> &p_uniforms, int p_first_index) const;

template void MaterialStorage::Samplers::append_uniforms(Vector<RD::Uniform> &p_uniforms, int p_first_index) const;

template <typename Collection>
void MaterialStorage::Samplers::append_uniforms(Collection &p_uniforms, int p_first_index) const {
	// Binding ids are aligned with samplers_inc.glsl.
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 0, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 1, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 2, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 3, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 4, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 5, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 6, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 7, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 8, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 9, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 10, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]));
	p_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, p_first_index + 11, rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]));
}

bool MaterialStorage::Samplers::is_valid() const {
	return rids[1][1].is_valid();
}

bool MaterialStorage::Samplers::is_null() const {
	return rids[1][1].is_null();
}

///////////////////////////////////////////////////////////////////////////
// MaterialStorage

MaterialStorage *MaterialStorage::singleton = nullptr;

MaterialStorage *MaterialStorage::get_singleton() {
	return singleton;
}

#ifdef TESTS_ENABLED
MaterialStorage::MaterialStorage(NativeHoldTestTag) {
	singleton = this;
	native_hold_test_minimal = true;
	for (int i = 0; i < SHADER_TYPE_MAX; ++i) {
		shader_data_request_func[i] = nullptr;
		material_data_request_func[i] = nullptr;
	}
}
#endif

MaterialStorage::MaterialStorage() {
	singleton = this;

	//default samplers
	default_samplers = samplers_rd_allocate();

	// buffers
	{ //create index array for copy shaders
		Vector<uint8_t> pv;
		pv.resize(6 * 2);
		{
			uint8_t *w = pv.ptrw();
			uint16_t *p16 = (uint16_t *)w;
			p16[0] = 0;
			p16[1] = 1;
			p16[2] = 2;
			p16[3] = 0;
			p16[4] = 2;
			p16[5] = 3;
		}
		quad_index_buffer = RD::get_singleton()->index_buffer_create(6, RenderingDevice::INDEX_BUFFER_FORMAT_UINT16, pv);
		quad_index_array = RD::get_singleton()->index_array_create(quad_index_buffer, 0, 6);
	}

	// Shaders
	for (int i = 0; i < SHADER_TYPE_MAX; i++) {
		shader_data_request_func[i] = nullptr;
	}

	static_assert(sizeof(GlobalShaderUniforms::Value) == 16);

	global_shader_uniforms.buffer_size = MAX(4096, (int)GLOBAL_GET("rendering/limits/global_shader_variables/buffer_size"));
	global_shader_uniforms.buffer_values = memnew_arr(GlobalShaderUniforms::Value, global_shader_uniforms.buffer_size);
	memset(global_shader_uniforms.buffer_values, 0, sizeof(GlobalShaderUniforms::Value) * global_shader_uniforms.buffer_size);
	global_shader_uniforms.buffer_usage = memnew_arr(GlobalShaderUniforms::ValueUsage, global_shader_uniforms.buffer_size);
	global_shader_uniforms.buffer_dirty_regions = memnew_arr(bool, 1 + (global_shader_uniforms.buffer_size / GlobalShaderUniforms::BUFFER_DIRTY_REGION_SIZE));
	memset(global_shader_uniforms.buffer_dirty_regions, 0, sizeof(bool) * (1 + (global_shader_uniforms.buffer_size / GlobalShaderUniforms::BUFFER_DIRTY_REGION_SIZE)));
	global_shader_uniforms.buffer = RD::get_singleton()->storage_buffer_create(sizeof(GlobalShaderUniforms::Value) * global_shader_uniforms.buffer_size);
}

MaterialStorage::~MaterialStorage() {
#ifdef TESTS_ENABLED
	if (native_hold_test_minimal) {
		singleton = nullptr;
		return;
	}
#endif
	memdelete_arr(global_shader_uniforms.buffer_values);
	memdelete_arr(global_shader_uniforms.buffer_usage);
	memdelete_arr(global_shader_uniforms.buffer_dirty_regions);
	RD::get_singleton()->free_rid(global_shader_uniforms.buffer);

	// buffers

	RD::get_singleton()->free_rid(quad_index_buffer); //array gets freed as dependency

	//def samplers
	samplers_rd_free(default_samplers);

	singleton = nullptr;
}

bool MaterialStorage::free(RID p_rid) {
	if (owns_shader(p_rid)) {
		shader_free(p_rid);
		return true;
	} else if (owns_material(p_rid)) {
		material_free(p_rid);
		return true;
	}

	return false;
}

/* GLOBAL SHADER UNIFORM API */

int32_t MaterialStorage::_global_shader_uniform_allocate(uint32_t p_elements) {
	int32_t idx = 0;
	while (idx + p_elements <= global_shader_uniforms.buffer_size) {
		if (global_shader_uniforms.buffer_usage[idx].elements == 0) {
			bool valid = true;
			for (uint32_t i = 1; i < p_elements; i++) {
				if (global_shader_uniforms.buffer_usage[idx + i].elements > 0) {
					valid = false;
					idx += i + global_shader_uniforms.buffer_usage[idx + i].elements;
					break;
				}
			}

			if (!valid) {
				continue; //if not valid, idx is in new position
			}

			return idx;
		} else {
			idx += global_shader_uniforms.buffer_usage[idx].elements;
		}
	}

	return -1;
}

void MaterialStorage::_global_shader_uniform_store_in_buffer(int32_t p_index, RSE::GlobalShaderParameterType p_type, const Variant &p_value) {
	switch (p_type) {
		case RSE::GLOBAL_VAR_TYPE_BOOL: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			bool b = p_value;
			bv.x = b ? 1.0 : 0.0;
			bv.y = 0.0;
			bv.z = 0.0;
			bv.w = 0.0;

		} break;
		case RSE::GLOBAL_VAR_TYPE_BVEC2: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			uint32_t bvec = p_value;
			bv.x = (bvec & 1) ? 1.0 : 0.0;
			bv.y = (bvec & 2) ? 1.0 : 0.0;
			bv.z = 0.0;
			bv.w = 0.0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_BVEC3: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			uint32_t bvec = p_value;
			bv.x = (bvec & 1) ? 1.0 : 0.0;
			bv.y = (bvec & 2) ? 1.0 : 0.0;
			bv.z = (bvec & 4) ? 1.0 : 0.0;
			bv.w = 0.0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_BVEC4: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			uint32_t bvec = p_value;
			bv.x = (bvec & 1) ? 1.0 : 0.0;
			bv.y = (bvec & 2) ? 1.0 : 0.0;
			bv.z = (bvec & 4) ? 1.0 : 0.0;
			bv.w = (bvec & 8) ? 1.0 : 0.0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_INT: {
			GlobalShaderUniforms::ValueInt &bv = *(GlobalShaderUniforms::ValueInt *)&global_shader_uniforms.buffer_values[p_index];
			int32_t v = p_value;
			bv.x = v;
			bv.y = 0;
			bv.z = 0;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_IVEC2: {
			GlobalShaderUniforms::ValueInt &bv = *(GlobalShaderUniforms::ValueInt *)&global_shader_uniforms.buffer_values[p_index];
			Vector2i v = convert_to_vector<Vector2i>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = 0;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_IVEC3: {
			GlobalShaderUniforms::ValueInt &bv = *(GlobalShaderUniforms::ValueInt *)&global_shader_uniforms.buffer_values[p_index];
			Vector3i v = convert_to_vector<Vector3i>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = v.z;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_IVEC4: {
			GlobalShaderUniforms::ValueInt &bv = *(GlobalShaderUniforms::ValueInt *)&global_shader_uniforms.buffer_values[p_index];
			Vector4i v = convert_to_vector<Vector4i>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = v.z;
			bv.w = v.w;
		} break;
		case RSE::GLOBAL_VAR_TYPE_RECT2I: {
			GlobalShaderUniforms::ValueInt &bv = *(GlobalShaderUniforms::ValueInt *)&global_shader_uniforms.buffer_values[p_index];
			Rect2i v = p_value;
			bv.x = v.position.x;
			bv.y = v.position.y;
			bv.z = v.size.x;
			bv.w = v.size.y;
		} break;
		case RSE::GLOBAL_VAR_TYPE_UINT: {
			GlobalShaderUniforms::ValueUInt &bv = *(GlobalShaderUniforms::ValueUInt *)&global_shader_uniforms.buffer_values[p_index];
			uint32_t v = p_value;
			bv.x = v;
			bv.y = 0;
			bv.z = 0;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_UVEC2: {
			GlobalShaderUniforms::ValueUInt &bv = *(GlobalShaderUniforms::ValueUInt *)&global_shader_uniforms.buffer_values[p_index];
			Vector2i v = convert_to_vector<Vector2i>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = 0;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_UVEC3: {
			GlobalShaderUniforms::ValueUInt &bv = *(GlobalShaderUniforms::ValueUInt *)&global_shader_uniforms.buffer_values[p_index];
			Vector3i v = convert_to_vector<Vector3i>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = v.z;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_UVEC4: {
			GlobalShaderUniforms::ValueUInt &bv = *(GlobalShaderUniforms::ValueUInt *)&global_shader_uniforms.buffer_values[p_index];
			Vector4i v = convert_to_vector<Vector4i>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = v.z;
			bv.w = v.w;
		} break;
		case RSE::GLOBAL_VAR_TYPE_FLOAT: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			float v = p_value;
			bv.x = v;
			bv.y = 0;
			bv.z = 0;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_VEC2: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			Vector2 v = convert_to_vector<Vector2>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = 0;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_VEC3: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			Vector3 v = convert_to_vector<Vector3>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = v.z;
			bv.w = 0;
		} break;
		case RSE::GLOBAL_VAR_TYPE_VEC4: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			Vector4 v = convert_to_vector<Vector4>(p_value);
			bv.x = v.x;
			bv.y = v.y;
			bv.z = v.z;
			bv.w = v.w;
		} break;
		case RSE::GLOBAL_VAR_TYPE_COLOR: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			Color v = p_value;
			bv.x = v.r;
			bv.y = v.g;
			bv.z = v.b;
			bv.w = v.a;

			GlobalShaderUniforms::Value &bv_linear = global_shader_uniforms.buffer_values[p_index + 1];
			v = v.srgb_to_linear();
			bv_linear.x = v.r;
			bv_linear.y = v.g;
			bv_linear.z = v.b;
			bv_linear.w = v.a;

		} break;
		case RSE::GLOBAL_VAR_TYPE_RECT2: {
			GlobalShaderUniforms::Value &bv = global_shader_uniforms.buffer_values[p_index];
			Rect2 v = p_value;
			bv.x = v.position.x;
			bv.y = v.position.y;
			bv.z = v.size.x;
			bv.w = v.size.y;
		} break;
		case RSE::GLOBAL_VAR_TYPE_MAT2: {
			GlobalShaderUniforms::Value *bv = &global_shader_uniforms.buffer_values[p_index];
			Vector<float> m2 = p_value;
			if (m2.size() < 4) {
				m2.resize(4);
			}
			bv[0].x = m2[0];
			bv[0].y = m2[1];
			bv[0].z = 0;
			bv[0].w = 0;

			bv[1].x = m2[2];
			bv[1].y = m2[3];
			bv[1].z = 0;
			bv[1].w = 0;

		} break;
		case RSE::GLOBAL_VAR_TYPE_MAT3: {
			GlobalShaderUniforms::Value *bv = &global_shader_uniforms.buffer_values[p_index];
			Basis v = p_value;
			convert_item_std140<Basis>(v, &bv->x);

		} break;
		case RSE::GLOBAL_VAR_TYPE_MAT4: {
			GlobalShaderUniforms::Value *bv = &global_shader_uniforms.buffer_values[p_index];
			Projection m = p_value;
			convert_item_std140<Projection>(m, &bv->x);

		} break;
		case RSE::GLOBAL_VAR_TYPE_TRANSFORM_2D: {
			GlobalShaderUniforms::Value *bv = &global_shader_uniforms.buffer_values[p_index];
			Transform2D v = p_value;
			convert_item_std140<Transform2D>(v, &bv->x);

		} break;
		case RSE::GLOBAL_VAR_TYPE_TRANSFORM: {
			GlobalShaderUniforms::Value *bv = &global_shader_uniforms.buffer_values[p_index];
			Transform3D v = p_value;
			convert_item_std140<Transform3D>(v, &bv->x);

		} break;
		default: {
			ERR_FAIL();
		}
	}
}

void MaterialStorage::_global_shader_uniform_mark_buffer_dirty(int32_t p_index, int32_t p_elements) {
	int32_t prev_chunk = -1;

	for (int32_t i = 0; i < p_elements; i++) {
		int32_t chunk = (p_index + i) / GlobalShaderUniforms::BUFFER_DIRTY_REGION_SIZE;
		if (chunk != prev_chunk) {
			if (!global_shader_uniforms.buffer_dirty_regions[chunk]) {
				global_shader_uniforms.buffer_dirty_regions[chunk] = true;
				global_shader_uniforms.buffer_dirty_region_count++;
			}
		}

		prev_chunk = chunk;
	}
}

void MaterialStorage::global_shader_parameter_add(const StringName &p_name, RSE::GlobalShaderParameterType p_type, const Variant &p_value) {
	ERR_FAIL_COND(global_shader_uniforms.variables.has(p_name));
	GlobalShaderUniforms::Variable gv;
	gv.type = p_type;
	gv.value = p_value;
	gv.buffer_index = -1;

	if (p_type >= RSE::GLOBAL_VAR_TYPE_SAMPLER2D) {
		//is texture
		global_shader_uniforms.must_update_texture_materials = true; //normally there are none
	} else {
		gv.buffer_elements = 1;
		if (p_type == RSE::GLOBAL_VAR_TYPE_COLOR || p_type == RSE::GLOBAL_VAR_TYPE_MAT2) {
			//color needs to elements to store srgb and linear
			gv.buffer_elements = 2;
		}
		if (p_type == RSE::GLOBAL_VAR_TYPE_MAT3 || p_type == RSE::GLOBAL_VAR_TYPE_TRANSFORM_2D) {
			//color needs to elements to store srgb and linear
			gv.buffer_elements = 3;
		}
		if (p_type == RSE::GLOBAL_VAR_TYPE_MAT4 || p_type == RSE::GLOBAL_VAR_TYPE_TRANSFORM) {
			//color needs to elements to store srgb and linear
			gv.buffer_elements = 4;
		}

		//is vector, allocate in buffer and update index
		gv.buffer_index = _global_shader_uniform_allocate(gv.buffer_elements);
		ERR_FAIL_COND_MSG(gv.buffer_index < 0, vformat("Failed allocating global variable '%s' out of buffer memory. Consider increasing it in the Project Settings.", String(p_name)));
		global_shader_uniforms.buffer_usage[gv.buffer_index].elements = gv.buffer_elements;
		_global_shader_uniform_store_in_buffer(gv.buffer_index, gv.type, gv.value);
		_global_shader_uniform_mark_buffer_dirty(gv.buffer_index, gv.buffer_elements);

		global_shader_uniforms.must_update_buffer_materials = true; //normally there are none
	}

	RendererUtilities::bump_static_shadow_mutation_epoch();
	global_shader_uniforms.variables[p_name] = gv;
}

void MaterialStorage::global_shader_parameter_remove(const StringName &p_name) {
	if (!global_shader_uniforms.variables.has(p_name)) {
		return;
	}
	const GlobalShaderUniforms::Variable &gv = global_shader_uniforms.variables[p_name];

	if (gv.buffer_index >= 0) {
		global_shader_uniforms.buffer_usage[gv.buffer_index].elements = 0;
		global_shader_uniforms.must_update_buffer_materials = true;
	} else {
		global_shader_uniforms.must_update_texture_materials = true;
	}

	RendererUtilities::bump_static_shadow_mutation_epoch();
	global_shader_uniforms.variables.erase(p_name);
}

Vector<StringName> MaterialStorage::global_shader_parameter_get_list() const {
	if (!Engine::get_singleton()->is_editor_hint()) {
		ERR_FAIL_V_MSG(Vector<StringName>(), "This function should never be used outside the editor, it can severely damage performance.");
	}

	Vector<StringName> names;
	for (const KeyValue<StringName, GlobalShaderUniforms::Variable> &E : global_shader_uniforms.variables) {
		names.push_back(E.key);
	}
	names.sort_custom<StringName::AlphCompare>();
	return names;
}

void MaterialStorage::global_shader_parameter_set(const StringName &p_name, const Variant &p_value) {
	ERR_FAIL_COND(!global_shader_uniforms.variables.has(p_name));
	GlobalShaderUniforms::Variable &gv = global_shader_uniforms.variables[p_name];
	if (gv.value != p_value) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	gv.value = p_value;
	if (gv.override.get_type() == Variant::NIL) {
		if (gv.buffer_index >= 0) {
			//buffer
			_global_shader_uniform_store_in_buffer(gv.buffer_index, gv.type, gv.value);
			_global_shader_uniform_mark_buffer_dirty(gv.buffer_index, gv.buffer_elements);
		} else {
			//texture
			MaterialStorage *material_storage = MaterialStorage::get_singleton();
			for (const RID &E : gv.texture_materials) {
				Material *material = material_storage->get_material(E);
				ERR_CONTINUE(!material);
				material_storage->_material_queue_update(material, false, true);
			}
		}
	}
}

void MaterialStorage::global_shader_parameter_set_override(const StringName &p_name, const Variant &p_value) {
	if (!global_shader_uniforms.variables.has(p_name)) {
		return; //variable may not exist
	}

	ERR_FAIL_COND(p_value.get_type() == Variant::OBJECT);

	GlobalShaderUniforms::Variable &gv = global_shader_uniforms.variables[p_name];

	if (gv.override != p_value) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	gv.override = p_value;

	if (gv.buffer_index >= 0) {
		//buffer
		if (gv.override.get_type() == Variant::NIL) {
			_global_shader_uniform_store_in_buffer(gv.buffer_index, gv.type, gv.value);
		} else {
			_global_shader_uniform_store_in_buffer(gv.buffer_index, gv.type, gv.override);
		}

		_global_shader_uniform_mark_buffer_dirty(gv.buffer_index, gv.buffer_elements);
	} else {
		//texture
		MaterialStorage *material_storage = MaterialStorage::get_singleton();
		for (const RID &E : gv.texture_materials) {
			Material *material = material_storage->get_material(E);
			ERR_CONTINUE(!material);
			material_storage->_material_queue_update(material, false, true);
		}
	}
}

Variant MaterialStorage::global_shader_parameter_get(const StringName &p_name) const {
	if (!Engine::get_singleton()->is_editor_hint()) {
		ERR_FAIL_V_MSG(Variant(), "This function should never be used outside the editor, it can severely damage performance.");
	}

	if (!global_shader_uniforms.variables.has(p_name)) {
		return Variant();
	}

	return global_shader_uniforms.variables[p_name].value;
}

RSE::GlobalShaderParameterType MaterialStorage::global_shader_parameter_get_type_internal(const StringName &p_name) const {
	if (!global_shader_uniforms.variables.has(p_name)) {
		return RSE::GLOBAL_VAR_TYPE_MAX;
	}

	return global_shader_uniforms.variables[p_name].type;
}

RSE::GlobalShaderParameterType MaterialStorage::global_shader_parameter_get_type(const StringName &p_name) const {
	if (!Engine::get_singleton()->is_editor_hint()) {
		ERR_FAIL_V_MSG(RSE::GLOBAL_VAR_TYPE_MAX, "This function should never be used outside the editor, it can severely damage performance.");
	}

	return global_shader_parameter_get_type_internal(p_name);
}

void MaterialStorage::global_shader_parameters_load_settings(bool p_load_textures) {
	List<PropertyInfo> settings;
	ProjectSettings::get_singleton()->get_property_list(&settings);

	for (const PropertyInfo &E : settings) {
		if (E.name.begins_with("shader_globals/")) {
			StringName name = E.name.get_slicec('/', 1);
			Dictionary d = GLOBAL_GET(E.name);

			ERR_CONTINUE(!d.has("type"));
			ERR_CONTINUE(!d.has("value"));

			String type = d["type"];

			static const char *global_var_type_names[RSE::GLOBAL_VAR_TYPE_MAX] = {
				"bool",
				"bvec2",
				"bvec3",
				"bvec4",
				"int",
				"ivec2",
				"ivec3",
				"ivec4",
				"rect2i",
				"uint",
				"uvec2",
				"uvec3",
				"uvec4",
				"float",
				"vec2",
				"vec3",
				"vec4",
				"color",
				"rect2",
				"mat2",
				"mat3",
				"mat4",
				"transform_2d",
				"transform",
				"sampler2D",
				"sampler2DArray",
				"sampler3D",
				"samplerCube",
				"samplerExternalOES",
			};

			RSE::GlobalShaderParameterType gvtype = RSE::GLOBAL_VAR_TYPE_MAX;

			for (int i = 0; i < RSE::GLOBAL_VAR_TYPE_MAX; i++) {
				if (global_var_type_names[i] == type) {
					gvtype = RSE::GlobalShaderParameterType(i);
					break;
				}
			}

			ERR_CONTINUE(gvtype == RSE::GLOBAL_VAR_TYPE_MAX); //type invalid

			Variant value = d["value"];

			if (gvtype >= RSE::GLOBAL_VAR_TYPE_SAMPLER2D) {
				String path = value;
				// Don't load the textures, but still add the parameter so shaders compile correctly while loading.
				if (!p_load_textures || path.is_empty()) {
					value = RID();
				} else {
					Ref<Resource> resource = ResourceLoader::load(path);
					value = resource;
				}
			}

			if (global_shader_uniforms.variables.has(name)) {
				//has it, update it
				global_shader_parameter_set(name, value);
			} else {
				global_shader_parameter_add(name, gvtype, value);
			}
		}
	}
}

void MaterialStorage::global_shader_parameters_clear() {
	RendererUtilities::bump_static_shadow_mutation_epoch();
	global_shader_uniforms.variables.clear(); //not right but for now enough
}

RID MaterialStorage::global_shader_uniforms_get_storage_buffer() const {
	return global_shader_uniforms.buffer;
}

int32_t MaterialStorage::global_shader_parameters_instance_allocate(RID p_instance) {
	ERR_FAIL_COND_V(global_shader_uniforms.instance_buffer_pos.has(p_instance), -1);
	int32_t pos = _global_shader_uniform_allocate(ShaderLanguage::MAX_INSTANCE_UNIFORM_INDICES);
	global_shader_uniforms.instance_buffer_pos[p_instance] = pos; //save anyway
	ERR_FAIL_COND_V_MSG(pos < 0, -1, "Too many instances using shader instance variables. Increase buffer size in Project Settings.");
	global_shader_uniforms.buffer_usage[pos].elements = ShaderLanguage::MAX_INSTANCE_UNIFORM_INDICES;
	return pos;
}

void MaterialStorage::global_shader_parameters_instance_free(RID p_instance) {
	ERR_FAIL_COND(!global_shader_uniforms.instance_buffer_pos.has(p_instance));
	int32_t pos = global_shader_uniforms.instance_buffer_pos[p_instance];
	if (pos >= 0) {
		global_shader_uniforms.buffer_usage[pos].elements = 0;
	}
	global_shader_uniforms.instance_buffer_pos.erase(p_instance);
}

void MaterialStorage::global_shader_parameters_instance_update(RID p_instance, int p_index, const Variant &p_value, int p_flags_count) {
	if (!global_shader_uniforms.instance_buffer_pos.has(p_instance)) {
		return; //just not allocated, ignore
	}
	int32_t pos = global_shader_uniforms.instance_buffer_pos[p_instance];

	if (pos < 0) {
		return; //again, not allocated, ignore
	}
	ERR_FAIL_INDEX(p_index, ShaderLanguage::MAX_INSTANCE_UNIFORM_INDICES);

	Variant::Type value_type = p_value.get_type();
	ERR_FAIL_COND_MSG(p_value.get_type() > Variant::COLOR, "Unsupported variant type for instance parameter: " + Variant::get_type_name(value_type)); //anything greater not supported

	const ShaderLanguage::DataType datatype_from_value[Variant::COLOR + 1] = {
		ShaderLanguage::TYPE_MAX, //nil
		ShaderLanguage::TYPE_BOOL, //bool
		ShaderLanguage::TYPE_INT, //int
		ShaderLanguage::TYPE_FLOAT, //float
		ShaderLanguage::TYPE_MAX, //string
		ShaderLanguage::TYPE_VEC2, //vec2
		ShaderLanguage::TYPE_IVEC2, //vec2i
		ShaderLanguage::TYPE_VEC4, //rect2
		ShaderLanguage::TYPE_IVEC4, //rect2i
		ShaderLanguage::TYPE_VEC3, // vec3
		ShaderLanguage::TYPE_IVEC3, //vec3i
		ShaderLanguage::TYPE_MAX, //xform2d not supported here
		ShaderLanguage::TYPE_VEC4, //vec4
		ShaderLanguage::TYPE_IVEC4, //vec4i
		ShaderLanguage::TYPE_VEC4, //plane
		ShaderLanguage::TYPE_VEC4, //quat
		ShaderLanguage::TYPE_MAX, //aabb not supported here
		ShaderLanguage::TYPE_MAX, //basis not supported here
		ShaderLanguage::TYPE_MAX, //xform not supported here
		ShaderLanguage::TYPE_MAX, //projection not supported here
		ShaderLanguage::TYPE_VEC4 //color
	};

	ShaderLanguage::DataType datatype = ShaderLanguage::TYPE_MAX;
	if (value_type == Variant::INT && p_flags_count > 0) {
		switch (p_flags_count) {
			case 1:
				datatype = ShaderLanguage::TYPE_BVEC2;
				break;
			case 2:
				datatype = ShaderLanguage::TYPE_BVEC3;
				break;
			case 3:
				datatype = ShaderLanguage::TYPE_BVEC4;
				break;
		}
	} else {
		datatype = datatype_from_value[value_type];
	}
	ERR_FAIL_COND_MSG(datatype == ShaderLanguage::TYPE_MAX, "Unsupported variant type for instance parameter: " + Variant::get_type_name(value_type)); //anything greater not supported

	pos += p_index;

	_fill_std140_variant_ubo_value(datatype, 0, p_value, (uint8_t *)&global_shader_uniforms.buffer_values[pos], true); //instances always use linear color in this renderer
	_global_shader_uniform_mark_buffer_dirty(pos, 1);
}

void MaterialStorage::_update_global_shader_uniforms() {
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	if (global_shader_uniforms.buffer_dirty_region_count > 0) {
		uint32_t total_regions = 1 + (global_shader_uniforms.buffer_size / GlobalShaderUniforms::BUFFER_DIRTY_REGION_SIZE);
		if (total_regions / global_shader_uniforms.buffer_dirty_region_count <= 4) {
			// 25% of regions dirty, just update all buffer
			RD::get_singleton()->buffer_update(global_shader_uniforms.buffer, 0, sizeof(GlobalShaderUniforms::Value) * global_shader_uniforms.buffer_size, global_shader_uniforms.buffer_values);
			memset(global_shader_uniforms.buffer_dirty_regions, 0, sizeof(bool) * total_regions);
		} else {
			uint32_t region_byte_size = sizeof(GlobalShaderUniforms::Value) * GlobalShaderUniforms::BUFFER_DIRTY_REGION_SIZE;

			for (uint32_t i = 0; i < total_regions; i++) {
				if (global_shader_uniforms.buffer_dirty_regions[i]) {
					RD::get_singleton()->buffer_update(global_shader_uniforms.buffer, i * region_byte_size, region_byte_size, &global_shader_uniforms.buffer_values[i * GlobalShaderUniforms::BUFFER_DIRTY_REGION_SIZE]);

					global_shader_uniforms.buffer_dirty_regions[i] = false;
				}
			}
		}

		global_shader_uniforms.buffer_dirty_region_count = 0;
	}

	if (global_shader_uniforms.must_update_buffer_materials) {
		// only happens in the case of a buffer variable added or removed,
		// so not often.
		for (const RID &E : global_shader_uniforms.materials_using_buffer) {
			Material *material = material_storage->get_material(E);
			ERR_CONTINUE(!material); //wtf

			if (material->data) {
				material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
				material->data->single_dirty_param = StringName();
			}
			material_storage->_material_queue_update(material, true, false);
		}

		global_shader_uniforms.must_update_buffer_materials = false;
	}

	if (global_shader_uniforms.must_update_texture_materials) {
		// only happens in the case of a buffer variable added or removed,
		// so not often.
		for (const RID &E : global_shader_uniforms.materials_using_texture) {
			Material *material = material_storage->get_material(E);
			ERR_CONTINUE(!material); //wtf

			material_storage->_material_queue_update(material, false, true);
		}

		global_shader_uniforms.must_update_texture_materials = false;
	}
}

/* SHADER API */

RID MaterialStorage::shader_allocate() {
	return shader_owner.allocate_rid();
}

void MaterialStorage::shader_initialize(RID p_rid, bool p_embedded) {
	Shader shader;
	shader.mutex = memnew(Mutex);
	shader.data = nullptr;
	shader.type = SHADER_TYPE_MAX;
	shader.embedded = p_embedded;

	shader_owner.initialize_rid(p_rid, shader);

	if (p_embedded) {
		// Add to the global embedded set.
		MutexLock lock(embedded_set_mutex);
		embedded_set.insert(p_rid);
	}
}

void MaterialStorage::shader_free(RID p_rid) {
	Shader *shader = shader_owner.get_or_null(p_rid);
	ERR_FAIL_NULL(shader);
	ERR_FAIL_COND_MSG(shader->selection_holds, "Original selection must return before owner replacement or free.");

	{
		MutexLock lock(*shader->mutex);

		//make material unreference this
		while (shader->owners.size()) {
			_material_set_shader((*shader->owners.begin())->self, RID(), true);
		}

		//clear data if exists
		if (shader->data) {
			memdelete(shader->data);
		}
	}

	if (shader->embedded) {
		// Remove from the global embedded set.
		MutexLock lock(embedded_set_mutex);
		embedded_set.erase(p_rid);
	}

	memdelete(shader->mutex);

	shader_owner.free(p_rid);
}

void MaterialStorage::shader_set_code(RID p_shader, const String &p_code) {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL(shader);
	ERR_FAIL_COND_MSG(_shader_native_immutable_busy(shader), "Shader native inputs are immutable while retained.");

	MutexLock lock(*shader->mutex);

	const bool was_spatial = shader->type == SHADER_TYPE_3D;
	const bool affected_gi = !shader->owners.is_empty() && _shader_affects_gi(shader);
	shader->code = p_code;
	String mode_string = ShaderLanguage::get_shader_type(p_code);

	ShaderType new_type;
	if (mode_string == "canvas_item") {
		new_type = SHADER_TYPE_2D;
	} else if (mode_string == "particles") {
		new_type = SHADER_TYPE_PARTICLES;
	} else if (mode_string == "spatial") {
		new_type = SHADER_TYPE_3D;
	} else if (mode_string == "sky") {
		new_type = SHADER_TYPE_SKY;
	} else if (mode_string == "fog") {
		new_type = SHADER_TYPE_FOG;
	} else if (mode_string == "texture_blit") {
		new_type = SHADER_TYPE_TEXTURE_BLIT;
	} else {
		new_type = SHADER_TYPE_MAX;
	}

	if (new_type == SHADER_TYPE_3D || shader->type == SHADER_TYPE_3D) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	if (new_type != shader->type) {
		if (shader->data) {
			memdelete(shader->data);
			shader->data = nullptr;
		}

		for (Material *E : shader->owners) {
			Material *material = E;
			material->shader_type = new_type;
			if (material->data) {
				memdelete(material->data);
				material->data = nullptr;
			}
		}

		shader->type = new_type;

		if (new_type < SHADER_TYPE_MAX && shader_data_request_func[new_type]) {
			shader->data = shader_data_request_func[new_type]();
		} else {
			shader->type = SHADER_TYPE_MAX; //invalid
		}

		for (Material *E : shader->owners) {
			Material *material = E;
			if (shader->data) {
				material->data = material_get_data_request_function(new_type)(shader->data);
				material->data->self = material->self;
				material->data->set_next_pass(material->next_pass);
				material->data->set_render_priority(material->priority);
				material->data->postfx_translucency_stage = material->postfx_translucency_stage;
				material->data->postfx_reactive = material->postfx_reactive;
				material->data->postfx_motion_vectors = material->postfx_motion_vectors;
			}
			material->shader_type = new_type;
		}

		if (shader->data) {
			for (const KeyValue<StringName, HashMap<int, RID>> &E : shader->default_texture_parameter) {
				for (const KeyValue<int, RID> &E2 : E.value) {
					shader->data->set_default_texture_parameter(E.key, E2.value, E2.key);
				}
			}
		}
	}

	if (shader->data) {
		shader->data->set_path_hint(shader->path_hint);
		shader->data->set_code(p_code);
	}

	// Recompiling in place can move existing surfaces into or out of the opaque pass.
	if (!shader->owners.is_empty() && (affected_gi || _shader_affects_gi(shader) || was_spatial != (shader->type == SHADER_TYPE_3D))) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
	}
	for (Material *E : shader->owners) {
		Material *material = E;
		if (material->generation != UINT64_MAX) {
			++material->generation;
		}
		if (material->data) {
			material->data->generation = material->generation;
			material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
			material->data->single_dirty_param = StringName();
		}

		material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
		_material_queue_update(material, true, true);
	}
}

void MaterialStorage::shader_set_path_hint(RID p_shader, const String &p_path) {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL(shader);

	shader->path_hint = p_path;
	if (shader->data) {
		shader->data->set_path_hint(p_path);
	}
}

String MaterialStorage::shader_get_code(RID p_shader) const {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL_V(shader, String());
	return shader->code;
}

void MaterialStorage::get_shader_parameter_list(RID p_shader, List<PropertyInfo> *p_param_list) const {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL(shader);
	if (shader->data) {
		return shader->data->get_shader_uniform_list(p_param_list);
	}
}

void MaterialStorage::shader_set_default_texture_parameter(RID p_shader, const StringName &p_name, RID p_texture, int p_index) {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL(shader);
	ERR_FAIL_COND_MSG(_shader_native_immutable_busy(shader), "Shader native inputs are immutable while retained.");
	if (shader->type == SHADER_TYPE_3D) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}

	if (p_texture.is_valid() && TextureStorage::get_singleton()->owns_texture(p_texture)) {
		if (!shader->default_texture_parameter.has(p_name)) {
			shader->default_texture_parameter[p_name] = HashMap<int, RID>();
		}
		shader->default_texture_parameter[p_name][p_index] = p_texture;
	} else {
		if (shader->default_texture_parameter.has(p_name) && shader->default_texture_parameter[p_name].has(p_index)) {
			shader->default_texture_parameter[p_name].erase(p_index);

			if (shader->default_texture_parameter[p_name].is_empty()) {
				shader->default_texture_parameter.erase(p_name);
			}
		}
	}
	if (shader->data) {
		shader->data->set_default_texture_parameter(p_name, p_texture, p_index);
	}

	{
		MutexLock lock(*shader->mutex);

		for (Material *E : shader->owners) {
			Material *material = E;
			if (material->generation != UINT64_MAX) {
				++material->generation;
			}
			if (material->data) {
				material->data->generation = material->generation;
				material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
				material->data->single_dirty_param = StringName();
			}

			_material_queue_update(material, false, true);
		}
	}
}

RID MaterialStorage::shader_get_default_texture_parameter(RID p_shader, const StringName &p_name, int p_index) const {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL_V(shader, RID());
	if (shader->default_texture_parameter.has(p_name) && shader->default_texture_parameter[p_name].has(p_index)) {
		return shader->default_texture_parameter[p_name][p_index];
	}

	return RID();
}

Variant MaterialStorage::shader_get_parameter_default(RID p_shader, const StringName &p_param) const {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL_V(shader, Variant());
	if (shader->data) {
		return shader->data->get_default_parameter(p_param);
	}
	return Variant();
}

void MaterialStorage::shader_set_data_request_function(ShaderType p_shader_type, ShaderDataRequestFunction p_function) {
	ERR_FAIL_INDEX(p_shader_type, SHADER_TYPE_MAX);
	shader_data_request_func[p_shader_type] = p_function;
}

MaterialStorage::ShaderData *MaterialStorage::shader_get_data(RID p_shader) const {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL_V(shader, nullptr);
	return shader->data;
}

RenderingServerTypes::ShaderNativeSourceCode MaterialStorage::shader_get_native_source_code(RID p_shader) const {
	Shader *shader = shader_owner.get_or_null(p_shader);
	ERR_FAIL_NULL_V(shader, RenderingServerTypes::ShaderNativeSourceCode());
	if (shader->data) {
		return shader->data->get_native_source_code();
	}
	return RenderingServerTypes::ShaderNativeSourceCode();
}

void MaterialStorage::shader_embedded_set_lock() {
	embedded_set_mutex.lock();
}

const HashSet<RID> &MaterialStorage::shader_embedded_set_get() const {
	return embedded_set;
}

void MaterialStorage::shader_embedded_set_unlock() {
	embedded_set_mutex.unlock();
}

/* MATERIAL API */

void MaterialStorage::_material_uniform_set_erased(void *p_material) {
	RID rid = *(RID *)p_material;
	Material *material = MaterialStorage::get_singleton()->get_material(rid);
	if (material) {
		if (material->data) {
			// Uniform set may be gone because a dependency was erased. This happens
			// if a texture is deleted, so re-create it.
			MaterialStorage::get_singleton()->_material_queue_update(material, false, true);
		}
		material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
	}
}

void MaterialStorage::_material_queue_update(Material *material, bool p_uniform, bool p_texture) {
	MutexLock lock(material_update_list_mutex);
	material->uniform_dirty = material->uniform_dirty || p_uniform;
	material->texture_dirty = material->texture_dirty || p_texture;

	if (material->update_element.in_list()) {
		return;
	}

	material_update_list.add(&material->update_element);
}

void MaterialStorage::_material_queue_single_local_param_update(Material *material, const StringName &p_param) {
	MutexLock lock(material_update_list_mutex);
	if (material->data) {
		if (!material->uniform_dirty && !material->texture_dirty) {
			material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_SINGLE_LOCAL;
			material->data->single_dirty_param = p_param;
		} else if (material->data->uniform_patch_mode != MaterialData::UniformPatchMode::PATCH_SINGLE_LOCAL || material->data->single_dirty_param != p_param) {
			material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
			material->data->single_dirty_param = StringName();
		}
	}
	material->uniform_dirty = true;
	if (material->update_element.in_list()) {
		return;
	}
	material_update_list.add(&material->update_element);
}

void MaterialStorage::_update_queued_materials() {
	SelfList<Material>::List copy;
	{
		MutexLock lock(material_update_list_mutex);
		while (SelfList<Material> *E = material_update_list.first()) {
			DEV_ASSERT(E == &E->self()->update_element);
			material_update_list.remove(E);
			copy.add(E);
		}
	}

	while (SelfList<Material> *E = copy.first()) {
		Material *material = E->self();
		copy.remove(E);
		if (material->data && material->data->native_immutable_busy()) {
			_material_queue_update(material, false, false);
			continue;
		}
		bool uniforms_changed = false;
		if (material->data) {
			// Reset once per service turn; linear/sRGB helper calls OR failures.
			material->data->update_retry_pending = false;
			material->data->update_uniform_set_changed = false;
		}

		if (material->data) {
			uniforms_changed = material->data->update_parameters(material->params, material->uniform_dirty, material->texture_dirty);
		}
		const bool retry = material->data && material->data->update_retry_pending;
		if (material->data) {
			if (retry) {
				material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
				material->data->single_dirty_param = StringName();
			} else {
				material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_NONE;
				material->data->single_dirty_param = StringName();
			}
		}
		material->texture_dirty = retry;
		material->uniform_dirty = retry;
		if (retry) {
			// Requeue exactly one next-turn attempt; _material_queue_update coalesces it.
			_material_queue_update(material, false, false);
		}

		if (uniforms_changed || (material->data && material->data->update_uniform_set_changed)) {
			//some implementations such as 3D renderer cache the material uniform set, so update is required
			material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
		}
	}
}

RID MaterialStorage::material_allocate() {
	return material_owner.allocate_rid();
}

void MaterialStorage::material_initialize(RID p_rid) {
	material_owner.initialize_rid(p_rid);
	Material *material = material_owner.get_or_null(p_rid);
	material->self = p_rid;
}

void MaterialStorage::material_free(RID p_rid) {
	Material *material = material_owner.get_or_null(p_rid);
	ERR_FAIL_NULL(material);
	ERR_FAIL_COND_MSG(material->selection_holds, "Original selection must return before owner replacement or free.");

	// Need to clear texture arrays to prevent spin locking of their RID's.
	// This happens when the app is being closed.
	for (KeyValue<StringName, Variant> &E : material->params) {
		if (E.value.get_type() == Variant::ARRAY) {
			// Clear the array for this material only (the array may be shared).
			E.value = Variant();
		}
	}

	_material_set_shader(p_rid, RID(), true); //clean up shader
	material->dependency.deleted_notify(p_rid);

	material_owner.free(p_rid);
}

bool MaterialStorage::_shader_affects_gi(const Shader *p_shader) {
	// The opaque capture passes include cutouts and unshaded emitters. The shader's
	// shadow predicate also conservatively includes alpha depth prepasses.
	return !p_shader || p_shader->type == SHADER_TYPE_SKY || p_shader->type == SHADER_TYPE_MAX ||
			(p_shader->type == SHADER_TYPE_3D && (!p_shader->data || p_shader->data->casts_shadows()));
}

bool MaterialStorage::_material_affects_gi(const Material *p_material) const {
	for (int depth = 0; depth < 8; depth++) {
		if (!p_material || _shader_affects_gi(p_material->shader)) {
			return true;
		}
		if (p_material->next_pass.is_null()) {
			return false;
		}
		p_material = material_owner.get_or_null(p_material->next_pass);
	}
	return true; // Cyclic or unusually long pass chain.
}

bool MaterialStorage::material_affects_gi(RID p_material) const {
	const Material *material = material_owner.get_or_null(p_material);
	// A missing or incompatible surface material falls back to the default opaque material.
	return !material || material->shader_type != SHADER_TYPE_3D || !material->data || _material_affects_gi(material);
}

void MaterialStorage::material_set_shader(RID p_material, RID p_shader) {
	_material_set_shader(p_material, p_shader, false);
}

void MaterialStorage::_material_set_shader(RID p_material, RID p_shader, bool p_freeing) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL(material);
	ERR_FAIL_COND_MSG(material->selection_holds, "Original selection must return before owner replacement or free.");
	ERR_FAIL_COND_MSG(!p_freeing && material->data && material->data->native_immutable_busy(), "Material native inputs are immutable while retained.");
	if (material->generation != UINT64_MAX) {
		material->generation++;
	}

	Shader *next_shader = p_shader.is_valid() ? shader_owner.get_or_null(p_shader) : nullptr;
	// Switching between spatial and missing/incompatible shaders changes the opaque fallback.
	const bool was_spatial = material->shader_type == SHADER_TYPE_3D;
	const bool is_spatial = next_shader && next_shader->type == SHADER_TYPE_3D;
	if (material->shader != next_shader &&
			(was_spatial != is_spatial || (material->shader && _shader_affects_gi(material->shader)) || (next_shader && _shader_affects_gi(next_shader)))) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		if ((material->shader && material->shader->type == SHADER_TYPE_3D) || (next_shader && next_shader->type == SHADER_TYPE_3D)) {
			RendererUtilities::bump_static_shadow_mutation_epoch();
		}
	}

	if (material->data) {
		memdelete(material->data);
		material->data = nullptr;
	}

	if (material->shader) {
		{
			MutexLock lock(*material->shader->mutex);
			material->shader->owners.erase(material);
		}

		material->shader = nullptr;
		material->shader_type = SHADER_TYPE_MAX;
	}

	if (p_shader.is_null()) {
		material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
		material->shader_id = 0;
		return;
	}

	Shader *shader = get_shader(p_shader);
	ERR_FAIL_NULL(shader);

	MutexLock lock(*shader->mutex);

	material->shader = shader;
	material->shader_type = shader->type;
	material->shader_id = p_shader.get_local_index();
	shader->owners.insert(material);

	if (shader->type == SHADER_TYPE_MAX) {
		return;
	}

	ERR_FAIL_NULL(shader->data);

	material->data = material_data_request_func[shader->type](shader->data);
	material->data->self = p_material;
	material->data->generation = material->generation;
	material->data->set_next_pass(material->next_pass);
	material->data->set_render_priority(material->priority);
	material->data->postfx_translucency_stage = material->postfx_translucency_stage;
	material->data->postfx_reactive = material->postfx_reactive;
	material->data->postfx_motion_vectors = material->postfx_motion_vectors;
	material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
	material->data->single_dirty_param = StringName();
	//updating happens later
	material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
	_material_queue_update(material, true, true);
}

MaterialStorage::ShaderData *MaterialStorage::material_get_shader_data(RID p_material) {
	const MaterialStorage::Material *material = MaterialStorage::get_singleton()->get_material(p_material);
	if (material && material->shader && material->shader->data) {
		return material->shader->data;
	}

	return nullptr;
}

void MaterialStorage::material_set_param(RID p_material, const StringName &p_param, const Variant &p_value) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL(material);
	if (material->data && material->data->native_immutable_busy()) {
		// Horizon 2 [B-092]: Permit zero-churn in-place UBO updates exclusively for
		// declared scalar/vector runtime scene-environment coupling uniforms on live
		// external-output particle materials without bumping material->generation or
		// rebuilding descriptor sets. All other mutations remain strictly rejected.
		static const StringName kEnvLightDir("u_light_dir");
		static const StringName kEnvLightColor("u_light_color");
		static const StringName kEnvLightEnergy("u_light_energy");
		static const StringName kEnvAmbientTop("u_ambient_top");
		static const StringName kEnvAmbientBottom("u_ambient_bottom");
		static const StringName kEnvFogColor("u_fog_color");
		static const StringName kEnvFogDensity("u_fog_density");
		static const StringName kBudgetStepCount("u_step_count");
		static const StringName kSimTime("u_sim_time");
		const bool is_env_param =
				p_param == kEnvLightDir || p_param == kEnvLightColor || p_param == kEnvLightEnergy ||
				p_param == kEnvAmbientTop || p_param == kEnvAmbientBottom ||
				p_param == kEnvFogColor || p_param == kEnvFogDensity ||
				p_param == kBudgetStepCount || p_param == kSimTime;
		if (is_env_param &&
				p_value.get_type() != Variant::NIL && p_value.get_type() != Variant::OBJECT &&
				material->shader && material->shader->data &&
				material->shader->data->uniforms.has(p_param) &&
				!material->shader->data->is_parameter_texture(p_param)) {
			material->params[p_param] = p_value;
			const MaterialData::UniformPatchMode prev_mode = material->data->uniform_patch_mode;
			const StringName prev_param = material->data->single_dirty_param;
			material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_SINGLE_LOCAL;
			material->data->single_dirty_param = p_param;
			const bool updated = material->data->update_retained_env_ubo(material->params);
			material->data->uniform_patch_mode = prev_mode;
			material->data->single_dirty_param = prev_param;
			if (updated) {
				return;
			}
		}
		ERR_FAIL_MSG("Material native inputs are immutable while retained.");
	}
	if (material->generation != UINT64_MAX) {
		material->generation++;
	}

	bool changed = false;
	if (p_value.get_type() == Variant::NIL) {
		changed = material->params.erase(p_param);
	} else {
		ERR_FAIL_COND(p_value.get_type() == Variant::OBJECT); //object not allowed
		Variant *existing = material->params.getptr(p_param);
		changed = (existing == nullptr) || (*existing != p_value);
		material->params[p_param] = p_value;
	}
	if (changed && _material_affects_gi(material)) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		if (material->shader && material->shader->type == SHADER_TYPE_3D) {
			if (!material->shader->data || material->shader->data->affects_shadow_depth()) {
				RendererUtilities::bump_static_shadow_mutation_epoch();
			} else {
				RendererUtilities::bump_shadow_mutation_epoch();
			}
		}
	}

	if (material->shader && material->shader->data) { //shader is valid
		bool is_texture = material->shader->data->is_parameter_texture(p_param);
		if (!is_texture && p_value.get_type() != Variant::NIL) {
			_material_queue_single_local_param_update(material, p_param);
		} else {
			if (material->data) {
				material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
				material->data->single_dirty_param = StringName();
			}
			_material_queue_update(material, !is_texture, is_texture);
		}
	} else {
		if (material->data) {
			material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
			material->data->single_dirty_param = StringName();
		}
		_material_queue_update(material, true, true);
	}
	if (material->data) {
		material->data->generation = material->generation;
	}
}

Variant MaterialStorage::material_get_param(RID p_material, const StringName &p_param) const {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL_V(material, Variant());
	if (material->params.has(p_param)) {
		return material->params[p_param];
	} else {
		return Variant();
	}
}

void MaterialStorage::material_set_next_pass(RID p_material, RID p_next_material) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL(material);
	ERR_FAIL_COND_MSG(material->data && material->data->native_immutable_busy(), "Material native inputs are immutable while retained.");

	if (material->next_pass == p_next_material) {
		return;
	}

	if ((material->next_pass.is_valid() && _material_affects_gi(get_material(material->next_pass))) ||
			(p_next_material.is_valid() && _material_affects_gi(get_material(p_next_material)))) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		if (material->shader && material->shader->type == SHADER_TYPE_3D) {
			RendererUtilities::bump_static_shadow_mutation_epoch();
		}
	}
	material->next_pass = p_next_material;
	if (material->generation != UINT64_MAX) {
		material->generation++;
	}
	if (material->data) {
		material->data->set_next_pass(p_next_material);
		material->data->generation = material->generation;
	}

	material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
}

void MaterialStorage::material_set_render_priority(RID p_material, int priority) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL(material);
	ERR_FAIL_COND_MSG(material->data && material->data->native_immutable_busy(), "Material native inputs are immutable while retained.");
	if (material->priority != priority && _material_affects_gi(material)) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		if (material->shader && material->shader->type == SHADER_TYPE_3D) {
			RendererUtilities::bump_static_shadow_mutation_epoch();
		}
	}
	material->priority = priority;
	if (material->generation != UINT64_MAX) {
		material->generation++;
	}
	if (material->data) {
		material->data->set_render_priority(priority);
		material->data->generation = material->generation;
	}
	material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
}

void MaterialStorage::material_set_postfx_hints(RID p_material, int p_translucency_stage, float p_reactive, bool p_motion_vectors) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL(material);
	const uint8_t stage = uint8_t(CLAMP(p_translucency_stage, 0, 2));
	const float reactive = p_reactive < 0.0f ? -1.0f : CLAMP(p_reactive, 0.0f, 1.0f);
	material->postfx_translucency_stage = stage;
	material->postfx_reactive = reactive;
	material->postfx_motion_vectors = p_motion_vectors;
	if (material->data) {
		material->data->postfx_translucency_stage = stage;
		material->data->postfx_reactive = reactive;
		material->data->postfx_motion_vectors = p_motion_vectors;
	}
	material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
}

Dictionary MaterialStorage::material_get_postfx_hints(RID p_material) const {
	Dictionary out;
	const Material *material = material_owner.get_or_null(p_material);
	if (!material) {
		return out;
	}
	out["translucency_stage"] = int(material->postfx_translucency_stage);
	out["reactive"] = material->postfx_reactive;
	out["motion_vectors"] = material->postfx_motion_vectors;
	return out;
}

uint64_t MaterialStorage::material_get_generation(RID p_material) const {
	const Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL_V(material, 0);
	return material->generation;
}

Error MaterialStorage::material_get_native_preparation_data(RID p_material, uint64_t p_expected_generation, MaterialData *&r_data) {
	r_data = nullptr;
	const Material *material = material_owner.get_or_null(p_material);
	if (!material || material->shader_type != SHADER_TYPE_3D || !material->data ||
			!material->shader || !material->shader->data || material->generation != p_expected_generation || material->generation == UINT64_MAX) {
		return ERR_INVALID_DATA;
	}
	// Preparation consumes a serviced original material, never a dirty fallback.
	if (material->uniform_dirty || material->texture_dirty) {
		return ERR_BUSY;
	}
	if (material->next_pass.is_valid()) {
		return ERR_UNAVAILABLE;
	}
	r_data = material->data;
	return OK;
}

bool MaterialStorage::material_is_animated(RID p_material) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL_V(material, false);
	if (material->shader && material->shader->data) {
		if (material->shader->data->is_animated()) {
			return true;
		} else if (material->next_pass.is_valid()) {
			return material_is_animated(material->next_pass);
		}
	}
	return false; //by default nothing is animated
}

bool MaterialStorage::material_casts_shadows(RID p_material) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL_V(material, true);
	if (material->shader && material->shader->data) {
		if (material->shader->data->casts_shadows()) {
			return true;
		} else if (material->next_pass.is_valid()) {
			return material_casts_shadows(material->next_pass);
		}
	}
	return true; //by default everything casts shadows
}

RSE::CullMode RendererRD::MaterialStorage::material_get_cull_mode(RID p_material) const {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL_V(material, RSE::CULL_MODE_DISABLED);
	ERR_FAIL_NULL_V(material->shader, RSE::CULL_MODE_DISABLED);
	if (material->shader->type == ShaderType::SHADER_TYPE_3D && material->shader->data) {
		RendererSceneRenderImplementation::SceneShaderForwardClustered::ShaderData *sd_clustered = dynamic_cast<RendererSceneRenderImplementation::SceneShaderForwardClustered::ShaderData *>(material->shader->data);
		if (sd_clustered) {
			return (RSE::CullMode)sd_clustered->cull_mode;
		}

		RendererSceneRenderImplementation::SceneShaderForwardMobile::ShaderData *sd_mobile = dynamic_cast<RendererSceneRenderImplementation::SceneShaderForwardMobile::ShaderData *>(material->shader->data);
		if (sd_mobile) {
			return (RSE::CullMode)sd_mobile->cull_mode;
		}

		RendererSceneRenderImplementation::SceneShaderAngeUnified::ShaderData *sd_ange = dynamic_cast<RendererSceneRenderImplementation::SceneShaderAngeUnified::ShaderData *>(material->shader->data);
		if (sd_ange) {
			return (RSE::CullMode)sd_ange->cull_mode;
		}
	}
	return RSE::CULL_MODE_DISABLED;
}

void MaterialStorage::material_get_instance_shader_parameters(RID p_material, List<InstanceShaderParam> *r_parameters) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL(material);
	if (material->shader && material->shader->data) {
		material->shader->data->get_instance_param_list(r_parameters);

		if (material->next_pass.is_valid()) {
			material_get_instance_shader_parameters(material->next_pass, r_parameters);
		}
	}
}

void MaterialStorage::material_update_dependency(RID p_material, DependencyTracker *p_instance) {
	Material *material = material_owner.get_or_null(p_material);
	ERR_FAIL_NULL(material);
	p_instance->update_dependency(&material->dependency);
	if (material->next_pass.is_valid()) {
		material_update_dependency(material->next_pass, p_instance);
	}
}

MaterialStorage::Samplers MaterialStorage::samplers_rd_allocate(float p_mipmap_bias, RSE::ViewportAnisotropicFiltering anisotropic_filtering_level, bool p_anisotropic_mipmaps) const {
	Samplers samplers;
	samplers.mipmap_bias = p_mipmap_bias;
	samplers.anisotropic_filtering_level = (int)anisotropic_filtering_level;
	samplers.use_nearest_mipmap_filter = GLOBAL_GET_CACHED(bool, "rendering/textures/default_filters/use_nearest_mipmap_filter");

	RD::SamplerFilter mip_filter = samplers.use_nearest_mipmap_filter ? RD::SAMPLER_FILTER_NEAREST : RD::SAMPLER_FILTER_LINEAR;
	float anisotropy_max = float(1 << samplers.anisotropic_filtering_level);

	for (int i = 1; i < RSE::CANVAS_ITEM_TEXTURE_FILTER_MAX; i++) {
		for (int j = 1; j < RSE::CANVAS_ITEM_TEXTURE_REPEAT_MAX; j++) {
			RD::SamplerState sampler_state;
			switch (i) {
				case RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST: {
					sampler_state.mag_filter = RD::SAMPLER_FILTER_NEAREST;
					sampler_state.min_filter = RD::SAMPLER_FILTER_NEAREST;
					sampler_state.max_lod = 0;
				} break;
				case RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR: {
					sampler_state.mag_filter = RD::SAMPLER_FILTER_LINEAR;
					sampler_state.min_filter = RD::SAMPLER_FILTER_LINEAR;
					sampler_state.max_lod = 0;
				} break;
				case RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS: {
					sampler_state.mag_filter = RD::SAMPLER_FILTER_NEAREST;
					sampler_state.min_filter = RD::SAMPLER_FILTER_NEAREST;
					sampler_state.mip_filter = mip_filter;
					sampler_state.lod_bias = samplers.mipmap_bias;
				} break;
				case RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS: {
					sampler_state.mag_filter = RD::SAMPLER_FILTER_LINEAR;
					sampler_state.min_filter = RD::SAMPLER_FILTER_LINEAR;
					sampler_state.mip_filter = mip_filter;
					sampler_state.lod_bias = samplers.mipmap_bias;
					sampler_state.use_anisotropy = p_anisotropic_mipmaps;
					sampler_state.anisotropy_max = anisotropy_max;
				} break;
				case RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC: {
					sampler_state.mag_filter = RD::SAMPLER_FILTER_NEAREST;
					sampler_state.min_filter = RD::SAMPLER_FILTER_NEAREST;
					sampler_state.mip_filter = mip_filter;
					sampler_state.lod_bias = samplers.mipmap_bias;
					sampler_state.use_anisotropy = true;
					sampler_state.anisotropy_max = anisotropy_max;
				} break;
				case RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC: {
					sampler_state.mag_filter = RD::SAMPLER_FILTER_LINEAR;
					sampler_state.min_filter = RD::SAMPLER_FILTER_LINEAR;
					sampler_state.mip_filter = mip_filter;
					sampler_state.lod_bias = samplers.mipmap_bias;
					sampler_state.use_anisotropy = true;
					sampler_state.anisotropy_max = anisotropy_max;

				} break;
				default: {
				}
			}
			switch (j) {
				case RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED: {
					sampler_state.repeat_u = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
					sampler_state.repeat_v = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
					sampler_state.repeat_w = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;

				} break;
				case RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED: {
					sampler_state.repeat_u = RD::SAMPLER_REPEAT_MODE_REPEAT;
					sampler_state.repeat_v = RD::SAMPLER_REPEAT_MODE_REPEAT;
					sampler_state.repeat_w = RD::SAMPLER_REPEAT_MODE_REPEAT;
				} break;
				case RSE::CANVAS_ITEM_TEXTURE_REPEAT_MIRROR: {
					sampler_state.repeat_u = RD::SAMPLER_REPEAT_MODE_MIRRORED_REPEAT;
					sampler_state.repeat_v = RD::SAMPLER_REPEAT_MODE_MIRRORED_REPEAT;
					sampler_state.repeat_w = RD::SAMPLER_REPEAT_MODE_MIRRORED_REPEAT;
				} break;
				default: {
				}
			}

			samplers.rids[i][j] = RD::get_singleton()->sampler_create(sampler_state);
		}
	}

	return samplers;
}

void MaterialStorage::samplers_rd_free(Samplers &p_samplers) const {
	for (int i = 1; i < RSE::CANVAS_ITEM_TEXTURE_FILTER_MAX; i++) {
		for (int j = 1; j < RSE::CANVAS_ITEM_TEXTURE_REPEAT_MAX; j++) {
			if (p_samplers.rids[i][j].is_valid()) {
				RD::get_singleton()->free_rid(p_samplers.rids[i][j]);
				p_samplers.rids[i][j] = RID();
			}
		}
	}
}

void MaterialStorage::material_set_data_request_function(ShaderType p_shader_type, MaterialStorage::MaterialDataRequestFunction p_function) {
	ERR_FAIL_INDEX(p_shader_type, SHADER_TYPE_MAX);
	material_data_request_func[p_shader_type] = p_function;
}

MaterialStorage::MaterialDataRequestFunction MaterialStorage::material_get_data_request_function(ShaderType p_shader_type) {
	ERR_FAIL_INDEX_V(p_shader_type, SHADER_TYPE_MAX, nullptr);
	return material_data_request_func[p_shader_type];
}

Error MaterialStorage::material_recipe_source_acquire(RID p_material, NativeRecipeSource &source, uint32_t limit, uint32_t p_allowed_rejections) {
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (source.is_active() || source.selection.is_active() || source.physical.is_active()) {
		return ERR_ALREADY_IN_USE;
	}
	if (!limit || limit > 1024) {
		return ERR_INVALID_PARAMETER;
	}
	// Resolve the generation here under the original RT owner, never accept a
	// caller-copied revision as selection or a native ready-shader identity.
	const Error selected = material_selection_acquire(p_material, source.selection, material_get_generation(p_material));
	if (selected != OK) {
		return selected;
	}
	source.owner = this;
	NativeSelectionShaderFeatures features;
	auto fail = [&](Error error) {
		const Error returned = material_recipe_source_release(source);
		return returned == OK ? error : returned; // A return prefix stays in source.
	};
	Error error = material_selection_get_shader_features(source.selection, features);
	if (error != OK) {
		return fail(error);
	}
	if (!features.compiled.zero_displacement || (features.compiled.material_recipe_rejections & ~p_allowed_rejections) != 0) {
		return fail(ERR_UNAVAILABLE);
	}
	auto *material = material_owner.get_or_null(p_material);
	RID ready_shader, uniform_set;
	uint64_t mask = 0;
	error = material->data->get_native_recipe_shader_if_ready(ready_shader, mask, uniform_set, p_allowed_rejections);
	if (error != OK) {
		return fail(error);
	}
	uint64_t actual_mask = 0;
	error = rd->shader_get_native_vertex_input_mask_if_ready(ready_shader, actual_mask);
	if (error != OK || ready_shader.is_null() || mask != actual_mask) {
		return fail(error == OK ? ERR_INVALID_DATA : error);
	}
	const uint64_t supported_mask = (1ull << 0) | (1ull << 1) | (1ull << 3) | (1ull << 4) | (1ull << 5);
	if (!(actual_mask & 1) || (actual_mask & ~supported_mask)) {
		return fail(ERR_UNAVAILABLE);
	}
	RD::ShaderReflection layout;
	error = rd->shader_get_native_raster_layout_if_ready(ready_shader, layout);
	if (error != OK) {
		return fail(error);
	}
	if (layout.uniform_sets.size() > 4 || layout.push_constant_size != 16 || !layout.stages_bits.has_flag(RD::SHADER_STAGE_FRAGMENT_BIT)) {
		return fail(ERR_UNAVAILABLE);
	}
	for (const auto &set : layout.uniform_sets) {
		for (const auto &binding : set) {
			if (binding.writable || binding.type == RD::UNIFORM_TYPE_IMAGE || binding.type == RD::UNIFORM_TYPE_IMAGE_BUFFER) {
				return fail(ERR_UNAVAILABLE);
			}
		}
	}
	NativeMaterialFuturePipelinePlan plan;
	error = material_selection_get_future_pipeline_hold_plan(source.selection, ready_shader, uniform_set, plan, limit);
	if (error != OK) {
		return fail(error);
	}
	Vector<RD::NativeProspectiveKey> future_closure;
	Vector<RD::NativeProspectiveSymbol> symbols;
	if (symbols.resize(1) != OK) {
		return fail(ERR_OUT_OF_MEMORY);
	}
	symbols.write[0] = plan.pipeline;
	{
		MutexLock lock(rd->_thread_safe_);
		error = rd->_native_prospective_closure_keys_locked(plan.roots, symbols, limit, false, future_closure);
	}
	if (error != OK) {
		return fail(error);
	}
	// Retain the exact RAW material roots without the not-yet-created pipeline.
	// This is the original material future plan, including all default samplers.
	error = rd->native_immutable_hold_acquire(plan.material.roots, source.physical, limit);
	if (error != OK) {
		return fail(error);
	}
	if (plan.material.snapshot.uniform_set.is_valid() && plan.material.snapshot.uniform_set_index != 3) {
		return fail(ERR_UNAVAILABLE);
	}
	source.borrowed_closure_nodes = source.physical._resource_span().size();
	source.material_future_closure_nodes = future_closure.size();
	source.plan = std::move(plan);
	for (const auto &state : material->data->native_uniform_sets) {
		if (state.supported && state.uniform_set == uniform_set && state.owner_generation == source.plan.material.uniform_state_owner_generation && state.shader == source.plan.material.uniform_state_shader) {
			source.uniform_sources = state.uniform_sources;
			break;
		}
	}
	source.layout = std::move(layout);
	source.input_mask = actual_mask;
	return OK;
}

Error MaterialStorage::material_recipe_source_release(NativeRecipeSource &source) {
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || source.owner != this) {
		return ERR_UNAUTHORIZED;
	}
	if (source.physical.is_active()) {
		const Error released = rd->native_immutable_hold_release(source.physical);
		if (released != OK) {
			return released;
		}
	}
	if (source.selection.is_active()) {
		const Error released = material_selection_release(source.selection);
		if (released != OK) {
			return released;
		}
	}
	source.plan = NativeMaterialFuturePipelinePlan();
	source.input_mask = 0;
	source.layout = RD::ShaderReflection();
	source.uniform_sources.clear();
	source.borrowed_closure_nodes = source.material_future_closure_nodes = 0;
	source.owner = nullptr;
	return OK;
}

#include "servers/rendering/renderer_rd/native_material_recipe_roster.h"

Error NativeMaterialRecipeRoster::_begin_material(MaterialStorage &storage, RID selected, uint32_t limit, uint32_t p_allowed_rejections) {
	if (is_active()) {
		return ERR_ALREADY_IN_USE;
	}
	RD *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!limit || limit > 1024) {
		return ERR_INVALID_PARAMETER;
	}
	const Error error = storage.material_recipe_source_acquire(selected, material, limit, p_allowed_rejections);
	if (error != OK) {
		if (material.is_active()) {
			material_owner = &storage;
			device = rd;
		}
		return error;
	}
	material_owner = &storage;
	device = rd;
	return OK;
}

Error NativeMaterialRecipeRoster::_begin(MaterialStorage &storage, MeshStorage &meshes, RID selected, RID selected_mesh, uint32_t selected_surface, RD::FramebufferFormatID format, uint32_t limit, uint32_t p_allowed_rejections) {
	Error error = _begin_material(storage, selected, limit, p_allowed_rejections);
	if (error != OK) {
		return error;
	}
	mesh_owner = &meshes;
	error = meshes.mesh_selection_acquire(selected_mesh, mesh);
	if (error == OK) {
		error = meshes.mesh_selection_source_hold_acquire(mesh, selected_surface, surface);
	}
	if (error == OK && (surface.is_external() || surface.get_primitive() != RSE::PRIMITIVE_TRIANGLES || surface.get_vertex_count() != 4 || surface.get_index_count() != 6)) {
		error = ERR_UNAVAILABLE;
	}
	if (error == OK && surface.get_material_selection().is_valid() && surface.get_material_selection() != selected) {
		error = ERR_INVALID_DATA;
	}
	if (error == OK) {
		error = device->framebuffer_format_get_native_layout(format, framebuffer);
	}
	if (error == OK) {
		// Exact finite normal opaque raster target. Keep the complete actual VRS
		// roster, but explicitly refuse it rather than silently dropping VRS.
		if (framebuffer.view_count != 1 || framebuffer.vrs_method != RD::VRS_METHOD_NONE || framebuffer.vrs_attachment != RD::ATTACHMENT_UNUSED || framebuffer.attachments.size() != 2 || framebuffer.passes.size() != 1 || framebuffer.passes[0].color_attachments.size() != 1 || framebuffer.passes[0].depth_attachment < 0 || !framebuffer.passes[0].input_attachments.is_empty() || !framebuffer.passes[0].resolve_attachments.is_empty() || framebuffer.passes[0].preserve_attachments.size() || framebuffer.passes[0].depth_resolve_attachment != RD::ATTACHMENT_UNUSED) {
			error = ERR_UNAVAILABLE;
		}
	}
	if (error == OK) {
		const uint32_t depth = framebuffer.passes[0].depth_attachment;
		const int32_t color = framebuffer.passes[0].color_attachments[0];
		const bool copy_ok = p_allowed_rejections != 0
				? ((framebuffer.attachments[color].usage_flags & RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT) != 0)
				: ((framebuffer.attachments[depth].usage_flags & RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT) != 0);
		if (depth >= uint32_t(framebuffer.attachments.size()) || color < 0 || color >= framebuffer.attachments.size() || uint32_t(color) == depth || framebuffer.attachments[depth].format != RD::DATA_FORMAT_D32_SFLOAT || !copy_ok || material.get_layout().fragment_output_mask != 1) {
			error = ERR_UNAVAILABLE;
		}
		for (const auto &attachment : framebuffer.attachments) {
			if (attachment.samples != RD::TEXTURE_SAMPLES_1 || attachment.usage_flags == RD::AttachmentFormat::UNUSED_ATTACHMENT || (attachment.usage_flags & RD::TEXTURE_USAGE_VRS_ATTACHMENT_BIT)) {
				error = ERR_UNAVAILABLE;
			}
		}
	}
	if (error == OK) {
		target_height = p_allowed_rejections ? 16u : 32u;
		framebuffer_format = format;
		return OK;
	}
	const Error returned = release();
	return returned == OK ? error : returned;
}

Error NativeMaterialRecipeRoster::_material_data(MaterialStorage::MaterialData *&out) const {
	if (!device || device != RD::get_singleton() || !device->native_immutable_is_render_thread() || !material_owner || !material.is_valid()) {
		return ERR_UNAUTHORIZED;
	}
	return material_owner->material_get_native_preparation_data(material.selection.rid, material.selection.generation, out);
}

Error NativeMaterialRecipeRoster::_input_kind(RD::UniformType type, uint32_t index, RD::NativeProspectiveInput::Kind &out) {
	switch (type) {
		case RD::UNIFORM_TYPE_UNIFORM_BUFFER:
			out = RD::NativeProspectiveInput::UNIFORM_BUFFER;
			return OK;
		case RD::UNIFORM_TYPE_STORAGE_BUFFER:
			out = RD::NativeProspectiveInput::STORAGE_BUFFER;
			return OK;
		case RD::UNIFORM_TYPE_TEXTURE:
			out = RD::NativeProspectiveInput::TEXTURE;
			return OK;
		case RD::UNIFORM_TYPE_SAMPLER:
			out = RD::NativeProspectiveInput::SAMPLER;
			return OK;
		case RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE:
			out = index % 2 ? RD::NativeProspectiveInput::TEXTURE : RD::NativeProspectiveInput::SAMPLER;
			return OK;
		default:
			return ERR_UNAVAILABLE;
	}
}

Error NativeMaterialRecipeRoster::_validate_borrowed(const RD::ShaderUniform &reflected, const RD::Uniform &source) const {
	if (source.uniform_type != reflected.type || reflected.writable) {
		return ERR_INVALID_DATA;
	}
	const bool buffer = reflected.type == RD::UNIFORM_TYPE_UNIFORM_BUFFER || reflected.type == RD::UNIFORM_TYPE_STORAGE_BUFFER;
	const uint64_t expected = buffer ? 1 : uint64_t(reflected.length) * (reflected.type == RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE ? 2 : 1);
	if (!expected || expected != source.get_id_count()) {
		return ERR_INVALID_DATA;
	}
	MutexLock lock(device->_thread_safe_);
	for (uint32_t i = 0; i < source.get_id_count(); i++) {
		const RID rid = source.get_id(i);
		RD::NativeProspectiveInput::Kind kind;
		const Error typed = _input_kind(reflected.type, i, kind);
		if (typed != OK || rid.is_null() || device->native_immutable_resource_is_retiring(rid)) {
			return typed == OK ? ERR_INVALID_DATA : typed;
		}
		switch (kind) {
			case RD::NativeProspectiveInput::UNIFORM_BUFFER: {
				const auto *actual = device->uniform_buffer_owner.get_or_null(rid);
				if (!actual || !actual->driver_id || actual->size < reflected.length) {
					return ERR_INVALID_DATA;
				}
			} break;
			case RD::NativeProspectiveInput::STORAGE_BUFFER: {
				const auto *actual = device->storage_buffer_owner.get_or_null(rid);
				if (!actual || !actual->driver_id || (reflected.length && actual->size != reflected.length)) {
					return ERR_INVALID_DATA;
				}
			} break;
			case RD::NativeProspectiveInput::TEXTURE: {
				const auto *actual = device->texture_owner.get_or_null(rid);
				if (!actual || !actual->driver_id || !(actual->usage_flags & RD::TEXTURE_USAGE_SAMPLING_BIT)) {
					return ERR_INVALID_DATA;
				}
			} break;
			case RD::NativeProspectiveInput::SAMPLER: {
				const auto *actual = device->sampler_owner.get_or_null(rid);
				if (!actual || !actual->driver_id) {
					return ERR_INVALID_DATA;
				}
			} break;
		}
	}
	return OK;
}

Error NativeMaterialRecipeRoster::_add_symbol(const RD::NativeProspectiveSymbol &symbol, Role role, const Vector<uint8_t> &bytes, RD::NativeProspectiveKey &key, uint32_t limit) {
	if (uint64_t(symbols.size()) >= limit) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	key = { RID(), uint32_t(symbols.size()) };
	if (symbols.push_back(symbol)) {
		return ERR_OUT_OF_MEMORY;
	}
	Owned item;
	item.role = role;
	item.symbol = key.future;
	item.bytes = bytes;
	if (owned.push_back(item)) {
		return ERR_OUT_OF_MEMORY;
	}
	return OK;
}

Error NativeMaterialRecipeRoster::_join_bindings(Backend backend, const Vector<RD::Uniform> &base, const Vector<RD::Uniform> &pass, const FixedData &fixed, uint32_t limit) {
	if (!material.is_valid() || !symbols.is_empty() || !borrowed.is_empty() || !bindings.is_empty()) {
		return ERR_INVALID_DATA;
	}
	const auto &reflection = material.get_layout();
	if (reflection.uniform_sets.size() > 4 || fixed.push.size() != 16) {
		return ERR_UNAVAILABLE;
	}
	for (RID rid : material.get_plan().material.roots) {
		if (uint64_t(borrowed.size()) >= limit) {
			return ERR_PARAMETER_RANGE_ERROR;
		}
		if (borrowed.push_back(rid)) {
			return ERR_OUT_OF_MEMORY;
		}
	}
	RD::NativeProspectiveKey pipeline;
	Error error = _add_symbol(material.get_plan().pipeline, Role::PIPELINE, {}, pipeline, limit);
	if (error != OK) {
		return error;
	}
	for (uint32_t set = 0; set < uint32_t(reflection.uniform_sets.size()); set++) {
		const Vector<RD::Uniform> *sources = set == 0 ? &base : (set == 1 ? &pass : (set == 3 ? &material.get_uniform_sources() : nullptr));
		RD::NativeProspectiveSymbol descriptor;
		descriptor.kind = RD::NativeProspectiveSymbol::FUTURE_UNIFORM_SET;
		descriptor.shader = material.get_plan().material.snapshot.shader;
		for (const auto &reflected : reflection.uniform_sets[set]) {
			if (reflected.writable) {
				return ERR_UNAVAILABLE;
			}
			Binding binding;
			binding.set = set;
			binding.binding = reflected.binding;
			binding.type = reflected.type;
			const RD::Uniform *raw = nullptr;
			if (sources) {
				for (const auto &entry : *sources) {
					if (entry.binding == reflected.binding) {
						if (raw) {
							return ERR_INVALID_DATA;
						}
						raw = &entry;
					}
				}
				if (!raw) {
					return ERR_INVALID_DATA;
				}
				binding.immutable_sampler = raw->immutable_sampler;
			}
			const Vector<uint8_t> *replacement = nullptr;
			Role role = Role::SCENE;
			RD::NativeProspectiveSymbol::Kind owned_kind = RD::NativeProspectiveSymbol::FUTURE_UNIFORM_BUFFER;
			if (set == 1 && reflected.binding == 0) {
				replacement = &fixed.scene;
			}
			if (set == 1 && reflected.binding == ((backend == Backend::MOBILE || backend == Backend::ANGE_UNIFIED) ? 1u : 2u)) {
				replacement = &fixed.instance;
				role = Role::INSTANCE;
				owned_kind = RD::NativeProspectiveSymbol::FUTURE_STORAGE_BUFFER;
			}
			if (set == 1 && backend == Backend::CLUSTERED && reflected.binding == 1) {
				replacement = &fixed.implementation;
				role = Role::IMPLEMENTATION;
			}
			if (set == 1 && backend == Backend::CLUSTERED && reflected.binding == 9) {
				replacement = &fixed.cluster;
				role = Role::CLUSTER;
				owned_kind = RD::NativeProspectiveSymbol::FUTURE_STORAGE_BUFFER;
			}
			if (set == 2) {
				if (reflected.binding > 2) {
					return ERR_UNAVAILABLE;
				}
				replacement = reflected.binding == 0 ? &fixed.current : (reflected.binding == 1 ? &fixed.previous : &fixed.aux);
				role = reflected.binding == 0 ? Role::CURRENT : (reflected.binding == 1 ? Role::PREVIOUS : Role::AUX_PARAMS);
				owned_kind = RD::NativeProspectiveSymbol::FUTURE_STORAGE_BUFFER;
			}
			if (replacement) {
				const bool ubo = owned_kind == RD::NativeProspectiveSymbol::FUTURE_UNIFORM_BUFFER;
				if (reflected.type != (ubo ? RD::UNIFORM_TYPE_UNIFORM_BUFFER : RD::UNIFORM_TYPE_STORAGE_BUFFER) || replacement->is_empty() || (ubo ? uint32_t(replacement->size()) < reflected.length : (reflected.length && uint32_t(replacement->size()) != reflected.length))) {
					return ERR_INVALID_DATA;
				}
				// The source slot may be original dynamic backing; only owned fixed
				// substitution converts it to the actual native static reflection.
				if (raw) {
					const bool typed_source = ubo ? (raw->uniform_type == RD::UNIFORM_TYPE_UNIFORM_BUFFER || raw->uniform_type == RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC) : (raw->uniform_type == RD::UNIFORM_TYPE_STORAGE_BUFFER || raw->uniform_type == RD::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC);
					if (!typed_source || raw->get_id_count() != 1 || raw->get_id(0).is_null()) {
						return ERR_INVALID_DATA;
					}
				}
				RD::NativeProspectiveSymbol leaf;
				leaf.kind = owned_kind;
				RD::NativeProspectiveKey key;
				error = _add_symbol(leaf, role, *replacement, key, limit);
				if (error != OK || binding.inputs.push_back(key)) {
					return error == OK ? ERR_OUT_OF_MEMORY : error;
				}
			} else {
				if (!raw) {
					return ERR_INVALID_DATA;
				}
				error = _validate_borrowed(reflected, *raw);
				if (error != OK) {
					return error;
				}
				for (uint32_t i = 0; i < raw->get_id_count(); i++) {
					const RID rid = raw->get_id(i);
					if (uint64_t(borrowed.size()) >= limit) {
						return ERR_PARAMETER_RANGE_ERROR;
					}
					if (binding.inputs.push_back({ rid, UINT32_MAX }) || borrowed.push_back(rid)) {
						return ERR_OUT_OF_MEMORY;
					}
				}
			}
			for (uint32_t i = 0; i < uint32_t(binding.inputs.size()); i++) {
				RD::NativeProspectiveInput input;
				input.key = binding.inputs[i];
				error = _input_kind(reflected.type, i, input.kind);
				if (error != OK) {
					return error;
				}
				bool present = false;
				for (const auto &existing : descriptor.inputs) {
					if (existing.key == input.key) {
						if (existing.kind != input.kind) {
							return ERR_INVALID_DATA;
						}
						present = true;
					}
				}
				if (!present && descriptor.inputs.push_back(input)) {
					return ERR_OUT_OF_MEMORY;
				}
			}
			if (uint64_t(bindings.size()) >= limit) {
				return ERR_PARAMETER_RANGE_ERROR;
			}
			if (bindings.push_back(binding)) {
				return ERR_OUT_OF_MEMORY;
			}
		}
		if (!reflection.uniform_sets[set].is_empty()) {
			if (set == 3) {
				if (material.get_plan().material.snapshot.uniform_set.is_null() || material.get_plan().material.snapshot.uniform_set_index != 3) {
					return ERR_INVALID_DATA;
				}
			} else {
				RD::NativeProspectiveKey key;
				error = _add_symbol(descriptor, Role::SET, {}, key, limit);
				if (error != OK) {
					return error;
				}
			}
		} else if (set == 3 && material.get_plan().material.snapshot.uniform_set.is_valid()) {
			return ERR_INVALID_DATA;
		}
	}
	return OK;
}

Error NativeMaterialRecipeRoster::_finish(Backend backend, const MeshStorage::NativeVertexArrayPlan &actual_geometry, const Vector<RD::Uniform> &base, const Vector<RD::Uniform> &pass, const FixedData &fixed, uint32_t limit) {
	if (!device || device != RD::get_singleton() || !device->native_immutable_is_render_thread() || !surface.is_valid() || roster_complete || borrowed_hold.is_active()) {
		return ERR_UNAUTHORIZED;
	}
	MeshStorage::NativeProspectiveGeometryPlan geometry_roster;
	Error error = MeshStorage::_native_hold_prospective_geometry(surface, material.get_input_mask(), actual_geometry, limit, geometry_roster);
	if (error != OK) {
		return error;
	}
	error = _join_bindings(backend, base, pass, fixed, limit);
	if (error != OK) {
		return error;
	}
	RD::NativeProspectiveKey va;
	if (geometry_roster.future_vertex_array) {
		error = _add_symbol(geometry_roster.vertex_array, Role::VERTEX_ARRAY, {}, va, limit);
		if (error != OK) {
			return error;
		}
	}
	for (const auto *group : { &geometry_roster.initial, &geometry_roster.directory }) {
		for (auto key : group->roots) {
			if (key.actual.is_valid()) {
				if (uint64_t(borrowed.size()) >= limit) {
					return ERR_PARAMETER_RANGE_ERROR;
				}
				if (borrowed.push_back(key.actual)) {
					return ERR_OUT_OF_MEMORY;
				}
			} else if (geometry_roster.future_vertex_array && key.future == 1) {
				key = va;
			} else {
				return ERR_INVALID_DATA;
			}
			if (roots.push_back(key)) {
				return ERR_OUT_OF_MEMORY;
			}
		}
	}
	// Every exact borrowed VB referenced by the future VA remains retained even
	// when that VA has not been instantiated yet.
	for (RID rid : geometry_roster.vertex_array.dependencies) {
		if (uint64_t(borrowed.size()) >= limit) {
			return ERR_PARAMETER_RANGE_ERROR;
		}
		if (borrowed.push_back(rid)) {
			return ERR_OUT_OF_MEMORY;
		}
	}
	RD::NativeProspectiveSymbol fb;
	fb.kind = RD::NativeProspectiveSymbol::FUTURE_FRAMEBUFFER;
	for (uint32_t i = 0; i < uint32_t(framebuffer.attachments.size()); i++) {
		const auto &attachment = framebuffer.attachments[i];
		RD::NativeProspectiveSymbol texture;
		texture.kind = RD::NativeProspectiveSymbol::FUTURE_TEXTURE;
		RD::NativeProspectiveKey key;
		error = _add_symbol(texture, Role::TARGET, {}, key, limit);
		if (error != OK) {
			return error;
		}
		auto &description = owned.write[owned.size() - 1].texture;
		description.format = attachment.format;
		description.width = 32;
		description.height = target_height;
		description.depth = description.array_layers = description.mipmaps = 1;
		description.texture_type = RD::TEXTURE_TYPE_2D;
		description.samples = attachment.samples;
		description.usage_bits = attachment.usage_flags;
		// Preserve exact original format usage; _begin already required depth copy-from.
		RD::NativeProspectiveInput input;
		input.kind = RD::NativeProspectiveInput::TEXTURE;
		input.key = key;
		if (fb.inputs.push_back(input)) {
			return ERR_OUT_OF_MEMORY;
		}
	}
	RD::NativeProspectiveKey framebuffer_key;
	error = _add_symbol(fb, Role::FRAMEBUFFER, {}, framebuffer_key, limit);
	if (error != OK) {
		return error;
	}
	for (uint32_t i = 0; i < uint32_t(symbols.size()); i++) {
		if (roots.push_back({ RID(), i })) {
			return ERR_OUT_OF_MEMORY;
		}
		edge_count += symbols[i].dependencies.size() + symbols[i].inputs.size() + uint32_t(symbols[i].shader.is_valid());
	}
	for (RID rid : borrowed) {
		if (roots.push_back({ rid, UINT32_MAX })) {
			return ERR_OUT_OF_MEMORY;
		}
	}
	{
		MutexLock lock(device->_thread_safe_);
		error = device->_native_prospective_closure_keys_locked(roots, symbols, limit, false, closure);
	}
	if (error != OK) {
		return error;
	}
	error = device->native_immutable_hold_acquire(borrowed, borrowed_hold, limit);
	if (error != OK) {
		return error;
	}
	geometry = actual_geometry;
	push = fixed.push;
	roster_complete = true;
	return OK;
}

Error NativeMaterialRecipeRoster::release() {
	if (!device || device != RD::get_singleton() || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	roster_complete = false; // A return prefix cannot be reused as a complete roster.
	if (borrowed_hold.is_active()) {
		const Error error = device->native_immutable_hold_release(borrowed_hold);
		if (error != OK) {
			return error;
		}
	}
	if (surface.is_active()) {
		const Error error = MeshStorage::mesh_surface_hold_release(surface);
		if (error != OK) {
			return error;
		}
	}
	if (material.is_active()) {
		const Error error = material_owner->material_recipe_source_release(material);
		if (error != OK) {
			return error;
		}
	}
	if (mesh.is_active()) {
		const Error error = mesh_owner->mesh_selection_release(mesh);
		if (error != OK) {
			return error;
		}
	}
	symbols.clear();
	owned.clear();
	borrowed.clear();
	bindings.clear();
	roots.clear();
	closure.clear();
	geometry = MeshStorage::NativeVertexArrayPlan();
	framebuffer = RD::NativeFramebufferLayout();
	framebuffer_format = 0;
	primitive = RD::RENDER_PRIMITIVE_MAX;
	raster = RD::PipelineRasterizationState();
	multisample = RD::PipelineMultisampleState();
	depth_stencil = RD::PipelineDepthStencilState();
	blend = RD::PipelineColorBlendState();
	specialization.clear();
	push.clear();
	edge_count = 0;
	target_height = 32;
	roster_complete = false;
	material_owner = nullptr;
	mesh_owner = nullptr;
	device = nullptr;
	return OK;
}

Error MaterialStorage::material_prepare_native_qualification(RID p_material) {
	RD *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	Material *material = material_owner.get_or_null(p_material);
	if (!material) {
		return ERR_DOES_NOT_EXIST;
	}
	bool was_queued = false;
	bool uniform_dirty = false;
	bool texture_dirty = false;
	{
		MutexLock lock(material_update_list_mutex);
		if (material->update_element.in_list()) {
			if (material->selection_holds || (material->data && material->data->native_immutable_busy())) {
				return ERR_BUSY;
			}
			material_update_list.remove(&material->update_element);
			was_queued = true;
			uniform_dirty = material->uniform_dirty;
			texture_dirty = material->texture_dirty;
			material->uniform_dirty = false;
			material->texture_dirty = false;
		}
	}
	if (was_queued) {
		bool uniforms_changed = false;
		if (material->data) {
			material->data->update_retry_pending = false;
			material->data->update_uniform_set_changed = false;
			struct ScopedNativePrep {
				bool &flag;
				ScopedNativePrep(bool &p_flag) : flag(p_flag) { flag = true; }
				~ScopedNativePrep() { flag = false; }
			} scoped_prep(material->data->preparing_native_qualification);
			uniforms_changed = material->data->update_parameters(material->params, uniform_dirty, texture_dirty);
		}
		const bool retry = material->data && material->data->update_retry_pending;
		if (material->data) {
			if (retry) {
				material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_FULL;
				material->data->single_dirty_param = StringName();
			} else {
				material->data->uniform_patch_mode = MaterialData::UniformPatchMode::PATCH_NONE;
				material->data->single_dirty_param = StringName();
			}
		}
		if (retry) {
			_material_queue_update(material, true, true);
			return ERR_BUSY;
		}
		if (uniforms_changed || (material->data && material->data->update_uniform_set_changed)) {
			material->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
		}
	}
	return material_settle_native_uploads(p_material);
}

Error MaterialStorage::material_settle_native_uploads(RID p_material) {
	RD *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (global_shader_uniforms.buffer.is_valid()) {
		const Error settled = rd->_native_settle_transfer_worker(global_shader_uniforms.buffer);
		if (settled != OK) {
			return settled;
		}
	}
	Material *material = material_owner.get_or_null(p_material);
	if (!material || !material->data) {
		return ERR_INVALID_DATA;
	}
	for (int i = 0; i < 2; ++i) {
		if (material->data->uniform_buffer[i].is_valid()) {
			const Error settled = rd->_native_settle_transfer_worker(material->data->uniform_buffer[i]);
			if (settled != OK) {
				return settled;
			}
		}
		if (material->data->native_uniform_sets[i].uniform_buffer.is_valid()) {
			const Error settled = rd->_native_settle_transfer_worker(material->data->native_uniform_sets[i].uniform_buffer);
			if (settled != OK) {
				return settled;
			}
		}
	}
	TextureStorage *textures = TextureStorage::get_singleton();
	auto settle_tex = [&](const RID &tex_rid) -> Error {
		if (!tex_rid.is_valid()) {
			return OK;
		}
		if (rd->texture_is_valid(tex_rid)) {
			return rd->_native_settle_transfer_worker(tex_rid);
		}
		if (textures && textures->owns_texture(tex_rid)) {
			const RID rd_tex = textures->texture_get_rd_texture(tex_rid);
			if (rd_tex.is_valid()) {
				return rd->_native_settle_transfer_worker(rd_tex);
			}
		}
		return OK;
	};
	for (const RID &tex_rid : material->data->texture_cache) {
		const Error settled = settle_tex(tex_rid);
		if (settled != OK) {
			return settled;
		}
	}
	for (uint32_t i = 0; i < 2; ++i) {
		for (const RID &tex_rid : material->data->native_uniform_sets[i].textures) {
			const Error settled = settle_tex(tex_rid);
			if (settled != OK) {
				return settled;
			}
		}
	}
	return OK;
}
