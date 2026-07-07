// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13d capstone (deterministic). Proves the full fetched-page render
// pipeline end to end over loopback: View::LoadUrl fetches a real HTTP main
// resource through the host URLLoaderFactory, commits + parses it, fetches a
// subresource through the same factory, composites, and paints real pixels to a
// BlinkSurface whose readback matches the page background.
//
// Loopback (not the live corpus) so the result is deterministic and independent
// of the host's not-yet-hardened internet network stack (DNS/TLS/cert
// verification — see view_navigate_smoke_test, which currently FETCH-FAILs on
// live https). This is the real proof that "the host renders a fetched page".
//
// Exit 0 == fetched page rendered with the expected pixels + subresource.

#include <atomic>
#include <iostream>
#include <memory>

#include "base/command_line.h"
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
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/web/web_frame_widget.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

namespace {

constexpr int kWidth = 800;
constexpr int kHeight = 600;

liberation::HeadlessBlinkSurface* g_blink_surface = nullptr;
std::atomic<bool> g_subresource_requested{false};

std::unique_ptr<cc::LayerTreeFrameSink> AllocateFrameSink() {
  auto output_device = std::make_unique<liberation::LiberationOutputDevice>();
  output_device->SetBlinkSurface(g_blink_surface);
  auto sink =
      std::make_unique<liberation::SurfaceFrameSink>(std::move(output_device));
  sink->SetBlinkSurface(g_blink_surface);
  return sink;
}

std::unique_ptr<net::test_server::HttpResponse> HandleRequest(
    const net::test_server::HttpRequest& request) {
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  if (request.relative_url == "/app.css") {
    g_subresource_requested = true;
    response->set_content_type("text/css");
    response->set_content("h1 { color: white; }\n");
  } else {
    response->set_content_type("text/html");
    response->set_content(
        "<html><head><link rel=\"stylesheet\" href=\"app.css\"></head>"
        "<body style=\"margin:0;background:#336699\"><h1>liberation</h1>"
        "</body></html>");
  }
  return response;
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

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  mojo::PendingRemote<network::mojom::URLLoaderFactory> factory_remote;
  broker->GetInterface(mojo::GenericPendingReceiver(
      network::mojom::URLLoaderFactory::Name_,
      factory_remote.InitWithNewPipeAndPassReceiver().PassPipe()));
  scoped_refptr<network::SharedURLLoaderFactory> shared_factory =
      base::MakeRefCounted<network::WrapperSharedURLLoaderFactory>(
          std::move(factory_remote));

  net::test_server::EmbeddedTestServer server;
  server.RegisterRequestHandler(base::BindRepeating(&HandleRequest));
  if (!server.Start()) {
    std::cerr << "embedded test server failed to start\n";
    return 1;
  }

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
  view.LoadUrl(server.GetURL("/"));
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(30));
  run_loop.Run();

  int result = 0;
  if (!view.frame_client().did_finish_load()) {
    std::cerr << "fetched page did not finish loading (net_error="
              << view.main_resource_net_error() << ")\n";
    return 1;
  }
  // Composite a few times (glyphs can raster a beat after the first frame),
  // keeping the strongest render analysis. This doubles as the regression guard
  // for the strengthened corpus metric: the page paints a real <h1>liberation</
  // h1> (white on blue), so the glyph-asserting LooksRendered() MUST pass here.
  liberation::RenderAnalysis best;
  for (int i = 0; i < 4; ++i) {
    view.widget()->CompositeForLiberation(gfx::Size(kWidth, kHeight),
                                          /*raster=*/true);
    PumpFor(base::Milliseconds(250));
    liberation::RenderAnalysis a =
        liberation::AnalyzeRender(blink_surface.last_frame());
    if (a.ink_pixels > best.ink_pixels) {
      best = a;
    }
  }

  if (blink_surface.frames_presented() == 0) {
    std::cerr << "no frame presented\n";
    result = 1;
  } else {
    const SkColor center = blink_surface.last_frame().getColor(kWidth / 2, 400);
    const bool bg_ok = SkColorGetA(center) == 0xFF &&
                       SkColorGetB(center) > SkColorGetR(center) &&
                       SkColorGetB(center) > 0x80 && SkColorGetR(center) < 0x80;
    if (!bg_ok) {
      std::cerr << "page background pixel wrong: rgba(" << SkColorGetR(center)
                << "," << SkColorGetG(center) << "," << SkColorGetB(center)
                << "," << SkColorGetA(center) << ")\n";
      result = 1;
    } else if (!g_subresource_requested.load()) {
      std::cerr << "stylesheet subresource was not fetched\n";
      result = 1;
    } else if (!liberation::LooksRendered(best)) {
      std::cerr << "glyph metric failed on a page with real text: ink_px="
                << best.ink_pixels << " struct_rows=" << best.structured_rows
                << " (the strengthened metric should pass <h1>liberation</h1>)\n";
      result = 1;
    } else {
      std::cout << "fetched page rendered: bg pixel matches, subresource "
                   "fetched, glyphs assert (ink_px="
                << best.ink_pixels << " struct_rows=" << best.structured_rows
                << "), frames=" << blink_surface.frames_presented() << "\n";
    }
  }

  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(nullptr);
  g_blink_surface = nullptr;
  return result;
}
