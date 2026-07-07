// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Implementation of the Project Liberation public C API (blink/blink.h).
//
// This is a thin, C-ABI skin over the host. The opaque handles wrap host
// objects:
//   BlinkContext  -> RuntimeInit() + the process-global URLLoaderFactory.
//   BlinkView     -> liberation::View (WebView + main frame + widget).
//   BlinkSurface  -> a liberation::BlinkSurface (HeadlessBlinkSurface for the
//                    built-in headless backend, or OsrSurface for the
//                    callback-delivered OSR backend).
//
// Present path (see 5-api-shell.md §2.3): the live compositor is owned by the
// WebFrameWidget; cc pulls a LayerTreeFrameSink through the process-global
// blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation hook, which we point
// at the attached surface. Frames are driven synchronously by
// WebFrameWidget::CompositeForLiberation (blink_view_present). There is no
// continuous begin-frame loop in v1.

#include "blink/blink.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/raw_ptr_exclusion.h"
#include "base/memory/scoped_refptr.h"
#include "base/run_loop.h"
#include "base/strings/string_number_conversions.h"
#include "base/time/time.h"
#include "base/values.h"
#include "cc/trees/layer_tree_frame_sink.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/liberation_output_device.h"
#include "liberation/host/runtime_init.h"
#include "liberation/host/surface.h"
#include "liberation/host/surface_frame_sink.h"
#include "liberation/host/view/local_frame_client.h"
#include "liberation/host/view/view.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "net/base/data_url.h"
#include "net/base/net_errors.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/common/input/web_coalesced_input_event.h"
#include "third_party/blink/public/common/input/web_keyboard_event.h"
#include "third_party/blink/public/common/input/web_mouse_event.h"
#include "third_party/blink/public/common/input/web_mouse_wheel_event.h"
#include "third_party/blink/public/mojom/script/script_evaluation_params.mojom.h"
#include "third_party/blink/public/platform/web_isolated_world_info.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_document.h"
#include "third_party/blink/public/web/web_frame_widget.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "third_party/blink/public/web/web_script_source.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/gfx/geometry/size.h"
#include "ui/latency/latency_info.h"
#include "url/gurl.h"

namespace {

// Version. Mirrors liberation/VERSION (149.0.7827.10) — keep in sync if the
// fork's base tag moves. No generated define binds these today.
constexpr int32_t kVersionMajor = 149;
constexpr int32_t kVersionMinor = 0;
constexpr int32_t kVersionBuild = 7827;
constexpr int32_t kVersionPatch = 10;
constexpr char kVersionString[] = "149.0.7827.10 (liberation-1)";

// A struct field is present iff the caller's struct_size covers it. v1 reads
// all fields when the caller built with this header (or newer); a smaller
// struct falls back to defaults.
template <typename T>
bool HasAllFields(const T* s) {
  return s && s->struct_size >= sizeof(T);
}

// OSR (off-screen-rendering) surface: forwards each composited frame to an
// embedder-supplied present callback as a software pixel buffer, and retains a
// copy so blink_view_capture_png can read the last frame back.
class OsrSurface : public liberation::BlinkSurface {
 public:
  explicit OsrSurface(const BlinkSurfaceConfig& config)
      : width_(config.width),
        height_(config.height),
        device_scale_(config.device_scale > 0 ? config.device_scale : 1.0f),
        user_data_(config.user_data),
        present_(config.present) {}

  // liberation::BlinkSurface:
  gfx::Size SizeInPixels() const override {
    return gfx::Size(width_, height_);
  }
  float DeviceScaleFactor() const override { return device_scale_; }
  void PresentFrame(const SkBitmap& frame) override {
    // Deep-copy: the input is the compositor's reused backbuffer.
    if (last_frame_.dimensions() != frame.dimensions() ||
        last_frame_.colorType() != frame.colorType()) {
      last_frame_.allocPixels(frame.info());
    }
    if (!frame.empty()) {
      frame.readPixels(last_frame_.pixmap(), 0, 0);
    }
    if (present_ && !last_frame_.empty()) {
      BlinkFrame out = {};
      out.struct_size = sizeof(BlinkFrame);
      out.pixels = last_frame_.getPixels();
      out.width = last_frame_.width();
      out.height = last_frame_.height();
      out.stride = static_cast<int32_t>(last_frame_.rowBytes());
      out.format = BLINK_FORMAT_BGRA8888;
      present_(user_data_, &out);
    }
  }

  void Resize(int32_t width, int32_t height, float device_scale) {
    width_ = width;
    height_ = height;
    if (device_scale > 0) {
      device_scale_ = device_scale;
    }
  }
  const SkBitmap& last_frame() const { return last_frame_; }

 private:
  int32_t width_;
  int32_t height_;
  float device_scale_;
  // Embedder-owned opaque pointer; void* cannot be a raw_ptr<T>.
  RAW_PTR_EXCLUSION void* const user_data_;
  const BlinkPresentCallback present_;
  SkBitmap last_frame_;
};

}  // namespace

// ---- Opaque handle definitions ---------------------------------------------

struct BlinkContext {
  scoped_refptr<network::SharedURLLoaderFactory> url_loader_factory;
  std::unique_ptr<base::RunLoop> run_loop;
  int32_t exit_code = 0;
};

struct BlinkSurface {
  std::unique_ptr<liberation::BlinkSurface> impl;
  // Returns the most recently presented frame (for capture_png), or nullptr.
  std::function<const SkBitmap*()> last_frame;
  // Resizes the backend (no-op for the fixed-size headless backend).
  std::function<void(int32_t, int32_t, float)> resize;
};

struct BlinkView {
  raw_ptr<BlinkContext> context = nullptr;
  std::unique_ptr<liberation::View> view;
  raw_ptr<BlinkSurface> surface = nullptr;
  // Held here so its address stays valid while installed as the process-global
  // frame-sink allocation hook.
  blink::AllocateLayerTreeFrameSinkCallback alloc_cb;
  BlinkNavigationDelegate delegate = {};
  bool has_delegate = false;
  int32_t width = 1024;
  int32_t height = 768;
  float device_scale = 1.0f;
  std::string current_url;
  std::string title_cache;
  std::string url_cache;
};

namespace {

// Wires the load-finished / load-failed closures so they fan out to the view's
// navigation delegate. Re-armed on every load (the host closures are OnceClosures).
void ArmLoadClosures(BlinkView* view, const std::string& url) {
  view->view->frame_client().set_load_closure(base::BindOnce(
      [](BlinkView* v, std::string u) {
        if (!v->has_delegate) {
          return;
        }
        if (v->delegate.did_finish_load) {
          v->delegate.did_finish_load(v->delegate.user_data, u.c_str());
        }
        if (v->delegate.did_change_title && v->view->main_frame()) {
          std::string title =
              v->view->main_frame()->GetDocument().Title().Utf8();
          v->delegate.did_change_title(v->delegate.user_data, title.c_str());
        }
      },
      view, url));
  view->view->set_main_resource_failed_closure(base::BindOnce(
      [](BlinkView* v, std::string u) {
        if (v->has_delegate && v->delegate.did_fail_load) {
          v->delegate.did_fail_load(v->delegate.user_data, u.c_str(),
                                    v->view->main_resource_net_error());
        }
      },
      view, url));
}

}  // namespace

// ---- Library / version -----------------------------------------------------

const char* blink_version_string(void) {
  return kVersionString;
}

void blink_version(int32_t* major,
                   int32_t* minor,
                   int32_t* build,
                   int32_t* patch) {
  if (major) {
    *major = kVersionMajor;
  }
  if (minor) {
    *minor = kVersionMinor;
  }
  if (build) {
    *build = kVersionBuild;
  }
  if (patch) {
    *patch = kVersionPatch;
  }
}

// ---- Context lifecycle -----------------------------------------------------

BlinkContext* blink_context_new(const BlinkContextOptions* options) {
  if (!base::CommandLine::InitializedForCurrentProcess()) {
    base::CommandLine::Init(0, nullptr);
  }
  // DevTools is opt-in: RuntimeInit reads --remote-debugging-port, so set it
  // before the (idempotent) RuntimeInit call below.
  if (HasAllFields(options) && options->enable_devtools) {
    base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
        "remote-debugging-port", base::NumberToString(options->devtools_port));
  }

  liberation::RuntimeInit();

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  if (!broker) {
    return nullptr;
  }
  auto context = std::make_unique<BlinkContext>();
  mojo::PendingRemote<network::mojom::URLLoaderFactory> factory_remote;
  broker->GetInterface(mojo::GenericPendingReceiver(
      network::mojom::URLLoaderFactory::Name_,
      factory_remote.InitWithNewPipeAndPassReceiver().PassPipe()));
  context->url_loader_factory =
      base::MakeRefCounted<network::WrapperSharedURLLoaderFactory>(
          std::move(factory_remote));
  return context.release();
}

void blink_context_delete(BlinkContext* context) {
  delete context;
}

int32_t blink_context_run(BlinkContext* context) {
  if (!context) {
    return -1;
  }
  context->exit_code = 0;
  context->run_loop = std::make_unique<base::RunLoop>();
  context->run_loop->Run();
  context->run_loop.reset();
  return context->exit_code;
}

void blink_context_quit(BlinkContext* context, int32_t exit_code) {
  if (context && context->run_loop) {
    context->exit_code = exit_code;
    context->run_loop->Quit();
  }
}

// ---- Surface lifecycle -----------------------------------------------------

BlinkSurface* blink_surface_create(const BlinkSurfaceConfig* config) {
  if (!config || config->width <= 0 || config->height <= 0 ||
      !config->present) {
    return nullptr;
  }
  auto surface = std::make_unique<BlinkSurface>();
  auto osr = std::make_unique<OsrSurface>(*config);
  OsrSurface* osr_raw = osr.get();
  surface->impl = std::move(osr);
  surface->last_frame = [osr_raw]() { return &osr_raw->last_frame(); };
  surface->resize = [osr_raw](int32_t w, int32_t h, float s) {
    osr_raw->Resize(w, h, s);
  };
  return surface.release();
}

BlinkSurface* blink_surface_create_headless(int32_t width, int32_t height) {
  if (width <= 0 || height <= 0) {
    return nullptr;
  }
  auto surface = std::make_unique<BlinkSurface>();
  auto headless = std::make_unique<liberation::HeadlessBlinkSurface>(
      gfx::Size(width, height));
  liberation::HeadlessBlinkSurface* headless_raw = headless.get();
  surface->impl = std::move(headless);
  surface->last_frame = [headless_raw]() { return &headless_raw->last_frame(); };
  // The headless backbuffer is fixed-size; resize is a no-op.
  surface->resize = [](int32_t, int32_t, float) {};
  return surface.release();
}

void blink_surface_delete(BlinkSurface* surface) {
  delete surface;
}

void blink_surface_resize(BlinkSurface* surface,
                          int32_t width,
                          int32_t height,
                          float device_scale) {
  if (surface && surface->resize && width > 0 && height > 0) {
    surface->resize(width, height, device_scale);
  }
}

// ---- View lifecycle --------------------------------------------------------

BlinkView* blink_view_new(BlinkContext* context,
                          const BlinkViewOptions* options) {
  if (!context) {
    return nullptr;
  }
  auto view = std::make_unique<BlinkView>();
  view->context = context;
  if (HasAllFields(options)) {
    if (options->width > 0) {
      view->width = options->width;
    }
    if (options->height > 0) {
      view->height = options->height;
    }
    if (options->device_scale > 0) {
      view->device_scale = options->device_scale;
    }
  }
  view->view = std::make_unique<liberation::View>();
  view->view->SetURLLoaderFactory(context->url_loader_factory);
  return view.release();
}

void blink_view_delete(BlinkView* view) {
  if (!view) {
    return;
  }
  blink_view_detach_surface(view);
  delete view;
}

void blink_view_attach_surface(BlinkView* view, BlinkSurface* surface) {
  if (!view || !surface) {
    return;
  }
  view->surface = surface;
  // Match the view's composite size to the surface's pixel size so readback
  // and present dimensions agree.
  const gfx::Size size = surface->impl->SizeInPixels();
  if (!size.IsEmpty()) {
    view->width = size.width();
    view->height = size.height();
    view->device_scale = surface->impl->DeviceScaleFactor();
  }
  // Install the process-global frame-sink allocation hook, pointed at this
  // surface. The address of alloc_cb must outlive its use, so it lives on the
  // view; the callback only borrows the surface impl pointer.
  liberation::BlinkSurface* impl = surface->impl.get();
  view->alloc_cb = base::BindRepeating(
      [](liberation::BlinkSurface* s)
          -> std::unique_ptr<cc::LayerTreeFrameSink> {
        auto output_device =
            std::make_unique<liberation::LiberationOutputDevice>();
        output_device->SetBlinkSurface(s);
        auto sink = std::make_unique<liberation::SurfaceFrameSink>(
            std::move(output_device));
        sink->SetBlinkSurface(s);
        return sink;
      },
      impl);
  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(&view->alloc_cb);
}

void blink_view_detach_surface(BlinkView* view) {
  if (!view || !view->surface) {
    return;
  }
  blink::SetAllocateLayerTreeFrameSinkCallbackForLiberation(nullptr);
  view->alloc_cb.Reset();
  view->surface = nullptr;
}

// ---- Navigation / content --------------------------------------------------

void blink_view_load_url(BlinkView* view, const char* url) {
  if (!view || !url) {
    return;
  }
  GURL gurl(url);
  view->current_url = gurl.possibly_invalid_spec();
  ArmLoadClosures(view, view->current_url);
  if (view->has_delegate && view->delegate.did_start_load) {
    view->delegate.did_start_load(view->delegate.user_data,
                                  view->current_url.c_str());
  }

  if (gurl.SchemeIs("about")) {
    // about:blank (and bare about:) commit an empty document; a net fetch would
    // fail. This is the path the Phase 5 exit gate exercises.
    view->view->CommitStaticHtml(gurl, std::string());
  } else if (gurl.SchemeIs("data")) {
    std::string mime_type;
    std::string charset;
    std::string body;
    if (net::DataURL::Parse(gurl, &mime_type, &charset, &body)) {
      // v1 commits the decoded body as HTML (CommitStaticHtml hardcodes
      // text/html); non-HTML data: payloads are a known v1 gap.
      view->view->CommitStaticHtml(gurl, body);
    } else {
      view->view->CommitStaticHtml(gurl, std::string());
    }
  } else {
    view->view->LoadUrl(gurl);
  }
}

void blink_view_load_html(BlinkView* view,
                          const char* base_url,
                          const char* html) {
  if (!view) {
    return;
  }
  GURL url(base_url ? base_url : "about:blank");
  view->current_url = url.possibly_invalid_spec();
  ArmLoadClosures(view, view->current_url);
  if (view->has_delegate && view->delegate.did_start_load) {
    view->delegate.did_start_load(view->delegate.user_data,
                                  view->current_url.c_str());
  }
  view->view->CommitStaticHtml(url, html ? std::string(html) : std::string());
}

void blink_view_reload(BlinkView* view) {
  if (view && !view->current_url.empty()) {
    blink_view_load_url(view, view->current_url.c_str());
  }
}

void blink_view_stop(BlinkView* view) {
  // v1: liberation::View exposes no in-flight-load cancel. No-op; the load
  // completes or times out. Tracked as a v1 gap.
  (void)view;
}

void blink_view_resize(BlinkView* view,
                       int32_t width,
                       int32_t height,
                       float device_scale) {
  if (!view || width <= 0 || height <= 0) {
    return;
  }
  view->width = width;
  view->height = height;
  if (device_scale > 0) {
    view->device_scale = device_scale;
  }
}

// ---- Present ---------------------------------------------------------------

void blink_view_present(BlinkView* view) {
  if (!view || !view->surface || !view->view->widget()) {
    return;
  }
  // CompositeForLiberation makes the compositor visible (pulling our frame sink
  // via the global hook) and synchronously runs update+commit+draw, submitting
  // one CompositorFrame. The present callback fires on a subsequent loop turn.
  view->view->widget()->CompositeForLiberation(
      gfx::Size(view->width, view->height), /*raster=*/true);
}

// ---- Scripting -------------------------------------------------------------

void blink_view_evaluate_script(BlinkView* view,
                                const char* javascript,
                                BlinkScriptCallback callback,
                                void* user_data) {
  if (!view || !javascript || !view->view->main_frame()) {
    if (callback) {
      callback(user_data, nullptr, 0);
    }
    return;
  }
  blink::WebScriptSource source(blink::WebString::FromUtf8(javascript));
  if (!callback) {
    view->view->main_frame()->ExecuteScript(source);
    return;
  }
  // RequestExecuteScript marshals the completion value to a base::Value; we
  // stringify it to JSON for the C callback.
  auto adapter = base::BindOnce(
      [](BlinkScriptCallback cb, void* ud, std::optional<base::Value> value,
         base::TimeTicks) {
        std::string json;
        const bool ok = value.has_value();
        if (ok) {
          base::JSONWriter::Write(*value, &json);
        }
        cb(ud, ok ? json.c_str() : nullptr, ok ? 1 : 0);
      },
      callback, user_data);
  view->view->main_frame()->RequestExecuteScript(
      blink::kMainDOMWorldId, base::span_from_ref(source),
      blink::mojom::UserActivationOption::kDoNotActivate,
      blink::mojom::EvaluationTiming::kSynchronous,
      blink::mojom::LoadEventBlockingOption::kDoNotBlock, std::move(adapter),
      blink::BackForwardCacheAware::kAllow,
      blink::mojom::WantResultOption::kWantResult,
      blink::mojom::PromiseResultOption::kDoNotWait);
}

// ---- Input -----------------------------------------------------------------

void blink_view_send_event(BlinkView* view, const BlinkEvent* event) {
  if (!view || !event || !view->view->widget()) {
    return;
  }
  const gfx::PointF pos(static_cast<float>(event->x),
                        static_cast<float>(event->y));
  const base::TimeTicks now = base::TimeTicks::Now();
  blink::WebFrameWidget* widget = view->view->widget();

  switch (event->type) {
    case BLINK_EVENT_MOUSE_MOVE:
    case BLINK_EVENT_MOUSE_DOWN:
    case BLINK_EVENT_MOUSE_UP: {
      blink::WebInputEvent::Type type =
          event->type == BLINK_EVENT_MOUSE_DOWN
              ? blink::WebInputEvent::Type::kMouseDown
          : event->type == BLINK_EVENT_MOUSE_UP
              ? blink::WebInputEvent::Type::kMouseUp
              : blink::WebInputEvent::Type::kMouseMove;
      blink::WebPointerProperties::Button button =
          blink::WebPointerProperties::Button::kNoButton;
      int click_count = 0;
      if (type != blink::WebInputEvent::Type::kMouseMove) {
        button = event->button == 2
                     ? blink::WebPointerProperties::Button::kRight
                 : event->button == 1
                     ? blink::WebPointerProperties::Button::kMiddle
                     : blink::WebPointerProperties::Button::kLeft;
        click_count = 1;
      }
      blink::WebMouseEvent mouse(type, pos, pos, button, click_count,
                                 blink::WebInputEvent::kNoModifiers, now);
      widget->HandleInputEvent(
          blink::WebCoalescedInputEvent(mouse, ui::LatencyInfo()));
      break;
    }
    case BLINK_EVENT_WHEEL: {
      blink::WebMouseWheelEvent wheel(
          blink::WebInputEvent::Type::kMouseWheel,
          blink::WebInputEvent::kNoModifiers, now);
      wheel.SetPositionInWidget(pos);
      wheel.SetPositionInScreen(pos);
      wheel.delta_x = static_cast<float>(event->delta_x);
      wheel.delta_y = static_cast<float>(event->delta_y);
      widget->HandleInputEvent(
          blink::WebCoalescedInputEvent(wheel, ui::LatencyInfo()));
      break;
    }
    case BLINK_EVENT_KEY_DOWN:
    case BLINK_EVENT_KEY_UP: {
      blink::WebInputEvent::Type type =
          event->type == BLINK_EVENT_KEY_UP
              ? blink::WebInputEvent::Type::kKeyUp
              : blink::WebInputEvent::Type::kRawKeyDown;
      blink::WebKeyboardEvent key(type, blink::WebInputEvent::kNoModifiers,
                                  now);
      key.windows_key_code = event->key_code;
      key.native_key_code = event->key_code;
      widget->HandleInputEvent(
          blink::WebCoalescedInputEvent(key, ui::LatencyInfo()));
      break;
    }
    default:
      break;
  }
}

// ---- Delegates / capture ---------------------------------------------------

void blink_view_set_navigation_delegate(
    BlinkView* view,
    const BlinkNavigationDelegate* delegate) {
  if (!view) {
    return;
  }
  if (delegate && HasAllFields(delegate)) {
    view->delegate = *delegate;
    view->has_delegate = true;
  } else {
    view->delegate = {};
    view->has_delegate = false;
  }
}

int32_t blink_view_capture_png(BlinkView* view, const char* path) {
  if (!view || !view->surface || !view->surface->last_frame || !path) {
    return 0;
  }
  const SkBitmap* bitmap = view->surface->last_frame();
  if (!bitmap || bitmap->empty()) {
    return 0;
  }
  std::optional<std::vector<uint8_t>> png =
      gfx::PNGCodec::EncodeBGRASkBitmap(*bitmap, /*discard_transparency=*/false);
  if (!png) {
    return 0;
  }
  return base::WriteFile(base::FilePath(path), *png) ? 1 : 0;
}

const char* blink_view_title(BlinkView* view) {
  if (!view || !view->view->main_frame()) {
    return "";
  }
  view->title_cache = view->view->main_frame()->GetDocument().Title().Utf8();
  return view->title_cache.c_str();
}

const char* blink_view_url(BlinkView* view) {
  if (!view) {
    return "";
  }
  view->url_cache = view->current_url;
  return view->url_cache.c_str();
}
