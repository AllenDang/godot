/**************************************************************************/
/*  ange_gpu_driver_quirks.h                                              */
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

#pragma once

#include "core/io/marshalls.h"
#include "core/string/print_string.h"
#include "core/string/ustring.h"
#include "servers/rendering/rendering_device.h"

namespace RendererSceneRenderImplementation {

// Single source of truth for GPU vendor/driver quirks in ange_unified.
// Main rendering orchestration checks semantic capability flags here rather than
// scattering vendor/model string comparisons across render passes.
struct AngeGpuDriverQuirks {
	String api_name;
	String vendor_name;
	String device_name;

	bool is_vulkan = false;
	bool is_metal = false;
	bool is_adreno = false;
	bool is_adreno_730 = false;
	bool is_adreno_740 = false;
	bool is_mali = false;
	bool is_mali_g615 = false;
	bool is_imgtec = false;

	// Semantic capability / workaround flags:
	// Adreno 730/740 qglc SPIR-V size cliff on monolithic lighting uber-shaders.
	bool prefer_compact_tile_variants = false;
	// Adreno 740 fails to link layout(depth_less) raymarch fragment shaders (VkResult -13).
	bool avoid_frag_depth_less_raymarch = false;
	// Mali-G615 MC6 Vulkan CSF loses queue on 1x/unsupported-2x dense Flora depth targets.
	bool avoid_mali_g615_single_sample_flora = false;
	// Imagination PowerVR Rogue has fragile shader cache mutex/cleanup behavior.
	bool conservative_shader_cache = false;

	void detect(RenderingDevice *p_rd) {
		if (!p_rd) {
			return;
		}
		api_name = p_rd->get_device_api_name();
		vendor_name = p_rd->get_device_vendor_name();
		device_name = p_rd->get_device_name();

		is_vulkan = api_name.contains("Vulkan");
		is_metal = api_name.contains("Metal");
		is_adreno = is_vulkan && (vendor_name.contains("Qualcomm") || device_name.contains("Adreno"));
		is_adreno_730 = is_adreno && device_name.contains("730");
		is_adreno_740 = is_adreno && device_name.contains("740");
		is_mali = is_vulkan && (vendor_name.contains("ARM") || device_name.contains("Mali"));
		is_mali_g615 = is_mali && device_name.contains("Mali-G615");
		is_imgtec = is_vulkan && (vendor_name.contains("Imagination") || device_name.contains("PowerVR"));

		prefer_compact_tile_variants = is_adreno;
		avoid_frag_depth_less_raymarch = is_adreno_740;
		avoid_mali_g615_single_sample_flora = is_mali_g615;
		conservative_shader_cache = is_imgtec;

		if (avoid_frag_depth_less_raymarch || avoid_mali_g615_single_sample_flora || conservative_shader_cache) {
			print_line(vformat("[ange_unified] GPU quirks active for %s (%s / %s): compact_tile=%s avoid_depth_less=%s mali_g615_flora=%s imgtec=%s",
					device_name, vendor_name, api_name,
					prefer_compact_tile_variants ? "true" : "false",
					avoid_frag_depth_less_raymarch ? "true" : "false",
					avoid_mali_g615_single_sample_flora ? "true" : "false",
					conservative_shader_cache ? "true" : "false"));
		}
	}
};

} // namespace RendererSceneRenderImplementation
