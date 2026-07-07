// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_LIBERATION_OUTPUT_DEVICE_H_
#define LIBERATION_HOST_LIBERATION_OUTPUT_DEVICE_H_

#include "base/memory/raw_ptr.h"
#include "components/viz/service/display/software_output_device.h"

namespace liberation {

class BlinkSurface;

// Bridges viz's software compositor output to a BlinkSurface. The
// viz::Display constructed by Surface (Phase 4.8c.3) owns one of
// these. The base SoftwareOutputDevice already allocates a raster
// SkSurface and hands the compositor an SkCanvas via BeginPaint;
// we override OnSwapBuffers to snapshot the rendered pixels into an
// SkBitmap and forward them to BlinkSurface::PresentFrame.
//
// Lifetime / threading:
// - Constructed on the host main thread, before the embedder
//   attaches a BlinkSurface. The blink_surface_ pointer is set
//   lazily via SetBlinkSurface() and may be null; null is the
//   "drop frames silently" state used between Detach and the next
//   Attach.
// - All methods run on the main thread (single-process, no
//   compositor thread).
//
// 4.8c.2 declares the device. 4.8c.3 wires it into the viz::Display
// inside Surface and starts producing frames.
class LiberationOutputDevice : public viz::SoftwareOutputDevice {
 public:
  LiberationOutputDevice();
  ~LiberationOutputDevice() override;

  LiberationOutputDevice(const LiberationOutputDevice&) = delete;
  LiberationOutputDevice& operator=(const LiberationOutputDevice&) = delete;

  // Set or replace the BlinkSurface that PresentFrame should target.
  // Pass nullptr to suppress further presents (e.g., during Detach).
  // The pointer is borrowed; the embedder owns the BlinkSurface and
  // must call SetBlinkSurface(nullptr) before destroying it.
  void SetBlinkSurface(BlinkSurface* surface);

  // viz::SoftwareOutputDevice.
  void OnSwapBuffers(SwapBuffersCallback swap_ack_callback,
                     gfx::FrameData data) override;

 private:
  raw_ptr<BlinkSurface> blink_surface_ = nullptr;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_LIBERATION_OUTPUT_DEVICE_H_
