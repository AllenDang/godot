/**************************************************************************/
/*  resource_snapshot_native.h                                            */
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

#pragma once
#include "scene/resources/resource_snapshot_bridge.h"

AngeCaptureStatusV1 ange_resource_content_revision_v1(void *, uint64_t *);
AngeCaptureStatusV1 ange_curve_snapshot_v1(void *, const double *, uint32_t, AngeCurvePointV1 *, uint32_t, double *, uint32_t, uint32_t *, uint32_t *, double *, double *, uint64_t *);
AngeCaptureStatusV1 ange_gradient_snapshot_v1(void *, const double *, uint32_t, AngeGradientStopV1 *, uint32_t, double *, uint32_t, uint32_t *, uint32_t *, int32_t *, int32_t *, uint64_t *);
uint32_t ange_texture_snapshot_plan_v1(void *, uint32_t, AngeTextureSnapshotPlanV1 *);
uint32_t ange_texture_snapshot_v1(void *, const AngeTextureSnapshotPlanV1 *, uint8_t *, uint64_t, void *, uint64_t, AngeTextureSnapshotResultV1 *);
void register_resource_snapshot_bridge();
