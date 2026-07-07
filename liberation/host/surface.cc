// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/surface.h"

#include <utility>

#include "base/task/single_thread_task_runner.h"
#include "base/threading/simple_thread.h"
#include "cc/animation/animation_host.h"
#include "cc/metrics/begin_main_frame_metrics.h"
#include "components/viz/common/surfaces/local_surface_id.h"
#include "liberation/host/liberation_output_device.h"
#include "liberation/host/surface_frame_sink.h"
#include "ui/gfx/geometry/rect.h"

namespace liberation {

namespace {

// Settings for the host-side LayerTreeHost. Kept minimal in 4.8b — no
// scheduling, no display, layer-list mode like the upstream blink test
// embedder. 4.8c will tune raster + memory caps once a real frame sink
// is plugged in.
cc::LayerTreeSettings MakeLayerTreeSettings() {
  cc::LayerTreeSettings settings;
  // 4.8c.3 wires a real BeginFrameSource through SurfaceFrameSink, so
  // the SingleThreadProxy scheduler now has something to observe and
  // we leave settings.single_thread_proxy_scheduler at its default
  // (true).
  // Layer-list mode is what Blink runs in modern Chromium; matches the
  // testing embedder. Switching back to the layer-tree builder later
  // would force a separate code path through PaintArtifactCompositor.
  settings.use_layer_lists = true;
  return settings;
}

}  // namespace

// ------ HeadlessBlinkSurface --------------------------------------------

HeadlessBlinkSurface::HeadlessBlinkSurface(gfx::Size size,
                                           float device_scale_factor)
    : size_(size), device_scale_factor_(device_scale_factor) {}

HeadlessBlinkSurface::~HeadlessBlinkSurface() = default;

gfx::Size HeadlessBlinkSurface::SizeInPixels() const {
  return size_;
}

float HeadlessBlinkSurface::DeviceScaleFactor() const {
  return device_scale_factor_;
}

void HeadlessBlinkSurface::PresentFrame(const SkBitmap& frame) {
  // Deep copy: the input bitmap is the compositor's backbuffer and
  // will be reused for the next frame. SkBitmap::operator= shares
  // the pixelref, so we explicitly allocate + copy pixels into a
  // private buffer.
  if (last_frame_.dimensions() != frame.dimensions() ||
      last_frame_.colorType() != frame.colorType()) {
    last_frame_.allocPixels(frame.info());
  }
  if (!frame.empty()) {
    frame.readPixels(last_frame_.pixmap(), 0, 0);
  }
  ++frames_presented_;
}

// ------ Surface ---------------------------------------------------------

Surface::Surface()
    : task_graph_runner_(std::make_unique<cc::SingleThreadTaskGraphRunner>()),
      animation_host_(cc::AnimationHost::CreateMainInstance()),
      settings_(MakeLayerTreeSettings()) {
  // Raster worker thread. Default priority; cc::Scheduler bumps it on
  // demand when it has work to do.
  task_graph_runner_->Start("LiberationCompositorRaster",
                            base::SimpleThread::Options());

  cc::LayerTreeHost::InitParams params;
  params.client = this;
  params.task_graph_runner = task_graph_runner_.get();
  params.settings = &settings_;
  params.main_task_runner =
      base::SingleThreadTaskRunner::GetCurrentDefault();
  params.mutator_host = animation_host_.get();

  layer_tree_host_ =
      cc::LayerTreeHost::CreateSingleThreaded(this, std::move(params));

  // LayerTreeHost starts invisible. 4.8c flips this when a real frame
  // sink is wired; until then SetVisible(true) would CHECK on the
  // missing frame source.
}

Surface::~Surface() {
  // Tear down in dependency order: LayerTreeHost references animation
  // and task graph; release it first. Member destructors handle the
  // rest, but the TaskGraphRunner's worker thread must be joined
  // before its members go away.
  layer_tree_host_.reset();
  task_graph_runner_->Shutdown();
}

void Surface::Attach(BlinkSurface* surface) {
  attached_ = surface;
  if (surface) {
    size_in_pixels_ = surface->SizeInPixels();
    device_scale_factor_ = surface->DeviceScaleFactor();
    PushViewportToLayerTreeHost();
  }
  // Keep the LiberationOutputDevice's BlinkSurface in sync so the
  // next composited frame lands in the right backbuffer. Safe even
  // before the frame sink exists — we re-apply on first creation in
  // RequestNewLayerTreeFrameSink.
  if (active_frame_sink_) {
    active_frame_sink_->SetBlinkSurface(surface);
  }
  // Flip cc visible. Doing this here (rather than in the ctor) means
  // cc only kicks off frame-sink requests once the embedder is ready
  // for output. The first SetVisible(true) drives cc to call
  // RequestNewLayerTreeFrameSink.
  if (surface) {
    layer_tree_host_->SetVisible(true);
  }
}

void Surface::Detach() {
  // Order matters: invisible-first stops cc from producing more
  // frames; clearing the device's BlinkSurface stops any in-flight
  // frame from landing on a half-detached embedder.
  layer_tree_host_->SetVisible(false);
  if (active_frame_sink_) {
    active_frame_sink_->SetBlinkSurface(nullptr);
  }
  attached_ = nullptr;
  // size/scale retained — the next Attach refreshes them. Keeping the
  // values means callers that DidResize -> Detach -> Attach across a
  // window-swap see continuous state, instead of a momentary 0x0.
}

void Surface::DidResize(gfx::Size size_in_pixels, float device_scale_factor) {
  size_in_pixels_ = size_in_pixels;
  device_scale_factor_ = device_scale_factor;
  PushViewportToLayerTreeHost();
}

void Surface::ScheduleRedraw() {
  if (!size_in_pixels_.IsEmpty()) {
    layer_tree_host_->SetNeedsRedrawRect(gfx::Rect(size_in_pixels_));
  }
}

std::unique_ptr<cc::BeginMainFrameMetrics> Surface::GetBeginMainFrameMetrics() {
  // Returning null is the documented "no metrics for this frame"
  // signal — used by the cc UKM aggregator.
  return nullptr;
}

void Surface::RequestNewLayerTreeFrameSink() {
  // cc asks for a frame sink whenever it goes from invisible to
  // visible (and on display-output-surface loss). We build a fresh
  // SurfaceFrameSink each time — the previous one was already
  // destroyed via cc's ReleaseLayerTreeFrameSink.
  auto output_device = std::make_unique<LiberationOutputDevice>();
  output_device->SetBlinkSurface(attached_);

  auto frame_sink =
      std::make_unique<SurfaceFrameSink>(std::move(output_device));
  active_frame_sink_ = frame_sink.get();
  layer_tree_host_->SetLayerTreeFrameSink(std::move(frame_sink));
}

void Surface::PushViewportToLayerTreeHost() {
  if (size_in_pixels_.IsEmpty()) {
    return;
  }
  // cc requires a fresh LocalSurfaceId every time the viewport rect
  // changes; the allocator advances the child-sequence number on each
  // GenerateId call.
  local_surface_id_allocator_.GenerateId();
  layer_tree_host_->SetViewportRectAndScale(
      gfx::Rect(size_in_pixels_),
      device_scale_factor_,
      local_surface_id_allocator_.GetCurrentLocalSurfaceId());
}

}  // namespace liberation
