// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// End-to-end check that the host's presentation pipeline stands up
// without crashing when a BlinkSurface is attached:
//
//   1. RuntimeInit() — brings up Surface alongside the rest of the host.
//   2. Resolve the Surface from the InterfaceBroker's direct path.
//   3. Construct an 800x600 HeadlessBlinkSurface and Attach() it.
//      Attach flips cc::LayerTreeHost visible, which in turn drives
//      cc to call Surface::RequestNewLayerTreeFrameSink and brings up
//      the SurfaceFrameSink (FrameSinkManagerImpl + viz::Display +
//      SoftwareRenderer + LiberationOutputDevice + begin-frame source
//      + CompositorFrameSinkSupport).
//   4. Spin the main RunLoop for ~500 ms — long enough for the begin-
//      frame source to tick and cc to cycle through several frames.
//      With no root layer, cc submits no CompositorFrames, so we don't
//      assert that PresentFrame fired; the bar here is "the bring-up
//      and tear-down don't crash".
//   5. Detach() — flips cc invisible, releases the device's BlinkSurface
//      pointer.
//   6. Exit 0.
//
// 4.8d. Once the headless flow above is solid, the next iteration adds
// a SolidColorLayer + property-tree setup so frames actually flow and
// HeadlessBlinkSurface::frames_presented() can be asserted > 0.

#include <iostream>

#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "liberation/host/surface.h"
#include "ui/gfx/geometry/size.h"

int main(int /*argc*/, char** /*argv*/) {
  liberation::RuntimeInit();

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  if (!broker) {
    std::cerr << "no broker\n";
    return 1;
  }

  liberation::Surface* surface = broker->GetDirect<liberation::Surface>();
  if (!surface) {
    std::cerr << "no Surface registered on broker\n";
    return 1;
  }

  liberation::HeadlessBlinkSurface backing(gfx::Size(800, 600));
  surface->Attach(&backing);

  if (surface->attached() != &backing) {
    std::cerr << "Surface::attached() mismatch after Attach\n";
    return 1;
  }

  // Let the begin-frame loop run for ~500 ms. cc will request a
  // frame sink, BindToClient will stand up viz::Display, and the
  // DelayBasedBeginFrameSource will tick a few times. No root layer
  // means cc has nothing to draw, so frames_presented stays 0 — the
  // assertion is "we didn't crash on the way."
  {
    base::RunLoop loop;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), base::Milliseconds(500));
    loop.Run();
  }

  std::cerr << "surface attached ok; ran 500ms; frames_presented="
            << backing.frames_presented() << "\n";

  surface->Detach();
  if (surface->attached() != nullptr) {
    std::cerr << "Surface::attached() not cleared after Detach\n";
    return 1;
  }

  return 0;
}
