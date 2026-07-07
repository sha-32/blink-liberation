// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_VIEW_VIEW_H_
#define LIBERATION_HOST_VIEW_VIEW_H_

#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "liberation/host/view/local_frame_client.h"
#include "liberation/host/view/web_view_client.h"
#include "url/gurl.h"

namespace network {
class SharedURLLoaderFactory;
class SimpleURLLoader;
}

namespace blink {
class WebFrameWidget;
class WebLocalFrame;
class WebView;
namespace scheduler {
class WebAgentGroupScheduler;
}
}  // namespace blink

namespace liberation {

// A single in-process page: owns a blink::WebView + its main WebLocalFrame.
// This is the renderer-side bring-up that replaces the deleted
// //content/renderer (RenderViewImpl/RenderFrameImpl), pared to one main frame.
//
// Phase 4.13a: load static documents (no widget, no compositing, no network).
// 4.13b adds the real network load path; 4.13c adds the WebFrameWidget +
// compositing so a loaded page paints. See 4.13-page-rendering.md.
//
// Must be constructed on the engine main thread after RuntimeInit().
class View {
 public:
  View();
  ~View();

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  // Commits a static (in-memory) HTML document — no network fetch. The body is
  // supplied directly via WebNavigationParams::FillStaticResponse. Load
  // progress surfaces through frame_client().
  void CommitStaticHtml(const GURL& url, const std::string& html);

  // Sets the factory Blink uses for subresource loads (Phase 4.13b); forwards
  // to the LocalFrameClient and is also used by LoadUrl for the main resource.
  // Set before loading a real URL.
  void SetURLLoaderFactory(
      scoped_refptr<network::SharedURLLoaderFactory> factory);

  // Loads a real URL (Phase 4.13d): fetches the main resource through the host
  // factory and commits it, after which subresources load via the
  // LocalFrameClient. Requires SetURLLoaderFactory first. The main-resource
  // fetch is the host playing the browser's navigation role (the renderer never
  // fetches its own main resource). On fetch failure, runs the closure set via
  // set_main_resource_failed_closure(); on success, DidFinishLoad fires as
  // usual (see frame_client().set_load_closure()).
  void LoadUrl(const GURL& url);

  void set_main_resource_failed_closure(base::OnceClosure closure) {
    main_resource_failed_closure_ = std::move(closure);
  }
  // net error of the last main-resource fetch (net::OK on success), valid after
  // LoadUrl completes.
  int main_resource_net_error() const;

  LocalFrameClient& frame_client() { return *frame_client_; }
  blink::WebLocalFrame* main_frame() { return main_frame_; }
  blink::WebFrameWidget* widget() { return widget_; }

 private:
  // Called when LoadUrl's main-resource fetch completes (body is nullopt on
  // failure).
  void OnMainResourceLoaded(GURL url, std::optional<std::string> body);

  std::unique_ptr<blink::scheduler::WebAgentGroupScheduler> agent_group_;
  std::unique_ptr<WebViewClientImpl> view_client_;
  std::unique_ptr<LocalFrameClient> frame_client_;
  scoped_refptr<network::SharedURLLoaderFactory> url_loader_factory_;
  std::unique_ptr<network::SimpleURLLoader> url_loader_;
  base::OnceClosure main_resource_failed_closure_;
  raw_ptr<blink::WebView> web_view_ = nullptr;        // owned by blink (Close())
  raw_ptr<blink::WebLocalFrame> main_frame_ = nullptr;  // owned by web_view_
  raw_ptr<blink::WebFrameWidget> widget_ = nullptr;     // owned by main_frame_
};

}  // namespace liberation

#endif  // LIBERATION_HOST_VIEW_VIEW_H_
