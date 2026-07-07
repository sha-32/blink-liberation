// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/surface_frame_sink.h"

#include <utility>

#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "cc/trees/layer_tree_frame_sink_client.h"
#include "components/viz/common/display/renderer_settings.h"
#include "components/viz/common/frame_sinks/delay_based_time_source.h"
#include "components/viz/common/quads/compositor_frame.h"
#include "components/viz/service/display/display.h"
#include "components/viz/service/display/display_scheduler.h"
#include "components/viz/service/display/overlay_processor_stub.h"
#include "components/viz/service/display_embedder/software_output_surface.h"
#include "components/viz/service/frame_sinks/compositor_frame_sink_support.h"
#include "components/viz/service/frame_sinks/frame_sink_manager_impl.h"
#include "liberation/host/host_gpu_service.h"
#include "liberation/host/liberation_output_device.h"
#include "liberation/host/software_shared_image_interface.h"

namespace liberation {

constexpr viz::FrameSinkId SurfaceFrameSink::kFrameSinkId;

SurfaceFrameSink::SurfaceFrameSink(
    std::unique_ptr<LiberationOutputDevice> output_device)
    : cc::LayerTreeFrameSink(
          /*context_provider=*/nullptr,
          /*worker_context_provider=*/nullptr,
          base::SingleThreadTaskRunner::GetCurrentDefault(),
          base::MakeRefCounted<SoftwareSharedImageInterface>(
              HostGpuService::Get().shared_image_manager(),
              HostGpuService::Get().memory_tracker())),
      pending_output_device_(std::move(output_device)),
      output_device_(pending_output_device_.get()) {}

SurfaceFrameSink::~SurfaceFrameSink() = default;

void SurfaceFrameSink::SetBlinkSurface(BlinkSurface* surface) {
  if (output_device_) {
    output_device_->SetBlinkSurface(surface);
  }
}

bool SurfaceFrameSink::BindToClient(cc::LayerTreeFrameSinkClient* client) {
  if (!cc::LayerTreeFrameSink::BindToClient(client)) {
    return false;
  }

  scoped_refptr<base::SingleThreadTaskRunner> task_runner =
      base::SingleThreadTaskRunner::GetCurrentDefault();

  frame_sink_manager_ = std::make_unique<viz::FrameSinkManagerImpl>(
      viz::FrameSinkManagerImpl::InitParams());

  // Wrap the output device in a SoftwareOutputSurface (this is what
  // viz::Display talks to). Ownership of LiberationOutputDevice
  // moves into the SoftwareOutputSurface; we keep `output_device_`
  // as a raw back-reference for SetBlinkSurface forwarding.
  auto output_surface = std::make_unique<viz::SoftwareOutputSurface>(
      std::move(pending_output_device_));

  // Software-mode display. ~60fps default begin-frame source — Blink
  // ticks from here via the ExternalBeginFrameSource we hand to cc.
  begin_frame_source_ = std::make_unique<viz::DelayBasedBeginFrameSource>(
      std::make_unique<viz::DelayBasedTimeSource>(task_runner.get()),
      viz::BeginFrameSource::kNotRestartableId);
  begin_frame_source_->OnUpdateVSyncParameters(
      base::TimeTicks::Now(), viz::BeginFrameArgs::DefaultInterval());

  auto scheduler = std::make_unique<viz::DisplayScheduler>(
      begin_frame_source_.get(), task_runner.get(),
      output_surface->capabilities().pending_swap_params);

  static viz::DebugRendererSettings debug_settings;

  // Share the host's software GPU service so DisplayResourceProviderSoftware
  // can resolve the SharedImage backings the frame sink's SII registers (tile/
  // text content). Solid-color-only frames never reach this path, but any real
  // page does.
  display_ = std::make_unique<viz::Display>(
      HostGpuService::Get().shared_image_manager(),
      HostGpuService::Get().scheduler(), viz::RendererSettings(),
      &debug_settings, kFrameSinkId,
      /*gpu_dependency=*/nullptr, std::move(output_surface),
      std::make_unique<viz::OverlayProcessorStub>(), std::move(scheduler),
      task_runner);

  // Root-mode CompositorFrameSinkSupport — the Display reads its root
  // surface from this sink.
  support_ = std::make_unique<viz::CompositorFrameSinkSupport>(
      this, frame_sink_manager_.get(), kFrameSinkId, /*is_root=*/true);

  // Hand the begin-frame source to both ends: the Display scheduler
  // (registered on the manager so the right sink receives BFs) and
  // cc (via the ExternalBeginFrameSource we own — cc's scheduler
  // observes that one).
  frame_sink_manager_->RegisterBeginFrameSource(begin_frame_source_.get(),
                                                kFrameSinkId);
  client_->SetBeginFrameSource(&external_begin_frame_source_);

  display_->Initialize(this, frame_sink_manager_->surface_manager());
  display_->SetVisible(true);
  return true;
}

void SurfaceFrameSink::DetachFromClient() {
  // Tear down in reverse-init order. BeginFrameSource must be
  // unregistered before the manager goes away or it will DCHECK on
  // an outstanding source.
  if (begin_frame_source_) {
    frame_sink_manager_->UnregisterBeginFrameSource(begin_frame_source_.get());
  }
  if (client_) {
    client_->SetBeginFrameSource(nullptr);
  }
  support_.reset();
  display_.reset();  // also drops the SoftwareOutputSurface + device
  output_device_ = nullptr;
  begin_frame_source_.reset();
  frame_sink_manager_.reset();
  cc::LayerTreeFrameSink::DetachFromClient();
}

void SurfaceFrameSink::SetLocalSurfaceId(
    const viz::LocalSurfaceId& /*local_surface_id*/) {
  // The sink owns its LocalSurfaceId (allocated in SubmitCompositorFrame on
  // viewport changes), so any value cc passes here is ignored. This keeps the
  // sink self-contained whether or not cc supplies an id — it doesn't on the
  // headless host's CompositeForTest path (no browser-allocated visual props).
}

void SurfaceFrameSink::SubmitCompositorFrame(viz::CompositorFrame frame,
                                             bool hit_test_data_changed) {
  // Allocate/refresh our own LocalSurfaceId on the first frame and on any
  // viewport change, then push the new size + scale to the Display.
  if (!last_submitted_local_surface_id_.is_valid() ||
      frame.size_in_pixels() != last_submitted_size_ ||
      frame.device_scale_factor() != last_submitted_device_scale_factor_) {
    parent_local_surface_id_allocator_.GenerateId();
    last_submitted_local_surface_id_ =
        parent_local_surface_id_allocator_.GetCurrentLocalSurfaceId();
    display_->SetLocalSurfaceId(last_submitted_local_surface_id_,
                                frame.device_scale_factor());
    display_->Resize(frame.size_in_pixels());
    last_submitted_size_ = frame.size_in_pixels();
    last_submitted_device_scale_factor_ = frame.device_scale_factor();
  }

  support_->SubmitCompositorFrame(last_submitted_local_surface_id_,
                                  std::move(frame), std::nullopt, 0);
}

void SurfaceFrameSink::DidNotProduceFrame(const viz::BeginFrameAck& ack,
                                          cc::FrameSkippedReason reason) {
  if (support_) {
    support_->DidNotProduceFrame(ack);
  }
}

void SurfaceFrameSink::NotifyNewLocalSurfaceIdExpectedWhilePaused() {}

void SurfaceFrameSink::DidReceiveCompositorFrameAck(
    std::vector<viz::ReturnedResource> resources) {
  ReclaimResources(std::move(resources));
  if (client_) {
    client_->DidReceiveCompositorFrameAck();
  }
}

void SurfaceFrameSink::OnBeginFrame(
    const viz::BeginFrameArgs& args,
    const viz::FrameTimingDetailsMap& timing_details,
    std::vector<viz::ReturnedResource> resources) {
  if (!resources.empty()) {
    ReclaimResources(std::move(resources));
  }
  if (client_) {
    for (const auto& [token, details] : timing_details) {
      client_->DidPresentCompositorFrame(token, details);
    }
  }
  external_begin_frame_source_.OnBeginFrame(args);
}

void SurfaceFrameSink::ReclaimResources(
    std::vector<viz::ReturnedResource> resources) {
  if (client_) {
    client_->ReclaimResources(std::move(resources));
  }
}

void SurfaceFrameSink::OnBeginFramePausedChanged(bool paused) {
  external_begin_frame_source_.OnSetBeginFrameSourcePaused(paused);
}

void SurfaceFrameSink::DisplayOutputSurfaceLost() {
  if (client_) {
    client_->DidLoseLayerTreeFrameSink();
  }
}

void SurfaceFrameSink::OnNeedsBeginFrames(bool needs_begin_frames) {
  if (support_) {
    support_->SetNeedsBeginFrame(needs_begin_frames);
  }
}

}  // namespace liberation
