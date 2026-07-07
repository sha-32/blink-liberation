// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 5a smoke test. Exercises the public C API end to end over the OSR
// (present-callback) surface — the real v1 presentation mechanism — driving the
// same fetched-page render path that view_render_smoke_test proves at the host
// level, but through blink/blink.h only:
//
//   blink_context_new -> blink_surface_create(present cb) -> blink_view_new ->
//   blink_view_attach_surface -> blink_view_load_url(loopback page) ->
//   blink_view_present -> the present callback inspects the page-background
//   pixel; then an evaluate_script round-trip and an about:blank commit.
//
// Loopback (EmbeddedTestServer), so the result is deterministic. base/ is used
// only for the run-loop watchdog and the test server; all engine interaction
// goes through the C API.
//
// Exit 0 == the API rendered the fetched page with the expected pixel, the
// stylesheet subresource was fetched, evaluate_script round-tripped, and
// about:blank committed without crashing.

#include <atomic>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>

#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "blink/blink.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"

namespace {

constexpr int kWidth = 800;
constexpr int kHeight = 600;

std::atomic<bool> g_subresource_requested{false};

// Captured by the present callback.
struct PixelCapture {
  int frames = 0;
  uint8_t b = 0, g = 0, r = 0, a = 0;
};

void OnPresent(void* user_data, const BlinkFrame* frame) {
  auto* cap = static_cast<PixelCapture*>(user_data);
  ++cap->frames;
  if (!frame || frame->width <= 0 || frame->height <= 0 || !frame->pixels) {
    return;
  }
  const int x = frame->width / 2;
  const int y = 400 < frame->height ? 400 : frame->height / 2;
  const size_t total =
      static_cast<size_t>(frame->stride) * static_cast<size_t>(frame->height);
  // The frame buffer is externally sized (stride * height); wrap it as a span
  // so the per-pixel reads below are bounds-checked.
  const auto bytes = UNSAFE_BUFFERS(
      base::span(static_cast<const uint8_t*>(frame->pixels), total));
  const size_t off = static_cast<size_t>(y) * static_cast<size_t>(frame->stride) +
                     static_cast<size_t>(x) * 4u;
  const auto px = bytes.subspan(off, 4u);
  // BLINK_FORMAT_BGRA8888.
  cap->b = px[0];
  cap->g = px[1];
  cap->r = px[2];
  cap->a = px[3];
}

bool g_loaded = false;
BlinkContext* g_context = nullptr;

void OnDidFinishLoad(void* /*user_data*/, const char* /*url*/) {
  g_loaded = true;
  blink_context_quit(g_context, 0);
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

// Runs the API main loop for `ms` then quits — used to flush the present.
void PumpFor(BlinkContext* context, int ms) {
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce([](BlinkContext* c) { blink_context_quit(c, 0); },
                                context),
      base::Milliseconds(ms));
  blink_context_run(context);
}

struct ScriptCapture {
  bool ok = false;
  std::string result;
};

void OnScriptResult(void* user_data, const char* json_result, int32_t ok) {
  auto* cap = static_cast<ScriptCapture*>(user_data);
  cap->ok = ok != 0;
  cap->result = json_result ? json_result : "";
}

}  // namespace

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);

  net::test_server::EmbeddedTestServer server;
  server.RegisterRequestHandler(base::BindRepeating(&HandleRequest));
  if (!server.Start()) {
    std::cerr << "embedded test server failed to start\n";
    return 1;
  }

  // --- version (must work before/independent of a context) ---
  if (!blink_version_string() || std::string(blink_version_string()).empty()) {
    std::cerr << "blink_version_string empty\n";
    return 1;
  }

  BlinkContext* context = blink_context_new(nullptr);
  if (!context) {
    std::cerr << "blink_context_new failed\n";
    return 1;
  }
  g_context = context;

  PixelCapture capture;
  BlinkSurfaceConfig surface_config = {};
  surface_config.struct_size = sizeof(surface_config);
  surface_config.width = kWidth;
  surface_config.height = kHeight;
  surface_config.device_scale = 1.0f;
  surface_config.user_data = &capture;
  surface_config.present = &OnPresent;
  BlinkSurface* surface = blink_surface_create(&surface_config);
  if (!surface) {
    std::cerr << "blink_surface_create failed\n";
    return 1;
  }

  BlinkViewOptions view_options = {};
  view_options.struct_size = sizeof(view_options);
  view_options.width = kWidth;
  view_options.height = kHeight;
  view_options.device_scale = 1.0f;
  BlinkView* view = blink_view_new(context, &view_options);
  if (!view) {
    std::cerr << "blink_view_new failed\n";
    return 1;
  }

  BlinkNavigationDelegate delegate = {};
  delegate.struct_size = sizeof(delegate);
  delegate.did_finish_load = &OnDidFinishLoad;
  blink_view_set_navigation_delegate(view, &delegate);

  blink_view_attach_surface(view, surface);

  // Watchdog: quit after 30s even if the load never finishes.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce([](BlinkContext* c) { blink_context_quit(c, 0); }, context),
      base::Seconds(30));
  blink_view_load_url(view, server.GetURL("/").spec().c_str());
  blink_context_run(context);

  int result = 0;
  if (!g_loaded) {
    std::cerr << "page did not finish loading\n";
    result = 1;
  } else {
    blink_view_present(view);
    PumpFor(context, 300);

    if (capture.frames == 0) {
      std::cerr << "no frame presented\n";
      result = 1;
    } else if (!(capture.a == 0xFF && capture.b > capture.r &&
                 capture.b > 0x80 && capture.r < 0x80)) {
      std::cerr << "page background pixel wrong: bgra(" << int(capture.b) << ","
                << int(capture.g) << "," << int(capture.r) << ","
                << int(capture.a) << ")\n";
      result = 1;
    } else if (!g_subresource_requested.load()) {
      std::cerr << "stylesheet subresource was not fetched\n";
      result = 1;
    }
  }

  // --- evaluate_script round-trip (side effect + result) ---
  if (result == 0) {
    ScriptCapture script;
    blink_view_evaluate_script(view, "document.title = 'EVALOK'; 2 + 3;",
                               &OnScriptResult, &script);
    if (!script.ok || script.result != "5") {
      std::cerr << "evaluate_script result wrong: ok=" << script.ok
                << " result=\"" << script.result << "\"\n";
      result = 1;
    } else if (std::string(blink_view_title(view)) != "EVALOK") {
      std::cerr << "evaluate_script side effect missing: title=\""
                << blink_view_title(view) << "\"\n";
      result = 1;
    }
  }

  // --- capture_png writes a file ---
  if (result == 0) {
    if (!blink_view_capture_png(view, "/tmp/liberation_api_smoke.png")) {
      std::cerr << "blink_view_capture_png failed\n";
      result = 1;
    }
  }

  // --- about:blank commits without crashing (the Phase 5 exit-gate URL) ---
  if (result == 0) {
    g_loaded = false;
    blink_view_load_url(view, "about:blank");
    PumpFor(context, 300);
    if (!g_loaded) {
      std::cerr << "about:blank did not commit\n";
      result = 1;
    }
  }

  if (result == 0) {
    std::cout << "API smoke OK: page rendered (frames=" << capture.frames
              << "), script round-tripped, about:blank committed\n";
  }

  blink_view_delete(view);
  blink_surface_delete(surface);
  blink_context_delete(context);
  return result;
}
