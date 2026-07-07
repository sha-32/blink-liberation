// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SURFACE_FRAME_SINK_H_
#define LIBERATION_HOST_SURFACE_FRAME_SINK_H_

#include <memory>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "cc/trees/layer_tree_frame_sink.h"
#include "components/viz/common/frame_sinks/begin_frame_source.h"
#include "components/viz/common/frame_timing_details_map.h"
#include "components/viz/common/surfaces/frame_sink_id.h"
#include "components/viz/common/surfaces/local_surface_id.h"
#include "components/viz/common/surfaces/parent_local_surface_id_allocator.h"
#include "components/viz/service/display/display_client.h"
#include "services/viz/public/mojom/compositing/compositor_frame_sink.mojom.h"

namespace viz {
class CompositorFrameSinkSupport;
class DelayBasedBeginFrameSource;
class Display;
class FrameSinkManagerImpl;
}  // namespace viz

namespace liberation {

class BlinkSurface;
class LiberationOutputDevice;

// SurfaceFrameSink is the LayerTreeFrameSink Surface hands to its
// cc::LayerTreeHost. It bundles the entire host-side compositor stack
// that would normally live in //services/viz: a FrameSinkManagerImpl,
// a viz::Display backed by SoftwareRenderer + LiberationOutputDevice,
// the begin-frame source the cc Scheduler ticks off of, and a
// CompositorFrameSinkSupport that pumps frames into the Display.
//
// Modeled on cc::TestLayerTreeFrameSink (cc/test/...) and ui::Direct-
// LayerTreeFrameSink, slimmed down for software-only single-thread
// headless mode (no GPU, no SharedImageInterface, no synchronous-
// composite path, no Mojo IPC — every "Mojo" pipe here is in-process
// and hand-bound).
//
// Lifetime:
// - Constructed by Surface::RequestNewLayerTreeFrameSink().
// - Wires itself up in BindToClient (called by cc::LayerTreeHost
//   internals shortly after SetLayerTreeFrameSink).
// - Tears down in DetachFromClient.
//
// Threading: single-threaded. All methods run on the host main thread.
class SurfaceFrameSink : public cc::LayerTreeFrameSink,
                         public viz::mojom::CompositorFrameSinkClient,
                         public viz::DisplayClient,
                         public viz::ExternalBeginFrameSourceClient {
 public:
  // Hands ownership of `output_device` to the SurfaceFrameSink. The
  // device is later wrapped in a SoftwareOutputSurface and handed to
  // the Display in BindToClient. A non-owning pointer is retained so
  // SetBlinkSurface() can forward to it.
  explicit SurfaceFrameSink(
      std::unique_ptr<LiberationOutputDevice> output_device);
  ~SurfaceFrameSink() override;

  SurfaceFrameSink(const SurfaceFrameSink&) = delete;
  SurfaceFrameSink& operator=(const SurfaceFrameSink&) = delete;

  // Forward to LiberationOutputDevice::SetBlinkSurface(). Safe to call
  // before BindToClient (the pointer is held throughout the sink's
  // lifetime, not just post-bind).
  void SetBlinkSurface(BlinkSurface* surface);

  // cc::LayerTreeFrameSink ----------------------------------------------
  bool BindToClient(cc::LayerTreeFrameSinkClient* client) override;
  void DetachFromClient() override;
  void SetLocalSurfaceId(const viz::LocalSurfaceId& local_surface_id) override;
  void SubmitCompositorFrame(viz::CompositorFrame frame,
                             bool hit_test_data_changed) override;
  void DidNotProduceFrame(const viz::BeginFrameAck& ack,
                          cc::FrameSkippedReason reason) override;
  void NotifyNewLocalSurfaceIdExpectedWhilePaused() override;

  // viz::mojom::CompositorFrameSinkClient -------------------------------
  void DidReceiveCompositorFrameAck(
      std::vector<viz::ReturnedResource> resources) override;
  void OnBeginFrame(const viz::BeginFrameArgs& args,
                    const viz::FrameTimingDetailsMap& timing_details,
                    std::vector<viz::ReturnedResource> resources) override;
  void ReclaimResources(
      std::vector<viz::ReturnedResource> resources) override;
  void OnBeginFramePausedChanged(bool paused) override;
  void OnCompositorFrameTransitionDirectiveProcessed(
      uint32_t sequence_id) override {}
  void OnSurfaceEvicted(
      const viz::LocalSurfaceId& local_surface_id) override {}

  // viz::DisplayClient --------------------------------------------------
  void DisplayOutputSurfaceLost() override;
  void DisplayWillDrawAndSwap(
      bool will_draw_and_swap,
      viz::AggregatedRenderPassList* render_passes) override {}
  void DisplayDidDrawAndSwap() override {}
  void DisplayDidReceiveCALayerParams(
      gfx::CALayerParams ca_layer_params) override {}
  void DisplayDidCompleteSwapWithSize(
      const gfx::Size& pixel_size) override {}
  void DisplayAddChildWindowToBrowser(
      gpu::SurfaceHandle child_window) override {}
  void SetWideColorEnabled(bool enabled) override {}

  // viz::ExternalBeginFrameSourceClient ---------------------------------
  void OnNeedsBeginFrames(bool needs_begin_frames) override;

 private:
  // (1, 1) — there is exactly one root frame sink in liberation. If
  // we ever support multiple BlinkViews, make this per-instance.
  static constexpr viz::FrameSinkId kFrameSinkId{1, 1};

  // Held until BindToClient hands it to the SoftwareOutputSurface.
  // After bind: nullptr (ownership lives in the Display chain), and
  // `output_device_` is the non-owning back-reference used to
  // forward SetBlinkSurface() through.
  std::unique_ptr<LiberationOutputDevice> pending_output_device_;
  raw_ptr<LiberationOutputDevice> output_device_;

  std::unique_ptr<viz::FrameSinkManagerImpl> frame_sink_manager_;
  std::unique_ptr<viz::DelayBasedBeginFrameSource> begin_frame_source_;
  viz::ExternalBeginFrameSource external_begin_frame_source_{this};
  std::unique_ptr<viz::Display> display_;
  std::unique_ptr<viz::CompositorFrameSinkSupport> support_;

  // The sink owns its LocalSurfaceId rather than relying on the caller to feed
  // one (cc only calls SetLocalSurfaceId when driven through a widget that was
  // given visual properties; the headless host path is not). Allocate a fresh
  // id on each viewport change, mirroring cc::TestLayerTreeFrameSink.
  viz::ParentLocalSurfaceIdAllocator parent_local_surface_id_allocator_;
  viz::LocalSurfaceId last_submitted_local_surface_id_;
  gfx::Size last_submitted_size_;
  float last_submitted_device_scale_factor_ = 0.0f;

  base::WeakPtrFactory<SurfaceFrameSink> weak_factory_{this};
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SURFACE_FRAME_SINK_H_
