#pragma once

#include "physical_atmosphere_lut.h"

#include "core/math/vector3.h"
#include "core/math/vector4.h"
#include "core/object/ref_counted.h"
#include "core/templates/hash_map.h"
#include "core/variant/dictionary.h"

namespace RendererRD {
// Render-thread provider for native ReflectionProbe captures. Native ONCE /
// ALWAYS still own scheduling; one prepared immutable view serves all six faces.
class PhysicalSkyView {
public:
	struct CloudLighting {
		RID view, transmittance;
		Vector3 gain;
		float altitude = 0, atmosphere_height = 0, mie_scattering = 0;
		Vector4 sun, moon;
	};
	CloudLighting cloud_lighting(RID p_sky) const;

private:

	struct Descriptor {
		CloudLighting clouds;
		bool high = false;
		int64_t source_generation = 0;
		Ref<PhysicalAtmosphereLut> source;
		float medium[32] = {};
		int64_t generation = 0;
		uint64_t revision = 0;
		bool enabled = false;
		String state = "DISABLED";
		String reason;
	};
	struct View : public RefCounted {
		bool high = false;
		uint64_t grading_revision = 0;
		Ref<PhysicalAtmosphereLut> source;
		RID texture;
		float medium[32] = {};
		~View();
	};
	struct Probe {
		RID sky;
		Ref<View> view;
		Vector3 origin;
		int64_t generation = 0;
	};
	static PhysicalSkyView *singleton;
	HashMap<RID, Descriptor> descriptors;
	HashMap<RID, Probe> probes;
	RID current_probe;
	Probe current;
	RID shader, pipeline, sampler;
	String shader_error;
	uint64_t revision = 0;
	uint64_t dispatches = 0;
	bool initialize();
	void free_compute_resources();
	void fail(RID p_sky, Descriptor &p_descriptor, const String &p_reason);
	void detach(RID p_sky);

public:
	static PhysicalSkyView *get_singleton() { return singleton; }
	static Dictionary get_capabilities();
	static String get_shader_source();
	void set_source(RID p_sky, const Dictionary &p_source);
	Dictionary get_status(RID p_sky) const;
	RID get_distant_irradiance(RID p_sky) const;
	Vector3 cloud_air_extinction(RID p_sky, float p_height_km) const;
	void free_sky(RID p_sky);
	void free_probe(RID p_probe);
	void precompile(RID p_sky);
	bool prepare(RID p_sky, RID p_probe, const Vector3 &p_origin);
	void finish(bool p_completed = false);
	RID get_texture(RID p_probe) const;
	Vector4 get_parameters(RID p_probe) const;
	PhysicalSkyView();
	~PhysicalSkyView();
};
} // namespace RendererRD
