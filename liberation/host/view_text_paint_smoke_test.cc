// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 6 prep diagnostic (text-paint on the network commit path). Phase 5
// verification found that pages loaded over the network (View::LoadUrl) paint
// their background but NOT their text, while in-memory commits
// (CommitStaticHtml) paint both. This isolates the cause: load a self-contained
// black-text-on-white page over loopback http, then composite REPEATEDLY
// (pumping between) and report the glyph-pixel count after each composite.
//
//   text appears only on a later composite  -> async glyph raster vs the single
//       synchronous CompositeForLiberation; fix = re-composite after raster.
//   text never appears                      -> deeper network-path paint gap.
//
// Exit 0 iff text eventually paints.

#include <iostream>
#include <memory>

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

// HTML served over loopback when bisecting from a file; null means serve the
// default self-contained text page below. Leaked (pointer is a trivial global,
// avoiding an exit-time destructor).
std::string* g_served_html = nullptr;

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
  // A solid-red 8x8 PNG at any *.png path, for testing http <img> loading
  // (loadsImagesAutomatically). Served over real loopback http, not data:.
  if (request.relative_url.find(".png") != std::string::npos) {
    static const unsigned char kRedPng[] = {
        137, 80,  78,  71,  13, 10, 26, 10, 0,  0,   0,   13, 73,  72, 68,
        82,  0,   0,   0,   8,  0,  0,  0,  8,  8,   2,   0,  0,   0,  75,
        109, 41,  220, 0,   0,  0,  18, 73, 68, 65,  84,  120, 156, 99, 248,
        207, 192, 128, 21,  97, 23, 29, 180, 18, 0,  40,  255, 63,  193, 110,
        236, 223, 97,  0,   0,  0,  0,  73, 69, 78,  68,  174, 66,  96, 130};
    response->set_content_type("image/png");
    response->set_content(
        std::string(reinterpret_cast<const char*>(kRedPng), sizeof(kRedPng)));
    return response;
  }
  response->set_content_type("text/html");
  if (g_served_html && !g_served_html->empty()) {
    response->set_content(*g_served_html);
  } else {
    // Self-contained: black text on white, no subresource, default font family.
    response->set_content(
        "<html><body style=\"margin:0;background:#ffffff\">"
        "<div style=\"color:#000000;font-size:90px;line-height:1.0\">"
        "TEXT TEXT TEXT TEXT TEXT TEXT TEXT TEXT TEXT TEXT TEXT TEXT"
        "</div></body></html>");
  }
  return response;
}

void PumpFor(base::TimeDelta duration) {
  base::RunLoop run_loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), duration);
  run_loop.Run();
}

int CountDarkPixels(const SkBitmap& bitmap) {
  if (bitmap.empty()) {
    return 0;
  }
  int dark = 0;
  for (int y = 0; y < bitmap.height(); y += 2) {
    for (int x = 0; x < bitmap.width(); x += 2) {
      const SkColor c = bitmap.getColor(x, y);
      if (SkColorGetR(c) < 100 && SkColorGetG(c) < 100 &&
          SkColorGetB(c) < 100) {
        ++dark;
      }
    }
  }
  return dark;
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

  // Arg modes:
  //   (none)              serve the default self-contained loopback text page.
  //   <http(s) URL>       LoadUrl that external URL directly.
  //   <path to .html>     serve that file's bytes over loopback, then LoadUrl it
  //                       (the bisection mode — vary the file, no rebuild).
  const base::CommandLine::StringVector args =
      base::CommandLine::ForCurrentProcess()->GetArgs();
  std::string arg = args.empty() ? std::string() : args[0];
  const bool is_external_url =
      arg.rfind("http://", 0) == 0 || arg.rfind("https://", 0) == 0;

  net::test_server::EmbeddedTestServer server;
  server.RegisterRequestHandler(base::BindRepeating(&HandleRequest));
  GURL load_url;
  if (is_external_url) {
    load_url = GURL(arg);
    std::cout << "loading external URL: " << load_url << "\n";
  } else {
    if (!arg.empty()) {
      g_served_html = new std::string();
      if (!base::ReadFileToString(base::FilePath(arg), g_served_html)) {
        std::cerr << "failed to read html file: " << arg << "\n";
        return 1;
      }
      std::cout << "serving " << arg << " (" << g_served_html->size()
                << " bytes) over loopback\n";
    }
    if (!server.Start()) {
      std::cerr << "embedded test server failed to start\n";
      return 1;
    }
    load_url = server.GetURL("/");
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
  view.LoadUrl(load_url);
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(30));
  run_loop.Run();

  if (!view.frame_client().did_finish_load()) {
    std::cerr << "page did not finish loading (net_error="
              << view.main_resource_net_error() << ")\n";
    return 1;
  }

  int best_dark = 0;
  for (int i = 1; i <= 6; ++i) {
    view.widget()->CompositeForLiberation(gfx::Size(kWidth, kHeight),
                                          /*raster=*/true);
    PumpFor(base::Milliseconds(250));
    const SkBitmap& frame = blink_surface.last_frame();
    const int dark = CountDarkPixels(frame);
    best_dark = std::max(best_dark, dark);
    // Also count red-ish pixels (for the http <img> red-PNG test).
    int red = 0;
    if (!frame.empty()) {
      for (int y = 0; y < frame.height(); y += 2) {
        for (int x = 0; x < frame.width(); x += 2) {
          const SkColor c = frame.getColor(x, y);
          if (SkColorGetR(c) > 180 && SkColorGetG(c) < 70 &&
              SkColorGetB(c) < 70) {
            ++red;
          }
        }
      }
    }
    // Also report the strengthened corpus metric (ink vs estimated background +
    // structured rows), so this bisection tool prints the same numbers the
    // navigate corpus driver classifies on.
    const liberation::RenderAnalysis a = liberation::AnalyzeRender(frame);
    std::cout << "composite #" << i
              << ": frames=" << blink_surface.frames_presented()
              << " dark_px=" << dark << " red_px=" << red
              << " ink_px=" << a.ink_pixels
              << " struct_rows=" << a.structured_rows << "\n";
  }

  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(nullptr);
  g_blink_surface = nullptr;

  if (best_dark > 500) {
    std::cout << "TEXT PAINTS over the network path (max dark_px=" << best_dark
              << ")\n";
    return 0;
  }
  std::cout << "NO TEXT over the network path (max dark_px=" << best_dark
            << ") — not a single-composite timing issue\n";
  return 1;
}
