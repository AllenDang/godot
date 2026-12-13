#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]
#version 450
#VERSION_DEFINES
layout(set = 0, binding = 0) uniform sampler2D source;
layout(location = 0) out float foreground;

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 last = textureSize(source, 0) - 1;
	foreground = 0.0;
#ifdef DILATE
	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			ivec2 q = clamp(p + ivec2(x, y), ivec2(0), last);
			foreground = min(foreground, texelFetch(source, q, 0).r);
		}
	}
#else
	for (int y = 0; y < 16; ++y) {
		for (int x = 0; x < 16; ++x) {
			ivec2 q = min(p * 16 + ivec2(x, y), last);
			foreground = min(foreground, texelFetch(source, q, 0).a);
		}
	}
#endif
}
