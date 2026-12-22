/**************************************************************************/
/*  aerial_perspective.h                                                  */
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
#include "core/templates/hash_set.h"
#include "core/variant/dictionary.h"
#include "servers/rendering/renderer_rd/environment/physical_atmosphere_lut.h"
#include "servers/rendering/renderer_rd/shaders/environment/terrain_max_height.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_buffer_custom_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

namespace RendererRD {

// The render thread owns all resources. RD tracks copy/compute/sample hazards
// and deferred destruction; no CPU readback or host fence is used as readiness.
class AerialPerspective {
public:
	struct HeightMaps {
		RID terrain, horizon;
		struct {
			float rect[4] = {}, horizon_rect[4] = {}, heights[4] = {};
		} relief;
	};
	const HeightMaps &get_height_maps() const;

	class View : public RenderBufferCustomDataRD {
		GDCLASS(View, RenderBufferCustomDataRD);

	public:
		int width = 32;
		RID volumes[2];
		HeightMaps height_maps;
		RID terrain_source, terrain_mips, horizon_source, horizon_mips;
		RID uniform_buffers[6];
		int uniform_cursor = 0;
		RID environment;
		RID probe;
		int capture_face = -1;
		int eye = 0;
		uint64_t revision = 0;
		uint64_t dispatches = 0;
		PackedByteArray key;
		Vector3 origin;
		Projection projection;
		bool orthographic = false;
		int64_t generation = 0;
		String state = "DISABLED";
		String reason;
		int front = 0;
		virtual void configure(RenderSceneBuffersRD *) override {}
		virtual void free_data() override;
		View();
		~View();
	};

private:
	struct Environment {
		int64_t source_generation = 0;
		Dictionary accepted;
		uint64_t last_meter = 0;
		float adapted_ev = 0;
		bool measure = false;
		float medium[32] = {};
		Vector4 extinction_and_start = Vector4(1, 1, 1, 32);
		Vector3 scale = Vector3(1, 1, 1);
		Ref<PhysicalAtmosphereLut> source;
		RID medium_buffer;
		uint64_t medium_buffer_revision = 0;
		uint64_t revision = 0;
		int64_t generation = 0;
		int width = 32;
		bool enabled = false;
		int debug = 0;
		String state = "DISABLED";
		String reason;
	};
	static AerialPerspective *singleton;
	HashMap<RID, Environment> environments;
	HashSet<View *> views;
	Ref<View> capture_view;
	Ref<View> current[2];
	RID shader;
	RID pipeline;
	RID terrain_pipeline;
	TerrainMaxHeightShaderRD max_program;
	RID max_pipeline, max_shader, max_version;
	void update_height_mips(RID &source, RID &mips, RID terrain);
	static void receive_meter(PackedByteArray data, RID environment, float scale);
	RID sampler;
	String shader_error;
	uint64_t serial = 0;
	uint64_t total_dispatches = 0;
	uint64_t scene_depth_copies = 0;
	uint64_t scene_depth_copy_resolves = 0;
	bool initialize();
	void detach(RID p_environment);
	void fail(Environment &r_environment, RID p_environment, const String &p_reason);
	bool render_view(const RenderDataRD *p_data, Ref<View> p_view, int p_eye);

public:
	static AerialPerspective *get_singleton() { return singleton; }
	void set_state(RID p_environment, const Dictionary &p_state);
	Dictionary get_state(RID p_environment) const;
	void measure_exposure(RID environment, RID meter, float scale);
	Dictionary get_status(RID p_environment) const;
	static Dictionary get_capabilities();
	// Renderer-wide actual Mobile copy calls, including AP-disabled frames.
	void record_scene_depth_copy(bool p_resolve) {
		scene_depth_copies++;
		scene_depth_copy_resolves += p_resolve ? 1 : 0;
	}
	void free_environment(RID p_environment);
	void prepare(const RenderDataRD *p_data);
	RID get_texture(int p_eye) const;
	Vector4 get_parameters() const;
	Vector4 get_extinction_and_start(RID p_environment) const;
	AerialPerspective();
	~AerialPerspective();
};
} //namespace RendererRD
