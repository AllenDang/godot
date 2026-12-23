/* MIT License
Copyright (c) 2025 Polyphony Digital Inc.
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
// SIGGRAPH 2025, Driving Toward Reality. ITU-R BT.2100 ICtCp (PQ).
const mat3 gt_rec709_to_2020 = mat3(.627404, .069097, .0163916, .329283, .919540, .0880132, .0433136, .0113612, .895595);
const mat3 gt_rgb_lms = mat3(1688, 683, 99, 2146, 2951, 309, 262, 462, 3688) / 4096.0;
const mat3 gt_lms_ictcp = mat3(2048, 6610, 17933, 2048, -13613, -17390, 0, 7003, -543) / 4096.0;
vec3 gt_pq(vec3 framebuffer) {
	vec3 x = pow(clamp(framebuffer * .01, 0.0, 1.0), vec3(2610.0 / 16384.0));
	return pow((3424.0 / 4096.0 + x * (2413.0 / 128.0)) / (1.0 + x * (2392.0 / 128.0)), vec3(2523.0 / 32.0));
}
vec3 gt_inverse_pq(vec3 pq) {
	vec3 x = pow(clamp(pq, 0.0, 1.0), vec3(32.0 / 2523.0));
	return 100.0 * pow(max(x - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - x * (2392.0 / 128.0)), vec3(16384.0 / 2610.0));
}
vec3 gt7(vec3 rec709, float headroom) {
#ifdef HDR_LUT
	const float display_scale = 1.0;
#else
	const float display_scale = 2.5; // normalize the 250 cd/m2 SDR reference
#endif
	float peak = display_scale * headroom;
	const float pivot = .538, section = .444, k = (1.0 - section) / .75;
	vec3 c = max(gt_rec709_to_2020 * rec709, vec3(0.0));
	vec3 toe = mix(pivot * pow(c / pivot, vec3(1.280)), c, smoothstep(0.0, pivot, c));
	vec3 shoulder = peak * (section + k * (1.0 - exp(min((section - c / peak) / k, vec3(0.0)))));
	vec3 mapped = mix(toe, shoulder, greaterThanEqual(c, vec3(section * peak)));
	vec3 original = gt_lms_ictcp * gt_pq(gt_rgb_lms * c);
	vec3 curved = gt_lms_ictcp * gt_pq(gt_rgb_lms * mapped);
	float fade = 1.0 - smoothstep(.98, 1.16, original.x / gt_pq(vec3(peak)).x);
	vec3 restored = inverse(gt_rgb_lms) * gt_inverse_pq(inverse(gt_lms_ictcp) * vec3(curved.x, original.yz * fade));
	return inverse(gt_rec709_to_2020) * min(vec3(peak), mix(mapped, restored, .6)) / display_scale;
}
