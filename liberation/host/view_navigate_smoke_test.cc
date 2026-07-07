// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13d driver: load a real URL end to end (fetch main resource through
// the host factory → commit → parse → subresources → composite → pixels) and
// report the outcome. Defaults to https://example.com/; pass a URL as argv[1].
//
// Outcome classes:
//   RENDERED   - DidFinishLoad fired and a non-blank frame was presented.
//   BLANK      - loaded but the presented frame is blank (or none presented).
//   FETCH-FAIL - the main-resource fetch failed (TLS/DNS/net error).
//   TIMEOUT    - fetched but the load never finished (e.g. the known external-
//                <script src> gap, or a slow/blocking page).
//
// Exit 0 iff RENDERED. Used both standalone and (later) by a corpus runner.

#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "cc/trees/layer_tree_frame_sink.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/liberation_output_device.h"
#include "liberation/host/render_assert.h"
#include "liberation/host/runtime_init.h"
#include "liberation/host/surface.h"
#include "liberation/host/surface_frame_sink.h"
#include "liberation/host/view/view.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "net/base/net_errors.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/web/web_frame_widget.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

namespace {

constexpr int kWidth = 1024;
constexpr int kHeight = 768;

liberation::HeadlessBlinkSurface* g_blink_surface = nullptr;

std::unique_ptr<cc::LayerTreeFrameSink> AllocateFrameSink() {
  auto output_device = std::make_unique<liberation::LiberationOutputDevice>();
  output_device->SetBlinkSurface(g_blink_surface);
  auto sink =
      std::make_unique<liberation::SurfaceFrameSink>(std::move(output_device));
  sink->SetBlinkSurface(g_blink_surface);
  return sink;
}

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

  const base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
  const base::CommandLine::StringVector args = cmd->GetArgs();
  const GURL url(args.empty() ? "https://example.com/" : args[0]);
  // Optional --png=PATH: dump the exact frame the verdict was computed from, so
  // the RENDERED/BLANK call always has a decodable artifact behind it.
  const base::FilePath png_path = cmd->GetSwitchValuePath("png");

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  mojo::PendingRemote<network::mojom::URLLoaderFactory> factory_remote;
  broker->GetInterface(mojo::GenericPendingReceiver(
      network::mojom::URLLoaderFactory::Name_,
      factory_remote.InitWithNewPipeAndPassReceiver().PassPipe()));
  scoped_refptr<network::SharedURLLoaderFactory> shared_factory =
      base::MakeRefCounted<network::WrapperSharedURLLoaderFactory>(
          std::move(factory_remote));

  liberation::HeadlessBlinkSurface blink_surface(gfx::Size(kWidth, kHeight));
  g_blink_surface = &blink_surface;
  blink::AllocateLayerTreeFrameSinkCallback allocate_callback =
      base::BindRepeating(&AllocateFrameSink);
  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(&allocate_callback);

  liberation::View view;
  view.SetURLLoaderFactory(shared_factory);

  base::RunLoop run_loop;
  view.frame_client().set_load_closure(run_loop.QuitClosure());
  view.set_main_resource_failed_closure(run_loop.QuitClosure());
  view.LoadUrl(url);
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(30));
  run_loop.Run();

  int result = 1;
  if (view.frame_client().did_finish_load()) {
    // Glyphs can raster a beat after the first synchronous composite, so drive
    // a few composites and keep the strongest analysis (mirrors the cadence of
    // view_text_paint_smoke_test).
    liberation::RenderAnalysis best;
    SkBitmap best_frame;  // deep copy of the frame `best` was computed from
    for (int i = 0; i < 4; ++i) {
      view.widget()->CompositeForLiberation(gfx::Size(kWidth, kHeight),
                                            /*raster=*/true);
      PumpFor(base::Milliseconds(250));
      const SkBitmap& frame = blink_surface.last_frame();
      liberation::RenderAnalysis a = liberation::AnalyzeRender(frame);
      if (a.ink_pixels > best.ink_pixels || best_frame.empty()) {
        best = a;
        // Deep-copy: last_frame() is overwritten on the next composite.
        if (!frame.empty() && best_frame.tryAllocPixels(frame.info())) {
          frame.readPixels(best_frame.pixmap(), 0, 0);
        }
      }
    }
    const bool rendered =
        blink_surface.frames_presented() > 0 && liberation::LooksRendered(best);
    // ink_pixels/structured_rows are the pixel evidence behind the verdict (a
    // flat colored background scores 0 structured rows — the failure mode the
    // old variation-only metric missed).
    std::cout << (rendered ? "RENDERED " : "BLANK ") << url
              << " (frames=" << blink_surface.frames_presented()
              << " ink_px=" << best.ink_pixels
              << " struct_rows=" << best.structured_rows << ")\n";
    if (rendered) {
      result = 0;
    }
    // Dump the analyzed frame (RENDERED or BLANK) so the verdict is auditable.
    if (!png_path.empty() && !best_frame.empty()) {
      std::optional<std::vector<uint8_t>> png =
          gfx::PNGCodec::EncodeBGRASkBitmap(best_frame,
                                            /*discard_transparency=*/false);
      if (png && base::WriteFile(png_path, *png)) {
        std::cout << "  png=" << png_path.value() << "\n";
      } else {
        std::cout << "  png-write-failed=" << png_path.value() << "\n";
      }
    }
  } else if (view.main_resource_net_error() != net::OK &&
             view.main_resource_net_error() != net::ERR_IO_PENDING) {
    std::cout << "FETCH-FAIL " << url << " ("
              << net::ErrorToString(view.main_resource_net_error()) << ")\n";
  } else {
    std::cout << "TIMEOUT " << url << " (load did not finish)\n";
  }

  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(nullptr);
  g_blink_surface = nullptr;
  return result;
}
