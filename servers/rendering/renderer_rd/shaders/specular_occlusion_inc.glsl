// Lagarde contact occlusion and bent-normal cone visibility.
half ange_contact_specular_occlusion_h(half ndotv, half ao, half roughness) {
	if (ao >= half(0.999)) {
		return half(1.0);
	}
	return clamp(pow(ndotv + ao, exp2(half(-16.0) * roughness - half(1.0))) - half(1.0) + ao, half(0.0), half(1.0));
}

half ange_compute_specular_occlusion_h(half ndotv, half ao, half roughness, hvec3 world_reflect, hvec3 world_bent_normal, half sky_vis, half strength) {
	half base_so = ange_contact_specular_occlusion_h(ndotv, ao, roughness);
	half cone_align = clamp(dot(world_reflect, world_bent_normal) * half(0.5) + half(0.5), half(0.25), half(1.0));
	half indoor_sky_gate = mix(half(1.0), mix(half(0.35), half(1.0), sky_vis) * cone_align, clamp(strength, half(0.0), half(1.0)));
	return clamp(base_so * indoor_sky_gate, half(0.05), half(1.0));
}
