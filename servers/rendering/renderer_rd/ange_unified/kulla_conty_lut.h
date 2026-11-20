/**************************************************************************/
/*  kulla_conty_lut.h                                                     */
/**************************************************************************/

#pragma once

#include "servers/rendering/rendering_device.h"

namespace RendererSceneRenderImplementation {

// Precomputed 32x32 RG16F LUT for Kulla-Conty multi-scattering GGX energy compensation:
//   R = directional albedo E(NdotV, roughness)
//   G = hemispherical average albedo E_avg(roughness)
class KullaContyLut {
private:
	RID texture;

public:
	static constexpr uint32_t LUT_SIZE = 32;

	void initialize();
	void free();

	_FORCE_INLINE_ RID get_texture() const { return texture; }
};

} // namespace RendererSceneRenderImplementation
