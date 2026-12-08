#pragma once

#include "core/math/vector3.h"
#include "core/object/ref_counted.h"

// One immutable medium generation. SkyView, AP and reflection captures hold
// a reference for as long as they sample its two RD textures.
class PhysicalAtmosphereLut : public RefCounted {
	GDCLASS(PhysicalAtmosphereLut, RefCounted);

	RID transmittance, multiscatter, distant_texture, distant_buffer;
	RID params_buffer;
	static void _bind_methods();

public:
	bool bake_medium(const PackedFloat32Array &p_medium, const Vector3 &p_albedo);
	bool reduce_distant(const PackedFloat32Array &p_medium, const Vector3 &p_gain);
	RID get_transmittance() const { return transmittance; }
	RID get_multiscatter() const { return multiscatter; }
	RID get_distant_texture() const { return distant_texture; }
	RID get_distant_buffer() const { return distant_buffer; }
	static void free_programs();
	~PhysicalAtmosphereLut();
};
