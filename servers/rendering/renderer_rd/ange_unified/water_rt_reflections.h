/**************************************************************************/
/*  water_rt_reflections.h                                                */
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

#include "core/templates/hash_map.h"
#include "servers/rendering/renderer_rd/ange_unified/water_render_contract.h"
#include "servers/rendering/rendering_device.h"

class RenderDataRD;

namespace RendererSceneRenderImplementation {

class WaterRTReflections {
	struct CachedSurface {
		RID blas;
		uint64_t revision;
	};
	// Each MeshStorage surface owns a unique vertex buffer RID, including its generation.
	HashMap<RID, CachedSurface> surfaces;
	RID tlas, materials;
	uint64_t quota_frame = UINT64_MAX;
	uint32_t builds = 0;
	bool tlas_built = false;
	uint32_t last_count = 0;
	RD::AccelerationStructureInstance last_instances[WaterRenderContract::max_rt_instances];
	WaterRenderContract::InstanceRTData last_materials[WaterRenderContract::max_rt_instances];

public:
	uint32_t build(const RenderDataRD *p_view, uint64_t p_frame);
	RID get_tlas() const { return tlas; }
	RID get_materials() const { return materials; }
	void free();
};

} // namespace RendererSceneRenderImplementation
