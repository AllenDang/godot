// Functions related to area lights

#define M_PI 3.14159265359
#define M_TAU 6.28318530718

float acos_approx(const float p_x) {
	float x = abs(p_x);
	float res = -0.156583f * x + (M_PI / 2.0);
	res *= sqrt(1.0f - x);
	return (p_x >= 0) ? res : M_PI - res;
}

vec3 fetch_ltc_lod(const vec2 uv, vec4 texture_rect, const float lod, const float max_mipmap, texture2D area_light_atlas, sampler texture_sampler) {
	float low = min(max(floor(lod), 0.0), max_mipmap - 1.0);
	float high = min(max(floor(lod + 1.0), 1.0), max_mipmap);
	vec2 sample_pos = texture_rect.xy + clamp(uv, 0.0, 1.0) * texture_rect.zw; // take border into account
	vec4 sample_col_low = textureLod(sampler2D(area_light_atlas, texture_sampler), sample_pos, low);
	vec4 sample_col_high = textureLod(sampler2D(area_light_atlas, texture_sampler), sample_pos, high);

	float blend = high - clamp(lod, high - 1.0, high);
	vec4 sample_col = mix(sample_col_high, sample_col_low, blend);
	return sample_col.rgb * sample_col.a; // premultiply alpha channel
}

vec3 integrate_edge_hill(const vec3 p0, const vec3 p1) {
	// Approximation suggested by Hill and Heitz, calculating the integral of the spherical cosine distribution over the line between p0 and p1.
	// Runs faster than the exact formula of Baum et al. (1989).
	float cosTheta = dot(p0, p1);

	float x = cosTheta;
	float y = abs(x);
	float a = 5.42031 + (3.12829 + 0.0902326 * y) * y;
	float b = 3.45068 + (4.18814 + y) * y;
	float theta_sintheta = a / b;

	if (x < 0.0) {
		theta_sintheta = M_PI * inversesqrt(1.0 - x * x) - theta_sintheta; // original paper: 0.5*inversesqrt(max(1.0 - x*x, 1e-7)) - theta_sintheta
	}
	return theta_sintheta * cross(p0, p1);
}

float integrate_edge(const vec3 p_proj0, const vec3 p_proj1, const vec3 p0, const vec3 p1) {
	float epsilon = 0.00001;
	bool opposite_sides = dot(p_proj0, p_proj1) < -1.0 + epsilon;
	if (opposite_sides) {
		// calculate the point on the line p0 to p1 that is closest to the vertex (origin)
		vec3 half_point_t = p0 + normalize(p1 - p0) * dot(p0, normalize(p0 - p1));
		vec3 half_point = normalize(half_point_t);

		// Note: "integrate_edge_hill(p_proj0, half_point).y + integrate_edge_hill(half_point, p_proj1).y" code inlined to work around Adreno 650/660 shader compiler bug. Keep in sync with "modules/lightmapper_rd/lm_area_lights_inc.glsl" and "integrate_edge_hill" method.
		float theta_sintheta = 0.0;
		{
			float cosTheta = dot(p_proj0, half_point);

			float x = cosTheta;
			float y = abs(x);
			float a = 5.42031 + (3.12829 + 0.0902326 * y) * y;
			float b = 3.45068 + (4.18814 + y) * y;
			theta_sintheta = a / b;
			if (x < 0.0) {
				theta_sintheta = M_PI * inversesqrt(1.0 - x * x) - theta_sintheta; // original paper: 0.5*inversesqrt(max(1.0 - x*x, 1e-7)) - theta_sintheta
			}
		}
		float aa = (theta_sintheta * cross(p_proj0, half_point)).y;
		{
			float cosTheta = dot(half_point, p_proj1);

			float x = cosTheta;
			float y = abs(x);
			float a = 5.42031 + (3.12829 + 0.0902326 * y) * y;
			float b = 3.45068 + (4.18814 + y) * y;
			theta_sintheta = a / b;
			if (x < 0.0) {
				theta_sintheta = M_PI * inversesqrt(1.0 - x * x) - theta_sintheta; // original paper: 0.5*inversesqrt(max(1.0 - x*x, 1e-7)) - theta_sintheta
			}
		}
		float bb = (theta_sintheta * cross(half_point, p_proj1)).y;
		return aa + bb;
	} else {
		// Note: "integrate_edge_hill(p_proj0, p_proj1).y" code inlined to work around Adreno 650/660 shader compiler bug. Keep in sync with "modules/lightmapper_rd/lm_area_lights_inc.glsl" and "integrate_edge_hill" method.
		float cosTheta = dot(p_proj0, p_proj1);

		float x = cosTheta;
		float y = abs(x);
		float a = 5.42031 + (3.12829 + 0.0902326 * y) * y;
		float b = 3.45068 + (4.18814 + y) * y;
		float theta_sintheta = a / b;

		if (x < 0.0) {
			theta_sintheta = M_PI * inversesqrt(1.0 - x * x) - theta_sintheta; // original paper: 0.5*inversesqrt(max(1.0 - x*x, 1e-7)) - theta_sintheta
		}
		return (theta_sintheta * cross(p_proj0, p_proj1)).y;
	}
}

vec3 fetch_ltc_filtered_texture_with_form_factor(vec4 texture_rect, const vec3 L_in0, const vec3 L_in1, const vec3 L_in2, const vec3 L_in3, const float max_mipmap, texture2D area_light_atlas, sampler texture_sampler) {
	vec3 L0 = normalize(L_in0);
	vec3 L1 = normalize(L_in1);
	vec3 L2 = normalize(L_in2);
	vec3 L3 = normalize(L_in3);

	vec3 F = vec3(0.0); // form factor
	F += integrate_edge_hill(L0, L1);
	F += integrate_edge_hill(L1, L2);
	F += integrate_edge_hill(L2, L3);
	F += integrate_edge_hill(L3, L0);

	vec2 uv;
	float lod = 0.0;

	if (dot(F, F) < 1e-16) {
		uv = vec2(0.5);
		lod = max_mipmap;
	} else {
		vec3 lx = L_in1 - L_in0;
		vec3 ly = L_in3 - L_in0;
		vec3 ln = cross(lx, ly);

		float dist_x_area = dot(L_in0, ln);
		float d = dist_x_area / dot(F, ln);
		vec3 isec = d * F;
		vec3 li = isec - L_in0; // light to intersection

		float dot_lxy = dot(lx, ly);
		float inv_dot_lxlx = 1.0 / dot(lx, lx);
		vec3 ly_ = vec3(ly - lx * dot_lxy * inv_dot_lxlx); // can't be computed with half precision
		uv.y = dot(vec3(li), ly_) / dot(ly_, ly_);
		uv.x = dot(vec3(li), lx) * inv_dot_lxlx - dot_lxy * inv_dot_lxlx * uv.y;

		lod = abs(dist_x_area) / pow(dot(ln, ln), 0.75);
		lod = log(2048.0 * lod) / log(3.0);
	}
	return fetch_ltc_lod(vec2(1.0) - uv, texture_rect, lod, max_mipmap, area_light_atlas, texture_sampler);
}

// Form factor function for area light, taken from Urena, Fajardo, et.al. (2013): An Area-Preserving Parametrization for Spherical Rectangles
float quad_solid_angle(const vec3 L0, const vec3 L1, const vec3 L2, const vec3 L3) {
	// The solid angle of a spherical rectangle is the difference of the sum of its angles
	// and the sum of the angles of a plane rectangle (2*PI)
	vec3 c1 = cross(L0, L1);
	vec3 c2 = cross(L1, L2);
	vec3 c3 = cross(L2, L3);
	vec3 c4 = cross(L3, L0);
	vec3 n0 = normalize(c1);
	vec3 n1 = normalize(c2);
	vec3 n2 = normalize(c3);
	vec3 n3 = normalize(c4);
	float g0 = acos(clamp(dot(-n0, n1), -1.0, 1.0));
	float g1 = acos(clamp(dot(-n1, n2), -1.0, 1.0));
	float g2 = acos(clamp(dot(-n2, n3), -1.0, 1.0));
	float g3 = acos(clamp(dot(-n3, n0), -1.0, 1.0));

	float angle_sum = g0 + g1 + g2 + g3;

	return clamp(angle_sum - M_TAU, 0.0, M_TAU);
}

vec3 clip_horizon_edge(const vec3 a, const vec3 b) {
	return abs(b.y) * a + abs(a.y) * b;
}

// Register-only convex quad clip against y > 0 (exact 16-case bitmask, zero thread-stack arrays).
void clip_quad_to_horizon(inout vec3 L0, inout vec3 L1, inout vec3 L2, inout vec3 L3, out vec3 L4, out int vertex_count) {
	int config = 0;
	if (L0.y > 0.0) {
		config += 1;
	}
	if (L1.y > 0.0) {
		config += 2;
	}
	if (L2.y > 0.0) {
		config += 4;
	}
	if (L3.y > 0.0) {
		config += 8;
	}

	vec3 s0 = L0;
	vec3 s1 = L1;
	vec3 s2 = L2;
	vec3 s3 = L3;
	vertex_count = 0;
	L4 = s0;

	if (config == 0) {
		// clip all
	} else if (config == 1) { // L0 clip L1 L2 L3
		vertex_count = 3;
		L0 = s0;
		L1 = clip_horizon_edge(s0, s1);
		L2 = clip_horizon_edge(s3, s0);
		L3 = L0;
		L4 = L0;
	} else if (config == 2) { // L1 clip L0 L2 L3
		vertex_count = 3;
		L0 = clip_horizon_edge(s0, s1);
		L1 = s1;
		L2 = clip_horizon_edge(s1, s2);
		L3 = L0;
		L4 = L0;
	} else if (config == 3) { // L0 L1 clip L2 L3
		vertex_count = 4;
		L0 = s0;
		L1 = s1;
		L2 = clip_horizon_edge(s1, s2);
		L3 = clip_horizon_edge(s3, s0);
		L4 = L0;
	} else if (config == 4) { // L2 clip L0 L1 L3
		vertex_count = 3;
		L0 = clip_horizon_edge(s1, s2);
		L1 = s2;
		L2 = clip_horizon_edge(s2, s3);
		L3 = L0;
		L4 = L0;
	} else if (config == 6) { // L1 L2 clip L0 L3
		vertex_count = 4;
		L0 = clip_horizon_edge(s0, s1);
		L1 = s1;
		L2 = s2;
		L3 = clip_horizon_edge(s2, s3);
		L4 = L0;
	} else if (config == 7) { // L0 L1 L2 clip L3
		vertex_count = 5;
		L0 = s0;
		L1 = s1;
		L2 = s2;
		L3 = clip_horizon_edge(s2, s3);
		L4 = clip_horizon_edge(s3, s0);
	} else if (config == 8) { // L3 clip L0 L1 L2
		vertex_count = 3;
		L0 = clip_horizon_edge(s2, s3);
		L1 = s3;
		L2 = clip_horizon_edge(s3, s0);
		L3 = L0;
		L4 = L0;
	} else if (config == 9) { // L0 L3 clip L1 L2
		vertex_count = 4;
		L0 = s0;
		L1 = clip_horizon_edge(s0, s1);
		L2 = clip_horizon_edge(s2, s3);
		L3 = s3;
		L4 = L0;
	} else if (config == 11) { // L0 L1 L3 clip L2
		vertex_count = 5;
		L0 = s0;
		L1 = s1;
		L2 = clip_horizon_edge(s1, s2);
		L3 = clip_horizon_edge(s2, s3);
		L4 = s3;
	} else if (config == 12) { // L2 L3 clip L0 L1
		vertex_count = 4;
		L0 = clip_horizon_edge(s1, s2);
		L1 = s2;
		L2 = s3;
		L3 = clip_horizon_edge(s3, s0);
		L4 = L0;
	} else if (config == 13) { // L0 L2 L3 clip L1
		vertex_count = 5;
		L0 = s0;
		L1 = clip_horizon_edge(s0, s1);
		L2 = clip_horizon_edge(s1, s2);
		L3 = s2;
		L4 = s3;
	} else if (config == 14) { // L1 L2 L3 clip L0
		vertex_count = 5;
		L0 = clip_horizon_edge(s0, s1);
		L1 = s1;
		L2 = s2;
		L3 = s3;
		L4 = clip_horizon_edge(s3, s0);
	} else if (config == 15) { // L0 L1 L2 L3
		vertex_count = 4;
		L0 = s0;
		L1 = s1;
		L2 = s2;
		L3 = s3;
		L4 = L0;
	}
}

float ltc_integrate_clipped_quad(const vec3 L0, const vec3 L1, const vec3 L2, const vec3 L3, const vec3 L4, const vec3 Lp0, const vec3 Lp1, const vec3 Lp2, const vec3 Lp3, const vec3 Lp4, const int vertices_above_horizon) {
	float I;
	I = integrate_edge(Lp0, Lp1, L0, L1);
	I += integrate_edge(Lp1, Lp2, L1, L2);
	I += integrate_edge(Lp2, Lp3, L2, L3);
	if (vertices_above_horizon >= 4) {
		I += integrate_edge(Lp3, Lp4, L3, L4);
	}
	if (vertices_above_horizon == 5) {
		I += integrate_edge(Lp4, Lp0, L4, L0);
	}
	return abs(I);
}

void ltc_evaluate(const vec3 normal, const vec3 eye_vec, mat3 M_inv, const vec3 p0, const vec3 p1, const vec3 p2, const vec3 p3, vec4 texture_rect, const float max_mipmap, texture2D area_light_atlas, sampler texture_sampler, out float integral, out vec3 tex_color) {
	// default is white
	tex_color = vec3(1.0);
	// construct the orthonormal basis around the normal vector
	vec3 x, z;
	z = -normalize(eye_vec - normal * dot(eye_vec, normal)); // expanding the angle between view and normal vector to 90 degrees, this gives a normal vector
	x = cross(normal, z);

	// rotate area light in (T1, normal, T2) basis
	M_inv = M_inv * transpose(mat3(x, normal, z));

	vec3 L0 = M_inv * p0;
	vec3 L1 = M_inv * p1;
	vec3 L2 = M_inv * p2;
	vec3 L3 = M_inv * p3;
	vec3 L4;

	vec3 Lu0 = L0;
	vec3 Lu1 = L1;
	vec3 Lu2 = L2;
	vec3 Lu3 = L3;

	int n;
	clip_quad_to_horizon(L0, L1, L2, L3, L4, n);
	if (n == 0) {
		integral = 0.0;
		return;
	}

	// project onto unit sphere
	vec3 Lp0 = normalize(L0);
	vec3 Lp1 = normalize(L1);
	vec3 Lp2 = normalize(L2);
	vec3 Lp3 = normalize(L3);
	vec3 Lp4 = normalize(L4);

	if (texture_rect != vec4(0.0)) {
		tex_color = vec3(fetch_ltc_filtered_texture_with_form_factor(texture_rect, Lu0, Lu1, Lu2, Lu3, max_mipmap, area_light_atlas, texture_sampler));
	}

	// Prevent abnormal values when the light goes through (or close to) the fragment
	vec3 pnorm = normalize(cross(Lp0 - Lp1, Lp2 - Lp1));
	if (abs(dot(pnorm, Lp0)) < 1e-10) {
		// we could just return black, but that would lead to some black pixels in front of the light.
		// Better, we check if the fragment is on the light, and return white if so.
		vec3 r10 = p0 - p1;
		vec3 r12 = p2 - p1;
		float alpha = -dot(p1, r10) / dot(r10, r10);
		float beta = -dot(p1, r12) / dot(r12, r12);
		if (0.0 < alpha && alpha < 1.0 && 0.0 < beta && beta < 1.0) { // fragment is on light {
			integral = 1.0;
			return;
		} else {
			integral = 0.0;
			return;
		}
	}

	float I = ltc_integrate_clipped_quad(L0, L1, L2, L3, L4, Lp0, Lp1, Lp2, Lp3, Lp4, n);
	integral = I / (2.0 * M_PI);
}

void ltc_evaluate_specular(const vec3 normal, const vec3 eye_vec, const float roughness, const vec3 p0, const vec3 p1, const vec3 p2, const vec3 p3, vec4 texture_rect, const float max_mipmap, texture2D area_light_atlas, sampler texture_sampler, sampler lut_sampler, texture2D ltc_lut1, texture2D ltc_lut2, out float ltc_specular, out vec2 fresnel, out vec3 ltc_specular_tex_color) {
	float theta = acos_approx(dot(normal, eye_vec));
	const float LTC_LUT_SIZE = float(64.0);
	vec2 lut_pos = vec2(max(roughness, float(0.02)), theta / float(0.5 * M_PI));
	vec2 lut_uv = vec2(lut_pos * (float(63.0) / LTC_LUT_SIZE) + vec2(float(0.5) / LTC_LUT_SIZE)); // offset by 1 pixel
	vec4 M_brdf_abcd = texture(sampler2D(ltc_lut1, lut_sampler), lut_uv);
	vec3 M_brdf_e_mag_fres = texture(sampler2D(ltc_lut2, lut_sampler), lut_uv).xyz;
	float scale = 1.0 / (M_brdf_abcd.x * M_brdf_e_mag_fres.x - M_brdf_abcd.y * M_brdf_abcd.w);

	mat3 M_inv = mat3(
			vec3(0, 0, 1.0 / M_brdf_abcd.z),
			vec3(-M_brdf_abcd.w * scale, M_brdf_abcd.x * scale, 0),
			vec3(-M_brdf_e_mag_fres.x * scale, M_brdf_abcd.y * scale, 0));

	ltc_evaluate(normal, eye_vec, M_inv, p0, p1, p2, p3, texture_rect, max_mipmap, area_light_atlas, texture_sampler, ltc_specular, ltc_specular_tex_color);
	fresnel = vec2(M_brdf_e_mag_fres.yz);
}

void ltc_evaluate_diff(const vec3 normal, const vec3 p0, const vec3 p1, const vec3 p2, const vec3 p3, vec4 texture_rect, const float max_mipmap, texture2D area_light_atlas, sampler texture_sampler, out float integral, out vec3 tex_color) {
	// default is white
	tex_color = vec3(1.0);
	// construct the orthonormal basis around the normal vector
	vec3 x, z;
	vec3 eye_vec = abs(normal.z) < 0.7 ? vec3(0.0, 0.0, -1.0) : vec3(1.0, 0.0, 0.0);
	z = -normalize(eye_vec - normal * dot(eye_vec, normal)); // expanding the angle between view and normal vector to 90 degrees, this gives a normal vector
	x = cross(normal, z);

	// rotate area light in (T1, normal, T2) basis
	mat3 M_inv = transpose(mat3(x, normal, z));

	vec3 L0 = M_inv * p0;
	vec3 L1 = M_inv * p1;
	vec3 L2 = M_inv * p2;
	vec3 L3 = M_inv * p3;
	vec3 L4;

	vec3 Lu0 = L0;
	vec3 Lu1 = L1;
	vec3 Lu2 = L2;
	vec3 Lu3 = L3;

	int n;
	clip_quad_to_horizon(L0, L1, L2, L3, L4, n);
	if (n == 0) {
		integral = 0.0;
		return;
	}

	// project onto unit sphere
	vec3 Lp0 = normalize(L0);
	vec3 Lp1 = normalize(L1);
	vec3 Lp2 = normalize(L2);
	vec3 Lp3 = normalize(L3);
	vec3 Lp4 = normalize(L4);

	// Prevent abnormal values when the light goes through (or close to) the fragment
	vec3 pnorm = normalize(cross(Lp0 - Lp1, Lp2 - Lp1));
	if (abs(dot(pnorm, Lp0)) < 1e-10) {
		// we could just return black, but that would lead to some black pixels in front of the light.
		// for global illumination that shouldn't cause any visual artifacts
		integral = 0.0;
		return;
	}

	if (texture_rect != vec4(0.0)) {
		tex_color = fetch_ltc_filtered_texture_with_form_factor(texture_rect, Lu0, Lu1, Lu2, Lu3, max_mipmap, area_light_atlas, texture_sampler);
	}

	float I = ltc_integrate_clipped_quad(L0, L1, L2, L3, L4, Lp0, Lp1, Lp2, Lp3, Lp4, n);
	integral = I; // no division by (2.0 * M_PI) for GI calculations
}
