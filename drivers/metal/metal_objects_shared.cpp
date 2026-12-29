/**************************************************************************/
/*  metal_objects_shared.cpp                                              */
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

#include "metal_objects_shared.h"

#include "core/io/compression.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "drivers/metal/rendering_device_driver_metal.h"
#include "servers/rendering/rendering_shader_container.h"

#include <os/signpost.h>
#include <simd/simd.h>

#include <shared_mutex>
#include <string>

#pragma mark - Resource Factory

NS::SharedPtr<MTL::Function> MDResourceFactory::new_func(NS::String *p_source, NS::String *p_name, NS::Error **p_error) {
	NS::SharedPtr<NS::AutoreleasePool> pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
	NS::SharedPtr<MTL::CompileOptions> options = NS::TransferPtr(MTL::CompileOptions::alloc()->init());
	NS::Error *err = nullptr;
	NS::SharedPtr<MTL::Library> mtlLib = NS::TransferPtr(device->newLibrary(p_source, options.get(), &err));
	if (err) {
		if (p_error != nullptr) {
			*p_error = err;
		}
	}
	if (!mtlLib) {
		return NS::SharedPtr<MTL::Function>();
	}
	return NS::TransferPtr(mtlLib->newFunction(p_name));
}

NS::SharedPtr<MTL::Function> MDResourceFactory::new_clear_vert_func(ClearAttKey &p_key) {
	NS::SharedPtr<NS::AutoreleasePool> pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
	char msl[1024];
	snprintf(msl, sizeof(msl), R"(
#include <metal_stdlib>
using namespace metal;

typedef struct {
    float4 a_position [[attribute(0)]];
} AttributesPos;

typedef struct {
    float4 colors[9];
} ClearColorsIn;

typedef struct {
    float4 v_position [[position]];
    uint layer%s;
} VaryingsPos;

vertex VaryingsPos vertClear(AttributesPos attributes [[stage_in]], constant ClearColorsIn& ccIn [[buffer(0)]]) {
    VaryingsPos varyings;
    varyings.v_position = float4(attributes.a_position.x, -attributes.a_position.y, ccIn.colors[%d].r, 1.0);
    varyings.layer = uint(attributes.a_position.w);
    return varyings;
}
)",
			p_key.is_layered_rendering_enabled() ? " [[render_target_array_index]]" : "", ClearAttKey::DEPTH_INDEX);

	return new_func(NS::String::string(msl, NS::UTF8StringEncoding), MTLSTR("vertClear"), nullptr);
}

NS::SharedPtr<MTL::Function> MDResourceFactory::new_clear_frag_func(ClearAttKey &p_key) {
	NS::SharedPtr<NS::AutoreleasePool> pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
	std::string msl;
	msl.reserve(2048);

	msl += R"(
#include <metal_stdlib>
using namespace metal;

typedef struct {
    float4 v_position [[position]];
} VaryingsPos;

typedef struct {
    float4 colors[9];
} ClearColorsIn;

typedef struct {
)";

	char line[128];
	for (uint32_t caIdx = 0; caIdx < ClearAttKey::COLOR_COUNT; caIdx++) {
		if (p_key.is_color_written(caIdx)) {
			const char *typeStr = get_format_type_string((MTL::PixelFormat)p_key.pixel_formats[caIdx]);
			snprintf(line, sizeof(line), "    %s4 color%u [[color(%u)]];\n", typeStr, caIdx, caIdx);
			msl += line;
		}
	}
	msl += R"(} ClearColorsOut;

fragment ClearColorsOut fragClear(VaryingsPos varyings [[stage_in]], constant ClearColorsIn& ccIn [[buffer(0)]]) {

    ClearColorsOut ccOut;
)";
	for (uint32_t caIdx = 0; caIdx < ClearAttKey::COLOR_COUNT; caIdx++) {
		if (p_key.is_color_written(caIdx)) {
			const char *typeStr = get_format_type_string((MTL::PixelFormat)p_key.pixel_formats[caIdx]);
			snprintf(line, sizeof(line), "    ccOut.color%u = %s4(ccIn.colors[%u]);\n", caIdx, typeStr, caIdx);
			msl += line;
		}
	}
	msl += R"(    return ccOut;
})";

	return new_func(NS::String::string(msl.c_str(), NS::UTF8StringEncoding), MTLSTR("fragClear"), nullptr);
}

const char *MDResourceFactory::get_format_type_string(MTL::PixelFormat p_fmt) const {
	switch (pixel_formats.getFormatType(p_fmt)) {
		case MTLFormatType::ColorInt8:
		case MTLFormatType::ColorInt16:
			return "short";
		case MTLFormatType::ColorUInt8:
		case MTLFormatType::ColorUInt16:
			return "ushort";
		case MTLFormatType::ColorInt32:
			return "int";
		case MTLFormatType::ColorUInt32:
			return "uint";
		case MTLFormatType::ColorHalf:
			return "half";
		case MTLFormatType::ColorFloat:
		case MTLFormatType::DepthStencil:
		case MTLFormatType::Compressed:
			return "float";
		case MTLFormatType::None:
		default:
			return "unexpected_MTLPixelFormatInvalid";
	}
}

NS::SharedPtr<MTL::DepthStencilState> MDResourceFactory::new_depth_stencil_state(bool p_use_depth, bool p_use_stencil) {
	NS::SharedPtr<MTL::DepthStencilDescriptor> dsDesc = NS::TransferPtr(MTL::DepthStencilDescriptor::alloc()->init());
	dsDesc->setDepthCompareFunction(MTL::CompareFunctionAlways);
	dsDesc->setDepthWriteEnabled(p_use_depth);

	if (p_use_stencil) {
		NS::SharedPtr<MTL::StencilDescriptor> sDesc = NS::TransferPtr(MTL::StencilDescriptor::alloc()->init());
		sDesc->setStencilCompareFunction(MTL::CompareFunctionAlways);
		sDesc->setStencilFailureOperation(MTL::StencilOperationReplace);
		sDesc->setDepthFailureOperation(MTL::StencilOperationReplace);
		sDesc->setDepthStencilPassOperation(MTL::StencilOperationReplace);

		dsDesc->setFrontFaceStencil(sDesc.get());
		dsDesc->setBackFaceStencil(sDesc.get());
	} else {
		dsDesc->setFrontFaceStencil(nullptr);
		dsDesc->setBackFaceStencil(nullptr);
	}

	return NS::TransferPtr(device->newDepthStencilState(dsDesc.get()));
}

NS::SharedPtr<MTL::RenderPipelineState> MDResourceFactory::new_clear_pipeline_state(ClearAttKey &p_key, NS::Error **p_error) {
	NS::SharedPtr<MTL::Function> vtxFunc = new_clear_vert_func(p_key);
	NS::SharedPtr<MTL::Function> fragFunc = new_clear_frag_func(p_key);
	NS::SharedPtr<MTL::RenderPipelineDescriptor> plDesc = NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
	plDesc->setLabel(MTLSTR("ClearRenderAttachments"));
	plDesc->setVertexFunction(vtxFunc.get());
	plDesc->setFragmentFunction(fragFunc.get());
	plDesc->setRasterSampleCount(p_key.sample_count);
	plDesc->setInputPrimitiveTopology(MTL::PrimitiveTopologyClassTriangle);

	for (uint32_t caIdx = 0; caIdx < ClearAttKey::COLOR_COUNT; caIdx++) {
		MTL::RenderPipelineColorAttachmentDescriptor *colorDesc = plDesc->colorAttachments()->object(caIdx);
		colorDesc->setPixelFormat((MTL::PixelFormat)p_key.pixel_formats[caIdx]);
		colorDesc->setWriteMask(p_key.is_color_written(caIdx) ? MTL::ColorWriteMaskAll : MTL::ColorWriteMaskNone);
	}

	MTL::PixelFormat mtlDepthFormat = (MTL::PixelFormat)p_key.depth_format();
	if (pixel_formats.isDepthFormat(mtlDepthFormat)) {
		plDesc->setDepthAttachmentPixelFormat(mtlDepthFormat);
	}

	MTL::PixelFormat mtlStencilFormat = (MTL::PixelFormat)p_key.stencil_format();
	if (pixel_formats.isStencilFormat(mtlStencilFormat)) {
		plDesc->setStencilAttachmentPixelFormat(mtlStencilFormat);
	}

	MTL::VertexDescriptor *vtxDesc = plDesc->vertexDescriptor();

	// Vertex attribute descriptors.
	NS::UInteger vtxBuffIdx = get_vertex_buffer_index(VERT_CONTENT_BUFFER_INDEX);
	NS::UInteger vtxStride = 0;

	// Vertex location.
	MTL::VertexAttributeDescriptor *vaDesc = vtxDesc->attributes()->object(0);
	vaDesc->setFormat(MTL::VertexFormatFloat4);
	vaDesc->setBufferIndex(vtxBuffIdx);
	vaDesc->setOffset(vtxStride);
	vtxStride += sizeof(simd::float4);

	// Vertex attribute buffer.
	MTL::VertexBufferLayoutDescriptor *vbDesc = vtxDesc->layouts()->object(vtxBuffIdx);
	vbDesc->setStepFunction(MTL::VertexStepFunctionPerVertex);
	vbDesc->setStepRate(1);
	vbDesc->setStride(vtxStride);

	NS::Error *err = nullptr;
	NS::SharedPtr<MTL::RenderPipelineState> state = NS::TransferPtr(device->newRenderPipelineState(plDesc.get(), &err));
	if (p_error != nullptr) {
		*p_error = err;
	}
	return state;
}

NS::SharedPtr<MTL::RenderPipelineState> MDResourceFactory::new_empty_draw_pipeline_state(ClearAttKey &p_key, NS::Error **p_error) {
	DEV_ASSERT(!p_key.is_layered_rendering_enabled());
	DEV_ASSERT(p_key.is_enabled(0));
	DEV_ASSERT(!p_key.is_depth_enabled());
	DEV_ASSERT(!p_key.is_stencil_enabled());

	NS::SharedPtr<NS::AutoreleasePool> pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
	static const char *msl = R"(#include <metal_stdlib>
using namespace metal;

struct FullscreenNoopOut {
    float4 position [[position]];
};

vertex FullscreenNoopOut fullscreenNoopVert(uint vid [[vertex_id]]) {
    float2 positions[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    float2 pos = positions[vid];

    FullscreenNoopOut out;
    out.position = float4(pos, 0.0, 1.0);
    return out;
}

fragment void fullscreenNoopFrag(float4 gl_FragCoord [[position]]) {
}
)";

	NS::Error *err = nullptr;
	NS::SharedPtr<MTL::CompileOptions> options = NS::TransferPtr(MTL::CompileOptions::alloc()->init());
	NS::SharedPtr<MTL::Library> mtlLib = NS::TransferPtr(device->newLibrary(NS::String::string(msl, NS::UTF8StringEncoding), options.get(), &err));
	if (err && p_error != nullptr) {
		*p_error = err;
	}

	if (!mtlLib) {
		return {};
	}

	NS::SharedPtr<MTL::Function> vtxFunc = NS::TransferPtr(mtlLib->newFunction(MTLSTR("fullscreenNoopVert")));
	NS::SharedPtr<MTL::Function> fragFunc = NS::TransferPtr(mtlLib->newFunction(MTLSTR("fullscreenNoopFrag")));

	NS::SharedPtr<MTL::RenderPipelineDescriptor> plDesc = NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
	plDesc->setLabel(MTLSTR("EmptyDrawFullscreenTriangle"));
	plDesc->setVertexFunction(vtxFunc.get());
	plDesc->setFragmentFunction(fragFunc.get());
	plDesc->setRasterSampleCount(p_key.sample_count ? p_key.sample_count : 1);
	plDesc->setInputPrimitiveTopology(MTL::PrimitiveTopologyClassTriangle);

	MTL::RenderPipelineColorAttachmentDescriptor *colorDesc = plDesc->colorAttachments()->object(0);
	colorDesc->setPixelFormat((MTL::PixelFormat)p_key.pixel_formats[0]);
	colorDesc->setWriteMask(MTL::ColorWriteMaskNone);

	err = nullptr;
	NS::SharedPtr<MTL::RenderPipelineState> state = NS::TransferPtr(device->newRenderPipelineState(plDesc.get(), &err));
	if (p_error != nullptr && err != nullptr) {
		*p_error = err;
	}
	return state;
}

#pragma mark - Resource Cache

MTL::RenderPipelineState *MDResourceCache::get_clear_render_pipeline_state(ClearAttKey &p_key, NS::Error **p_error) {
	HashMap::ConstIterator it = clear_states.find(p_key);
	if (it != clear_states.end()) {
		return it->value.get();
	}

	NS::SharedPtr<MTL::RenderPipelineState> state = resource_factory->new_clear_pipeline_state(p_key, p_error);
	MTL::RenderPipelineState *result = state.get();
	clear_states[p_key] = std::move(state);
	return result;
}

MTL::RenderPipelineState *MDResourceCache::get_empty_draw_pipeline_state(ClearAttKey &p_key, NS::Error **p_error) {
	HashMap::ConstIterator it = empty_draw_states.find(p_key);
	if (it != empty_draw_states.end()) {
		return it->value.get();
	}

	NS::SharedPtr<MTL::RenderPipelineState> state = resource_factory->new_empty_draw_pipeline_state(p_key, p_error);
	MTL::RenderPipelineState *result = state.get();
	empty_draw_states[p_key] = std::move(state);
	return result;
}

MTL::DepthStencilState *MDResourceCache::get_depth_stencil_state(bool p_use_depth, bool p_use_stencil) {
	if (p_use_depth && p_use_stencil) {
		if (!clear_depth_stencil_state.all) {
			clear_depth_stencil_state.all = resource_factory->new_depth_stencil_state(true, true);
		}
		return clear_depth_stencil_state.all.get();
	} else if (p_use_depth) {
		if (!clear_depth_stencil_state.depth_only) {
			clear_depth_stencil_state.depth_only = resource_factory->new_depth_stencil_state(true, false);
		}
		return clear_depth_stencil_state.depth_only.get();
	} else if (p_use_stencil) {
		if (!clear_depth_stencil_state.stencil_only) {
			clear_depth_stencil_state.stencil_only = resource_factory->new_depth_stencil_state(false, true);
		}
		return clear_depth_stencil_state.stencil_only.get();
	} else {
		if (!clear_depth_stencil_state.none) {
			clear_depth_stencil_state.none = resource_factory->new_depth_stencil_state(false, false);
		}
		return clear_depth_stencil_state.none.get();
	}
}

#pragma mark - Render Pass Types

MTLFmtCaps MDSubpass::getRequiredFmtCapsForAttachmentAt(uint32_t p_index) const {
	MTLFmtCaps caps = kMTLFmtCapsNone;

	for (const RDD::AttachmentReference &ar : input_references) {
		if (ar.attachment == p_index) {
			flags::set(caps, kMTLFmtCapsRead);
			break;
		}
	}

	for (const RDD::AttachmentReference &ar : color_references) {
		if (ar.attachment == p_index) {
			flags::set(caps, kMTLFmtCapsColorAtt);
			break;
		}
	}

	for (const RDD::AttachmentReference &ar : resolve_references) {
		if (ar.attachment == p_index) {
			flags::set(caps, kMTLFmtCapsResolve);
			break;
		}
	}

	if (depth_stencil_reference.attachment == p_index) {
		flags::set(caps, kMTLFmtCapsDSAtt);
	}

	return caps;
}

void MDAttachment::linkToSubpass(const MDRenderPass &p_pass) {
	firstUseSubpassIndex = UINT32_MAX;
	lastUseSubpassIndex = 0;

	for (const MDSubpass &subpass : p_pass.subpasses) {
		MTLFmtCaps reqCaps = subpass.getRequiredFmtCapsForAttachmentAt(index);
		if (reqCaps) {
			firstUseSubpassIndex = MIN(subpass.subpass_index, firstUseSubpassIndex);
			lastUseSubpassIndex = MAX(subpass.subpass_index, lastUseSubpassIndex);
		}
	}
}

MTL::StoreAction MDAttachment::getMTLStoreAction(const MDSubpass &p_subpass,
		bool p_is_rendering_entire_area,
		bool p_has_resolve,
		bool p_can_resolve,
		bool p_is_stencil) const {
	if (!p_is_rendering_entire_area || !isLastUseOf(p_subpass)) {
		return p_has_resolve && p_can_resolve ? MTL::StoreActionStoreAndMultisampleResolve : MTL::StoreActionStore;
	}

	switch (p_is_stencil ? stencilStoreAction : storeAction) {
		case MTL::StoreActionStore:
			return p_has_resolve && p_can_resolve ? MTL::StoreActionStoreAndMultisampleResolve : MTL::StoreActionStore;
		case MTL::StoreActionDontCare:
			return p_has_resolve ? (p_can_resolve ? MTL::StoreActionMultisampleResolve : MTL::StoreActionStore) : MTL::StoreActionDontCare;

		default:
			return MTL::StoreActionStore;
	}
}

bool MDAttachment::shouldClear(const MDSubpass &p_subpass, bool p_is_stencil) const {
	// If the subpass is not the first subpass to use this attachment, don't clear this attachment.
	if (p_subpass.subpass_index != firstUseSubpassIndex) {
		return false;
	}
	return (p_is_stencil ? stencilLoadAction : loadAction) == MTL::LoadActionClear;
}

MDRenderPass::MDRenderPass(LocalVector<MDAttachment> &&p_attachments, LocalVector<MDSubpass> &&p_subpasses, bool p_allow_tile_fusion) :
		attachments(std::move(p_attachments)), subpasses(std::move(p_subpasses)) {
	for (MDAttachment &att : attachments) {
		att.linkToSubpass(*this);
	}

	if (p_allow_tile_fusion && subpasses.size() > 1) {
		bool can_fuse = true;
		const uint32_t base_view_count = subpasses[0].view_count;
		uint32_t common_samples = 0;
		uint32_t unique_ds_att = RDD::AttachmentReference::UNUSED;

		for (uint32_t s = 0; s < subpasses.size() && can_fuse; s++) {
			const MDSubpass &sp = subpasses[s];
			if (sp.view_count != base_view_count) {
				can_fuse = false;
				break;
			}
			if (sp.depth_stencil_reference.attachment != RDD::AttachmentReference::UNUSED) {
				const uint32_t ds_idx = sp.depth_stencil_reference.attachment;
				if (unique_ds_att == RDD::AttachmentReference::UNUSED) {
					unique_ds_att = ds_idx;
				} else if (unique_ds_att != ds_idx) {
					can_fuse = false;
					break;
				}
				if (sp.depth_resolve_reference.attachment != RDD::AttachmentReference::UNUSED &&
						!attachments[ds_idx].isLastUseOf(sp)) {
					can_fuse = false;
					break;
				}
			}
			for (uint32_t c = 0; c < sp.color_references.size(); c++) {
				const uint32_t c_idx = sp.color_references[c].attachment;
				if (c_idx == RDD::AttachmentReference::UNUSED) {
					continue;
				}
				const uint32_t r_idx = c < sp.resolve_references.size() ? sp.resolve_references[c].attachment : RDD::AttachmentReference::UNUSED;
				if (r_idx != RDD::AttachmentReference::UNUSED && !attachments[c_idx].isLastUseOf(sp)) {
					can_fuse = false;
					break;
				}
			}
			// Input attachments in fused Apple Tile Imageblock must be color attachments.
			for (const RDD::AttachmentReference &in_ref : sp.input_references) {
				if (in_ref.attachment == RDD::AttachmentReference::UNUSED) {
					continue;
				}
				if (!(attachments[in_ref.attachment].type & MDAttachmentType::Color)) {
					can_fuse = false;
					break;
				}
			}
		}

		struct ColorSlotState {
			MTL::PixelFormat format = MTL::PixelFormatInvalid;
			uint32_t samples = 0;
			uint32_t last_subpass = 0;
			bool transient = false;
		};
		ColorSlotState slot_states[MAX_COLOR_ATTACHMENT_COUNT];
		uint32_t color_slot_count = 0;
		bool can_assign_slots = true;
		uint32_t assigned_slots[64];
		LocalVector<uint32_t> assigned_slots_overflow;
		uint8_t aliased_flags[64];
		LocalVector<uint8_t> aliased_flags_overflow;
		uint32_t *slot_out = attachments.size() <= 64 ? assigned_slots : (assigned_slots_overflow.resize(attachments.size()), assigned_slots_overflow.ptr());
		uint8_t *alias_out = attachments.size() <= 64 ? aliased_flags : (aliased_flags_overflow.resize(attachments.size()), aliased_flags_overflow.ptr());
		for (uint32_t i = 0; i < attachments.size(); i++) {
			slot_out[i] = UINT32_MAX;
			alias_out[i] = 0;
		}

		// Collect attachments referenced by any resolve op (source or target) so they are
		// never marked transient or aliased onto another attachment's tile slot.
		auto is_resolve_attachment = [&](uint32_t p_att_idx) -> bool {
			for (uint32_t s = 0; s < subpasses.size(); s++) {
				const MDSubpass &sp = subpasses[s];
				for (uint32_t c = 0; c < sp.resolve_references.size(); c++) {
					if (sp.resolve_references[c].attachment == p_att_idx) {
						return true;
					}
					if (sp.resolve_references[c].attachment != RDD::AttachmentReference::UNUSED &&
							c < sp.color_references.size() && sp.color_references[c].attachment == p_att_idx) {
						return true;
					}
				}
			}
			return false;
		};

		for (uint32_t i = 0; i < attachments.size() && can_fuse; i++) {
			const MDAttachment &att = attachments[i];
			const uint32_t first_sp = att.getFirstUseSubpassIndex();
			if (first_sp == UINT32_MAX) {
				continue;
			}
			if (common_samples == 0) {
				common_samples = att.samples;
			} else if (att.samples != common_samples) {
				can_fuse = false;
				break;
			}
			if (!(att.type & MDAttachmentType::Color)) {
				continue;
			}
			const uint32_t last_sp = att.getLastUseSubpassIndex();
			const bool is_transient = att.loadAction != MTL::LoadActionLoad &&
					att.storeAction != MTL::StoreActionStore &&
					!is_resolve_attachment(i);
			uint32_t chosen_slot = UINT32_MAX;
			if (is_transient) {
				// Reuse a freed transient color slot whose lifetime ended before this
				// attachment begins, requiring exact Metal pixel format and sample match.
				for (uint32_t s = 0; s < color_slot_count; s++) {
					if (slot_states[s].transient &&
							slot_states[s].last_subpass < first_sp &&
							slot_states[s].samples == att.samples &&
							slot_states[s].format == att.format) {
						chosen_slot = s;
						slot_states[s].last_subpass = MAX(slot_states[s].last_subpass, last_sp);
						alias_out[i] = 1;
						break;
					}
				}
			}
			if (chosen_slot == UINT32_MAX) {
				if (color_slot_count < MAX_COLOR_ATTACHMENT_COUNT) {
					chosen_slot = color_slot_count++;
					slot_states[chosen_slot] = { att.format, att.samples, last_sp, is_transient };
				} else {
					can_assign_slots = false;
					color_slot_count++;
				}
			}
			slot_out[i] = chosen_slot;
		}

		if (can_fuse && can_assign_slots && color_slot_count <= MAX_COLOR_ATTACHMENT_COUNT) {
			is_tile_fused = true;
			fused_depth_stencil_attachment = unique_ds_att;
			for (uint32_t i = 0; i < attachments.size(); i++) {
				MDAttachment &att = attachments[i];
				if (att.getFirstUseSubpassIndex() != UINT32_MAX && (att.type & MDAttachmentType::Color)) {
					att.metal_color_slot = slot_out[i];
					att.metal_color_slot_aliased = (alias_out[i] != 0);
				}
			}
			fused_color_count = color_slot_count;
		}
	}
}

#pragma mark - Command Buffer Base

MDCommandBufferBase::~MDCommandBufferBase() {
	release_resources();
}

void MDCommandBufferBase::_create_level_fences(MTL::Device *p_device) {
	for (uint32_t i = 0; i < 2; i++) {
		_fences[i] = NS::TransferPtr(p_device->newFence());
#ifdef DEV_ENABLED
		_fences[i]->setLabel(i == 0 ? MTLSTR("Level Fence 0") : MTLSTR("Level Fence 1"));
#endif
	}
}

MTL::Fence *MDCommandBufferBase::_fence_to_wait() {
	if (!_fences[0]) {
		return nullptr;
	}
	uint32_t i = _fence_wait_current_level ? (_fence_level & 1) : ((_fence_level + 1) & 1);
	_fence_wait_current_level = false;
#ifdef DEV_ENABLED
	_fence_wait_issued = true;
#endif
	return _fence_updated[i] ? _fences[i].get() : nullptr;
}

MTL::Fence *MDCommandBufferBase::_fence_to_update() {
	if (!_fences[0]) {
		return nullptr;
	}
#ifdef DEV_ENABLED
	DEV_ASSERT(_fence_wait_issued);
	_fence_wait_issued = false;
#endif
	uint32_t i = _fence_level & 1;
	_fence_updated[i] = true;
	_fence_level_dirty = true;
	return _fences[i].get();
}

void MDCommandBufferBase::advance_sync_level() {
	// No encoder may straddle a level boundary: per-encoder fences are only
	// sufficient if every encoder in level k closed before level k + 1 opens.
	DEV_ASSERT(type == MDCommandBufferStateType::None);
	// Must stay a no-op on a clean level: external_pass_fence() relies on the
	// next level still waiting F_prev when nothing here updated F_cur.
	if (!_fence_level_dirty) {
		return;
	}
	_fence_level_dirty = false;
	_fence_wait_current_level = false;
	_fence_level++;
}

MTL::Fence *MDCommandBufferBase::external_pass_fence() {
	// _fence_level_dirty only reflects closed encoders.
	DEV_ASSERT(type == MDCommandBufferStateType::None);
	if (!_fences[0]) {
		return nullptr;
	}
	// MetalFX exposes a single fence that it both waits for and updates, which
	// the alternating pair cannot express directly.
	if (_fence_level_dirty) {
		// An encoder in this level already waited F_prev and updated F_cur, so
		// waiting F_cur transitively covers the prior level, and updating F_cur
		// is what the next level waits on.
#ifdef DEV_ENABLED
		_fence_wait_issued = true; // The pass waits F_cur itself.
#endif
		return _fence_to_update();
	}
	// Nothing in this level has updated F_cur yet, so the pass joins the prior
	// level from the fence's point of view: it waits F_prev and updates F_prev.
	// Any later encoder in this level waits F_prev and so orders after the
	// pass; if the level stays clean, the next level is still this one and
	// waits F_prev too.
	uint32_t i = (_fence_level + 1) & 1;
	_fence_updated[i] = true;
	return _fences[i].get();
}

void MDCommandBufferBase::begin() {
	_begin();
}

void MDCommandBufferBase::commit() {
	_commit();
	advance_sync_level();
}

void MDCommandBufferBase::end() {
	_end();
}

void MDCommandBufferBase::retain_resource(CFTypeRef p_resource) {
	CFRetain(p_resource);
	_retained_resources.push_back(p_resource);
}

void MDCommandBufferBase::release_resources() {
	for (CFTypeRef r : _retained_resources) {
		CFRelease(r);
	}
	_retained_resources.clear();
}

void MDCommandBufferBase::render_set_viewport(VectorView<Rect2i> p_viewports) {
	RenderStateBase &state = get_render_state_base();
	state.viewports.resize(p_viewports.size());
	for (uint32_t i = 0; i < p_viewports.size(); i += 1) {
		const Rect2i &vp = p_viewports[i];
		state.viewports[i] = {
			.originX = static_cast<double>(vp.position.x),
			.originY = static_cast<double>(vp.position.y),
			.width = static_cast<double>(vp.size.width),
			.height = static_cast<double>(vp.size.height),
			.znear = 0.0,
			.zfar = 1.0,
		};
	}
	state.dirty.set_flag(RenderStateBase::DIRTY_VIEWPORT);
}

void MDCommandBufferBase::render_set_scissor(VectorView<Rect2i> p_scissors) {
	RenderStateBase &state = get_render_state_base();
	state.scissors.resize(p_scissors.size());
	for (uint32_t i = 0; i < p_scissors.size(); i += 1) {
		const Rect2i &vp = p_scissors[i];
		state.scissors[i] = {
			.x = static_cast<NS::UInteger>(vp.position.x),
			.y = static_cast<NS::UInteger>(vp.position.y),
			.width = static_cast<NS::UInteger>(vp.size.width),
			.height = static_cast<NS::UInteger>(vp.size.height),
		};
	}
	state.dirty.set_flag(RenderStateBase::DIRTY_SCISSOR);
}

void MDCommandBufferBase::render_set_blend_constants(const Color &p_constants) {
	DEV_ASSERT(type == MDCommandBufferStateType::Render);
	RenderStateBase &state = get_render_state_base();
	if (state.blend_constants != p_constants) {
		state.blend_constants = p_constants;
		state.dirty.set_flag(RenderStateBase::DIRTY_RASTER);
	}
}

void MDCommandBufferBase::_populate_vertices(simd::float4 *p_vertices, Size2i p_fb_size, VectorView<Rect2i> p_rects) {
	uint32_t idx = 0;
	for (uint32_t i = 0; i < p_rects.size(); i++) {
		const Rect2i &rect = p_rects[i];
		idx = _populate_vertices(p_vertices, idx, rect, p_fb_size);
	}
}

uint32_t MDCommandBufferBase::_populate_vertices(simd::float4 *p_vertices, uint32_t p_index, const Rect2i &p_rect, Size2i p_fb_size) {
	// Determine the positions of the four edges of the
	// clear rectangle as a fraction of the attachment size.
	float leftPos = (float)(p_rect.position.x) / (float)p_fb_size.width;
	float rightPos = (float)(p_rect.size.width) / (float)p_fb_size.width + leftPos;
	float bottomPos = (float)(p_rect.position.y) / (float)p_fb_size.height;
	float topPos = (float)(p_rect.size.height) / (float)p_fb_size.height + bottomPos;

	// Transform to clip-space coordinates, which are bounded by (-1.0 < p < 1.0) in clip-space.
	leftPos = (leftPos * 2.0f) - 1.0f;
	rightPos = (rightPos * 2.0f) - 1.0f;
	bottomPos = (bottomPos * 2.0f) - 1.0f;
	topPos = (topPos * 2.0f) - 1.0f;

	simd::float4 vtx;

	uint32_t idx = p_index;
	uint32_t endLayer = get_current_view_count();

	for (uint32_t layer = 0; layer < endLayer; layer++) {
		vtx.z = 0.0;
		vtx.w = (float)layer;

		// Top left vertex - First triangle.
		vtx.y = topPos;
		vtx.x = leftPos;
		p_vertices[idx++] = vtx;

		// Bottom left vertex.
		vtx.y = bottomPos;
		vtx.x = leftPos;
		p_vertices[idx++] = vtx;

		// Bottom right vertex.
		vtx.y = bottomPos;
		vtx.x = rightPos;
		p_vertices[idx++] = vtx;

		// Bottom right vertex - Second triangle.
		p_vertices[idx++] = vtx;

		// Top right vertex.
		vtx.y = topPos;
		vtx.x = rightPos;
		p_vertices[idx++] = vtx;

		// Top left vertex.
		vtx.y = topPos;
		vtx.x = leftPos;
		p_vertices[idx++] = vtx;
	}

	return idx;
}

void MDCommandBufferBase::_end_render_pass() {
	const MDFrameBuffer &fb_info = *get_frame_buffer();
	const MDSubpass &subpass = get_current_subpass();

	PixelFormats &pf = device_driver->get_pixel_formats();

	for (uint32_t i = 0; i < subpass.resolve_references.size(); i++) {
		uint32_t color_index = subpass.color_references[i].attachment;
		uint32_t resolve_index = subpass.resolve_references[i].attachment;
		DEV_ASSERT((color_index == RDD::AttachmentReference::UNUSED) == (resolve_index == RDD::AttachmentReference::UNUSED));
		if (color_index == RDD::AttachmentReference::UNUSED || !fb_info.has_texture(color_index)) {
			continue;
		}

		MTL::Texture *resolve_tex = fb_info.get_texture(resolve_index);

		CRASH_COND_MSG(!flags::all(pf.getCapabilities(resolve_tex->pixelFormat()), kMTLFmtCapsResolve), "not implemented: unresolvable texture types");
		// see: https://github.com/KhronosGroup/MoltenVK/blob/d20d13fe2735adb845636a81522df1b9d89c0fba/MoltenVK/MoltenVK/GPUObjects/MVKRenderPass.mm#L407
	}

	end_render_encoding();
}

void MDCommandBufferBase::_render_clear_render_area() {
	const MDRenderPass &pass = *get_render_pass();
	const MDSubpass &subpass = get_current_subpass();
	LocalVector<RDD::RenderPassClearValue> &clear_values = get_clear_values();

	uint32_t ds_index = pass.is_tile_fused ? pass.fused_depth_stencil_attachment : subpass.depth_stencil_reference.attachment;
	const MDSubpass &ds_sp = (pass.is_tile_fused && ds_index != RDD::AttachmentReference::UNUSED && pass.attachments[ds_index].getFirstUseSubpassIndex() != UINT32_MAX)
			? pass.subpasses[pass.attachments[ds_index].getFirstUseSubpassIndex()]
			: subpass;
	bool clear_depth = (ds_index != RDD::AttachmentReference::UNUSED && pass.attachments[ds_index].shouldClear(ds_sp, false));
	bool clear_stencil = (ds_index != RDD::AttachmentReference::UNUSED && pass.attachments[ds_index].shouldClear(ds_sp, true));

	uint32_t color_count = pass.is_tile_fused ? pass.attachments.size() : subpass.color_references.size();
	uint32_t clears_size = color_count + (clear_depth || clear_stencil ? 1 : 0);
	if (clears_size == 0) {
		return;
	}

	RDD::AttachmentClear *clears = ALLOCA_ARRAY(RDD::AttachmentClear, clears_size);
	uint32_t clears_count = 0;

	if (pass.is_tile_fused) {
		for (uint32_t idx = 0; idx < pass.attachments.size(); idx++) {
			const MDAttachment &att = pass.attachments[idx];
			if (att.getFirstUseSubpassIndex() == UINT32_MAX || !(att.type & MDAttachmentType::Color) || att.metal_color_slot == UINT32_MAX || att.metal_color_slot_aliased) {
				continue;
			}
			const MDSubpass &first_sp = pass.subpasses[att.getFirstUseSubpassIndex()];
			if (att.shouldClear(first_sp, false)) {
				clears[clears_count++] = { .aspect = RDD::TEXTURE_ASPECT_COLOR_BIT, .color_attachment = idx, .value = clear_values[idx] };
			}
		}
	} else {
		for (uint32_t i = 0; i < color_count; i++) {
			uint32_t idx = subpass.color_references[i].attachment;
			if (idx != RDD::AttachmentReference::UNUSED && pass.attachments[idx].shouldClear(subpass, false)) {
				clears[clears_count++] = { .aspect = RDD::TEXTURE_ASPECT_COLOR_BIT, .color_attachment = idx, .value = clear_values[idx] };
			}
		}
	}

	if (clear_depth || clear_stencil) {
		const MDAttachment &attachment = pass.attachments[ds_index];
		BitField<RDD::TextureAspectBits> bits = {};
		if (clear_depth && attachment.type & MDAttachmentType::Depth) {
			bits.set_flag(RDD::TEXTURE_ASPECT_DEPTH_BIT);
		}
		if (clear_stencil && attachment.type & MDAttachmentType::Stencil) {
			bits.set_flag(RDD::TEXTURE_ASPECT_STENCIL_BIT);
		}

		clears[clears_count++] = { .aspect = bits, .color_attachment = ds_index, .value = clear_values[ds_index] };
	}

	if (clears_count == 0) {
		return;
	}

	render_clear_attachments(VectorView(clears, clears_count), { get_render_area() });
}

void MDCommandBufferBase::encode_push_constant_data(RDD::ShaderID p_shader, VectorView<uint32_t> p_data) {
	switch (type) {
		case MDCommandBufferStateType::Render:
		case MDCommandBufferStateType::Compute: {
			MDShader *shader = (MDShader *)(p_shader.id);
			push_constant_binding = shader->push_constants.stage_binding;
			if (!push_constant_binding.is_valid()) {
				return;
			}
			const void *ptr = p_data.ptr();
			uint32_t data_len = p_data.size() * sizeof(uint32_t);
			// Round buffer length up to 16 bytes. SPIRV-Cross's MSL backend pads the
			// generated push struct to its strictest member alignment (typically vec4 → 16),
			// so Metal validates the bound buffer length against sizeof(struct), not the
			// caller's unpadded data size. The trailing bytes are never read by the shader.
			push_constant_data_len = (data_len + 15u) & ~15u;
			DEV_ASSERT(push_constant_data_len <= sizeof(push_constant_data));
			memcpy(push_constant_data, ptr, data_len);
			if (push_constant_data_len > 0) {
				mark_push_constants_dirty();
			}
		} break;
		case MDCommandBufferStateType::InlineRender:
		case MDCommandBufferStateType::Blit:
		case MDCommandBufferStateType::None:
			return;
	}
}

#pragma mark - Metal Library

static const char *SHADER_STAGE_NAMES[] = {
	"vert", // RDC::SHADER_STAGE_VERTEX
	"frag", // RDC::SHADER_STAGE_FRAGMENT
	"tess_ctrl", // RDC::SHADER_STAGE_TESSELATION_CONTROL
	"tess_eval", // RDC::SHADER_STAGE_TESSELATION_EVALUATION
	"comp", // RDC::SHADER_STAGE_COMPUTE
};

void ShaderCacheEntry::notify_free() {
	owner.shader_cache_free_entry(this);
}

#pragma mark - MDLibrary

MDLibrary::MDLibrary(ShaderCacheEntry *p_entry) :
		_entry(p_entry) {
}

MDLibrary::~MDLibrary() {
	if (_entry != nullptr) {
		_entry->notify_free();
	}
}

void MDLibrary::set_label(NS::String *p_label) {
}

const SHA256Digest *MDLibrary::get_cache_key() const {
	return _entry ? &_entry->key : nullptr;
}

const char *MDLibrary::get_debug_name() const {
	return (_entry != nullptr && _entry->name.length() > 0) ? _entry->name.get_data() : "<unnamed>";
}

RDC::ShaderStage MDLibrary::get_debug_stage() const {
	return _entry != nullptr ? _entry->stage : RDC::SHADER_STAGE_MAX;
}

NS::SharedPtr<MTL::Library> MDLibrary::acquire_library() {
	MTL::Library *lib = get_library();
	return lib ? NS::RetainPtr(lib) : NS::SharedPtr<MTL::Library>();
}

#pragma mark - MDLazyLibrary

/// Loads the MTLLibrary when the library is first accessed.
#ifdef TESTS_ENABLED
uint64_t MDLibrary::audit_creation_seq() const {
	return _entry->creation_seq.load();
}

Dictionary observe_shader_compile_options(MTL::CompileOptions *p_options) {
	Dictionary actual;
	actual["language_version"] = uint64_t(p_options->languageVersion());
	actual["preserve_invariance"] = p_options->preserveInvariance();
	actual["logging"] = Variant();
	if (__builtin_available(macOS 15.0, iOS 18.0, tvOS 18.0, visionOS 2.0, *)) {
		actual["logging"] = p_options->enableLogging();
	}
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000 || __IPHONE_OS_VERSION_MAX_ALLOWED >= 180000 || __TV_OS_VERSION_MAX_ALLOWED >= 180000 || defined(VISIONOS_ENABLED)
	if (__builtin_available(macOS 15.0, iOS 18.0, tvOS 18.0, visionOS 2.0, *)) {
		actual["api"] = "mathMode";
		actual["math_mode"] = int(p_options->mathMode());
		actual["math_floating_point_functions"] = int(p_options->mathFloatingPointFunctions());
	} else
#endif
	{
		actual["api"] = "fastMathEnabled";
		actual["fast_math_enabled"] = p_options->fastMathEnabled();
	}
	return actual;
}

static void audit_runtime_compile(ShaderCacheEntry *p_entry, MTL::CompileOptions *p_options) {
	Dictionary record = p_entry->audit_context.duplicate();
	record["phase"] = "runtime_compile";
	record["actual_options"] = observe_shader_compile_options(p_options);
	p_entry->creation_seq = ShaderCompileAudit::emit(record);
}
#endif

NS::SharedPtr<MTL::CompileOptions> make_shader_compile_options(uint32_t p_msl_version, bool p_logging, bool p_invariance, bool p_disable_fast_math) {
	NS::SharedPtr<MTL::CompileOptions> options = NS::TransferPtr(MTL::CompileOptions::alloc()->init());
	options->setLanguageVersion(MTL::LanguageVersion(((p_msl_version / 10000) << 16) | ((p_msl_version / 100) % 100)));
	options->setPreserveInvariance(p_invariance);
	if (__builtin_available(macOS 15.0, iOS 18.0, tvOS 18.0, visionOS 2.0, *)) {
		options->setEnableLogging(p_logging);
	}
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000 || __IPHONE_OS_VERSION_MAX_ALLOWED >= 180000 || __TV_OS_VERSION_MAX_ALLOWED >= 180000 || defined(VISIONOS_ENABLED)
	if (__builtin_available(macOS 15.0, iOS 18.0, tvOS 18.0, visionOS 2.0, *)) {
		options->setMathMode(p_disable_fast_math ? MTL::MathModeSafe : MTL::MathModeFast);
		if (p_disable_fast_math) {
			options->setMathFloatingPointFunctions(MTL::MathFloatingPointFunctionsPrecise);
		}
	} else
#endif
	{
		options->setFastMathEnabled(!p_disable_fast_math);
	}
	return options;
}

static std::atomic<uint64_t> total_lazy_libraries_loaded{ 0 };

uint64_t MDLibrary::get_total_lazy_libraries_loaded() {
	return total_lazy_libraries_loaded.load(std::memory_order_relaxed);
}

class MDLazyLibrary final : public MDLibrary {
	NS::SharedPtr<MTL::Library> _library;
	NS::SharedPtr<NS::Error> _error;
	mutable std::shared_mutex _mu;
	bool _loaded = false;
	std::atomic<bool> _loaded_atomic{ false };
	std::atomic<bool> _has_library_atomic{ false };
#ifdef TESTS_ENABLED
	bool _audited_compile = false;
#endif
	MTL::Device *_device = nullptr;
	NS::SharedPtr<MTL::CompileOptions> _options;
	Vector<uint8_t> _compressed_source;
	uint32_t _decompressed_size = 0;
	uint32_t _source_size = 0;
	uint32_t _compression_flags = 0;
	std::atomic<uint32_t> _last_used_frame{ 0 };
	std::atomic<uint32_t> _load_count{ 0 };
	std::atomic<bool> _async_started{ false };
	std::atomic<bool> _async_in_flight{ false };
	std::atomic<bool> _async_cancelled{ false };
	AirCacheSpec _air_cache_spec;
	std::atomic<bool> _air_cache_hit{ false };
	std::atomic<bool> _air_compile_claimed{ false };

	void _store_uncompressed_bytes(const uint8_t *p_bytes, uint32_t p_size);
	void _load_locked();

public:
	MDLazyLibrary(ShaderCacheEntry *p_entry,
			MTL::Device *p_device,
			NS::String *p_source,
			MTL::CompileOptions *p_options);

	MDLazyLibrary(ShaderCacheEntry *p_entry,
			MTL::Device *p_device,
			const Vector<uint8_t> &p_compressed_bytes,
			uint32_t p_decompressed_size,
			uint32_t p_source_size,
			uint32_t p_compression_flags,
			MTL::CompileOptions *p_options);

	bool retire_ready_nonblocking() const override { return !_async_in_flight.load(std::memory_order_acquire); }
	void start_async_compile(dispatch_group_t p_group = nullptr) override;
	void set_air_cache_spec(const AirCacheSpec &p_spec) override {
		std::unique_lock<std::shared_mutex> lock(_mu);
		_air_cache_spec = p_spec;
	}
	const AirCacheSpec *get_air_cache_spec() const override {
		return _air_cache_spec.path.is_empty() ? nullptr : &_air_cache_spec;
	}
	bool was_loaded_from_air_cache() const override {
		return _air_cache_hit.load(std::memory_order_acquire);
	}
	bool try_claim_air_compile() override {
		return !_air_compile_claimed.exchange(true, std::memory_order_acq_rel);
	}
	bool copy_decompressed_source(Vector<uint8_t> &r_out) const override;
	MTL::Library *get_library() override;
	NS::SharedPtr<MTL::Library> acquire_library() override;
	bool release_loaded_library() override;
	bool is_library_loaded() const override;
	bool is_library_loading_or_loaded() const override { return _async_started.load(std::memory_order_acquire) || is_library_loaded(); }
	uint32_t get_stored_source_bytes() const override;
	bool is_lazy_library() const override { return true; }
	void mark_used_frame(uint32_t p_frame) override { _last_used_frame.store(p_frame, std::memory_order_relaxed); }
	uint32_t get_last_used_frame() const override { return _last_used_frame.load(std::memory_order_relaxed); }
	uint32_t get_load_count() const override { return _load_count.load(std::memory_order_relaxed); }
	NS::Error *get_error() override;
};

void MDLazyLibrary::_store_uncompressed_bytes(const uint8_t *p_bytes, uint32_t p_size) {
	_decompressed_size = p_size;
	_source_size = p_size;
	_compression_flags = 0;
	_compressed_source.clear();
	if (p_bytes == nullptr || p_size == 0) {
		return;
	}
	if (p_size >= 512u) {
		const int64_t max_dst = Compression::get_max_compressed_buffer_size(p_size, Compression::MODE_ZSTD);
		if (max_dst > 0) {
			Vector<uint8_t> tmp;
			tmp.resize(max_dst);
			const int64_t comp_size = Compression::compress(tmp.ptrw(), p_bytes, p_size, Compression::MODE_ZSTD);
			if (comp_size > 0 && uint64_t(comp_size) < uint64_t(p_size)) {
				tmp.resize(comp_size);
				_compressed_source = std::move(tmp);
				_compression_flags = RenderingShaderContainer::COMPRESSION_FLAG_ZSTD;
				return;
			}
		}
	}
	_compressed_source.resize(p_size);
	memcpy(_compressed_source.ptrw(), p_bytes, p_size);
}

MDLazyLibrary::MDLazyLibrary(ShaderCacheEntry *p_entry,
		MTL::Device *p_device,
		NS::String *p_source,
		MTL::CompileOptions *p_options) :
		MDLibrary(p_entry),
		_device(p_device),
		_options(NS::RetainPtr(p_options)) {
	if (p_source != nullptr) {
		const char *utf8 = p_source->utf8String();
		if (utf8 != nullptr) {
			const size_t len = strlen(utf8);
			if (len <= UINT32_MAX) {
				_store_uncompressed_bytes(reinterpret_cast<const uint8_t *>(utf8), uint32_t(len));
			}
		}
	}
}

MDLazyLibrary::MDLazyLibrary(ShaderCacheEntry *p_entry,
		MTL::Device *p_device,
		const Vector<uint8_t> &p_compressed_bytes,
		uint32_t p_decompressed_size,
		uint32_t p_source_size,
		uint32_t p_compression_flags,
		MTL::CompileOptions *p_options) :
		MDLibrary(p_entry),
		_device(p_device),
		_options(NS::RetainPtr(p_options)) {
	if ((p_compression_flags & RenderingShaderContainer::COMPRESSION_FLAG_ZSTD) != 0) {
		_compressed_source = p_compressed_bytes;
		_decompressed_size = p_decompressed_size;
		_source_size = p_source_size;
		_compression_flags = p_compression_flags;
	} else if (p_source_size <= uint32_t(p_compressed_bytes.size())) {
		_store_uncompressed_bytes(p_compressed_bytes.ptr(), p_source_size);
	}
}

void MDLazyLibrary::_load_locked() {
	if (_loaded) {
		return;
	}
	if (_device == nullptr || _source_size == 0 || _compressed_source.is_empty()) {
		_loaded = true;
		_loaded_atomic.store(true, std::memory_order_release);
		_has_library_atomic.store(false, std::memory_order_release);
		return;
	}

	NS::SharedPtr<NS::AutoreleasePool> pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
#if TARGET_OS_OSX
	if (!_air_cache_spec.path.is_empty() && FileAccess::exists(_air_cache_spec.path)) {
		Ref<FileAccess> air_file = FileAccess::open(_air_cache_spec.path, FileAccess::READ);
		if (air_file.is_valid()) {
			const uint64_t air_len = air_file->get_length();
			if (air_len > 0 && air_len <= 64ull * 1024ull * 1024ull) {
				Vector<uint8_t> air_bytes = air_file->get_buffer(air_len);
				if (uint64_t(air_bytes.size()) == air_len) {
					dispatch_data_t binary = dispatch_data_create(air_bytes.ptr(), air_bytes.size(), dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
					NS::Error *bin_err = nullptr;
					_library = NS::TransferPtr(_device->newLibrary(binary, &bin_err));
					dispatch_release(binary);
					if (_library && bin_err == nullptr) {
						_error.reset();
						_air_cache_hit.store(true, std::memory_order_release);
						_load_count.fetch_add(1, std::memory_order_relaxed);
						total_lazy_libraries_loaded.fetch_add(1, std::memory_order_relaxed);
						_loaded = true;
						_has_library_atomic.store(true, std::memory_order_release);
						_loaded_atomic.store(true, std::memory_order_release);
						return;
					}
					_library.reset();
				}
			}
			// Remove corrupt or incompatible cached metallib and fall back to MSL compile.
			DirAccess::remove_absolute(_air_cache_spec.path);
		}
	}
#endif
	LocalVector<uint8_t> decompressed_scratch;
	const uint8_t *source_ptr = nullptr;
	if ((_compression_flags & RenderingShaderContainer::COMPRESSION_FLAG_ZSTD) != 0) {
		if (_decompressed_size == 0 || _source_size > _decompressed_size) {
			_loaded = true;
			_loaded_atomic.store(true, std::memory_order_release);
			_has_library_atomic.store(false, std::memory_order_release);
			return;
		}
		decompressed_scratch.resize(_decompressed_size);
		const int64_t written = Compression::decompress(decompressed_scratch.ptr(), _decompressed_size, _compressed_source.ptr(), _compressed_source.size(), Compression::MODE_ZSTD);
		if (written != int64_t(_decompressed_size)) {
			ERR_PRINT("MDLazyLibrary: failed to decompress zstd Metal shader source.");
			_loaded = true;
			_loaded_atomic.store(true, std::memory_order_release);
			_has_library_atomic.store(false, std::memory_order_release);
			return;
		}
		source_ptr = decompressed_scratch.ptr();
	} else {
		if (_source_size > uint32_t(_compressed_source.size())) {
			_loaded = true;
			_loaded_atomic.store(true, std::memory_order_release);
			_has_library_atomic.store(false, std::memory_order_release);
			return;
		}
		source_ptr = _compressed_source.ptr();
	}

	NS::SharedPtr<NS::String> source_str = NS::TransferPtr(NS::String::alloc()->init((void *)source_ptr, _source_size, NS::UTF8StringEncoding));
	// Release decompressed scratch buffer before invoking Metal compiler to keep peak RAM minimal.
	decompressed_scratch.reset();

	os_signpost_id_t compile_id = (os_signpost_id_t)(uintptr_t)this;
	if (_entry != nullptr) {
		os_signpost_interval_begin(LOG_INTERVALS, compile_id, "shader_compile",
				"shader_name=%{public}s stage=%{public}s hash=%X",
				_entry->name.get_data(), SHADER_STAGE_NAMES[_entry->stage], _entry->key.short_sha());
	}
	NS::Error *error = nullptr;
#ifdef TESTS_ENABLED
	if (_entry != nullptr && !_audited_compile) {
		audit_runtime_compile(_entry, _options.get());
		_audited_compile = true;
	}
#endif
	_library = NS::TransferPtr(_device->newLibrary(source_str.get(), _options.get(), &error));
	if (_entry != nullptr) {
		os_signpost_interval_end(LOG_INTERVALS, compile_id, "shader_compile");
	}
	_error = error ? NS::RetainPtr(error) : NS::SharedPtr<NS::Error>();
	if (_library) {
		_load_count.fetch_add(1, std::memory_order_relaxed);
		total_lazy_libraries_loaded.fetch_add(1, std::memory_order_relaxed);
	} else {
		const char *shader_name = get_debug_name();
		const RDC::ShaderStage stage = get_debug_stage();
		const char *stage_name = (static_cast<uint32_t>(stage) < std::size(SHADER_STAGE_NAMES)) ? SHADER_STAGE_NAMES[stage] : "unknown";
		const uint32_t short_hash = _entry != nullptr ? _entry->key.short_sha() : 0u;
		const char *err_desc = (error != nullptr && error->localizedDescription() != nullptr && error->localizedDescription()->utf8String() != nullptr)
				? error->localizedDescription()->utf8String()
				: "unknown Metal library compile error";
		ERR_PRINT(vformat("Error compiling lazy Metal shader '%s' (stage=%s hash=%08X): %s",
				String::utf8(shader_name), String::utf8(stage_name), short_hash, String::utf8(err_desc)));
	}
	_loaded = true;
	_has_library_atomic.store(_library.get() != nullptr, std::memory_order_release);
	_loaded_atomic.store(true, std::memory_order_release);
}

namespace {
struct AsyncLazyCompileTask {
	std::shared_ptr<MDLibrary> keep_alive;
	MDLazyLibrary *lazy = nullptr;
	dispatch_group_t group = nullptr;
};
} // namespace

void MDLazyLibrary::start_async_compile(dispatch_group_t p_group) {
	if (_loaded_atomic.load(std::memory_order_acquire)) {
		return;
	}
	if (_async_started.exchange(true, std::memory_order_acq_rel)) {
		return;
	}
	{
		std::shared_lock<std::shared_mutex> lock(_mu);
		if (_loaded || _device == nullptr || _source_size == 0 || _compressed_source.is_empty()) {
			return;
		}
	}
	_async_cancelled.store(false, std::memory_order_release);
	auto *task = new AsyncLazyCompileTask{ shared_from_this(), this, p_group };
	_async_in_flight.store(true, std::memory_order_release);
	if (p_group != nullptr) {
		dispatch_group_enter(p_group);
	}
	dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
	dispatch_async_f(q, task, [](void *p_ctx) {
		static dispatch_semaphore_t async_compile_sem = dispatch_semaphore_create(2);
		AsyncLazyCompileTask *t = static_cast<AsyncLazyCompileTask *>(p_ctx);
		dispatch_semaphore_wait(async_compile_sem, DISPATCH_TIME_FOREVER);
		{
			std::unique_lock<std::shared_mutex> lock(t->lazy->_mu);
			if (t->lazy->_async_cancelled.exchange(false, std::memory_order_acq_rel)) {
				if (!t->lazy->_loaded) {
					t->lazy->_async_started.store(false, std::memory_order_release);
				}
			} else {
				t->lazy->_load_locked();
			}
		}
		dispatch_semaphore_signal(async_compile_sem);
		t->lazy->_async_in_flight.store(false, std::memory_order_release);
		dispatch_group_t grp = t->group;
		delete t;
		if (grp != nullptr) {
			dispatch_group_leave(grp);
		}
	});
}

NS::SharedPtr<MTL::Library> MDLazyLibrary::acquire_library() {
	{
		std::shared_lock<std::shared_mutex> lock(_mu);
		if (_loaded) {
			return _library ? NS::RetainPtr(_library.get()) : NS::SharedPtr<MTL::Library>();
		}
	}
	std::unique_lock<std::shared_mutex> lock(_mu);
	_async_cancelled.store(false, std::memory_order_release);
	_load_locked();
	return _library ? NS::RetainPtr(_library.get()) : NS::SharedPtr<MTL::Library>();
}

bool MDLazyLibrary::release_loaded_library() {
	NS::SharedPtr<MTL::Library> dropped;
	{
		// Never block the render/main thread on an in-flight async/worker Metal compile;
		// opportunistic eviction simply skips busy libraries and retries on the next sweep.
		std::unique_lock<std::shared_mutex> lock(_mu, std::try_to_lock);
		if (!lock.owns_lock()) {
			return false;
		}
		if (!_library) {
			if (_async_in_flight.load(std::memory_order_acquire)) {
				_async_cancelled.store(true, std::memory_order_release);
			}
			return false;
		}
		if (_compressed_source.is_empty() || _device == nullptr || !_options) {
			return false;
		}
		dropped = std::move(_library);
		_loaded = false;
		_loaded_atomic.store(false, std::memory_order_release);
		_has_library_atomic.store(false, std::memory_order_release);
		_async_started.store(false, std::memory_order_release);
		_async_cancelled.store(false, std::memory_order_release);
	}
	NS::SharedPtr<NS::AutoreleasePool> pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
	dropped.reset();
	return true;
}

bool MDLazyLibrary::is_library_loaded() const {
	return _has_library_atomic.load(std::memory_order_acquire);
}

uint32_t MDLazyLibrary::get_stored_source_bytes() const {
	std::shared_lock<std::shared_mutex> lock(_mu);
	return uint32_t(_compressed_source.size());
}

bool MDLazyLibrary::copy_decompressed_source(Vector<uint8_t> &r_out) const {
	std::shared_lock<std::shared_mutex> lock(_mu);
	if (_source_size == 0 || _compressed_source.is_empty()) {
		return false;
	}
	if ((_compression_flags & RenderingShaderContainer::COMPRESSION_FLAG_ZSTD) != 0) {
		if (_decompressed_size == 0 || _source_size > _decompressed_size) {
			return false;
		}
		Vector<uint8_t> scratch;
		scratch.resize(_decompressed_size);
		const int64_t written = Compression::decompress(scratch.ptrw(), _decompressed_size, _compressed_source.ptr(), _compressed_source.size(), Compression::MODE_ZSTD);
		if (written != int64_t(_decompressed_size)) {
			return false;
		}
		if (_source_size < _decompressed_size) {
			scratch.resize(_source_size);
		}
		r_out = std::move(scratch);
		return true;
	}
	if (_source_size > uint32_t(_compressed_source.size())) {
		return false;
	}
	r_out.resize(_source_size);
	memcpy(r_out.ptrw(), _compressed_source.ptr(), _source_size);
	return true;
}

MTL::Library *MDLazyLibrary::get_library() {
	{
		std::shared_lock<std::shared_mutex> lock(_mu);
		if (_loaded) {
			return _library.get();
		}
	}
	std::unique_lock<std::shared_mutex> lock(_mu);
	_async_cancelled.store(false, std::memory_order_release);
	_load_locked();
	return _library.get();
}

NS::Error *MDLazyLibrary::get_error() {
	{
		std::shared_lock<std::shared_mutex> lock(_mu);
		if (_loaded) {
			return _error.get();
		}
	}
	std::unique_lock<std::shared_mutex> lock(_mu);
	_load_locked();
	return _error.get();
}

#pragma mark - MDImmediateLibrary

/// Loads the MTLLibrary immediately on initialization, using Metal's async compilation API.
class MDImmediateLibrary final : public MDLibrary {
	NS::SharedPtr<MTL::Library> _library;
	NS::SharedPtr<NS::Error> _error;
	mutable std::mutex _cv_mutex;
	std::condition_variable _cv;
	bool _complete = false;

	void _check_and_wait() {
		std::unique_lock<std::mutex> lock(_cv_mutex);
		_cv.wait(lock, [this] { return _complete; });
	}

public:
	MDImmediateLibrary(ShaderCacheEntry *p_entry,
			MTL::Device *p_device,
			NS::String *p_source,
			MTL::CompileOptions *p_options);
	~MDImmediateLibrary() override;
	bool retire_ready_nonblocking() const override {
		std::unique_lock<std::mutex> lock(_cv_mutex, std::try_to_lock);
		return lock.owns_lock() && _complete;
	}

	MTL::Library *get_library() override;
	NS::Error *get_error() override;
};

MDImmediateLibrary::MDImmediateLibrary(ShaderCacheEntry *p_entry,
		MTL::Device *p_device,
		NS::String *p_source,
		MTL::CompileOptions *p_options) :
		MDLibrary(p_entry) {
	NS::SharedPtr<NS::AutoreleasePool> pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
	os_signpost_id_t compile_id = (os_signpost_id_t)(uintptr_t)this;
	os_signpost_interval_begin(LOG_INTERVALS, compile_id, "shader_compile",
			"shader_name=%{public}s stage=%{public}s hash=%X",
			p_entry->name.get_data(), SHADER_STAGE_NAMES[p_entry->stage], p_entry->key.short_sha());

	// Use Metal's async compilation API with std::function callback.
#ifdef TESTS_ENABLED
	audit_runtime_compile(p_entry, p_options);
#endif
	// Retain source only for the lifetime of the async compilation callback.
	NS::SharedPtr<NS::String> source_ref = NS::RetainPtr(p_source);
	p_device->newLibrary(source_ref.get(), p_options, [this, compile_id, p_entry, source_ref](MTL::Library *library, NS::Error *error) {
		NS::SharedPtr<NS::AutoreleasePool> cb_pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
		os_signpost_interval_end(LOG_INTERVALS, compile_id, "shader_compile");
		if (library) {
			_library = NS::RetainPtr(library);
		}
		_error = error ? NS::RetainPtr(error) : NS::SharedPtr<NS::Error>();
		if (error) {
			ERR_PRINT(vformat(U"Error compiling shader %s: %s", p_entry->name.get_data(), error->localizedDescription()->utf8String()));
		}

		std::lock_guard<std::mutex> lock(_cv_mutex);
		_complete = true;
		_cv.notify_all();
	});
}

MDImmediateLibrary::~MDImmediateLibrary() {
	// Wait for the async compilation callback to complete before destroying to avoid segfault.
	_check_and_wait();
}

MTL::Library *MDImmediateLibrary::get_library() {
	_check_and_wait();
	return _library.get();
}

NS::Error *MDImmediateLibrary::get_error() {
	_check_and_wait();
	return _error.get();
}

#pragma mark - MDBinaryLibrary

/// Loads the MTLLibrary from pre-compiled binary data.
class MDBinaryLibrary final : public MDLibrary {
	NS::SharedPtr<MTL::Library> _library;
	NS::SharedPtr<NS::Error> _error;

public:
	MDBinaryLibrary(ShaderCacheEntry *p_entry,
			MTL::Device *p_device,
			dispatch_data_t p_data);

	MTL::Library *get_library() override;
	NS::Error *get_error() override;
};

MDBinaryLibrary::MDBinaryLibrary(ShaderCacheEntry *p_entry,
		MTL::Device *p_device,
		dispatch_data_t p_data) :
		MDLibrary(p_entry) {
	NS::SharedPtr<NS::AutoreleasePool> pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
	NS::Error *error = nullptr;
	_library = NS::TransferPtr(p_device->newLibrary(p_data, &error));
	if (error != nullptr) {
		_error = NS::RetainPtr(error);
		ERR_PRINT(vformat("Unable to load shader library: %s", error->localizedDescription()->utf8String()));
	}
}

MTL::Library *MDBinaryLibrary::get_library() {
	return _library.get();
}

NS::Error *MDBinaryLibrary::get_error() {
	return _error.get();
}

#pragma mark - MDLibrary Factory Methods

std::shared_ptr<MDLibrary> MDLibrary::create(ShaderCacheEntry *p_entry,
		MTL::Device *p_device,
		NS::String *p_source,
		MTL::CompileOptions *p_options,
		ShaderLoadStrategy p_strategy) {
	std::shared_ptr<MDLibrary> lib;
	switch (p_strategy) {
		case ShaderLoadStrategy::IMMEDIATE:
			[[fallthrough]];
		default:
			lib = std::make_shared<MDImmediateLibrary>(p_entry, p_device, p_source, p_options);
			break;
		case ShaderLoadStrategy::LAZY:
			lib = std::make_shared<MDLazyLibrary>(p_entry, p_device, p_source, p_options);
			break;
	}
	if (p_entry != nullptr) {
		p_entry->library = lib;
	}
	return lib;
}

std::shared_ptr<MDLibrary> MDLibrary::create_lazy_compressed(ShaderCacheEntry *p_entry,
		MTL::Device *p_device,
		const Vector<uint8_t> &p_compressed_bytes,
		uint32_t p_decompressed_size,
		uint32_t p_source_size,
		uint32_t p_compression_flags,
		MTL::CompileOptions *p_options) {
	std::shared_ptr<MDLibrary> lib = std::make_shared<MDLazyLibrary>(p_entry, p_device, p_compressed_bytes, p_decompressed_size, p_source_size, p_compression_flags, p_options);
	if (p_entry != nullptr) {
		p_entry->library = lib;
	}
	return lib;
}

std::shared_ptr<MDLibrary> MDLibrary::create(ShaderCacheEntry *p_entry,
		MTL::Device *p_device,
		dispatch_data_t p_data) {
	std::shared_ptr<MDLibrary> lib = std::make_shared<MDBinaryLibrary>(p_entry, p_device, p_data);
	p_entry->library = lib;
	return lib;
}
