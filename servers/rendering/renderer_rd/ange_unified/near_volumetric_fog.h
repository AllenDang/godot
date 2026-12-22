/**************************************************************************/
/*  near_volumetric_fog.h                                                 */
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

#include "servers/rendering/renderer_rd/ange_unified/zbin_light_grid.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/storage/environment_storage.h"

class NearVolumetricFog {
	struct Programs;
	Programs *programs = nullptr;

public:
	static constexpr int WIDTH = 128, HEIGHT = 72, DEPTH = 48;
	static constexpr float MAX_DISTANCE = 128.0f;
	struct History {
		Projection previous_view_projection;
		Transform3D previous_camera;
		RID environment;
		uint64_t frame = UINT64_MAX;
	};
	struct Inputs {
		const RendererSceneRenderImplementation::ZBinLightGrid &grid;
		RID irradiance, quarter_depth, previous_depth;
	};
	static constexpr float ULTRA_DISTANCE = 180.0f;
	static constexpr int ULTRA_WIDTH = 160, ULTRA_HEIGHT = 90, ULTRA_DEPTH = 64;
	static bool ultra(RenderSceneBuffersRD *buffers);
	static void configure(RenderSceneBuffersRD *buffers, int mode, bool dense);
	static int mode(RenderSceneBuffersRD *buffers);
	static RID texture(RenderSceneBuffersRD *buffers, bool shaft);
	void dispatch(RenderDataRD *data, History &history, const Inputs &inputs, const RendererSceneRenderImplementation::AngeUnifiedParamsUBO &lighting, double time, uint64_t frame);
	~NearVolumetricFog();
};
