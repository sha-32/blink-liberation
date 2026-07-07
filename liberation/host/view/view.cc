// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/view/view.h"

#include <tuple>
#include <utility>

#include "base/check.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/unguessable_token.h"
#include "liberation/host/view/code_cache_host.h"
#include "cc/trees/layer_tree_settings.h"
#include "components/viz/common/surfaces/frame_sink_id.h"
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/system/message_pipe.h"
#include "net/base/net_errors.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/blink/public/common/tokens/tokens.h"
#include "third_party/blink/public/mojom/page/prerender_page_param.mojom.h"
#include "third_party/blink/public/mojom/page/widget.mojom.h"
#include "third_party/blink/public/mojom/widget/platform_widget.mojom.h"
#include "third_party/blink/public/mojom/loader/code_cache.mojom.h"
#include "third_party/blink/public/platform/browser_interface_broker_proxy.h"
#include "third_party/blink/public/platform/scheduler/web_agent_group_scheduler.h"
#include "third_party/blink/public/common/web_preferences/web_preferences.h"
#include "third_party/blink/public/platform/scheduler/web_thread_scheduler.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_frame_widget.h"
#include "third_party/blink/public/web/web_navigation_control.h"
#include "third_party/blink/public/web/web_navigation_params.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "third_party/blink/public/web/web_settings.h"
#include "third_party/blink/public/web/web_view.h"
#include "ui/display/screen_info.h"
#include "ui/display/screen_infos.h"
#include "url/gurl.h"

namespace liberation {

View::View()
    : agent_group_(blink::scheduler::WebThreadScheduler::MainThreadScheduler()
                       .CreateWebAgentGroupScheduler()),
      view_client_(std::make_unique<WebViewClientImpl>()),
      frame_client_(std::make_unique<LocalFrameClient>()) {
  web_view_ = blink::WebView::Create(
      view_client_.get(),
      /*is_hidden=*/false,
      /*prerender_param=*/nullptr,
      /*fenced_frame_mode=*/std::nullopt,
      /*compositing_enabled=*/true,
      /*widgets_never_composited=*/false,
      /*opener=*/nullptr,
      mojo::NullAssociatedReceiver(), *agent_group_,
      /*session_storage_namespace_id=*/std::string(),
      /*page_base_background_color=*/std::nullopt,
      base::UnguessableToken::Create(),
      /*color_provider_colors=*/nullptr,
      /*history_index=*/-1, /*history_length=*/0);
  CHECK(web_view_);

  // A bare WebView leaves blink::Settings at their raw initial values — values a
  // real renderer would have overwritten by applying the browser's
  // WebPreferences. Several of those raw defaults silently break rendering
  // (no crash, just wrong output):
  //   - default_font_size == 0, so the CSS `medium` keyword (the initial value
  //     of `font-size`) resolves to 0 and ALL default-sized text — most of the
  //     real web — lays out with zero-size glyphs and paints nothing;
  //   - loadsImagesAutomatically == false, so images never load;
  //   - the default text encoding is empty (charset-less pages mis-decode);
  //   - the generic font-family maps (serif/sans-serif/monospace/...) are unset.
  // Apply a default WebPreferences — exactly what the deleted //content renderer
  // did — to get sane values for all of these at once (including
  // javascript_enabled == true, which real pages and <script src> need).
  blink::WebView::ApplyWebPreferences(blink::web_pref::WebPreferences(),
                                      web_view_);

  main_frame_ = blink::WebLocalFrame::CreateMainFrame(
      web_view_, frame_client_.get(), /*interface_registry=*/nullptr,
      mojo::NullRemote(), blink::LocalFrameToken(), blink::DocumentToken(),
      /*policy_container=*/nullptr);
  CHECK(main_frame_);

  // Blink fetches a code-cache entry before executing any classic/module
  // script and defers the script's body until the browser replies. The frame
  // was created without a BrowserInterfaceBroker remote, so it falls back to
  // the (process-global) empty broker, which would drop the CodeCacheHost
  // receiver and hang the script (and the load event) forever — Phase 4.13d
  // blocker #3. Bind the host's CodeCacheHost (an empty cache that replies
  // "no entry") through the broker's public binder seam. Idempotent: the empty
  // broker is a singleton, so only the first View's registration takes effect
  // and every frame shares the one stateless service.
  main_frame_->GetBrowserInterfaceBroker().SetBinderForTesting(
      blink::mojom::CodeCacheHost::Name_,
      base::BindRepeating([](mojo::ScopedMessagePipeHandle pipe) {
        GetCodeCacheHost().Bind(
            mojo::PendingReceiver<blink::mojom::CodeCacheHost>(
                std::move(pipe)));
      }));

  // The main frame needs a WebFrameWidget before DidAttachLocalMainFrame (which
  // touches the widget, e.g. SetBackgroundColor). Mirror frame_test_helpers'
  // CreateFrameWidget: four dedicated associated channels; we keep the widget-
  // facing ends and drop the browser-facing peers (no host impl in 4.13a). The
  // compositor is initialized but never made visible, so no LayerTreeFrameSink
  // is requested — the GPU/frame-sink seam is deferred to 4.13c.
  mojo::AssociatedRemote<blink::mojom::FrameWidget> frame_widget;
  mojo::PendingAssociatedReceiver<blink::mojom::FrameWidget>
      frame_widget_receiver =
          frame_widget.BindNewEndpointAndPassDedicatedReceiver();
  mojo::AssociatedRemote<blink::mojom::FrameWidgetHost> frame_widget_host;
  std::ignore = frame_widget_host.BindNewEndpointAndPassDedicatedReceiver();
  mojo::AssociatedRemote<blink::mojom::Widget> widget;
  mojo::PendingAssociatedReceiver<blink::mojom::Widget> widget_receiver =
      widget.BindNewEndpointAndPassDedicatedReceiver();
  mojo::AssociatedRemote<blink::mojom::WidgetHost> widget_host;
  std::ignore = widget_host.BindNewEndpointAndPassDedicatedReceiver();

  widget_ = main_frame_->InitializeFrameWidget(
      frame_widget_host.Unbind(), std::move(frame_widget_receiver),
      widget_host.Unbind(), std::move(widget_receiver),
      viz::FrameSinkId(1, 1));
  CHECK(widget_);

  // Single-threaded, scheduler-disabled compositing: the host has no compositor
  // thread, and frames are driven synchronously via CompositeForLiberation
  // (CompositeForTest), which requires single_thread_proxy_scheduler = false.
  cc::LayerTreeSettings settings;
  settings.single_thread_proxy_scheduler = false;
  settings.use_layer_lists = true;
  display::ScreenInfos screen_infos{display::ScreenInfo()};
  widget_->InitializeCompositing(screen_infos, &settings);

  web_view_->DidAttachLocalMainFrame();
}

View::~View() {
  if (web_view_) {
    web_view_->Close();
    web_view_ = nullptr;
  }
}

void View::SetURLLoaderFactory(
    scoped_refptr<network::SharedURLLoaderFactory> factory) {
  url_loader_factory_ = factory;
  frame_client_->set_url_loader_factory(std::move(factory));
}

void View::LoadUrl(const GURL& url) {
  CHECK(url_loader_factory_) << "SetURLLoaderFactory must precede LoadUrl";
  constexpr net::NetworkTrafficAnnotationTag kAnnotation =
      net::DefineNetworkTrafficAnnotation("liberation_main_resource", R"(
          semantics {
            sender: "Liberation host navigation"
            description: "Fetches a navigated document's main HTML resource."
            trigger: "blink_view_load_url / a corpus run."
            data: "An HTTP(S) GET for the navigated URL."
            destination: WEBSITE
          }
          policy {
            cookies_allowed: YES
            setting: "No user setting; the embedder drives navigations."
            policy_exception_justification: "Embedder-initiated load."
          })");
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = url;
  url_loader_ =
      network::SimpleURLLoader::Create(std::move(request), kAnnotation);
  // Commit error pages too (4xx/5xx still have a body worth rendering).
  url_loader_->SetAllowHttpErrorResults(true);
  // 5 MiB cap (DownloadToString's max for a bounded string). Main HTML
  // documents are well under this; subresources stream separately.
  url_loader_->DownloadToString(
      url_loader_factory_.get(),
      base::BindOnce(&View::OnMainResourceLoaded, base::Unretained(this), url),
      5u * 1024 * 1024);
}

void View::OnMainResourceLoaded(GURL url, std::optional<std::string> body) {
  if (!body.has_value()) {
    // Fetch failed (net error / TLS / DNS). Surface to the caller; don't
    // commit. main_resource_net_error() carries the reason.
    if (main_resource_failed_closure_) {
      std::move(main_resource_failed_closure_).Run();
    }
    return;
  }
  std::string mime_type = "text/html";
  if (const network::mojom::URLResponseHead* head = url_loader_->ResponseInfo();
      head && !head->mime_type.empty()) {
    mime_type = head->mime_type;
  }
  auto params = std::make_unique<blink::WebNavigationParams>();
  params->url = url;
  blink::WebNavigationParams::FillStaticResponse(
      params.get(), blink::WebString::FromUtf8(mime_type), "UTF-8",
      base::span(body.value()));
  frame_client_->navigation_control()->CommitNavigation(std::move(params),
                                                        /*extra_data=*/nullptr);
}

int View::main_resource_net_error() const {
  return url_loader_ ? url_loader_->NetError() : net::ERR_FAILED;
}

void View::CommitStaticHtml(const GURL& url, const std::string& html) {
  auto params = std::make_unique<blink::WebNavigationParams>();
  params->url = url;
  blink::WebNavigationParams::FillStaticResponse(params.get(), "text/html",
                                                 "UTF-8", base::span(html));
  frame_client_->navigation_control()->CommitNavigation(std::move(params),
                                                        /*extra_data=*/nullptr);
}

}  // namespace liberation
