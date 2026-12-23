/**************************************************************************/
/*  postfx_tier.cpp                                                       */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "postfx_tier.h"

#include "servers/rendering/rendering_device.h"

using namespace RendererRD;

namespace {

int parse_first_number_after(const String &p_text, const String &p_prefix) {
	int pos = p_text.findn(p_prefix);
	if (pos < 0) {
		return -1;
	}
	pos += p_prefix.length();
	while (pos < p_text.length() && (p_text[pos] < '0' || p_text[pos] > '9')) {
		pos++;
	}
	int val = 0;
	bool found = false;
	while (pos < p_text.length() && p_text[pos] >= '0' && p_text[pos] <= '9') {
		val = val * 10 + int(p_text[pos] - '0');
		found = true;
		pos++;
	}
	return found ? val : -1;
}

ViewportPostFX::Tier classify_device_uncached() {
	RD *rd = RD::get_singleton();
	if (!rd) {
		return ViewportPostFX::TIER_HIGH;
	}
	const RenderingDeviceEnums::DeviceType dtype = rd->get_device_type();
	if (dtype == RenderingDeviceEnums::DEVICE_TYPE_DISCRETE_GPU) {
		return ViewportPostFX::TIER_ULTRA;
	}
	const String vendor = rd->get_device_vendor_name().to_lower();
	const String name = rd->get_device_name();
	const String lower = name.to_lower();

	// Apple Silicon: M-series desktops & Apple9+ (A18 Pro+) -> Ultra; Apple8 (A16/A17) -> High; older -> Medium.
	if (vendor.contains("apple") || lower.contains("apple")) {
		if (lower.contains("apple m") || lower.contains("apple9") || lower.contains("apple10") || lower.contains("a18") || lower.contains("a19")) {
			return ViewportPostFX::TIER_ULTRA;
		}
		if (lower.contains("apple8") || lower.contains("a16") || lower.contains("a17")) {
			return ViewportPostFX::TIER_HIGH;
		}
		return ViewportPostFX::TIER_MEDIUM;
	}

	// Qualcomm Adreno: 8xx -> Ultra, 730-799 -> High, 6xx & 700-729 -> Medium, < 600 -> Low.
	if (vendor.contains("qualcomm") || lower.contains("adreno")) {
		int model = parse_first_number_after(name, "adreno");
		if (model >= 800) {
			return ViewportPostFX::TIER_ULTRA;
		}
		if (model >= 730) {
			return ViewportPostFX::TIER_HIGH;
		}
		if (model >= 600) {
			return ViewportPostFX::TIER_MEDIUM;
		}
		return model > 0 ? ViewportPostFX::TIER_LOW : ViewportPostFX::TIER_MEDIUM;
	}

	// Arm Immortalis / Mali: G925+ -> Ultra, Immortalis-G715/G720 & Mali-G715/G720 -> High, G68/G78/G610/G710 -> Medium.
	if (vendor.contains("arm") || lower.contains("mali") || lower.contains("immortalis")) {
		int gnum = parse_first_number_after(name, "g");
		if (gnum >= 900) {
			return ViewportPostFX::TIER_ULTRA;
		}
		if (lower.contains("immortalis") || gnum >= 715) {
			return ViewportPostFX::TIER_HIGH;
		}
		if (gnum >= 68) {
			return ViewportPostFX::TIER_MEDIUM;
		}
		return ViewportPostFX::TIER_LOW;
	}

	// Desktop integrated GPUs (AMD/Intel/NVIDIA integrated) default to High.
	if (vendor.contains("nvidia") || vendor.contains("amd") || vendor.contains("intel")) {
		return ViewportPostFX::TIER_HIGH;
	}

	return ViewportPostFX::TIER_MEDIUM;
}

} //namespace

ViewportPostFX::Tier PostFXTier::classify_device() {
	static bool cached = false;
	static ViewportPostFX::Tier cached_tier = ViewportPostFX::TIER_HIGH;
	if (!cached) {
		cached_tier = classify_device_uncached();
		cached = true;
	}
	return cached_tier;
}

ViewportPostFX::Tier PostFXTier::resolve(ViewportPostFX::Tier p_requested) {
	if (p_requested == ViewportPostFX::TIER_AUTO) {
		return classify_device();
	}
	return p_requested;
}

PostFXTierBudget PostFXTier::budget_for(ViewportPostFX::Tier p_requested) {
	const ViewportPostFX::Tier tier = resolve(p_requested);
	PostFXTierBudget b;
	b.resolved = tier;
	switch (tier) {
		case ViewportPostFX::TIER_ULTRA:
			b.dof_max_rings = 3;
			b.dof_max_scatter_sprites = 16384;
			b.mb_half_res_velocity = false;
			b.glow_max_octaves = 7;
			b.auto_upscaler = ViewportPostFX::TSR;
			break;
		case ViewportPostFX::TIER_HIGH:
			b.dof_max_rings = 2;
			b.dof_max_scatter_sprites = 4096;
			b.mb_half_res_velocity = true;
			b.glow_max_octaves = 6;
			b.auto_upscaler = ViewportPostFX::ASR;
			break;
		case ViewportPostFX::TIER_MEDIUM:
			b.dof_max_rings = 1;
			b.dof_max_scatter_sprites = 0;
			b.mb_half_res_velocity = true;
			b.glow_max_octaves = 5;
			b.auto_upscaler = ViewportPostFX::ASR;
			break;
		case ViewportPostFX::TIER_LOW:
		default:
			b.dof_max_rings = 1;
			b.dof_max_scatter_sprites = 0;
			b.mb_half_res_velocity = true;
			b.glow_max_octaves = 4;
			b.auto_upscaler = ViewportPostFX::SGSR2;
			break;
	}
	return b;
}

const char *PostFXTier::tier_name(ViewportPostFX::Tier p_tier) {
	switch (p_tier) {
		case ViewportPostFX::TIER_AUTO:
			return "auto";
		case ViewportPostFX::TIER_ULTRA:
			return "ultra";
		case ViewportPostFX::TIER_HIGH:
			return "high";
		case ViewportPostFX::TIER_MEDIUM:
			return "medium";
		case ViewportPostFX::TIER_LOW:
			return "low";
		default:
			return "auto";
	}
}
