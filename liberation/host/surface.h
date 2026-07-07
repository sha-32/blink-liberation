// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SURFACE_H_
#define LIBERATION_HOST_SURFACE_H_

#include <memory>
#include <optional>
#include <string>

#include "base/memory/raw_ptr.h"
#include "cc/raster/single_thread_task_graph_runner.h"
#include "cc/trees/layer_tree_host.h"
#include "cc/trees/layer_tree_host_delegate.h"
#include "cc/trees/layer_tree_host_single_thread_client.h"
#include "cc/trees/layer_tree_settings.h"
#include "components/viz/common/surfaces/parent_local_surface_id_allocator.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/geometry/size.h"

namespace cc {
class AnimationHost;
}  // namespace cc

namespace liberation {

class SurfaceFrameSink;

// The embedder-facing presentation target. PLAN.md declares this as an
// opaque struct in the C API:
//
//     typedef struct BlinkSurface  BlinkSurface;
//     void blink_view_attach_surface(BlinkView*, BlinkSurface*);
//
// Inside the host this is an abstract C++ interface. The real backends
// live under liberation/api/ (wayland_surface.cc, x11_surface.cc, ...);
// HeadlessBlinkSurface below is a built-in backend used by the smoke
// tests and the headless flavor of blink-shell.
//
// Lifetime: embedder owns. The embedder hands a pointer to Surface
// via Attach() and must not destroy it until after Detach() returns.
//
// Threading: every method is called on the host main thread.
class BlinkSurface {
 public:
  BlinkSurface(const BlinkSurface&) = delete;
  BlinkSurface& operator=(const BlinkSurface&) = delete;
  virtual ~BlinkSurface() = default;

  // Pixel size of the backbuffer. Embedders refresh this through
  // Surface::DidResize() when their window changes.
  virtual gfx::Size SizeInPixels() const = 0;

  // Device scale factor (1.0 normal, 2.0 HiDPI, ...). The compositor
  // (Phase 4.8b) will pick raster resolution from this.
  virtual float DeviceScaleFactor() const = 0;

  // Called by Surface once per composited frame, on the host main
  // thread, with the composited result. The bitmap is owned by the
  // compositor; backends must copy or hand off any pixels they need
  // to keep, and must not retain a reference past the call. Sized to
  // SizeInPixels() at the time of the most recent commit, which may
  // lag the BlinkSurface's reported size if a resize is in flight.
  //
  // 4.8c.1 only declares this; the compositor doesn't drive it until
  // 4.8c.2 adds the SoftwareOutputDevice and 4.8c.3 wires the frame
  // sink that flows pixels through.
  virtual void PresentFrame(const SkBitmap& frame) = 0;

 protected:
  BlinkSurface() = default;
};

// In-memory, no-display BlinkSurface. Used by surface_smoke_test
// (Phase 4.8d) and the headless flavor of blink-shell — anywhere a
// real window-system surface would be wrong (CI, snapshot tests).
// Stores the most recent presented frame as a backing SkBitmap so
// tests can read it back; counts presents for liveness checks.
class HeadlessBlinkSurface : public BlinkSurface {
 public:
  explicit HeadlessBlinkSurface(gfx::Size size,
                                float device_scale_factor = 1.0f);
  ~HeadlessBlinkSurface() override;

  HeadlessBlinkSurface(const HeadlessBlinkSurface&) = delete;
  HeadlessBlinkSurface& operator=(const HeadlessBlinkSurface&) = delete;

  // BlinkSurface.
  gfx::Size SizeInPixels() const override;
  float DeviceScaleFactor() const override;
  void PresentFrame(const SkBitmap& frame) override;

  // Inspection — for tests and the headless embedder. last_frame() is
  // a reference into this surface; valid until the next PresentFrame
  // or destruction.
  int frames_presented() const { return frames_presented_; }
  const SkBitmap& last_frame() const { return last_frame_; }

 private:
  const gfx::Size size_;
  const float device_scale_factor_;

  // Most recent frame handed to PresentFrame(), deep-copied. Empty
  // until the first present.
  SkBitmap last_frame_;
  int frames_presented_ = 0;
};

// The host-side presentation pipeline: wires Blink's compositor (//cc)
// to a BlinkSurface. Phase 4.8 lands in four sub-steps:
//
//   4.8a — skeleton: Attach/Detach + viewport state plumbing.
//   4.8b — compose cc::LayerTreeHost (single-threaded). The host now
//          owns the compositor objects (AnimationHost, TaskGraphRunner,
//          LayerTreeHost) and pushes viewport changes into them. No
//          LayerTreeFrameSink is wired up yet, so the LayerTreeHost
//          stays invisible and never produces frames.
//   4.8c.1 — Add BlinkSurface::PresentFrame + Headless backbuffer.
//   4.8c.2 — Add LiberationOutputDevice (SoftwareOutputDevice ->
//            BlinkSurface).
//   4.8c.3 — Build SurfaceFrameSink (LayerTreeFrameSink + viz::Display
//            + FrameSinkManagerImpl) and hand it to cc when requested;
//            flip SetVisible(true) on Attach.
//   4.8d   — surface_smoke_test exits 0.
//
// One Surface per BlinkView. The host owns it; the broker exposes it
// via RegisterDirect<Surface> so the future C-API entry points
// (blink_view_attach_surface, ...) resolve directly with no Mojo
// round-trip.
//
// No Mojo path. The compositor pipeline is intra-process by design —
// there is no //services/viz to talk to — so Surface is direct-call
// only. vN keeps it as-is.
//
// LayerTreeHost wiring (4.8b):
// - Surface itself implements cc::LayerTreeHostDelegate and cc::
//   LayerTreeHostSingleThreadClient. Most overrides are no-ops in 4.8b
//   because we never enter the begin-frame loop yet.
// - cc owns its own raster worker thread via SingleThreadTaskGraphRunner;
//   Surface starts it during construction and shuts it down in the
//   destructor.
// - LocalSurfaceIds are minted with a ParentLocalSurfaceIdAllocator on
//   every viewport change (Attach / DidResize). cc requires a valid
//   LocalSurfaceId before SetViewportRectAndScale will take effect.
class Surface : public cc::LayerTreeHostDelegate,
                public cc::LayerTreeHostSingleThreadClient {
 public:
  Surface();
  ~Surface() override;

  Surface(const Surface&) = delete;
  Surface& operator=(const Surface&) = delete;

  // Take a pointer to the embedder's BlinkSurface. Must outlive every
  // frame Surface presents. Calling Attach a second time replaces the
  // previous surface; the host does NOT present the next frame against
  // the old one. Reads size+scale once at attach time so callers
  // don't need an immediate DidResize.
  void Attach(BlinkSurface* surface);

  // Drop the current surface. Safe to call when nothing is attached.
  // Detach() makes no guarantees about in-flight frames in 4.8b+ —
  // the compositor may have an unsent commit when Detach runs; that
  // commit is silently dropped.
  void Detach();

  // Last surface passed to Attach(), or null. Embedder is free to
  // compare against its own pointer to detect lifecycle mismatches.
  BlinkSurface* attached() const { return attached_; }

  // Cached size/scale. The compositor reads these every frame, so
  // having them on the host saves a virtual call per redraw.
  gfx::Size size_in_pixels() const { return size_in_pixels_; }
  float device_scale_factor() const { return device_scale_factor_; }

  // Embedder reports a resize. Mints a new LocalSurfaceId and
  // forwards to cc::LayerTreeHost::SetViewportRectAndScale().
  void DidResize(gfx::Size size_in_pixels, float device_scale_factor);

  // Request a redraw. 4.8b: cc::LayerTreeHost::SetNeedsRedrawRect on
  // the current viewport. The host is invisible until 4.8c so this
  // currently has no observable effect; the call is wired regardless
  // so 4.8c only has to flip the visibility bit.
  void ScheduleRedraw();

  // Accessor for tests / 4.8c. The pointer is stable for Surface's
  // lifetime; never null after the constructor returns.
  cc::LayerTreeHost* layer_tree_host() { return layer_tree_host_.get(); }

  // cc::LayerTreeHostSingleThreadClient ---------------------------------
  void DidSubmitCompositorFrame() override {}
  void DidLoseLayerTreeFrameSink() override {}

  // cc::LayerTreeHostDelegate -------------------------------------------
  // Almost everything is a no-op in 4.8b. 4.8c will fill in the
  // RequestNewLayerTreeFrameSink hook; the rest stay empty until the
  // host begins producing real frames.
  void WillBeginMainFrame() override {}
  void BeginMainFrame(const viz::BeginFrameArgs& args) override {}
  void BeginMainFrameNotExpectedSoon() override {}
  void BeginMainFrameNotExpectedUntil(base::TimeTicks time) override {}
  void DidBeginMainFrame() override {}
  void WillUpdateLayers() override {}
  void DidUpdateLayers() override {}
  void DidObserveFirstScrollDelay(
      int source_frame_number,
      base::TimeDelta first_scroll_delay,
      base::TimeTicks first_scroll_timestamp) override {}
  void OnDeferMainFrameUpdatesChanged(bool) override {}
  void OnDeferCommitsChanged(
      bool defer_status,
      cc::PaintHoldingReason reason,
      std::optional<cc::PaintHoldingCommitTrigger> trigger) override {}
  void OnCommitRequested() override {}
  void UpdateLayerTreeHost() override {}
  void ApplyViewportChanges(const cc::ApplyViewportChangesArgs& args) override {
  }
  void UpdateCompositorScrollState(
      const cc::CompositorCommitData& commit_data) override {}
  void RequestNewLayerTreeFrameSink() override;
  void DidInitializeLayerTreeFrameSink() override {}
  void DidFailToInitializeLayerTreeFrameSink() override {}
  void WillCommit(const cc::CommitState&) override {}
  void DidCommit(int source_frame_number,
                 base::TimeTicks commit_start_time,
                 base::TimeTicks commit_finish_time) override {}
  void DidCommitAndDrawFrame(int source_frame_number) override {}
  void DidCompletePageScaleAnimation(int source_frame_number) override {}
  void DidPresentCompositorFrame(
      uint32_t frame_token,
      const viz::FrameTimingDetails& frame_timing_details) override {}
  void RecordStartOfFrameMetrics() override {}
  void RecordEndOfFrameMetrics(
      base::TimeTicks frame_begin_time,
      cc::ActiveFrameSequenceTrackers trackers) override {}
  std::unique_ptr<cc::BeginMainFrameMetrics> GetBeginMainFrameMetrics() override;
  void NotifyCompositorMetricsTrackerResults(
      cc::CustomTrackerResults results) override {}

 private:
  // Push the cached viewport size+scale into the LayerTreeHost. No-op
  // if the cached size is empty (haven't been Attached yet). Generates
  // a fresh LocalSurfaceId on every call — cc requires the id to
  // advance for SetViewportRectAndScale to commit.
  void PushViewportToLayerTreeHost();

  // Embedder-owned. Cleared on Detach.
  raw_ptr<BlinkSurface> attached_ = nullptr;

  // Mirror of the embedder's viewport state. Updated on Attach and
  // DidResize; stale between an embedder resize and the matching
  // DidResize call (we deliberately don't poll BlinkSurface mid-frame).
  gfx::Size size_in_pixels_;
  float device_scale_factor_ = 1.0f;

  // Compositor objects. Declaration order matters for destruction:
  // layer_tree_host_ must be torn down before the things it back-
  // references (animation_host_, task_graph_runner_, settings_).
  // Members destroy in reverse declaration order, so list the
  // longest-lived first.
  std::unique_ptr<cc::SingleThreadTaskGraphRunner> task_graph_runner_;
  std::unique_ptr<cc::AnimationHost> animation_host_;
  cc::LayerTreeSettings settings_;
  viz::ParentLocalSurfaceIdAllocator local_surface_id_allocator_;
  std::unique_ptr<cc::LayerTreeHost> layer_tree_host_;

  // The frame sink most recently handed to cc. Owned via the
  // SetLayerTreeFrameSink call into cc::LayerTreeHost; the back-
  // reference here is so Attach/Detach can forward the BlinkSurface
  // pointer down to LiberationOutputDevice. Cleared (along with the
  // cc-side) on DidLoseLayerTreeFrameSink, which currently only
  // happens on display-output-surface loss in headless and is not
  // expected for Phase 4.8c.
  raw_ptr<SurfaceFrameSink> active_frame_sink_ = nullptr;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SURFACE_H_
