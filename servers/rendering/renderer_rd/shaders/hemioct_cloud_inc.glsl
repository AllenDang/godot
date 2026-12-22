// Rotate the upper octahedron's diamond onto the entire square. The four
// mirrored octants meet continuously at the zenith and along their edges.
vec2 cloud_hemi_encode(vec3 d) {
	float y = clamp((d.y + 0.087155743) / 1.087155743, 0.0, 1.0);
	vec2 p = d.xz * ((1.0 - y) / max(abs(d.x) + abs(d.z), 1e-8));
	return vec2(p.x + p.y, p.y - p.x) * 0.5 + 0.5;
}
vec3 cloud_hemi_decode(vec2 uv) {
	vec2 a = uv * 2.0 - 1.0;
	vec2 p = vec2(a.x - a.y, a.x + a.y) * 0.5;
	float y = clamp((1.0 - abs(p.x) - abs(p.y)) * 1.087155743 - 0.087155743, -1.0, 1.0);
	vec2 h = p * sqrt(max(0.0, 1.0 - y * y) / max(dot(p, p), 1e-12));
	return vec3(h.x, y, h.y);
}
// All lengths in km, with a tangent-plane origin on the planetary surface.
vec2 cloud_sphere(vec3 o, vec3 d, float planet, float height) {
	float b = dot(o, d) + planet * d.y;
	float c = dot(o, o) + 2.0 * planet * (o.y - height) - height * height;
	float disc = b * b - c;
	if (disc < 0.0) {
		return vec2(1, -1);
	}
	float q = sqrt(disc);
	return vec2(-b - q, -b + q);
}
