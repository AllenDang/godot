#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 128) in;
layout(set = 0, binding = 0, rgba32f) uniform readonly image2D input_line;
layout(set = 0, binding = 1, rgba32f) uniform writeonly image2D output_line;
layout(push_constant, std430) uniform Axis {
	uint vertical;
}
axis;
shared vec4 bank[512];

ivec2 at(int i) {
	ivec2 pos = ivec2(i, gl_WorkGroupID.x);
	return axis.vertical == 0u ? pos : pos.yx;
}

void main() {
	int i = int(gl_LocalInvocationID.x);
	bank[i] = imageLoad(input_line, at(i));
	bank[i + 128] = imageLoad(input_line, at(i + 128));
	int src = 0;
	// Stockham autosort. One workgroup owns a complete row or column.
	for (int m = 1; m < 256; m <<= 1) {
		barrier();
		int j = i & (m - 1);
		float angle = 3.14159265359 * float(j) / float(m);
		vec4 a = bank[src + i];
		vec4 b = bank[src + i + 128];
		b = b * cos(angle) + b.yxwz * vec4(-1, 1, -1, 1) * sin(angle);
		src ^= 256;
		int dst = src + 2 * i - j;
		bank[dst] = a + b;
		bank[dst + m] = a - b;
	}
	barrier();
	imageStore(output_line, at(i), bank[i]);
	imageStore(output_line, at(i + 128), bank[i + 128]);
}
