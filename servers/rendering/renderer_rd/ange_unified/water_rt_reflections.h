#pragma once

#include "water_render_contract.h"

#include "core/templates/hash_map.h"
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
