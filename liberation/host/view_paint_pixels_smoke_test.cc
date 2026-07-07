// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13c.2 verification driver. Proves a loaded page paints real pixels
// all the way to a BlinkSurface.
//
// Instead of the counting fake sink of 4.13c.1, the widget's frame sink is a
// real liberation::SurfaceFrameSink — the full software viz pipeline
// (viz::Display + SoftwareRenderer → LiberationOutputDevice → BlinkSurface).
// The driver loads a document with a solid background color, drives a
// synchronous composite (the blink fork hook), pumps the loop so the Display
// draws, and asserts the HeadlessBlinkSurface received a non-blank frame whose
// pixels match the page background.
//
// Exit 0 == a loaded page's pixels reached the BlinkSurface.

#include <iostream>
#include <memory>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "cc/trees/layer_tree_frame_sink.h"
#include "liberation/host/liberation_output_device.h"
#include "liberation/host/runtime_init.h"
#include "liberation/host/surface.h"
#include "liberation/host/surface_frame_sink.h"
#include "liberation/host/view/view.h"
#include "third_party/blink/public/web/web_frame_widget.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

namespace {

constexpr int kWidth = 800;
constexpr int kHeight = 600;

// The readback target. Set before the View is created so the frame-sink factory
// can wire each sink to it.
liberation::HeadlessBlinkSurface* g_blink_surface = nullptr;

std::unique_ptr<cc::LayerTreeFrameSink> AllocateFrameSink() {
  auto output_device = std::make_unique<liberation::LiberationOutputDevice>();
  output_device->SetBlinkSurface(g_blink_surface);
  auto sink =
      std::make_unique<liberation::SurfaceFrameSink>(std::move(output_device));
  sink->SetBlinkSurface(g_blink_surface);
  return sink;
}

// Pumps the loop for a bounded time so the viz Display (begin-frame driven) can
// aggregate, draw, and present the submitted CompositorFrame.
void PumpFor(base::TimeDelta duration) {
  base::RunLoop run_loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), duration);
  run_loop.Run();
}

}  // namespace

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  liberation::RuntimeInit();

  liberation::HeadlessBlinkSurface blink_surface(gfx::Size(kWidth, kHeight));
  g_blink_surface = &blink_surface;

  blink::AllocateLayerTreeFrameSinkCallback allocate_callback =
      base::BindRepeating(&AllocateFrameSink);
  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(&allocate_callback);

  liberation::View view;

  base::RunLoop run_loop;
  view.frame_client().set_load_closure(run_loop.QuitClosure());
  // body background becomes the page (viewport) background in CSS.
  view.CommitStaticHtml(
      GURL("https://liberation.test/"),
      "<html><body style=\"margin:0;background:#336699\"></body></html>");
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(30));
  run_loop.Run();

  int result = 0;
  if (!view.frame_client().did_finish_load()) {
    std::cerr << "document did not finish loading\n";
    result = 1;
  } else {
    view.widget()->CompositeForLiberation(gfx::Size(kWidth, kHeight),
                                          /*raster=*/true);
    // Let the Display draw + present the frame.
    PumpFor(base::Milliseconds(300));

    if (blink_surface.frames_presented() == 0) {
      std::cerr << "no frame was presented to the BlinkSurface\n";
      result = 1;
    } else {
      const SkBitmap& frame = blink_surface.last_frame();
      const SkColor center = frame.getColor(kWidth / 2, kHeight / 2);
      std::cout << "presented " << blink_surface.frames_presented()
                << " frame(s); center pixel = rgba(" << SkColorGetR(center)
                << "," << SkColorGetG(center) << "," << SkColorGetB(center)
                << "," << SkColorGetA(center) << ")\n";
      // Expect the opaque page background #336699 (R=51,G=102,B=153), i.e. a
      // real painted bluish pixel — not a blank/transparent/white surface.
      const bool looks_like_bg =
          SkColorGetA(center) == 0xFF && SkColorGetB(center) > SkColorGetR(center) &&
          SkColorGetB(center) > 0x80 && SkColorGetR(center) < 0x80;
      if (!looks_like_bg) {
        std::cerr << "center pixel does not match the page background\n";
        result = 1;
      }
    }
  }

  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(nullptr);
  g_blink_surface = nullptr;
  return result;
}
