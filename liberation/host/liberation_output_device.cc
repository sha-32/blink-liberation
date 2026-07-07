// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/liberation_output_device.h"

#include <utility>

#include "liberation/host/surface.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkSurface.h"

namespace liberation {

LiberationOutputDevice::LiberationOutputDevice() = default;
LiberationOutputDevice::~LiberationOutputDevice() = default;

void LiberationOutputDevice::SetBlinkSurface(BlinkSurface* surface) {
  blink_surface_ = surface;
}

void LiberationOutputDevice::OnSwapBuffers(
    SwapBuffersCallback swap_ack_callback,
    gfx::FrameData data) {
  if (blink_surface_ && surface_) {
    SkBitmap bitmap;
    if (bitmap.tryAllocPixels(surface_->imageInfo()) &&
        surface_->readPixels(bitmap, 0, 0)) {
      blink_surface_->PresentFrame(bitmap);
    }
    // tryAllocPixels can fail under memory pressure, and readPixels
    // can fail if the surface backend doesn't expose CPU memory.
    // Either way the frame is silently dropped — losing one frame is
    // strictly better than crashing the compositor.
  }
  // Forward to the base impl, which posts the swap ack back to the
  // compositor (signaling that this frame is "on screen" and the
  // next BeginFrame may proceed). Skipping this would stall the
  // pipeline.
  SoftwareOutputDevice::OnSwapBuffers(std::move(swap_ack_callback), data);
}

}  // namespace liberation
