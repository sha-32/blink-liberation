// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13c.1 verification driver. Proves the loaded page's compositor runs
// and produces a CompositorFrame in the liberation host.
//
// The host has no GPU channel, so a WebFrameWidget cannot obtain a
// LayerTreeFrameSink the normal way. A small blink fork patch
// (SetAllocateLayerTreeFrameSinkCallbackForLiberation +
// WebFrameWidget::CompositeForLiberation) lets the host supply one and drive a
// synchronous composite. This driver supplies a cc::FakeLayerTreeFrameSink
// (records submitted frames) and asserts a frame was produced after loading a
// document. 4.13c.2 swaps the fake sink for a real one feeding the BlinkSurface.
//
// Exit 0 == the compositor produced a CompositorFrame for a loaded page.

#include <iostream>
#include <memory>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/memory/scoped_refptr.h"
#include "base/time/time.h"
#include "cc/trees/layer_tree_frame_sink.h"
#include "cc/trees/layer_tree_frame_sink_client.h"
#include "components/viz/common/frame_sinks/begin_frame_args.h"
#include "components/viz/common/quads/compositor_frame.h"
#include "liberation/host/runtime_init.h"
#include "liberation/host/software_shared_image_interface.h"
#include "liberation/host/view/view.h"
#include "third_party/blink/public/web/web_frame_widget.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

namespace {

// A minimal software cc::LayerTreeFrameSink that counts submitted frames and
// acks them so the compositor makes progress. (cc's FakeLayerTreeFrameSink
// shares a build target with layer_tree_test.cc, which depends on the
// carve-deleted //components/ukm, so it can't be used here.) This is enough to
// prove the compositor produced a CompositorFrame; 4.13c.2 replaces it with a
// real sink feeding the BlinkSurface's viz pipeline.
class CountingFrameSink : public cc::LayerTreeFrameSink {
 public:
  // Software frame sink: no context providers, but a SoftwareSharedImageInterface
  // (the host's 4.8 software SII) — cc's software raster path
  // (ZeroCopyRasterBufferProvider, is_software=true) requires
  // shared_image_interface() to be non-null even with no GPU context.
  CountingFrameSink()
      : cc::LayerTreeFrameSink(
            /*context_provider=*/nullptr,
            /*worker_context_provider=*/nullptr,
            /*compositor_task_runner=*/nullptr,
            base::MakeRefCounted<liberation::SoftwareSharedImageInterface>()) {}

  void SubmitCompositorFrame(viz::CompositorFrame /*frame*/,
                             bool /*hit_test_data_changed*/) override {
    ++num_frames_;
    if (client_) {
      client_->DidReceiveCompositorFrameAck();
    }
  }
  void DidNotProduceFrame(const viz::BeginFrameAck& /*ack*/,
                          cc::FrameSkippedReason /*reason*/) override {}
  void NotifyNewLocalSurfaceIdExpectedWhilePaused() override {}

  int num_frames() const { return num_frames_; }

 private:
  int num_frames_ = 0;
};

// The most recently created frame sink, so the driver can read num_frames().
CountingFrameSink* g_last_frame_sink = nullptr;

std::unique_ptr<cc::LayerTreeFrameSink> AllocateFrameSink() {
  auto sink = std::make_unique<CountingFrameSink>();
  g_last_frame_sink = sink.get();
  return sink;
}

}  // namespace

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  liberation::RuntimeInit();

  // Install the host frame-sink factory (the blink fork patch). Cleared before
  // exit so the static pointer never dangles.
  blink::AllocateLayerTreeFrameSinkCallback allocate_callback =
      base::BindRepeating(&AllocateFrameSink);
  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(&allocate_callback);

  liberation::View view;

  base::RunLoop run_loop;
  view.frame_client().set_load_closure(run_loop.QuitClosure());
  view.CommitStaticHtml(
      GURL("https://liberation.test/"),
      "<html><body style=\"background:#336699\">"
      "<h1>liberation 4.13c.1</h1></body></html>");
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(30));
  run_loop.Run();

  int result = 0;
  if (!view.frame_client().did_finish_load()) {
    std::cerr << "document did not finish loading\n";
    result = 1;
  } else {
    // Drive a synchronous composite: makes the compositor visible (requesting
    // our frame sink) and runs update + commit + draw.
    view.widget()->CompositeForLiberation(gfx::Size(800, 600), /*raster=*/true);

    if (!g_last_frame_sink) {
      std::cerr << "no LayerTreeFrameSink was requested\n";
      result = 1;
    } else if (g_last_frame_sink->num_frames() == 0) {
      std::cerr << "compositor produced no CompositorFrame\n";
      result = 1;
    } else {
      std::cout << "compositor produced " << g_last_frame_sink->num_frames()
                << " CompositorFrame(s) for the loaded page\n";
    }
  }

  // Clear the static callback before allocate_callback goes out of scope.
  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(nullptr);
  return result;
}
