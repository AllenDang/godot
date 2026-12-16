#pragma once

#include "core/math/projection.h"
#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/string/string_name.h"
#include "core/templates/rid.h"

class RenderSceneBuffersRD;

namespace RendererRD {

// One adapter per render buffer. Eye textures are 2D slices. Velocity is in
// normalized UV units, jitter in internal pixels, and color is pre-exposed HDR.
class TemporalUpscaler {
public:
	struct Configuration {
		Size2i internal_size, target_size;
		uint32_t views;
		RID depth;
	};
	struct Frame {
		uint32_t eye;
		RID color, depth, history_depth, velocity, reactive;
		RID exposure, previous_exposure, normal_roughness, reconstruction_uniforms;
		Vector2 jitter, previous_jitter_uv;
		Projection reprojection, projection, previous_projection;
		float near_z, far_z;
		float fovy = 0.0f, delta_time = 1.0f / 60.0f, sharpness = 0.0f;
		bool reset, orthogonal, static_motion;
		bool camera_stationary = false;
		bool simple_persp = false;
	};
	// The adapter owns the target HDR image until reconfigure/release. The
	// router publishes the returned texture name only after all eyes have resolved.
	virtual bool configure(RenderSceneBuffersRD &rb, const Configuration &config) = 0;
	virtual StringName resolve(RenderSceneBuffersRD &rb, const Frame &frame) = 0;
	virtual ~TemporalUpscaler() = default;
};
} // namespace RendererRD
