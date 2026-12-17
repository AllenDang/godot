#pragma once

#include "servers/rendering/storage/render_scene_buffers.h"

namespace RendererRD {

struct PostFXTierBudget {
	ViewportPostFX::Tier resolved = ViewportPostFX::TIER_ULTRA;
	uint32_t dof_max_rings = 3;
	int32_t dof_max_scatter_sprites = 16384;
	bool mb_half_res_velocity = false;
	int glow_max_octaves = 7;
	ViewportPostFX::Upscaler auto_upscaler = ViewportPostFX::TSR;
};

class PostFXTier {
public:
	static ViewportPostFX::Tier classify_device();
	static ViewportPostFX::Tier resolve(ViewportPostFX::Tier p_requested);
	static PostFXTierBudget budget_for(ViewportPostFX::Tier p_requested);
	static const char *tier_name(ViewportPostFX::Tier p_tier);
};

} //namespace RendererRD
